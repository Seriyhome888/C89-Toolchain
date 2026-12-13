#include "emit.h"
#include <stdlib.h>
#include <string.h>

static EmitMode current_mode = EMIT_MODE_ASM;

static const char* gpr32[] = { "eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi" };
static const char* gpr16[] = { "ax",  "cx",  "dx",  "bx",  "sp",  "bp",  "si",  "di" };
static const char* gpr8[] = { "al",  "cl",  "dl",  "bl",  "ah",  "ch",  "dh",  "bh" };

static const char* cc_suffix[] = {
	"e", "ne", "l", "le", "g", "ge", "b", "be", "a", "ae", "p", "np"
};

// x86 condition code nibbles for 0x0F 0x80+cc (Jcc) and 0x0F 0x90+cc (SETcc)
static const unsigned char cc_opcode_nibble[] = {
	0x4, // CC_E  (jz/sete)
	0x5, // CC_NE (jnz/setne)
	0xC, // CC_L  (jl/setl)
	0xE, // CC_LE (jle/setle)
	0xF, // CC_G  (jg/setg)
	0xD, // CC_GE (jge/setge)
	0x2, // CC_B  (jb/setb)
	0x6, // CC_BE (jbe/setbe)
	0x7, // CC_A  (ja/seta)
	0x3, // CC_AE (jae/setae)
	0xA, // CC_P  (jp/setp)
	0xB  // CC_NP (jnp/setnp)
};

MemAddr mem_ebp(int signed_offset) {
	MemAddr m = { 0, HW_EBP, NULL, signed_offset };
	return m;
}

MemAddr mem_reg(HwReg base, int disp) {
	MemAddr m = { 0, base, NULL, disp };
	return m;
}

MemAddr mem_sym(const char* label, int disp) {
	MemAddr m = { 1, HW_EAX, label, disp };
	return m;
}

static int is_internal_asm_label(const char* name) {
	if (!name) return 0;
	return (strncmp(name, "str_lbl_", 8) == 0 ||
		strncmp(name, "__init_str_", 11) == 0 ||
		strncmp(name, "flt_lbl_", 8) == 0 ||
		strncmp(name, "dbl_lbl_", 8) == 0 ||
		strncmp(name, "inc_dbl_one_", 12) == 0 ||
		strncmp(name, "inc_one_", 8) == 0 ||
		strncmp(name, "u32_f64_", 8) == 0 ||
		strncmp(name, "f64_u31_", 8) == 0 ||
		strncmp(name, "dbl_neg_mask_", 13) == 0 ||
		strncmp(name, "neg_mask_", 9) == 0);
}

static void format_asm_sym(const char* name, char* buf, size_t max_len) {
	if (!name) {
		snprintf(buf, max_len, "   ");
	}
	else if (is_internal_asm_label(name)) {
		snprintf(buf, max_len, "%s", name);
	}
	else {
		snprintf(buf, max_len, "_%s", name);
	}
}

static void format_mem_asm(MemAddr m, char* buf, size_t max_len) {
	if (m.is_symbol) {
		char sbuf[128];
		format_asm_sym(m.sym_name, sbuf, sizeof(sbuf));
		if (m.disp == 0) snprintf(buf, max_len, "%s", sbuf);
		else if (m.disp > 0) snprintf(buf, max_len, "%s + %d", sbuf, m.disp);
		else snprintf(buf, max_len, "%s - %d", sbuf, -m.disp);
	}
	else {
		if (m.disp == 0) snprintf(buf, max_len, "%s", gpr32[m.base_reg]);
		else if (m.disp > 0) snprintf(buf, max_len, "%s + %d", gpr32[m.base_reg], m.disp);
		else snprintf(buf, max_len, "%s - %d", gpr32[m.base_reg], -m.disp);
	}
}

static void emit_real8_formatted(double val) {
	char buf[64];
	snprintf(buf, sizeof(buf), "%.17g", val);
	if (!strchr(buf, '.') && !strchr(buf, 'e') && !strchr(buf, 'E')) {
		strcat(buf, ".0");
	}
	printf("%s", buf);
}

// ============================================================================
// WIN32 COFF .OBJ & X86 MACHINE CODE ENCODER ENGINE
// ============================================================================

#define IMAGE_FILE_MACHINE_I386          0x014C
#define IMAGE_SCN_CNT_CODE               0x00000020
#define IMAGE_SCN_CNT_INITIALIZED_DATA   0x00000040
#define IMAGE_SCN_ALIGN_4BYTES           0x00300000
#define IMAGE_SCN_ALIGN_16BYTES          0x00500000
#define IMAGE_SCN_MEM_EXECUTE            0x20000000
#define IMAGE_SCN_MEM_READ               0x40000000
#define IMAGE_SCN_MEM_WRITE              0x80000000

#define IMAGE_REL_I386_DIR32             0x0006
#define IMAGE_REL_I386_REL32             0x0014

#define IMAGE_SYM_CLASS_EXTERNAL         2
#define IMAGE_SYM_CLASS_STATIC           3

typedef struct {
	unsigned char* data;
	int size;
	int cap;
} ByteBuf;

typedef struct {
	unsigned int virtual_addr;
	int sym_index;
	unsigned short type;
} CoffReloc;

typedef struct {
	char name[64];
	unsigned int value;
	short section_num;     // 0 = UNDEF/EXTERN, 1 = .text, 2 = .data
	unsigned short type;   // 0x20 = function, 0x00 = data/label
	unsigned char storage_class;
	int is_c_symbol;       // 1 = prepend '_' for Win32 cdecl ABI
} CoffSym;

typedef struct {
	int patch_offset;      // Byte offset in text_buf of the 4-byte rel32 field
	int target_label;      // $$L<id>
} LabelPatch;

static char obj_output_path[260] = "output.obj";
static ByteBuf text_buf = { 0 };
static ByteBuf data_buf = { 0 };

static CoffReloc* text_relocs = NULL;
static int text_reloc_count = 0, text_reloc_cap = 0;

static CoffReloc* data_relocs = NULL;
static int data_reloc_count = 0, data_reloc_cap = 0;

static CoffSym* coff_syms = NULL;
static int coff_sym_count = 0, coff_sym_cap = 0;

static int* label_offsets = NULL;
static int label_cap = 0;

static LabelPatch* label_patches = NULL;
static int label_patch_count = 0, label_patch_cap = 0;

static PeObjLine* obj_lines = NULL;
static int obj_line_count = 0, obj_line_cap = 0;

static PeObjFuncDebug* obj_funcs = NULL;
static int obj_func_count = 0, obj_func_cap = 0;

static PeObjLocal* obj_locals = NULL;
static int obj_local_count = 0, obj_local_cap = 0;

void emit_set_obj_output(const char* filename) {
	if (filename) {
		strncpy(obj_output_path, filename, sizeof(obj_output_path) - 1);
		obj_output_path[sizeof(obj_output_path) - 1] = '\0';
	}
}

static void buf_push_u8(ByteBuf* b, unsigned char v) {
	if (b->size >= b->cap) {
		b->cap = (b->cap == 0) ? 1024 : (b->cap * 2);
		b->data = (unsigned char*)realloc(b->data, (size_t)b->cap);
		if (!b->data) { fprintf(stderr, "Fatal Error: Out of memory in OBJ encoder.\n"); exit(1); }
	}
	b->data[b->size++] = v;
}

static void buf_push_u32(ByteBuf* b, unsigned int v) {
	buf_push_u8(b, (unsigned char)(v & 0xFF));
	buf_push_u8(b, (unsigned char)((v >> 8) & 0xFF));
	buf_push_u8(b, (unsigned char)((v >> 16) & 0xFF));
	buf_push_u8(b, (unsigned char)((v >> 24) & 0xFF));
}

static void buf_push_bytes(ByteBuf* b, const void* src, int len) {
	const unsigned char* p = (const unsigned char*)src;
	for (int i = 0; i < len; i++) buf_push_u8(b, p[i]);
}


static int find_or_add_coff_sym(const char* name, int is_c_symbol) {
	for (int i = 0; i < coff_sym_count; i++) {
		if (strcmp(coff_syms[i].name, name) == 0 && coff_syms[i].is_c_symbol == is_c_symbol) {
			return i;
		}
	}
	if (coff_sym_count >= coff_sym_cap) {
		coff_sym_cap = (coff_sym_cap == 0) ? 128 : (coff_sym_cap * 2);
		coff_syms = (CoffSym*)realloc(coff_syms, sizeof(CoffSym) * (size_t)coff_sym_cap);
		if (!coff_syms) { fprintf(stderr, "Fatal Error: Out of memory.\n"); exit(1); }
	}
	int idx = coff_sym_count++;
	memset(&coff_syms[idx], 0, sizeof(CoffSym));
	strncpy(coff_syms[idx].name, name, sizeof(coff_syms[idx].name) - 1);
	coff_syms[idx].section_num = 0;
	coff_syms[idx].storage_class = IMAGE_SYM_CLASS_EXTERNAL;
	coff_syms[idx].is_c_symbol = is_c_symbol;
	return idx;
}

