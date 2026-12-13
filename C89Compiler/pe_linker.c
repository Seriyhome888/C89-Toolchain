#include "pe_linker.h"
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#define PE_IMAGE_BASE          0x00400000u
#define PE_SECTION_ALIGNMENT   0x00001000u
#define PE_FILE_ALIGNMENT      0x00000200u

#define REL_I386_DIR32         0x0006
#define REL_I386_REL32         0x0014

#define SYM_CLASS_EXTERNAL     2
#define SYM_CLASS_STATIC       3

#define MAX_LINK_LIBS          64
#define MAX_LIB_DIRS           32

typedef struct {
	unsigned char* data;
	int size;
	int cap;
} PeBuf;

typedef struct {
	char name[64];
	int defined;           // 1 = defined in .text or .data, 0 = DLL import
	int section;           // 1 = .text, 2 = .data
	unsigned int offset;   // Offset within merged .text or .data
	int import_index;      // Index in g_imports if defined == 0
} GlobalSym;

typedef struct {
	char dll_name[64];     // e.g., "msvcrt.dll", "kernel32.dll", "user32.dll"
	char func_name[64];    // C symbol name (e.g., "printf", "MessageBoxA")
	int thunk_text_offset; // Offset in merged .text of thunk
	int iat_rva;           // Filled when building .idata
} ImportEntry;

typedef struct {
	char dll_name[64];
	char* name_pool;       // Flat NUL-separated export strings
	int* name_offsets;     // Sorted array of offsets into name_pool
	int export_count;
	int loaded;
} DllLibrary;

static DllLibrary g_libs[MAX_LINK_LIBS];
static int g_lib_count = 0;

static char g_lib_dirs[MAX_LIB_DIRS][260];
static int g_lib_dir_count = 0;

static void pe_buf_u8(PeBuf* b, unsigned char v) {
	if (b->size >= b->cap) {
		b->cap = (b->cap == 0) ? 2048 : (b->cap * 2);
		b->data = (unsigned char*)realloc(b->data, (size_t)b->cap);
		if (!b->data) { fprintf(stderr, "PE Linker Error: Out of memory.\n"); exit(1); }
	}
	b->data[b->size++] = v;
}

static void pe_buf_u16(PeBuf* b, unsigned short v) {
	pe_buf_u8(b, (unsigned char)(v & 0xFF));
	pe_buf_u8(b, (unsigned char)((v >> 8) & 0xFF));
}

static void pe_buf_u32(PeBuf* b, unsigned int v) {
	pe_buf_u8(b, (unsigned char)(v & 0xFF));
	pe_buf_u8(b, (unsigned char)((v >> 8) & 0xFF));
	pe_buf_u8(b, (unsigned char)((v >> 16) & 0xFF));
	pe_buf_u8(b, (unsigned char)((v >> 24) & 0xFF));
}

static void pe_buf_bytes(PeBuf* b, const void* src, int len) {
	const unsigned char* p = (const unsigned char*)src;
	for (int i = 0; i < len; i++) pe_buf_u8(b, p[i]);
}

static void pe_buf_pad_to(PeBuf* b, int target_size) {
	while (b->size < target_size) pe_buf_u8(b, 0);
}

static void pe_patch_u32(unsigned char* buf, int offset, unsigned int val) {
	buf[offset + 0] = (unsigned char)(val & 0xFF);
	buf[offset + 1] = (unsigned char)((val >> 8) & 0xFF);
	buf[offset + 2] = (unsigned char)((val >> 16) & 0xFF);
	buf[offset + 3] = (unsigned char)((val >> 24) & 0xFF);
}

static unsigned int pe_read_u32(const unsigned char* buf, int offset) {
	return ((unsigned int)buf[offset + 0]) |
		(((unsigned int)buf[offset + 1]) << 8) |
		(((unsigned int)buf[offset + 2]) << 16) |
		(((unsigned int)buf[offset + 3]) << 24);
}

static unsigned short pe_read_u16(const unsigned char* buf, int offset) {
	return (unsigned short)(((unsigned int)buf[offset + 0]) |
		(((unsigned int)buf[offset + 1]) << 8));
}

static unsigned int align_up_u32(unsigned int val, unsigned int align) {
	return (val + align - 1u) & ~(align - 1u);
}

static void normalize_dll_name(const char* in_name, char* out_name, size_t max_len) {
	size_t i = 0;
	while (in_name[i] != '\0' && i < max_len - 5) {
		out_name[i] = (char)tolower((unsigned char)in_name[i]);
		i++;
	}
	out_name[i] = '\0';
	if (i < 4 || strcmp(out_name + i - 4, ".dll") != 0) {
		strcat(out_name, ".dll");
	}
}

void pe_add_lib_dir(const char* dir_path) {
	if (!dir_path || dir_path[0] == '\0' || g_lib_dir_count >= MAX_LIB_DIRS) return;
	strncpy(g_lib_dirs[g_lib_dir_count], dir_path, 259);
	g_lib_dirs[g_lib_dir_count][259] = '\0';
	g_lib_dir_count++;
}