static void add_text_reloc(unsigned int vaddr, int sym_idx, unsigned short type) {
	if (text_reloc_count >= text_reloc_cap) {
		text_reloc_cap = (text_reloc_cap == 0) ? 128 : (text_reloc_cap * 2);
		text_relocs = (CoffReloc*)realloc(text_relocs, sizeof(CoffReloc) * (size_t)text_reloc_cap);
	}
	text_relocs[text_reloc_count].virtual_addr = vaddr;
	text_relocs[text_reloc_count].sym_index = sym_idx;
	text_relocs[text_reloc_count].type = type;
	text_reloc_count++;
}

static void add_data_reloc(unsigned int vaddr, int sym_idx, unsigned short type) {
	if (data_reloc_count >= data_reloc_cap) {
		data_reloc_cap = (data_reloc_cap == 0) ? 64 : (data_reloc_cap * 2);
		data_relocs = (CoffReloc*)realloc(data_relocs, sizeof(CoffReloc) * (size_t)data_reloc_cap);
	}
	data_relocs[data_reloc_count].virtual_addr = vaddr;
	data_relocs[data_reloc_count].sym_index = sym_idx;
	data_relocs[data_reloc_count].type = type;
	data_reloc_count++;
}

static void obj_record_label(int label_id) {
	if (label_id >= label_cap) {
		int new_cap = (label_cap == 0) ? 256 : label_cap;
		while (new_cap <= label_id) new_cap *= 2;
		label_offsets = (int*)realloc(label_offsets, sizeof(int) * (size_t)new_cap);
		for (int i = label_cap; i < new_cap; i++) label_offsets[i] = -1;
		label_cap = new_cap;
	}
	label_offsets[label_id] = text_buf.size;
}

static void obj_add_label_patch(int patch_offset, int target_label) {
	if (label_patch_count >= label_patch_cap) {
		label_patch_cap = (label_patch_cap == 0) ? 128 : (label_patch_cap * 2);
		label_patches = (LabelPatch*)realloc(label_patches, sizeof(LabelPatch) * (size_t)label_patch_cap);
	}
	label_patches[label_patch_count].patch_offset = patch_offset;
	label_patches[label_patch_count].target_label = target_label;
	label_patch_count++;
}

static void obj_resolve_label_patches(void) {
	for (int i = 0; i < label_patch_count; i++) {
		int p_off = label_patches[i].patch_offset;
		int lbl = label_patches[i].target_label;
		if (lbl < 0 || lbl >= label_cap || label_offsets[lbl] < 0) {
			fprintf(stderr, "Backend OBJ Error: Unresolved internal label $$L%d.\n", lbl);
			exit(1);
		}
		int target_off = label_offsets[lbl];
		int rel32 = target_off - (p_off + 4);
		text_buf.data[p_off + 0] = (unsigned char)(rel32 & 0xFF);
		text_buf.data[p_off + 1] = (unsigned char)((rel32 >> 8) & 0xFF);
		text_buf.data[p_off + 2] = (unsigned char)((rel32 >> 16) & 0xFF);
		text_buf.data[p_off + 3] = (unsigned char)((rel32 >> 24) & 0xFF);
	}
	label_patch_count = 0;
}

static void obj_emit_modrm_mem(int reg_opcode, MemAddr m) {
	int reg_field = (reg_opcode & 7) << 3;
	if (m.is_symbol) {
		buf_push_u8(&text_buf, (unsigned char)(0x05 | reg_field));
		int is_c_sym = !is_internal_asm_label(m.sym_name);
		int sym_idx = find_or_add_coff_sym(m.sym_name, is_c_sym);
		add_text_reloc((unsigned int)text_buf.size, sym_idx, IMAGE_REL_I386_DIR32);
		buf_push_u32(&text_buf, (unsigned int)m.disp);
		return;
	}

	int rm = m.base_reg & 7;
	int needs_sib = (rm == HW_ESP);

	if (m.disp == 0 && rm != HW_EBP) {
		buf_push_u8(&text_buf, (unsigned char)(0x00 | reg_field | rm));
		if (needs_sib) buf_push_u8(&text_buf, 0x24);
	}
	else if (m.disp >= -128 && m.disp <= 127) {
		buf_push_u8(&text_buf, (unsigned char)(0x40 | reg_field | rm));
		if (needs_sib) buf_push_u8(&text_buf, 0x24);
		buf_push_u8(&text_buf, (unsigned char)(m.disp & 0xFF));
	}
	else {
		buf_push_u8(&text_buf, (unsigned char)(0x80 | reg_field | rm));
		if (needs_sib) buf_push_u8(&text_buf, 0x24);
		buf_push_u32(&text_buf, (unsigned int)m.disp);
	}
}

static void obj_emit_modrm_reg(int reg_opcode, int rm_reg) {
	buf_push_u8(&text_buf, (unsigned char)(0xC0 | ((reg_opcode & 7) << 3) | (rm_reg & 7)));
}

static void write_coff_object_file(void) {
	FILE* f = fopen(obj_output_path, "wb");
	if (!f) {
		fprintf(stderr, "Error: Could not open output object file %s\n", obj_output_path);
		exit(1);
	}

	ByteBuf str_tab = { 0 };
	buf_push_u32(&str_tab, 4);

	unsigned int text_raw_ptr = 20 + (2 * 40);
	unsigned int data_raw_ptr = text_raw_ptr + (unsigned int)text_buf.size;
	unsigned int text_reloc_ptr = (text_reloc_count > 0) ? (data_raw_ptr + (unsigned int)data_buf.size) : 0;
	unsigned int data_reloc_ptr = (data_reloc_count > 0)
		? (data_raw_ptr + (unsigned int)data_buf.size + (unsigned int)(text_reloc_count * 10))
		: 0;
	unsigned int symtab_ptr = data_raw_ptr + (unsigned int)data_buf.size
		+ (unsigned int)((text_reloc_count + data_reloc_count) * 10);
	// 1. COFF File Header (20 bytes)
	unsigned short machine = IMAGE_FILE_MACHINE_I386;
	unsigned short num_sections = 2;
	unsigned int time_stamp = 0;
	unsigned int num_syms = (unsigned int)coff_sym_count;
	unsigned short opt_hdr_size = 0;
	unsigned short characteristics = 0;
	fwrite(&machine, 2, 1, f);
	fwrite(&num_sections, 2, 1, f);
	fwrite(&time_stamp, 4, 1, f);
	fwrite(&symtab_ptr, 4, 1, f);
	fwrite(&num_syms, 4, 1, f);
	fwrite(&opt_hdr_size, 2, 1, f);
	fwrite(&characteristics, 2, 1, f);
	// 2. Section Header 1: .text (40 bytes)
	char sec_name[8];
	unsigned int zero32 = 0;
	unsigned short zero16 = 0;
	unsigned int sec_size, sec_ptr, rel_ptr, sec_chars;
	unsigned short rel_cnt;
	memset(sec_name, 0, 8);
	memcpy(sec_name, ".text", 5);
	sec_size = (unsigned int)text_buf.size;
	sec_ptr = (sec_size > 0) ? text_raw_ptr : 0;
	rel_ptr = text_reloc_ptr;
	rel_cnt = (unsigned short)text_reloc_count;
	sec_chars = IMAGE_SCN_CNT_CODE | IMAGE_SCN_ALIGN_16BYTES | IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ;
	fwrite(sec_name, 1, 8, f);
	fwrite(&zero32, 4, 1, f);
	fwrite(&zero32, 4, 1, f);
	fwrite(&sec_size, 4, 1, f);
	fwrite(&sec_ptr, 4, 1, f);
	fwrite(&rel_ptr, 4, 1, f);
	fwrite(&zero32, 4, 1, f);
	fwrite(&rel_cnt, 2, 1, f);
	fwrite(&zero16, 2, 1, f);
	fwrite(&sec_chars, 4, 1, f);
	// 3. Section Header 2: .data (40 bytes)
	memset(sec_name, 0, 8);
	memcpy(sec_name, ".data", 5);
	sec_size = (unsigned int)data_buf.size;
	sec_ptr = (sec_size > 0) ? data_raw_ptr : 0;
	rel_ptr = data_reloc_ptr;
	rel_cnt = (unsigned short)data_reloc_count;
	sec_chars = IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_ALIGN_4BYTES | IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE;
	fwrite(sec_name, 1, 8, f);
	fwrite(&zero32, 4, 1, f);
	fwrite(&zero32, 4, 1, f);
	fwrite(&sec_size, 4, 1, f);
	fwrite(&sec_ptr, 4, 1, f);
	fwrite(&rel_ptr, 4, 1, f);
	fwrite(&zero32, 4, 1, f);
	fwrite(&rel_cnt, 2, 1, f);
	fwrite(&zero16, 2, 1, f);
	fwrite(&sec_chars, 4, 1, f);
	// 4. Raw Section Data
	if (text_buf.size > 0) fwrite(text_buf.data, 1, (size_t)text_buf.size, f);
	if (data_buf.size > 0) fwrite(data_buf.data, 1, (size_t)data_buf.size, f);
	// 5. Relocation Entries
	for (int i = 0; i < text_reloc_count; i++) {
		unsigned int sidx = (unsigned int)text_relocs[i].sym_index;
		fwrite(&text_relocs[i].virtual_addr, 4, 1, f);
		fwrite(&sidx, 4, 1, f);
		fwrite(&text_relocs[i].type, 2, 1, f);
	}
	for (int i = 0; i < data_reloc_count; i++) {
		unsigned int sidx = (unsigned int)data_relocs[i].sym_index;
		fwrite(&data_relocs[i].virtual_addr, 4, 1, f);
		fwrite(&sidx, 4, 1, f);
		fwrite(&data_relocs[i].type, 2, 1, f);
	}
	// 6. Symbol Table
	for (int i = 0; i < coff_sym_count; i++) {
		char full_name[80];
		if (coff_syms[i].is_c_symbol) {
			snprintf(full_name, sizeof(full_name), "_%s", coff_syms[i].name);
		}
		else {
			snprintf(full_name, sizeof(full_name), "%s", coff_syms[i].name);
		}
		size_t nlen = strlen(full_name);
		unsigned char name_field[8];
		memset(name_field, 0, 8);
		if (nlen <= 8) {
			memcpy(name_field, full_name, nlen);
		}
		else {
			unsigned int str_offset = (unsigned int)str_tab.size;
			buf_push_bytes(&str_tab, full_name, (int)(nlen + 1));
			memcpy(name_field + 4, &str_offset, 4);
		}
		unsigned char aux_count = 0;
		fwrite(name_field, 1, 8, f);
		fwrite(&coff_syms[i].value, 4, 1, f);
		fwrite(&coff_syms[i].section_num, 2, 1, f);
		fwrite(&coff_syms[i].type, 2, 1, f);
		fwrite(&coff_syms[i].storage_class, 1, 1, f);
		fwrite(&aux_count, 1, 1, f);
	}
	// 7. String Table
	unsigned int total_str_size = (unsigned int)str_tab.size;
	str_tab.data[0] = (unsigned char)(total_str_size & 0xFF);
	str_tab.data[1] = (unsigned char)((total_str_size >> 8) & 0xFF);
	str_tab.data[2] = (unsigned char)((total_str_size >> 16) & 0xFF);
	str_tab.data[3] = (unsigned char)((total_str_size >> 24) & 0xFF);
	fwrite(str_tab.data, 1, (size_t)str_tab.size, f);
	fclose(f);
	free(str_tab.data);
}

void emit_capture_obj_module(PeObjModule* out_mod) {
	memset(out_mod, 0, sizeof(PeObjModule));

	if (text_buf.size > 0) {
		out_mod->text_data = (unsigned char*)malloc((size_t)text_buf.size);
		memcpy(out_mod->text_data, text_buf.data, (size_t)text_buf.size);
		out_mod->text_size = text_buf.size;
	}
	if (data_buf.size > 0) {
		out_mod->data_data = (unsigned char*)malloc((size_t)data_buf.size);
		memcpy(out_mod->data_data, data_buf.data, (size_t)data_buf.size);
		out_mod->data_size = data_buf.size;
	}
	if (text_reloc_count > 0) {
		out_mod->text_relocs = (PeObjReloc*)malloc(sizeof(PeObjReloc) * (size_t)text_reloc_count);
		for (int i = 0; i < text_reloc_count; i++) {
			out_mod->text_relocs[i].virtual_addr = text_relocs[i].virtual_addr;
			out_mod->text_relocs[i].sym_index = text_relocs[i].sym_index;
			out_mod->text_relocs[i].type = text_relocs[i].type;
		}
		out_mod->text_reloc_count = text_reloc_count;
	}
	if (data_reloc_count > 0) {
		out_mod->data_relocs = (PeObjReloc*)malloc(sizeof(PeObjReloc) * (size_t)data_reloc_count);
		for (int i = 0; i < data_reloc_count; i++) {
			out_mod->data_relocs[i].virtual_addr = data_relocs[i].virtual_addr;
			out_mod->data_relocs[i].sym_index = data_relocs[i].sym_index;
			out_mod->data_relocs[i].type = data_relocs[i].type;
		}
		out_mod->data_reloc_count = data_reloc_count;
	}
	if (coff_sym_count > 0) {
		out_mod->syms = (PeObjSym*)malloc(sizeof(PeObjSym) * (size_t)coff_sym_count);
		for (int i = 0; i < coff_sym_count; i++) {
			strcpy(out_mod->syms[i].name, coff_syms[i].name);
			out_mod->syms[i].value = coff_syms[i].value;
			out_mod->syms[i].section_num = coff_syms[i].section_num;
			out_mod->syms[i].type = coff_syms[i].type;
			out_mod->syms[i].storage_class = coff_syms[i].storage_class;
			out_mod->syms[i].is_c_symbol = coff_syms[i].is_c_symbol;
		}
		out_mod->sym_count = coff_sym_count;
	}
	if (obj_line_count > 0) {
		out_mod->lines = (PeObjLine*)malloc(sizeof(PeObjLine) * (size_t)obj_line_count);
		memcpy(out_mod->lines, obj_lines, sizeof(PeObjLine) * (size_t)obj_line_count);
		out_mod->line_count = obj_line_count;
	}
	if (obj_func_count > 0) {
		out_mod->funcs = (PeObjFuncDebug*)malloc(sizeof(PeObjFuncDebug) * (size_t)obj_func_count);
		memcpy(out_mod->funcs, obj_funcs, sizeof(PeObjFuncDebug) * (size_t)obj_func_count);
		out_mod->func_count = obj_func_count;
	}
	if (obj_local_count > 0) {
		out_mod->locals = (PeObjLocal*)malloc(sizeof(PeObjLocal) * (size_t)obj_local_count);
		memcpy(out_mod->locals, obj_locals, sizeof(PeObjLocal) * (size_t)obj_local_count);
		out_mod->local_count = obj_local_count;
	}
}

int emit_debug_func_begin(const char* name, const char* file, int start_line) {
	if (current_mode != EMIT_MODE_OBJ) return -1;
	if (obj_func_count >= obj_func_cap) {
		obj_func_cap = (obj_func_cap == 0) ? 32 : (obj_func_cap * 2);
		obj_funcs = (PeObjFuncDebug*)realloc(obj_funcs, sizeof(PeObjFuncDebug) * (size_t)obj_func_cap);
	}
	int idx = obj_func_count++;
	memset(&obj_funcs[idx], 0, sizeof(PeObjFuncDebug));
	if (name) {
		strncpy(obj_funcs[idx].name, name, sizeof(obj_funcs[idx].name) - 1);
	}
	if (file) {
		strncpy(obj_funcs[idx].file, file, sizeof(obj_funcs[idx].file) - 1);
	}
	obj_funcs[idx].start_line = start_line > 0 ? start_line : 1;
	obj_funcs[idx].start_off = (unsigned int)text_buf.size;
	obj_funcs[idx].end_off = (unsigned int)text_buf.size;
	return idx;
}

void emit_debug_func_end(int func_idx) {
	if (current_mode != EMIT_MODE_OBJ) return;
	if (func_idx < 0 || func_idx >= obj_func_count) return;
	obj_funcs[func_idx].end_off = (unsigned int)text_buf.size;
}

void emit_debug_line(const char* file, int line) {
	if (current_mode != EMIT_MODE_OBJ || line <= 0) return;
	unsigned int cur_off = (unsigned int)text_buf.size;
	const char* safe_file = file ? file : "";
	if (obj_line_count > 0) {
		PeObjLine* last = &obj_lines[obj_line_count - 1];
		if (last->text_offset == cur_off) {
			last->line = line;
			strncpy(last->file, safe_file, sizeof(last->file) - 1);
			last->file[sizeof(last->file) - 1] = '\0';
			return;
		}
		if (last->line == line && strcmp(last->file, safe_file) == 0) {
			return;
		}
	}
	if (obj_line_count >= obj_line_cap) {
		obj_line_cap = (obj_line_cap == 0) ? 256 : (obj_line_cap * 2);
		obj_lines = (PeObjLine*)realloc(obj_lines, sizeof(PeObjLine) * (size_t)obj_line_cap);
	}
	PeObjLine* entry = &obj_lines[obj_line_count++];
	memset(entry, 0, sizeof(*entry));
	entry->text_offset = cur_off;
	entry->line = line;
	strncpy(entry->file, safe_file, sizeof(entry->file) - 1);
}

void emit_debug_local(int func_idx, const char* name, const char* type_name, int ebp_offset, int size) {
	if (current_mode != EMIT_MODE_OBJ) return;
	if (func_idx < 0 || !name || !name[0]) return;
	for (int i = obj_local_count - 1; i >= 0 && obj_locals[i].func_index == func_idx; i--) {
		if (obj_locals[i].ebp_offset == ebp_offset && strcmp(obj_locals[i].name, name) == 0) {
			return;
		}
	}
	if (obj_local_count >= obj_local_cap) {
		obj_local_cap = (obj_local_cap == 0) ? 128 : (obj_local_cap * 2);
		obj_locals = (PeObjLocal*)realloc(obj_locals, sizeof(PeObjLocal) * (size_t)obj_local_cap);
	}
	PeObjLocal* loc = &obj_locals[obj_local_count++];
	memset(loc, 0, sizeof(*loc));
	loc->func_index = func_idx;
	strncpy(loc->name, name, sizeof(loc->name) - 1);
	strncpy(loc->type_name, (type_name && type_name[0]) ? type_name : "int", sizeof(loc->type_name) - 1);
	loc->ebp_offset = ebp_offset;
	loc->size = size > 0 ? size : 4;
}