void pe_add_library(const char* lib_name) {
	if (!lib_name || lib_name[0] == '\0') return;
	char norm[64];
	normalize_dll_name(lib_name, norm, sizeof(norm));
	for (int i = 0; i < g_lib_count; i++) {
		if (strcmp(g_libs[i].dll_name, norm) == 0) return;
	}
	if (g_lib_count >= MAX_LINK_LIBS) {
		fprintf(stderr, "PE Linker Error: Too many external libraries (max %d).\n", MAX_LINK_LIBS);
		exit(1);
	}
	memset(&g_libs[g_lib_count], 0, sizeof(DllLibrary));
	strcpy(g_libs[g_lib_count].dll_name, norm);
	g_lib_count++;
}

static FILE* open_dll_file(const char* dll_name) {
	FILE* f = fopen(dll_name, "rb");
	if (f) return f;

	char path[260];
	for (int i = 0; i < g_lib_dir_count; i++) {
		snprintf(path, sizeof(path), "%s\\%s", g_lib_dirs[i], dll_name);
		f = fopen(path, "rb");
		if (f) return f;
	}

	snprintf(path, sizeof(path), "C:\\Windows\\SysWOW64\\%s", dll_name);
	f = fopen(path, "rb");
	if (f) return f;

	snprintf(path, sizeof(path), "C:\\Windows\\System32\\%s", dll_name);
	f = fopen(path, "rb");
	return f;
}

static unsigned int rva_to_file_offset(const unsigned char* img, int file_size, unsigned int rva) {
	if (file_size < 0x40) return 0;
	unsigned int pe_off = pe_read_u32(img, 0x3C);
	if (pe_off + 24u > (unsigned int)file_size) return 0;
	unsigned short num_sections = pe_read_u16(img, (int)(pe_off + 6));
	unsigned short opt_hdr_size = pe_read_u16(img, (int)(pe_off + 20));
	unsigned int sec_table_off = pe_off + 24u + (unsigned int)opt_hdr_size;

	for (unsigned short i = 0; i < num_sections; i++) {
		unsigned int sh = sec_table_off + (unsigned int)i * 40u;
		if (sh + 40u > (unsigned int)file_size) break;
		unsigned int vsize = pe_read_u32(img, (int)(sh + 8));
		unsigned int vaddr = pe_read_u32(img, (int)(sh + 12));
		unsigned int rsize = pe_read_u32(img, (int)(sh + 16));
		unsigned int rptr = pe_read_u32(img, (int)(sh + 20));
		unsigned int span = (vsize > rsize) ? vsize : rsize;
		if (rva >= vaddr && rva < vaddr + span) {
			return rptr + (rva - vaddr);
		}
	}
	return 0;
}

static void load_dll_exports(DllLibrary* lib) {
	if (lib->loaded) return;
	lib->loaded = 1;

	FILE* f = open_dll_file(lib->dll_name);
	if (!f) {
		fprintf(stderr, "PE Linker Warning: Could not locate '%s' to inspect exports.\n", lib->dll_name);
		return;
	}
	fseek(f, 0, SEEK_END);
	long fsize = ftell(f);
	fseek(f, 0, SEEK_SET);
	if (fsize <= 0 || fsize > 64 * 1024 * 1024) {
		fclose(f);
		return;
	}
	unsigned char* img = (unsigned char*)malloc((size_t)fsize);
	if (!img) { fclose(f); return; }
	if (fread(img, 1, (size_t)fsize, f) != (size_t)fsize) {
		free(img);
		fclose(f);
		return;
	}
	fclose(f);

	int file_size = (int)fsize;
	if (file_size < 0x40 || pe_read_u16(img, 0) != 0x5A4Du) { free(img); return; }
	unsigned int pe_off = pe_read_u32(img, 0x3C);
	if (pe_off + 24u + 96u > (unsigned int)file_size) { free(img); return; }
	if (pe_read_u32(img, (int)pe_off) != 0x00004550u) { free(img); return; }

	unsigned short magic = pe_read_u16(img, (int)(pe_off + 24));
	unsigned int data_dir_off = (magic == 0x020Bu) ? (pe_off + 24u + 112u) : (pe_off + 24u + 96u);
	if (data_dir_off + 8u > (unsigned int)file_size) { free(img); return; }

	unsigned int exp_rva = pe_read_u32(img, (int)data_dir_off);
	unsigned int exp_size = pe_read_u32(img, (int)(data_dir_off + 4));
	if (exp_rva == 0 || exp_size == 0) { free(img); return; }

	unsigned int exp_off = rva_to_file_offset(img, file_size, exp_rva);
	if (exp_off == 0 || exp_off + 40u > (unsigned int)file_size) { free(img); return; }

	unsigned int num_names = pe_read_u32(img, (int)(exp_off + 24));
	unsigned int names_rva = pe_read_u32(img, (int)(exp_off + 32));
	unsigned int names_off = rva_to_file_offset(img, file_size, names_rva);
	if (names_off == 0 || num_names == 0) { free(img); return; }

	lib->name_offsets = (int*)calloc((size_t)num_names, sizeof(int));
	PeBuf pool = { 0 };
	int count = 0;

	for (unsigned int i = 0; i < num_names; i++) {
		if (names_off + (i + 1u) * 4u > (unsigned int)file_size) break;
		unsigned int name_rva = pe_read_u32(img, (int)(names_off + i * 4u));
		unsigned int name_off = rva_to_file_offset(img, file_size, name_rva);
		if (name_off == 0 || name_off >= (unsigned int)file_size) continue;

		const char* s = (const char*)(img + name_off);
		size_t max_avail = (size_t)file_size - (size_t)name_off;
		size_t slen = 0;
		while (slen < max_avail && s[slen] != '\0') slen++;
		if (slen == 0 || slen >= max_avail) continue;

		lib->name_offsets[count++] = pool.size;
		pe_buf_bytes(&pool, s, (int)(slen + 1));
	}

	lib->name_pool = (char*)pool.data;
	lib->export_count = count;
	free(img);
}

static int dll_has_export(DllLibrary* lib, const char* symbol_name) {
	load_dll_exports(lib);
	int lo = 0, hi = lib->export_count - 1;
	while (lo <= hi) {
		int mid = lo + (hi - lo) / 2;
		const char* exp_str = lib->name_pool + lib->name_offsets[mid];
		int cmp = strcmp(exp_str, symbol_name);
		if (cmp == 0) return 1;
		if (cmp < 0) lo = mid + 1;
		else hi = mid - 1;
	}
	return 0;
}

static GlobalSym* g_syms = NULL;
static int g_sym_count = 0, g_sym_cap = 0;

static ImportEntry* g_imports = NULL;
static int g_import_count = 0, g_import_cap = 0;

static int find_global_sym(const char* name) {
	for (int i = 0; i < g_sym_count; i++) {
		if (strcmp(g_syms[i].name, name) == 0) return i;
	}
	return -1;
}

static int add_or_get_global_sym(const char* name) {
	int idx = find_global_sym(name);
	if (idx != -1) return idx;
	if (g_sym_count >= g_sym_cap) {
		g_sym_cap = (g_sym_cap == 0) ? 256 : (g_sym_cap * 2);
		g_syms = (GlobalSym*)realloc(g_syms, sizeof(GlobalSym) * (size_t)g_sym_cap);
	}
	idx = g_sym_count++;
	memset(&g_syms[idx], 0, sizeof(GlobalSym));
	strncpy(g_syms[idx].name, name, sizeof(g_syms[idx].name) - 1);
	g_syms[idx].import_index = -1;
	return idx;
}