// ============================================================================
// PUBLIC DUAL-MODE EMISSION API
// ============================================================================
void emit_init(EmitMode mode) {
	current_mode = mode;
	if (mode == EMIT_MODE_OBJ) {
		text_buf.size = 0;
		data_buf.size = 0;
		text_reloc_count = 0;
		data_reloc_count = 0;
		coff_sym_count = 0;
		label_patch_count = 0;
		obj_line_count = 0;
		obj_func_count = 0;
		obj_local_count = 0;
	}
}
void emit_begin_module(void) {
	if (current_mode == EMIT_MODE_ASM) {
		printf(".model flat, syscall\n");
		printf("option casemap:none\n");
		printf(".code\n\n");
	}
}
void emit_end_module(void) {
	if (current_mode == EMIT_MODE_ASM) {
		printf("end\n");
	}
	else {
		write_coff_object_file();
	}
}
void emit_begin_func(const char* name, int is_static, int total_frame, int probe_lbl, int done_lbl) {
	if (current_mode == EMIT_MODE_ASM) {
		if (!is_static) {
			printf("PUBLIC _%s\n", name);
		}
		printf("_%s proc\n", name);
		printf("    push ebp\n    mov ebp, esp\n");
		if (total_frame >= 4096) {
			printf("    mov eax, %d\n", total_frame);
			printf("$$L%d:\n", probe_lbl);
			printf("    cmp eax, 4096\n");
			printf("    jb $$L%d\n", done_lbl);
			printf("    sub esp, 4096\n");
			printf("    test dword ptr [esp], eax\n");
			printf("    sub eax, 4096\n");
			printf("    jmp $$L%d\n", probe_lbl);
			printf("$$L%d:\n", done_lbl);
			printf("    sub esp, eax\n");
		}
		else {
			printf("    sub esp, %d\n", total_frame);
		}
	}
	else {
		int idx = find_or_add_coff_sym(name, 1);
		coff_syms[idx].value = (unsigned int)text_buf.size;
		coff_syms[idx].section_num = 1; // .text
		coff_syms[idx].type = 0x0020;   // Function
		coff_syms[idx].storage_class = is_static ? IMAGE_SYM_CLASS_STATIC : IMAGE_SYM_CLASS_EXTERNAL;
		emit_push_r(HW_EBP);
		emit_mov_rr(HW_EBP, HW_ESP);
		if (total_frame >= 4096) {
			emit_mov_ri(HW_EAX, total_frame);
			emit_label(probe_lbl);
			emit_cmp_ri(HW_EAX, 4096);
			emit_jcc(CC_B, done_lbl);
			emit_sub_ri(HW_ESP, 4096);
			// test dword ptr [esp], eax -> 85 04 24
			buf_push_u8(&text_buf, 0x85);
			buf_push_u8(&text_buf, 0x04);
			buf_push_u8(&text_buf, 0x24);
			emit_sub_ri(HW_EAX, 4096);
			emit_jmp(probe_lbl);
			emit_label(done_lbl);
			emit_sub_rr(HW_ESP, HW_EAX);
		}
		else {
			emit_sub_ri(HW_ESP, total_frame);
		}
	}
}

void emit_end_func(const char* name, int callee_cleanup_bytes) {
	if (current_mode == EMIT_MODE_ASM) {
		if (callee_cleanup_bytes > 0)
			printf("    mov esp, ebp\n    pop ebp\n    ret %d\n_%s endp\n\n", callee_cleanup_bytes, name);
		else
			printf("    mov esp, ebp\n    pop ebp\n    ret\n_%s endp\n\n", name);
	}
	else {
		emit_func_epilogue_ret(callee_cleanup_bytes);
		obj_resolve_label_patches();
	}
}