static int add_or_get_import(const char* dll_name, const char* func_name) {
	for (int i = 0; i < g_import_count; i++) {
		if (strcmp(g_imports[i].dll_name, dll_name) == 0 &&
			strcmp(g_imports[i].func_name, func_name) == 0) {
			return i;
		}
	}
	if (g_import_count >= g_import_cap) {
		g_import_cap = (g_import_cap == 0) ? 128 : (g_import_cap * 2);
		g_imports = (ImportEntry*)realloc(g_imports, sizeof(ImportEntry) * (size_t)g_import_cap);
	}
	int idx = g_import_count++;
	memset(&g_imports[idx], 0, sizeof(ImportEntry));
	strncpy(g_imports[idx].dll_name, dll_name, sizeof(g_imports[idx].dll_name) - 1);
	strncpy(g_imports[idx].func_name, func_name, sizeof(g_imports[idx].func_name) - 1);
	g_imports[idx].thunk_text_offset = -1;
	return idx;
}
static const char* map_dll_export_name(const char* c_func_name) {
	if (strcmp(c_func_name, "snprintf") == 0) {
		return "_snprintf";
	}
	if (strcmp(c_func_name, "__acrt_iob_func") == 0) {
		return "__iob_func";
	}
	return c_func_name;
}
static const char* resolve_symbol_dll(const char* c_func_name) {
	const char* export_name = map_dll_export_name(c_func_name);
	for (int i = 0; i < g_lib_count; i++) {
		if (dll_has_export(&g_libs[i], export_name)) {
			return g_libs[i].dll_name;
		}
	}
	return NULL;
}
int pe_link_modules(PeObjModule* modules, int module_count, const char* output_exe_path) {
	g_sym_count = 0;
	g_import_count = 0;
	// Ensure baseline Win32 CRT and OS libraries are always available
	pe_add_library("kernel32.dll");
	pe_add_library("msvcrt.dll");
	PeBuf merged_text = { 0 };
	PeBuf merged_data = { 0 };
	int* mod_text_base = (int*)calloc((size_t)module_count, sizeof(int));
	int* mod_data_base = (int*)calloc((size_t)module_count, sizeof(int));
	// 1. Reserve 80 bytes at start of .text for _mainCRTStartup entry stub
	int crt_entry_offset = 0;
	for (int i = 0; i < 80; i++) pe_buf_u8(&merged_text, 0x90);
	// 2. Merge .text and .data sections across all modules
	for (int m = 0; m < module_count; m++) {
		while ((merged_text.size % 16) != 0) pe_buf_u8(&merged_text, 0x90);
		mod_text_base[m] = merged_text.size;
		if (modules[m].text_size > 0) {
			pe_buf_bytes(&merged_text, modules[m].text_data, modules[m].text_size);
		}
		while ((merged_data.size % 4) != 0) pe_buf_u8(&merged_data, 0x00);
		mod_data_base[m] = merged_data.size;
		if (modules[m].data_size > 0) {
			pe_buf_bytes(&merged_data, modules[m].data_data, modules[m].data_size);
		}
	}
	// 3. Register all defined external (PUBLIC) symbols across modules
	for (int m = 0; m < module_count; m++) {
		for (int s = 0; s < modules[m].sym_count; s++) {
			PeObjSym* sym = &modules[m].syms[s];
			if (sym->section_num > 0 && sym->storage_class == SYM_CLASS_EXTERNAL) {
				int gidx = add_or_get_global_sym(sym->name);
				if (g_syms[gidx].defined) {
					fprintf(stderr, "PE Linker Error: Duplicate public symbol '%s'.\n", sym->name);
					return 0;
				}
				g_syms[gidx].defined = 1;
				g_syms[gidx].section = sym->section_num;
				g_syms[gidx].offset = sym->value +
					(unsigned int)((sym->section_num == 1) ? mod_text_base[m] : mod_data_base[m]);
			}
		}
	}
	// Verify 'main' exists
	int main_sym_idx = find_global_sym("main");
	if (main_sym_idx == -1 || !g_syms[main_sym_idx].defined) {
		fprintf(stderr, "PE Linker Error: Unresolved entry point 'main'.\n");
		return 0;
	}
	// 4. Register mandatory CRT startup imports (__set_app_type, __getmainargs, exit)
	int imp_setapptype = add_or_get_import("msvcrt.dll", "__set_app_type");
	int imp_getmainargs = add_or_get_import("msvcrt.dll", "__getmainargs");
	int imp_exit = add_or_get_import("msvcrt.dll", "exit");
	// 5. Discover all unresolved external symbols and match against registered DLLs
	for (int m = 0; m < module_count; m++) {
		for (int s = 0; s < modules[m].sym_count; s++) {
			PeObjSym* sym = &modules[m].syms[s];
			if (sym->section_num == 0) {
				int gidx = add_or_get_global_sym(sym->name);
				if (!g_syms[gidx].defined && g_syms[gidx].import_index == -1) {
					const char* dll = resolve_symbol_dll(sym->name);
					if (!dll) {
						fprintf(stderr, "PE Linker Error: Unresolved external symbol '%s'.\n", sym->name);
						return 0;
					}
					g_syms[gidx].import_index = add_or_get_import(dll, sym->name);
				}
			}
		}
	}
	// 6. Emit thunks in .text for every imported function
	while ((merged_text.size % 4) != 0) pe_buf_u8(&merged_text, 0x90);
	for (int i = 0; i < g_import_count; i++) {
		g_imports[i].thunk_text_offset = merged_text.size;
		if (strcmp(g_imports[i].func_name, "__acrt_iob_func") == 0) {
			pe_buf_u8(&merged_text, 0xFF); pe_buf_u8(&merged_text, 0x15); pe_buf_u32(&merged_text, 0);
			pe_buf_u8(&merged_text, 0x8B); pe_buf_u8(&merged_text, 0x4C); pe_buf_u8(&merged_text, 0x24); pe_buf_u8(&merged_text, 0x04);
			pe_buf_u8(&merged_text, 0xC1); pe_buf_u8(&merged_text, 0xE1); pe_buf_u8(&merged_text, 0x05);
			pe_buf_u8(&merged_text, 0x01); pe_buf_u8(&merged_text, 0xC8);
			pe_buf_u8(&merged_text, 0xC3);
		}
		else {
			pe_buf_u8(&merged_text, 0xFF);
			pe_buf_u8(&merged_text, 0x25);
			pe_buf_u32(&merged_text, 0);
		}
	}
	// 7. Compute Section RVAs
	unsigned int text_rva = 0x1000u;
	unsigned int text_vsize = (unsigned int)merged_text.size;
	unsigned int data_rva = text_rva + align_up_u32(text_vsize > 0 ? text_vsize : 1u, PE_SECTION_ALIGNMENT);
	unsigned int data_vsize = (unsigned int)merged_data.size;
	unsigned int idata_rva = data_rva + align_up_u32(data_vsize > 0 ? data_vsize : 1u, PE_SECTION_ALIGNMENT);
	// 8. Build .idata section dynamically for all active DLLs
	char active_dlls[MAX_LINK_LIBS][64];
	int active_dll_count = 0;
	int dll_import_counts[MAX_LINK_LIBS] = { 0 };
	for (int i = 0; i < g_import_count; i++) {
		int d_idx = -1;
		for (int d = 0; d < active_dll_count; d++) {
			if (strcmp(active_dlls[d], g_imports[i].dll_name) == 0) {
				d_idx = d;
				break;
			}
		}
		if (d_idx == -1) {
			d_idx = active_dll_count++;
			strcpy(active_dlls[d_idx], g_imports[i].dll_name);
		}
		dll_import_counts[d_idx]++;
	}
	PeBuf idata_buf = { 0 };
	int idt_size = (active_dll_count + 1) * 20;
	int ilt_offsets[MAX_LINK_LIBS] = { 0 };
	int iat_offsets[MAX_LINK_LIBS] = { 0 };
	int dll_name_offsets[MAX_LINK_LIBS] = { 0 };
	int cursor = idt_size;
	for (int d = 0; d < active_dll_count; d++) {
		ilt_offsets[d] = cursor;
		cursor += (dll_import_counts[d] + 1) * 4;
	}
	int all_iat_start_off = cursor;
	for (int d = 0; d < active_dll_count; d++) {
		iat_offsets[d] = cursor;
		cursor += (dll_import_counts[d] + 1) * 4;
	}
	int all_iat_end_off = cursor;
	pe_buf_pad_to(&idata_buf, all_iat_end_off);
	for (int d = 0; d < active_dll_count; d++) {
		dll_name_offsets[d] = idata_buf.size;
		pe_buf_bytes(&idata_buf, active_dlls[d], (int)strlen(active_dlls[d]) + 1);
	}
	for (int d = 0; d < active_dll_count; d++) {
		int slot = 0;
		for (int i = 0; i < g_import_count; i++) {
			if (strcmp(g_imports[i].dll_name, active_dlls[d]) != 0) continue;
			if ((idata_buf.size & 1) != 0) pe_buf_u8(&idata_buf, 0);
			unsigned int hn_rva = idata_rva + (unsigned int)idata_buf.size;
			pe_buf_u16(&idata_buf, 0);
			const char* exp_name = map_dll_export_name(g_imports[i].func_name);
			int flen = (int)strlen(exp_name) + 1;
			pe_buf_bytes(&idata_buf, exp_name, flen);
			pe_patch_u32(idata_buf.data, ilt_offsets[d] + slot * 4, hn_rva);
			pe_patch_u32(idata_buf.data, iat_offsets[d] + slot * 4, hn_rva);
			g_imports[i].iat_rva = (int)(idata_rva + (unsigned int)(iat_offsets[d] + slot * 4));
			slot++;
		}
		int desc_off = d * 20;
		pe_patch_u32(idata_buf.data, desc_off + 0, idata_rva + (unsigned int)ilt_offsets[d]);
		pe_patch_u32(idata_buf.data, desc_off + 12, idata_rva + (unsigned int)dll_name_offsets[d]);
		pe_patch_u32(idata_buf.data, desc_off + 16, idata_rva + (unsigned int)iat_offsets[d]);
	}
	// 9. Patch all IAT VAs into the jmp dword ptr [IAT] thunks in .text
	for (int i = 0; i < g_import_count; i++) {
		unsigned int iat_va = PE_IMAGE_BASE + (unsigned int)g_imports[i].iat_rva;
		pe_patch_u32(merged_text.data, g_imports[i].thunk_text_offset + 2, iat_va);
	}
	// 10. Assemble _mainCRTStartup at .text offset 0
	{
		int p = crt_entry_offset;
		merged_text.data[p++] = 0x83; merged_text.data[p++] = 0xE4; merged_text.data[p++] = 0xF0;
		merged_text.data[p++] = 0x83; merged_text.data[p++] = 0xEC; merged_text.data[p++] = 0x0C;
		merged_text.data[p++] = 0x6A; merged_text.data[p++] = 0x01;
		merged_text.data[p++] = 0xE8;
		int rel_sat = g_imports[imp_setapptype].thunk_text_offset - (p + 4);
		pe_patch_u32(merged_text.data, p, (unsigned int)rel_sat); p += 4;
		merged_text.data[p++] = 0x83; merged_text.data[p++] = 0xC4; merged_text.data[p++] = 0x10;
		merged_text.data[p++] = 0x83; merged_text.data[p++] = 0xEC; merged_text.data[p++] = 0x20;
		merged_text.data[p++] = 0x8D; merged_text.data[p++] = 0x44; merged_text.data[p++] = 0x24; merged_text.data[p++] = 0x0C;
		merged_text.data[p++] = 0x50;
		merged_text.data[p++] = 0x6A; merged_text.data[p++] = 0x00;
		merged_text.data[p++] = 0x8D; merged_text.data[p++] = 0x44; merged_text.data[p++] = 0x24; merged_text.data[p++] = 0x10;
		merged_text.data[p++] = 0x50;
		merged_text.data[p++] = 0x8D; merged_text.data[p++] = 0x44; merged_text.data[p++] = 0x24; merged_text.data[p++] = 0x10;
		merged_text.data[p++] = 0x50;
		merged_text.data[p++] = 0x8D; merged_text.data[p++] = 0x44; merged_text.data[p++] = 0x24; merged_text.data[p++] = 0x10;
		merged_text.data[p++] = 0x50;
		merged_text.data[p++] = 0xE8;
		int rel_gma = g_imports[imp_getmainargs].thunk_text_offset - (p + 4);
		pe_patch_u32(merged_text.data, p, (unsigned int)rel_gma); p += 4;
		merged_text.data[p++] = 0x83; merged_text.data[p++] = 0xC4; merged_text.data[p++] = 0x14;
		merged_text.data[p++] = 0x8B; merged_text.data[p++] = 0x74; merged_text.data[p++] = 0x24; merged_text.data[p++] = 0x04;
		merged_text.data[p++] = 0x8B; merged_text.data[p++] = 0x3C; merged_text.data[p++] = 0x24;
		merged_text.data[p++] = 0x83; merged_text.data[p++] = 0xEC; merged_text.data[p++] = 0x08;
		merged_text.data[p++] = 0x56;
		merged_text.data[p++] = 0x57;
		merged_text.data[p++] = 0xE8;
		int rel_main = (int)g_syms[main_sym_idx].offset - (p + 4);
		pe_patch_u32(merged_text.data, p, (unsigned int)rel_main); p += 4;
		merged_text.data[p++] = 0x83; merged_text.data[p++] = 0xC4; merged_text.data[p++] = 0x10;
		merged_text.data[p++] = 0x83; merged_text.data[p++] = 0xEC; merged_text.data[p++] = 0x0C;
		merged_text.data[p++] = 0x50;
		merged_text.data[p++] = 0xE8;
		int rel_exit = g_imports[imp_exit].thunk_text_offset - (p + 4);
		pe_patch_u32(merged_text.data, p, (unsigned int)rel_exit); p += 4;
	}
	// 11. Apply all .text and .data relocations across all modules
	for (int m = 0; m < module_count; m++) {
		for (int r = 0; r < modules[m].text_reloc_count; r++) {
			PeObjReloc* rel = &modules[m].text_relocs[r];
			PeObjSym* sym = &modules[m].syms[rel->sym_index];
			int patch_off = mod_text_base[m] + (int)rel->virtual_addr;
			unsigned int target_rva = 0;
			if (sym->section_num > 0) {
				target_rva = ((sym->section_num == 1) ? text_rva : data_rva) +
					(unsigned int)((sym->section_num == 1) ? mod_text_base[m] : mod_data_base[m]) +
					sym->value;
			}
			else {
				int gidx = find_global_sym(sym->name);
				if (gidx == -1) {
					fprintf(stderr, "PE Linker Error: Unresolved symbol '%s'.\n", sym->name);
					return 0;
				}
				if (g_syms[gidx].defined) {
					target_rva = ((g_syms[gidx].section == 1) ? text_rva : data_rva) + g_syms[gidx].offset;
				}
				else {
					int imp_idx = g_syms[gidx].import_index;
					target_rva = text_rva + (unsigned int)g_imports[imp_idx].thunk_text_offset;
				}
			}
			if (rel->type == REL_I386_DIR32) {
				unsigned int addend = pe_read_u32(merged_text.data, patch_off);
				pe_patch_u32(merged_text.data, patch_off, PE_IMAGE_BASE + target_rva + addend);
			}
			else if (rel->type == REL_I386_REL32) {
				unsigned int patch_rva = text_rva + (unsigned int)patch_off;
				int disp = (int)target_rva - (int)(patch_rva + 4u);
				pe_patch_u32(merged_text.data, patch_off, (unsigned int)disp);
			}
		}
		for (int r = 0; r < modules[m].data_reloc_count; r++) {
			PeObjReloc* rel = &modules[m].data_relocs[r];
			PeObjSym* sym = &modules[m].syms[rel->sym_index];
			int patch_off = mod_data_base[m] + (int)rel->virtual_addr;
			unsigned int target_rva = 0;
			if (sym->section_num > 0) {
				target_rva = ((sym->section_num == 1) ? text_rva : data_rva) +
					(unsigned int)((sym->section_num == 1) ? mod_text_base[m] : mod_data_base[m]) +
					sym->value;
			}
			else {
				int gidx = find_global_sym(sym->name);
				if (gidx == -1) {
					fprintf(stderr, "PE Linker Error: Unresolved data symbol '%s'.\n", sym->name);
					return 0;
				}
				if (g_syms[gidx].defined) {
					target_rva = ((g_syms[gidx].section == 1) ? text_rva : data_rva) + g_syms[gidx].offset;
				}
				else {
					int imp_idx = g_syms[gidx].import_index;
					target_rva = text_rva + (unsigned int)g_imports[imp_idx].thunk_text_offset;
				}
			}
			if (rel->type == REL_I386_DIR32) {
				unsigned int addend = pe_read_u32(merged_data.data, patch_off);
				pe_patch_u32(merged_data.data, patch_off, PE_IMAGE_BASE + target_rva + addend);
			}
		}
	}
	// 12. Serialize PE32 Executable File
	unsigned int idata_vsize = (unsigned int)idata_buf.size;
	unsigned int size_of_image = idata_rva + align_up_u32(idata_vsize > 0 ? idata_vsize : 1u, PE_SECTION_ALIGNMENT);
	unsigned int headers_raw_size = 0x200u;
	unsigned int text_raw_size = align_up_u32(text_vsize > 0 ? text_vsize : 1u, PE_FILE_ALIGNMENT);
	unsigned int data_raw_size = align_up_u32(data_vsize > 0 ? data_vsize : 1u, PE_FILE_ALIGNMENT);
	unsigned int idata_raw_size = align_up_u32(idata_vsize > 0 ? idata_vsize : 1u, PE_FILE_ALIGNMENT);
	unsigned int text_raw_ptr = headers_raw_size;
	unsigned int data_raw_ptr = text_raw_ptr + text_raw_size;
	unsigned int idata_raw_ptr = data_raw_ptr + data_raw_size;
	PeBuf pe = { 0 };
	// DOS Header (128 bytes)
	pe_buf_u16(&pe, 0x5A4D);
	pe_buf_pad_to(&pe, 0x3C);
	pe_buf_u32(&pe, 0x80);
	pe_buf_pad_to(&pe, 0x80);
	// PE Signature + COFF File Header (24 bytes)
	pe_buf_u32(&pe, 0x00004550u);
	pe_buf_u16(&pe, 0x014Cu);
	pe_buf_u16(&pe, 3);
	pe_buf_u32(&pe, 0);
	pe_buf_u32(&pe, 0);
	pe_buf_u32(&pe, 0);
	pe_buf_u16(&pe, 0x00E0u);
	pe_buf_u16(&pe, 0x0103u);
	// PE32 Optional Header (224 bytes)
	pe_buf_u16(&pe, 0x010Bu);
	pe_buf_u8(&pe, 14);
	pe_buf_u8(&pe, 0);
	pe_buf_u32(&pe, text_raw_size);
	pe_buf_u32(&pe, data_raw_size + idata_raw_size);
	pe_buf_u32(&pe, 0);
	pe_buf_u32(&pe, text_rva + (unsigned int)crt_entry_offset);
	pe_buf_u32(&pe, text_rva);
	pe_buf_u32(&pe, data_rva);
	pe_buf_u32(&pe, PE_IMAGE_BASE);
	pe_buf_u32(&pe, PE_SECTION_ALIGNMENT);
	pe_buf_u32(&pe, PE_FILE_ALIGNMENT);
	pe_buf_u16(&pe, 6);
	pe_buf_u16(&pe, 0);
	pe_buf_u16(&pe, 0);
	pe_buf_u16(&pe, 0);
	pe_buf_u16(&pe, 6);
	pe_buf_u16(&pe, 0);
	pe_buf_u32(&pe, 0);
	pe_buf_u32(&pe, size_of_image);
	pe_buf_u32(&pe, headers_raw_size);
	pe_buf_u32(&pe, 0);
	pe_buf_u16(&pe, 3);
	pe_buf_u16(&pe, 0);
	pe_buf_u32(&pe, 0x00800000u);
	pe_buf_u32(&pe, 0x00010000u);
	pe_buf_u32(&pe, 0x00100000u);
	pe_buf_u32(&pe, 0x00010000u);
	pe_buf_u32(&pe, 0);
	pe_buf_u32(&pe, 16);
	for (int d = 0; d < 16; d++) {
		if (d == 1) {
			pe_buf_u32(&pe, idata_rva);
			pe_buf_u32(&pe, (unsigned int)(active_dll_count * 20));
		}
		else if (d == 12 && all_iat_end_off > all_iat_start_off) {
			pe_buf_u32(&pe, idata_rva + (unsigned int)all_iat_start_off);
			pe_buf_u32(&pe, (unsigned int)(all_iat_end_off - all_iat_start_off));
		}
		else {
			pe_buf_u32(&pe, 0);
			pe_buf_u32(&pe, 0);
		}
	}
	// Section Header 1: .text
	pe_buf_bytes(&pe, ".text\0\0\0", 8);
	pe_buf_u32(&pe, text_vsize);
	pe_buf_u32(&pe, text_rva);
	pe_buf_u32(&pe, text_raw_size);
	pe_buf_u32(&pe, text_raw_ptr);
	pe_buf_u32(&pe, 0); pe_buf_u32(&pe, 0); pe_buf_u16(&pe, 0); pe_buf_u16(&pe, 0);
	pe_buf_u32(&pe, 0x60000020u);
	// Section Header 2: .data
	pe_buf_bytes(&pe, ".data\0\0\0", 8);
	pe_buf_u32(&pe, data_vsize);
	pe_buf_u32(&pe, data_rva);
	pe_buf_u32(&pe, data_raw_size);
	pe_buf_u32(&pe, data_raw_ptr);
	pe_buf_u32(&pe, 0); pe_buf_u32(&pe, 0); pe_buf_u16(&pe, 0); pe_buf_u16(&pe, 0);
	pe_buf_u32(&pe, 0xC0000040u);
	// Section Header 3: .idata
	pe_buf_bytes(&pe, ".idata\0\0", 8);
	pe_buf_u32(&pe, idata_vsize);
	pe_buf_u32(&pe, idata_rva);
	pe_buf_u32(&pe, idata_raw_size);
	pe_buf_u32(&pe, idata_raw_ptr);
	pe_buf_u32(&pe, 0); pe_buf_u32(&pe, 0); pe_buf_u16(&pe, 0); pe_buf_u16(&pe, 0);
	pe_buf_u32(&pe, 0xC0000040u);
	pe_buf_pad_to(&pe, (int)text_raw_ptr);
	if (merged_text.size > 0) pe_buf_bytes(&pe, merged_text.data, merged_text.size);
	pe_buf_pad_to(&pe, (int)data_raw_ptr);
	if (merged_data.size > 0) pe_buf_bytes(&pe, merged_data.data, merged_data.size);
	pe_buf_pad_to(&pe, (int)idata_raw_ptr);
	if (idata_buf.size > 0) pe_buf_bytes(&pe, idata_buf.data, idata_buf.size);
	pe_buf_pad_to(&pe, (int)(idata_raw_ptr + idata_raw_size));
	FILE* out = fopen(output_exe_path, "wb");
	if (!out) {
		fprintf(stderr, "PE Linker Error: Could not create executable '%s'.\n", output_exe_path);
		return 0;
	}
	fwrite(pe.data, 1, (size_t)pe.size, out);
	fclose(out);

	/* Emit sidecar .c89dbg debug symbol & source line map for Win32Debugger and ToolchainIDE */
	char dbg_path[300];
	strncpy(dbg_path, output_exe_path, sizeof(dbg_path) - 8);
	dbg_path[sizeof(dbg_path) - 8] = '\0';
	{
		char* dot = strrchr(dbg_path, '.');
		char* sep1 = strrchr(dbg_path, '\\');
		char* sep2 = strrchr(dbg_path, '/');
		char* sep = (sep1 && sep2) ? (sep1 > sep2 ? sep1 : sep2) : (sep1 ? sep1 : sep2);
		if (dot && (!sep || dot > sep)) strcpy(dot, ".c89dbg");
		else strcat(dbg_path, ".c89dbg");

		FILE* dbg_out = fopen(dbg_path, "w");
		if (dbg_out) {
			fprintf(dbg_out, "C89DBG\t1\tIMAGEBASE\t0x%08X\n", PE_IMAGE_BASE);
			int global_func_idx = 0;
			for (int m = 0; m < module_count; m++) {
				int fn_base_idx = global_func_idx;
				for (int f = 0; f < modules[m].func_count; f++) {
					const PeObjFuncDebug* fn = &modules[m].funcs[f];
					unsigned int start_rva = text_rva + (unsigned int)mod_text_base[m] + fn->start_off;
					unsigned int end_rva = text_rva + (unsigned int)mod_text_base[m] + fn->end_off;
					fprintf(dbg_out, "FUNC\t%d\t%s\t0x%08X\t0x%08X\t%d\t%s\n",
						global_func_idx, fn->name, start_rva, end_rva, fn->start_line, fn->file);
					global_func_idx++;
				}
				for (int l = 0; l < modules[m].line_count; l++) {
					const PeObjLine* ln = &modules[m].lines[l];
					unsigned int rva = text_rva + (unsigned int)mod_text_base[m] + ln->text_offset;
					fprintf(dbg_out, "LINE\t0x%08X\t%d\t%s\n", rva, ln->line, ln->file);
				}
				for (int v = 0; v < modules[m].local_count; v++) {
					const PeObjLocal* loc = &modules[m].locals[v];
					fprintf(dbg_out, "LOCAL\t%d\t%s\t%s\t%d\t%d\n",
						fn_base_idx + loc->func_index, loc->name, loc->type_name, loc->ebp_offset, loc->size);
				}
			}
			fclose(dbg_out);
		}
	}

	free(pe.data);
	free(merged_text.data);
	free(merged_data.data);
	free(idata_buf.data);
	free(mod_text_base);
	free(mod_data_base);
	return 1;
}