void emit_label(int label_id) {
	if (current_mode == EMIT_MODE_ASM) {
		printf("$$L%d:\n", label_id);
	}
	else {
		obj_record_label(label_id);
	}
}
void emit_comment(const char* text) {
	if (current_mode == EMIT_MODE_ASM) {
		printf("    ; %s\n", text);
	}
}
static void obj_define_data_label(const char* label) {
	if (!label) return;
	int is_c = !is_internal_asm_label(label);
	int idx = find_or_add_coff_sym(label, is_c);
	coff_syms[idx].value = (unsigned int)data_buf.size;
	coff_syms[idx].section_num = 2; // .data
	coff_syms[idx].type = 0x0000;
	if (!is_c) {
		coff_syms[idx].storage_class = IMAGE_SYM_CLASS_STATIC;
	}
}
void emit_inline_real4(const char* prefix, int id, double val) {
	if (current_mode == EMIT_MODE_ASM) {
		printf("    .data\n%s_%d REAL4 %.1f\n    .code\n", prefix, id, val);
	}
	else {
		char lbl[64];
		snprintf(lbl, sizeof(lbl), "%s_%d", prefix, id);
		obj_define_data_label(lbl);
		float f = (float)val;
		buf_push_bytes(&data_buf, &f, 4);
	}
}
void emit_inline_real8(const char* prefix, int id, double val) {
	if (current_mode == EMIT_MODE_ASM) {
		printf("    .data\n%s_%d REAL8 %.1f\n    .code\n", prefix, id, val);
	}
	else {
		char lbl[64];
		snprintf(lbl, sizeof(lbl), "%s_%d", prefix, id);
		obj_define_data_label(lbl);
		double d = val;
		buf_push_bytes(&data_buf, &d, 8);
	}
}
void emit_begin_externs(void) {
	if (current_mode == EMIT_MODE_ASM) {
		printf("\n; --- DYNAMIC EXTERNAL SYMBOL REGISTRY --- \n");
	}
}
void emit_extern_proc(const char* name) {
	if (current_mode == EMIT_MODE_ASM) {
		printf("extern _%s:proc\n", name);
	}
	else {
		int idx = find_or_add_coff_sym(name, 1);
		coff_syms[idx].type = 0x0020;
	}
}
void emit_extern_data(const char* label, int elem_size, int is_float, int is_double) {
	if (current_mode == EMIT_MODE_ASM) {
		char sbuf[128];
		format_asm_sym(label, sbuf, sizeof(sbuf));
		if (is_double)      printf("extern %s:real8\n", sbuf);
		else if (is_float)  printf("extern %s:real4\n", sbuf);
		else if (elem_size == 1) printf("extern %s:byte\n", sbuf);
		else if (elem_size == 2) printf("extern %s:word\n", sbuf);
		else                printf("extern %s:dword\n", sbuf);
	}
	else {
		find_or_add_coff_sym(label, 1);
	}
}
void emit_begin_data_segment(void) {
	if (current_mode == EMIT_MODE_ASM) {
		printf("\n.data\n");
	}
}
void emit_public_symbol(const char* label) {
	if (current_mode == EMIT_MODE_ASM) {
		char sbuf[128];
		format_asm_sym(label, sbuf, sizeof(sbuf));
		printf("PUBLIC %s\n", sbuf);
	}
	else {
		int idx = find_or_add_coff_sym(label, 1);
		coff_syms[idx].storage_class = IMAGE_SYM_CLASS_EXTERNAL;
	}
}
void emit_data_zeros(const char* label, int byte_count) {
	if (current_mode == EMIT_MODE_ASM) {
		char sbuf[128];
		format_asm_sym(label, sbuf, sizeof(sbuf));
		printf("%s DB %d DUP(0)\n", sbuf, byte_count);
	}
	else {
		obj_define_data_label(label);
		for (int i = 0; i < byte_count; i++) buf_push_u8(&data_buf, 0);
	}
}
void emit_data_bytes(const char* label, const unsigned char* data, int len) {
	if (current_mode == EMIT_MODE_ASM) {
		char sbuf[128];
		format_asm_sym(label, sbuf, sizeof(sbuf));
		for (int b = 0; b < len; b++) {
			if (b == 0) printf("%s DB %u", sbuf, (unsigned int)data[b]);
			else if ((b % 16) == 0) printf("\n    DB %u", (unsigned int)data[b]);
			else printf(", %u", (unsigned int)data[b]);
		}
		printf("\n");
	}
	else {
		obj_define_data_label(label);
		buf_push_bytes(&data_buf, data, len);
	}
}
void emit_data_string_literal(int id, const char* str, int len) {
	if (current_mode == EMIT_MODE_ASM) {
		printf("str_lbl_%d DB ", id);
		int in_quotes = 0;
		int first_item = 1;
		for (int j = 0; j < len; j++) {
			unsigned char c = (unsigned char)str[j];
			if (c >= 32 && c <= 126 && c != '"' && c != '\\') {
				if (!in_quotes) {
					if (!first_item) printf(", ");
					putchar('"');
					in_quotes = 1;
					first_item = 0;
				}
			putchar(c);
		}
	else {
		if (in_quotes) {
			putchar('"');
			in_quotes = 0;
		}
		if (!first_item) printf(", ");
		printf("%u", (unsigned int)c);
		first_item = 0;
	}
	}
	if (in_quotes) putchar('"');
	if (!first_item) printf(", 0\n");
	else printf("0\n");
}
else {
	char lbl[64];
	snprintf(lbl, sizeof(lbl), "str_lbl_%d", id);
	obj_define_data_label(lbl);
	buf_push_bytes(&data_buf, str, len);
	buf_push_u8(&data_buf, 0);
	}
}
void emit_data_reloc(const char* label, const char* target_label) {
	if (current_mode == EMIT_MODE_ASM) {
		char lbuf[128];
		char tbuf[128];
		format_asm_sym(label, lbuf, sizeof(lbuf));
		format_asm_sym(target_label, tbuf, sizeof(tbuf));
		printf("%s DD %s\n", lbuf, tbuf);
	}
	else {
		obj_define_data_label(label);
		int is_c_target = !is_internal_asm_label(target_label);
		int sym_idx = find_or_add_coff_sym(target_label, is_c_target);
		add_data_reloc((unsigned int)data_buf.size, sym_idx, IMAGE_REL_I386_DIR32);
		buf_push_u32(&data_buf, 0);
	}
}
void emit_data_scalar(const char* label, int size, int is_float, int int_val, double float_val) {
	if (current_mode == EMIT_MODE_ASM) {
		char prefix[128];
		format_asm_sym(label, prefix, sizeof(prefix));
		if (size == 1)      printf("%s DB %d\n", prefix, int_val & 0xFF);
		else if (size == 2) printf("%s DW %d\n", prefix, int_val & 0xFFFF);
		else if (size == 8) {
			printf("%s REAL8 ", prefix);
			emit_real8_formatted(float_val);
			printf("\n");
		}
		else if (is_float)  printf("%s REAL4 %f\n", prefix, float_val);
		else                printf("%s DD %d\n", prefix, int_val);
	}
	else {
		obj_define_data_label(label);
		if (size == 1) {
			buf_push_u8(&data_buf, (unsigned char)(int_val & 0xFF));
		}
		else if (size == 2) {
			unsigned short s = (unsigned short)(int_val & 0xFFFF);
			buf_push_bytes(&data_buf, &s, 2);
		}
		else if (size == 8) {
			double d = float_val;
			buf_push_bytes(&data_buf, &d, 8);
		}
		else if (is_float) {
			float f = (float)float_val;
			buf_push_bytes(&data_buf, &f, 4);
		}
		else {
			buf_push_u32(&data_buf, (unsigned int)int_val);
		}
	}
}
// --- GPR Instructions ---
void emit_mov_rr(HwReg dst, HwReg src) {
	if (current_mode == EMIT_MODE_ASM) printf("    mov %s, %s\n", gpr32[dst], gpr32[src]);
	else {
		buf_push_u8(&text_buf, 0x89);
		obj_emit_modrm_reg((int)src, (int)dst);
	}
}
void emit_mov_ri(HwReg dst, int imm) {
	if (current_mode == EMIT_MODE_ASM) printf("    mov %s, %d\n", gpr32[dst], imm);
	else {
		buf_push_u8(&text_buf, (unsigned char)(0xB8 + ((int)dst & 7)));
		buf_push_u32(&text_buf, (unsigned int)imm);
	}
}
void emit_mov_rm(HwReg dst, MemAddr addr, int size) {
	if (current_mode == EMIT_MODE_ASM) {
		char mbuf[128];
		format_mem_asm(addr, mbuf, sizeof(mbuf));
		if (size == 1)      printf("    mov %s, byte ptr [%s]\n", gpr8[dst], mbuf);
		else if (size == 2) printf("    mov %s, word ptr [%s]\n", gpr16[dst], mbuf);
		else                printf("    mov %s, dword ptr [%s]\n", gpr32[dst], mbuf);
	}
	else {
		if (size == 1) {
			buf_push_u8(&text_buf, 0x8A);
		}
		else if (size == 2) {
			buf_push_u8(&text_buf, 0x66);
			buf_push_u8(&text_buf, 0x8B);
		}
		else {
			buf_push_u8(&text_buf, 0x8B);
		}
		obj_emit_modrm_mem((int)dst, addr);
	}
}
void emit_mov_mr(MemAddr addr, HwReg src, int size) {
	if (current_mode == EMIT_MODE_ASM) {
		char mbuf[128];
		format_mem_asm(addr, mbuf, sizeof(mbuf));
		if (size == 1)      printf("    mov byte ptr [%s], %s\n", mbuf, gpr8[src]);
		else if (size == 2) printf("    mov word ptr [%s], %s\n", mbuf, gpr16[src]);
		else                printf("    mov dword ptr [%s], %s\n", mbuf, gpr32[src]);
	}
	else {
		if (size == 1) {
			buf_push_u8(&text_buf, 0x88);
		}
		else if (size == 2) {
			buf_push_u8(&text_buf, 0x66);
			buf_push_u8(&text_buf, 0x89);
		}
		else {
			buf_push_u8(&text_buf, 0x89);
		}
		obj_emit_modrm_mem((int)src, addr);
	}
}
void emit_movsx_rm(HwReg dst, MemAddr addr, int src_size) {
	if (current_mode == EMIT_MODE_ASM) {
		char mbuf[128];
		format_mem_asm(addr, mbuf, sizeof(mbuf));
		printf("    movsx %s, %s ptr [%s]\n", gpr32[dst], src_size == 1 ? "byte" : "word", mbuf);
	}
	else {
		buf_push_u8(&text_buf, 0x0F);
		buf_push_u8(&text_buf, (src_size == 1) ? 0xBE : 0xBF);
		obj_emit_modrm_mem((int)dst, addr);
	}
}
void emit_movzx_rm(HwReg dst, MemAddr addr, int src_size) {
	if (current_mode == EMIT_MODE_ASM) {
		char mbuf[128];
		format_mem_asm(addr, mbuf, sizeof(mbuf));
		printf("    movzx %s, %s ptr [%s]\n", gpr32[dst], src_size == 1 ? "byte" : "word", mbuf);
	}
	else {
		buf_push_u8(&text_buf, 0x0F);
		buf_push_u8(&text_buf, (src_size == 1) ? 0xB6 : 0xB7);
		obj_emit_modrm_mem((int)dst, addr);
	}
}
void emit_movsx_rr(HwReg dst, HwReg src, int src_size) {
	if (current_mode == EMIT_MODE_ASM) {
		printf("    movsx %s, %s\n", gpr32[dst], src_size == 1 ? gpr8[src] : gpr16[src]);
	}
	else {
		buf_push_u8(&text_buf, 0x0F);
		buf_push_u8(&text_buf, (src_size == 1) ? 0xBE : 0xBF);
		obj_emit_modrm_reg((int)dst, (int)src);
	}
}
void emit_movzx_rr(HwReg dst, HwReg src, int src_size) {
	if (current_mode == EMIT_MODE_ASM) {
		printf("    movzx %s, %s\n", gpr32[dst], src_size == 1 ? gpr8[src] : gpr16[src]);
	}
	else {
		buf_push_u8(&text_buf, 0x0F);
		buf_push_u8(&text_buf, (src_size == 1) ? 0xB6 : 0xB7);
		obj_emit_modrm_reg((int)dst, (int)src);
	}
}
void emit_lea_rm(HwReg dst, MemAddr addr) {
	if (current_mode == EMIT_MODE_ASM) {
		char mbuf[128];
		format_mem_asm(addr, mbuf, sizeof(mbuf));
		printf("    lea %s, dword ptr [%s]\n", gpr32[dst], mbuf);
	}
	else {
		if (addr.is_symbol && addr.disp == 0) {
			emit_mov_sym_addr(dst, addr.sym_name);
			return;
		}
		buf_push_u8(&text_buf, 0x8D);
		obj_emit_modrm_mem((int)dst, addr);
	}
}
void emit_lea_sym_direct(HwReg dst, const char* sym_name) {
	if (current_mode == EMIT_MODE_ASM) {
		char sbuf[128];
		format_asm_sym(sym_name, sbuf, sizeof(sbuf));
		printf("    lea %s, %s\n", gpr32[dst], sbuf);
	}
	else {
		emit_mov_sym_addr(dst, sym_name);
	}
}
void emit_mov_sym_addr(HwReg dst, const char* sym_name) {
	if (current_mode == EMIT_MODE_ASM) {
		char sbuf[128];
		format_asm_sym(sym_name, sbuf, sizeof(sbuf));
		printf("    mov %s, offset %s\n", gpr32[dst], sbuf);
	}
	else {
		buf_push_u8(&text_buf, (unsigned char)(0xB8 + ((int)dst & 7)));
		int is_c = !is_internal_asm_label(sym_name);
		int sym_idx = find_or_add_coff_sym(sym_name, is_c);
		add_text_reloc((unsigned int)text_buf.size, sym_idx, IMAGE_REL_I386_DIR32);
		buf_push_u32(&text_buf, 0);
	}
}
// --- ALU & Shifts ---
void emit_add_rr(HwReg dst, HwReg src) {
	if (current_mode == EMIT_MODE_ASM) printf("    add %s, %s\n", gpr32[dst], gpr32[src]);
	else { buf_push_u8(&text_buf, 0x01); obj_emit_modrm_reg((int)src, (int)dst); }
}
void emit_add_ri(HwReg dst, int imm) {
	if (current_mode == EMIT_MODE_ASM) printf("    add %s, %d\n", gpr32[dst], imm);
	else {
		if (imm >= -128 && imm <= 127) {
			buf_push_u8(&text_buf, 0x83);
			obj_emit_modrm_reg(0, (int)dst);
			buf_push_u8(&text_buf, (unsigned char)(imm & 0xFF));
		}
		else {
			buf_push_u8(&text_buf, 0x81);
			obj_emit_modrm_reg(0, (int)dst);
			buf_push_u32(&text_buf, (unsigned int)imm);
		}
	}
}
void emit_sub_rr(HwReg dst, HwReg src) {
	if (current_mode == EMIT_MODE_ASM) printf("    sub %s, %s\n", gpr32[dst], gpr32[src]);
	else { buf_push_u8(&text_buf, 0x29); obj_emit_modrm_reg((int)src, (int)dst); }
}
void emit_sub_ri(HwReg dst, int imm) {
	if (current_mode == EMIT_MODE_ASM) printf("    sub %s, %d\n", gpr32[dst], imm);
	else {
		if (imm >= -128 && imm <= 127) {
			buf_push_u8(&text_buf, 0x83);
			obj_emit_modrm_reg(5, (int)dst);
			buf_push_u8(&text_buf, (unsigned char)(imm & 0xFF));
		}
		else {
			buf_push_u8(&text_buf, 0x81);
			obj_emit_modrm_reg(5, (int)dst);
			buf_push_u32(&text_buf, (unsigned int)imm);
		}
	}
}
void emit_imul_rr(HwReg dst, HwReg src) {
	if (current_mode == EMIT_MODE_ASM) printf("    imul %s, %s\n", gpr32[dst], gpr32[src]);
	else {
		buf_push_u8(&text_buf, 0x0F);
		buf_push_u8(&text_buf, 0xAF);
		obj_emit_modrm_reg((int)dst, (int)src);
	}
}
void emit_imul_ri(HwReg dst, int imm) {
	if (current_mode == EMIT_MODE_ASM) printf("    imul %s, %d\n", gpr32[dst], imm);
	else {
		if (imm >= -128 && imm <= 127) {
			buf_push_u8(&text_buf, 0x6B);
			obj_emit_modrm_reg((int)dst, (int)dst);
			buf_push_u8(&text_buf, (unsigned char)(imm & 0xFF));
		}
		else {
			buf_push_u8(&text_buf, 0x69);
			obj_emit_modrm_reg((int)dst, (int)dst);
			buf_push_u32(&text_buf, (unsigned int)imm);
		}
	}
}
void emit_and_rr(HwReg dst, HwReg src) {
	if (current_mode == EMIT_MODE_ASM) printf("    and %s, %s\n", gpr32[dst], gpr32[src]);
	else { buf_push_u8(&text_buf, 0x21); obj_emit_modrm_reg((int)src, (int)dst); }
}
void emit_and_ri(HwReg dst, int imm) {
	if (current_mode == EMIT_MODE_ASM) printf("    and %s, 0%Xh\n", gpr32[dst], (unsigned int)imm);
	else {
		buf_push_u8(&text_buf, 0x81);
		obj_emit_modrm_reg(4, (int)dst);
		buf_push_u32(&text_buf, (unsigned int)imm);
	}
}
void emit_or_rr(HwReg dst, HwReg src) {
	if (current_mode == EMIT_MODE_ASM) printf("    or %s, %s\n", gpr32[dst], gpr32[src]);
	else { buf_push_u8(&text_buf, 0x09); obj_emit_modrm_reg((int)src, (int)dst); }
}
void emit_xor_rr(HwReg dst, HwReg src) {
	if (current_mode == EMIT_MODE_ASM) printf("    xor %s, %s\n", gpr32[dst], gpr32[src]);
	else { buf_push_u8(&text_buf, 0x31); obj_emit_modrm_reg((int)src, (int)dst); }
}
void emit_shl_ri(HwReg dst, int imm) {
	if (current_mode == EMIT_MODE_ASM) printf("    shl %s, %d\n", gpr32[dst], imm);
	else {
		buf_push_u8(&text_buf, 0xC1);
		obj_emit_modrm_reg(4, (int)dst);
		buf_push_u8(&text_buf, (unsigned char)(imm & 0xFF));
	}
}
void emit_shl_cl(HwReg dst) {
	if (current_mode == EMIT_MODE_ASM) printf("    shl %s, cl\n", gpr32[dst]);
	else { buf_push_u8(&text_buf, 0xD3); obj_emit_modrm_reg(4, (int)dst); }
}
void emit_shr_ri(HwReg dst, int imm) {
	if (current_mode == EMIT_MODE_ASM) printf("    shr %s, %d\n", gpr32[dst], imm);
	else {
		buf_push_u8(&text_buf, 0xC1);
		obj_emit_modrm_reg(5, (int)dst);
		buf_push_u8(&text_buf, (unsigned char)(imm & 0xFF));
	}
}
void emit_shr_cl(HwReg dst) {
	if (current_mode == EMIT_MODE_ASM) printf("    shr %s, cl\n", gpr32[dst]);
	else { buf_push_u8(&text_buf, 0xD3); obj_emit_modrm_reg(5, (int)dst); }
}
void emit_sar_ri(HwReg dst, int imm) {
	if (current_mode == EMIT_MODE_ASM) printf("    sar %s, %d\n", gpr32[dst], imm);
	else {
		buf_push_u8(&text_buf, 0xC1);
		obj_emit_modrm_reg(7, (int)dst);
		buf_push_u8(&text_buf, (unsigned char)(imm & 0xFF));
	}
}
void emit_sar_cl(HwReg dst) {
	if (current_mode == EMIT_MODE_ASM) printf("    sar %s, cl\n", gpr32[dst]);
	else { buf_push_u8(&text_buf, 0xD3); obj_emit_modrm_reg(7, (int)dst); }
}
void emit_neg_r(HwReg reg) {
	if (current_mode == EMIT_MODE_ASM) printf("    neg %s\n", gpr32[reg]);
	else { buf_push_u8(&text_buf, 0xF7); obj_emit_modrm_reg(3, (int)reg); }
}
void emit_not_r(HwReg reg) {
	if (current_mode == EMIT_MODE_ASM) printf("    not %s\n", gpr32[reg]);
	else { buf_push_u8(&text_buf, 0xF7); obj_emit_modrm_reg(2, (int)reg); }
}
void emit_cdq(void) {
	if (current_mode == EMIT_MODE_ASM) printf("    cdq\n");
	else buf_push_u8(&text_buf, 0x99);
}
void emit_idiv_r(HwReg divisor) {
	if (current_mode == EMIT_MODE_ASM) printf("    idiv %s\n", gpr32[divisor]);
	else { buf_push_u8(&text_buf, 0xF7); obj_emit_modrm_reg(7, (int)divisor); }
}
void emit_div_r(HwReg divisor) {
	if (current_mode == EMIT_MODE_ASM) printf("    div %s\n", gpr32[divisor]);
	else { buf_push_u8(&text_buf, 0xF7); obj_emit_modrm_reg(6, (int)divisor); }
}
void emit_idiv_m(MemAddr addr) {
	if (current_mode == EMIT_MODE_ASM) {
		char mbuf[128];
		format_mem_asm(addr, mbuf, sizeof(mbuf));
		printf("    idiv dword ptr [%s]\n", mbuf);
	}
	else {
		buf_push_u8(&text_buf, 0xF7);
		obj_emit_modrm_mem(7, addr);
	}
}
void emit_div_m(MemAddr addr) {
	if (current_mode == EMIT_MODE_ASM) {
		char mbuf[128];
		format_mem_asm(addr, mbuf, sizeof(mbuf));
		printf("    div dword ptr [%s]\n", mbuf);
	}
	else {
		buf_push_u8(&text_buf, 0xF7);
		obj_emit_modrm_mem(6, addr);
	}
}
// --- Comparisons & Branches ---
void emit_cmp_rr(HwReg lhs, HwReg rhs) {
	if (current_mode == EMIT_MODE_ASM) printf("    cmp %s, %s\n", gpr32[lhs], gpr32[rhs]);
	else { buf_push_u8(&text_buf, 0x39); obj_emit_modrm_reg((int)rhs, (int)lhs); }
}
void emit_cmp_ri(HwReg lhs, int imm) {
	if (current_mode == EMIT_MODE_ASM) printf("    cmp %s, %d\n", gpr32[lhs], imm);
	else {
		if (imm >= -128 && imm <= 127) {
			buf_push_u8(&text_buf, 0x83);
			obj_emit_modrm_reg(7
				, (int)lhs);
			buf_push_u8(&text_buf, (unsigned char)(imm & 0xFF));
		}
		else {
			buf_push_u8(&text_buf, 0x81);
			obj_emit_modrm_reg(7, (int)lhs);
			buf_push_u32(&text_buf, (unsigned int)imm);
		}
	}
}
void emit_setcc(CondCode cc, HwReg dst_8bit) {
	if (current_mode == EMIT_MODE_ASM) printf("    set%s %s\n", cc_suffix[cc], gpr8[dst_8bit]);
	else {
		buf_push_u8(&text_buf, 0x0F);
		buf_push_u8(&text_buf, (unsigned char)(0x90 | cc_opcode_nibble[cc]));
		obj_emit_modrm_reg(0, (int)dst_8bit);
	}
}
void emit_jmp(int label_id) {
	if (current_mode == EMIT_MODE_ASM) printf("    jmp $$L%d\n", label_id);
	else {
		buf_push_u8(&text_buf, 0xE9);
		obj_add_label_patch(text_buf.size, label_id);
		buf_push_u32(&text_buf, 0);
	}
}
void emit_jcc(CondCode cc, int label_id) {
	if (current_mode == EMIT_MODE_ASM) printf("    j%s $$L%d\n", cc_suffix[cc], label_id);
	else {
		buf_push_u8(&text_buf, 0x0F);
		buf_push_u8(&text_buf, (unsigned char)(0x80 | cc_opcode_nibble[cc]));
		obj_add_label_patch(text_buf.size, label_id);
		buf_push_u32(&text_buf, 0);
	}
}
// --- Stack, Calls & Block Copy ---
void emit_push_r(HwReg reg) {
	if (current_mode == EMIT_MODE_ASM) printf("    push %s\n", gpr32[reg]);
	else buf_push_u8(&text_buf, (unsigned char)(0x50 + ((int)reg & 7)));
}
void emit_pop_r(HwReg reg) {
	if (current_mode == EMIT_MODE_ASM) printf("    pop %s\n", gpr32[reg]);
	else buf_push_u8(&text_buf, (unsigned char)(0x58 + ((int)reg & 7)));
}
void emit_call_direct(const char* func_name) {
	if (current_mode == EMIT_MODE_ASM) printf("    call _%s\n", func_name);
	else {
		buf_push_u8(&text_buf, 0xE8);
		int sym_idx = find_or_add_coff_sym(func_name, 1);
		add_text_reloc((unsigned int)text_buf.size, sym_idx, IMAGE_REL_I386_REL32);
		buf_push_u32(&text_buf, 0);
	}
}
void emit_call_indirect(HwReg target_reg) {
	if (current_mode == EMIT_MODE_ASM) printf("    call %s\n", gpr32[target_reg]);
	else { buf_push_u8(&text_buf, 0xFF); obj_emit_modrm_reg(2, (int)target_reg); }
}

void emit_func_epilogue_ret(int callee_cleanup_bytes) {
	if (current_mode == EMIT_MODE_ASM) {
		if (callee_cleanup_bytes > 0)
			printf("    mov esp, ebp\n    pop ebp\n    ret %d\n", callee_cleanup_bytes);
		else
			printf("    mov esp, ebp\n    pop ebp\n    ret\n");
	}
	else {
		emit_mov_rr(HW_ESP, HW_EBP);
		emit_pop_r(HW_EBP);
		if (callee_cleanup_bytes > 0) {
			buf_push_u8(&text_buf, 0xC2); // ret imm16
			buf_push_u8(&text_buf, (unsigned char)(callee_cleanup_bytes & 0xFF));
			buf_push_u8(&text_buf, (unsigned char)((callee_cleanup_bytes >> 8) & 0xFF));
		}
		else {
			buf_push_u8(&text_buf, 0xC3); // ret
		}
	}
}

void emit_rep_movsb(void) {
	if (current_mode == EMIT_MODE_ASM) printf("    rep movsb\n");
	else {
		buf_push_u8(&text_buf, 0xF3);
		buf_push_u8(&text_buf, 0xA4);
	}
}
// --- SSE2 & x87 Floating-Point ---
void emit_movss_xm(int xmm, MemAddr addr) {
	if (current_mode == EMIT_MODE_ASM) {
		char mbuf[128];
		format_mem_asm(addr, mbuf, sizeof(mbuf));
		printf("    movss xmm%d, dword ptr [%s]\n", xmm, mbuf);
	}
	else {
		buf_push_u8(&text_buf, 0xF3);
		buf_push_u8(&text_buf, 0x0F);
		buf_push_u8(&text_buf, 0x10);
		obj_emit_modrm_mem(xmm, addr);
	}
}
void emit_movsd_xm(int xmm, MemAddr addr) {
	if (current_mode == EMIT_MODE_ASM) {
		char mbuf[128];
		format_mem_asm(addr, mbuf, sizeof(mbuf));
		printf("    movsd xmm%d, qword ptr [%s]\n", xmm, mbuf);
	}
	else {
		buf_push_u8(&text_buf, 0xF2);
		buf_push_u8(&text_buf, 0x0F);
		buf_push_u8(&text_buf, 0x10);
		obj_emit_modrm_mem(xmm, addr);
	}
}
void emit_movsd_mx(MemAddr addr, int xmm) {
	if (current_mode == EMIT_MODE_ASM) {
		char mbuf[128];
		format_mem_asm(addr, mbuf, sizeof(mbuf));
		printf("    movsd qword ptr [%s], xmm%d\n", mbuf, xmm);
	}
	else {
		buf_push_u8(&text_buf, 0xF2);
		buf_push_u8(&text_buf, 0x0F);
		buf_push_u8(&text_buf, 0x11);
		obj_emit_modrm_mem(xmm, addr);
	}
}
void emit_movd_xr(int xmm, HwReg src) {
	if (current_mode == EMIT_MODE_ASM) printf("    movd xmm%d, %s\n", xmm, gpr32[src]);
	else {
		buf_push_u8(&text_buf, 0x66);
		buf_push_u8(&text_buf, 0x0F);
		buf_push_u8(&text_buf, 0x6E);
		obj_emit_modrm_reg(xmm, (int)src);
	}
}
void emit_movd_rx(HwReg dst, int xmm) {
	if (current_mode == EMIT_MODE_ASM) printf("    movd %s, xmm%d\n", gpr32[dst], xmm);
	else {
		buf_push_u8(&text_buf, 0x66);
		buf_push_u8(&text_buf, 0x0F);
		buf_push_u8(&text_buf, 0x7E);
		obj_emit_modrm_reg(xmm, (int)dst);
	}
}
void emit_addss_xx(int dst_xmm, int src_xmm) {
	if (current_mode == EMIT_MODE_ASM) printf("    addss xmm%d, xmm%d\n", dst_xmm, src_xmm);
	else { buf_push_u8(&text_buf, 0xF3); buf_push_u8(&text_buf, 0x0F); buf_push_u8(&text_buf, 0x58); obj_emit_modrm_reg(dst_xmm, src_xmm); }
}
void emit_subss_xx(int dst_xmm, int src_xmm) {
	if (current_mode == EMIT_MODE_ASM) printf("    subss xmm%d, xmm%d\n", dst_xmm, src_xmm);
	else { buf_push_u8(&text_buf, 0xF3); buf_push_u8(&text_buf, 0x0F); buf_push_u8(&text_buf, 0x5C); obj_emit_modrm_reg(dst_xmm, src_xmm); }
}
void emit_mulss_xx(int dst_xmm, int src_xmm) {
	if (current_mode == EMIT_MODE_ASM) printf("    mulss xmm%d, xmm%d\n", dst_xmm, src_xmm);
	else { buf_push_u8(&text_buf, 0xF3); buf_push_u8(&text_buf, 0x0F); buf_push_u8(&text_buf, 0x59); obj_emit_modrm_reg(dst_xmm, src_xmm); }
}
void emit_divss_xx(int dst_xmm, int src_xmm) {
	if (current_mode == EMIT_MODE_ASM) printf("    divss xmm%d, xmm%d\n", dst_xmm, src_xmm);
	else { buf_push_u8(&text_buf, 0xF3); buf_push_u8(&text_buf, 0x0F); buf_push_u8(&text_buf, 0x5E); obj_emit_modrm_reg(dst_xmm, src_xmm); }
}
void emit_addss_xm(int dst_xmm, MemAddr addr) {
	if (current_mode == EMIT_MODE_ASM) {
		char mbuf[128];
		format_mem_asm(addr, mbuf, sizeof(mbuf));
		printf("    addss xmm%d, dword ptr [%s]\n", dst_xmm, mbuf);
	}
	else { buf_push_u8(&text_buf, 0xF3); buf_push_u8(&text_buf, 0x0F); buf_push_u8(&text_buf, 0x58); obj_emit_modrm_mem(dst_xmm, addr); }
}
void emit_subss_xm(int dst_xmm, MemAddr addr) {
	if (current_mode == EMIT_MODE_ASM) {
		char mbuf[128];
		format_mem_asm(addr, mbuf, sizeof(mbuf));
		printf("    subss xmm%d, dword ptr [%s]\n", dst_xmm, mbuf);
	}
	else { buf_push_u8(&text_buf, 0xF3); buf_push_u8(&text_buf, 0x0F); buf_push_u8(&text_buf, 0x5C); obj_emit_modrm_mem(dst_xmm, addr); }
}
void emit_addsd_xx(int dst_xmm, int src_xmm) {
	if (current_mode == EMIT_MODE_ASM) printf("    addsd xmm%d, xmm%d\n", dst_xmm, src_xmm);
	else { buf_push_u8(&text_buf, 0xF2); buf_push_u8(&text_buf, 0x0F); buf_push_u8(&text_buf, 0x58); obj_emit_modrm_reg(dst_xmm, src_xmm); }
}
void emit_subsd_xx(int dst_xmm, int src_xmm) {
	if (current_mode == EMIT_MODE_ASM) printf("    subsd xmm%d, xmm%d\n", dst_xmm, src_xmm);
	else { buf_push_u8(&text_buf, 0xF2); buf_push_u8(&text_buf, 0x0F); buf_push_u8(&text_buf, 0x5C); obj_emit_modrm_reg(dst_xmm, src_xmm); }
}
void emit_mulsd_xx(int dst_xmm, int src_xmm) {
	if (current_mode == EMIT_MODE_ASM) printf("    mulsd xmm%d, xmm%d\n", dst_xmm, src_xmm);
	else { buf_push_u8(&text_buf, 0xF2); buf_push_u8(&text_buf, 0x0F); buf_push_u8(&text_buf, 0x59); obj_emit_modrm_reg(dst_xmm, src_xmm); }
}
void emit_divsd_xx(int dst_xmm, int src_xmm) {
	if (current_mode == EMIT_MODE_ASM) printf("    divsd xmm%d, xmm%d\n", dst_xmm, src_xmm);
	else { buf_push_u8(&text_buf, 0xF2); buf_push_u8(&text_buf, 0x0F); buf_push_u8(&text_buf, 0x5E); obj_emit_modrm_reg(dst_xmm, src_xmm); }
}
void emit_addsd_xm(int dst_xmm, MemAddr addr) {
	if (current_mode == EMIT_MODE_ASM) {
		char mbuf[128];
		format_mem_asm(addr, mbuf, sizeof(mbuf));
		printf("    addsd xmm%d, qword ptr [%s]\n", dst_xmm, mbuf);
	}
	else { buf_push_u8(&text_buf, 0xF2); buf_push_u8(&text_buf, 0x0F); buf_push_u8(&text_buf, 0x58); obj_emit_modrm_mem(dst_xmm, addr); }
}
void emit_subsd_xm(int dst_xmm, MemAddr addr) {
	if (current_mode == EMIT_MODE_ASM) {
		char mbuf[128];
		format_mem_asm(addr, mbuf, sizeof(mbuf));
		printf("    subsd xmm%d, qword ptr [%s]\n", dst_xmm, mbuf);
	}
	else { buf_push_u8(&text_buf, 0xF2); buf_push_u8(&text_buf, 0x0F); buf_push_u8(&text_buf, 0x5C); obj_emit_modrm_mem(dst_xmm, addr); }
}
void emit_mulsd_xm(int dst_xmm, MemAddr addr) {
	if (current_mode == EMIT_MODE_ASM) {
		char mbuf[128];
		format_mem_asm(addr, mbuf, sizeof(mbuf));
		printf("    mulsd xmm%d, qword ptr [%s]\n", dst_xmm, mbuf);
	}
	else { buf_push_u8(&text_buf, 0xF2); buf_push_u8(&text_buf, 0x0F); buf_push_u8(&text_buf, 0x59); obj_emit_modrm_mem(dst_xmm, addr); }
}
void emit_xorps_xx(int dst_xmm, int src_xmm) {
	if (current_mode == EMIT_MODE_ASM) printf("    xorps xmm%d, xmm%d\n", dst_xmm, src_xmm);
	else { buf_push_u8(&text_buf, 0x0F); buf_push_u8(&text_buf, 0x57); obj_emit_modrm_reg(dst_xmm, src_xmm); }
}
void emit_xorpd_xx(int dst_xmm, int src_xmm) {
	if (current_mode == EMIT_MODE_ASM) printf("    xorpd xmm%d, xmm%d\n", dst_xmm, src_xmm);
	else { buf_push_u8(&text_buf, 0x66); buf_push_u8(&text_buf, 0x0F); buf_push_u8(&text_buf, 0x57); obj_emit_modrm_reg(dst_xmm, src_xmm); }
}
void emit_comiss(int xmm1, int xmm2) {
	if (current_mode == EMIT_MODE_ASM) printf("    comiss xmm%d, xmm%d\n", xmm1, xmm2);
	else { buf_push_u8(&text_buf, 0x0F); buf_push_u8(&text_buf, 0x2F); obj_emit_modrm_reg(xmm1, xmm2); }
}
void emit_ucomiss(int xmm1, int xmm2) {
	if (current_mode == EMIT_MODE_ASM) printf("    ucomiss xmm%d, xmm%d\n", xmm1, xmm2);
	else { buf_push_u8(&text_buf, 0x0F); buf_push_u8(&text_buf, 0x2E); obj_emit_modrm_reg(xmm1, xmm2); }
}
void emit_comisd(int xmm1, int xmm2) {
	if (current_mode == EMIT_MODE_ASM) printf("    comisd xmm%d, xmm%d\n", xmm1, xmm2);
	else { buf_push_u8(&text_buf, 0x66); buf_push_u8(&text_buf, 0x0F); buf_push_u8(&text_buf, 0x2F); obj_emit_modrm_reg(xmm1, xmm2); }
}
void emit_ucomisd(int xmm1, int xmm2) {
	if (current_mode == EMIT_MODE_ASM) printf("    ucomisd xmm%d, xmm%d\n", xmm1, xmm2);
	else { buf_push_u8(&text_buf, 0x66); buf_push_u8(&text_buf, 0x0F); buf_push_u8(&text_buf, 0x2E); obj_emit_modrm_reg(xmm1, xmm2); }
}
void emit_cvtsi2ss(int dst_xmm, HwReg src) {
	if (current_mode == EMIT_MODE_ASM) printf("    cvtsi2ss xmm%d, %s\n", dst_xmm, gpr32[src]);
	else { buf_push_u8(&text_buf, 0xF3); buf_push_u8(&text_buf, 0x0F); buf_push_u8(&text_buf, 0x2A); obj_emit_modrm_reg(dst_xmm, (int)src); }
}
void emit_cvttss2si(HwReg dst, int src_xmm) {
	if (current_mode == EMIT_MODE_ASM) printf("    cvttss2si %s, xmm%d\n", gpr32[dst], src_xmm);
	else { buf_push_u8(&text_buf, 0xF3); buf_push_u8(&text_buf, 0x0F); buf_push_u8(&text_buf, 0x2C); obj_emit_modrm_reg((int)dst, src_xmm); }
}
void emit_cvtsi2sd(int dst_xmm, HwReg src) {
	if (current_mode == EMIT_MODE_ASM) printf("    cvtsi2sd xmm%d, %s\n", dst_xmm, gpr32[src]);
	else { buf_push_u8(&text_buf, 0xF2); buf_push_u8(&text_buf, 0x0F); buf_push_u8(&text_buf, 0x2A); obj_emit_modrm_reg(dst_xmm, (int)src); }
}
void emit_cvttsd2si(HwReg dst, int src_xmm) {
	if (current_mode == EMIT_MODE_ASM) printf("    cvttsd2si %s, xmm%d\n", gpr32[dst], src_xmm);
	else { buf_push_u8(&text_buf, 0xF2); buf_push_u8(&text_buf, 0x0F); buf_push_u8(&text_buf, 0x2C); obj_emit_modrm_reg((int)dst, src_xmm); }
}
void emit_cvtss2sd(int dst_xmm, int src_xmm) {
	if (current_mode == EMIT_MODE_ASM) printf("    cvtss2sd xmm%d, xmm%d\n", dst_xmm, src_xmm);
	else { buf_push_u8(&text_buf, 0xF3); buf_push_u8(&text_buf, 0x0F); buf_push_u8(&text_buf, 0x5A); obj_emit_modrm_reg(dst_xmm, src_xmm); }
}
void emit_cvtsd2ss(int dst_xmm, int src_xmm) {
	if (current_mode == EMIT_MODE_ASM) printf("    cvtsd2ss xmm%d, xmm%d\n", dst_xmm, src_xmm);
	else { buf_push_u8(&text_buf, 0xF2); buf_push_u8(&text_buf, 0x0F); buf_push_u8(&text_buf, 0x5A); obj_emit_modrm_reg(dst_xmm, src_xmm); }
}
void emit_fld_m32(MemAddr addr) {
	if (current_mode == EMIT_MODE_ASM) {
		char mbuf[128];
		format_mem_asm(addr, mbuf, sizeof(mbuf));
		printf("    fld dword ptr [%s]\n", mbuf);
	}
	else { buf_push_u8(&text_buf, 0xD9); obj_emit_modrm_mem(0, addr); }
}
void emit_fld_m64(MemAddr addr) {
	if (current_mode == EMIT_MODE_ASM) {
		char mbuf[128];
		format_mem_asm(addr, mbuf, sizeof(mbuf));
		printf("    fld qword ptr [%s]\n", mbuf);
	}
	else { buf_push_u8(&text_buf, 0xDD); obj_emit_modrm_mem(0, addr); }
}
void emit_fstp_m32(MemAddr addr) {
	if (current_mode == EMIT_MODE_ASM) {
		char mbuf[128];
		format_mem_asm(addr, mbuf, sizeof(mbuf));
		printf("    fstp dword ptr [%s]\n", mbuf);
	}
	else { buf_push_u8(&text_buf, 0xD9); obj_emit_modrm_mem(3, addr); }
}
void emit_fstp_m64(MemAddr addr) {
	if (current_mode == EMIT_MODE_ASM) {
		char mbuf[128];
		format_mem_asm(addr, mbuf, sizeof(mbuf));
		printf("    fstp qword ptr [%s]\n", mbuf);
	}
	else { buf_push_u8(&text_buf, 0xDD); obj_emit_modrm_mem(3, addr); }
}