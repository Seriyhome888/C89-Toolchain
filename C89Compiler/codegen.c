#include "cc.h"
#include "emit.h"
#include <stdarg.h>

static int current_func_cleanup_bytes = 0;
static DataType current_func_ret_type;

static void format_debug_type(DataType t, char* out, size_t max_len) {
	if (!out || max_len == 0) return;
	out[0] = '\0';
	DataType base = t;
	int ptr_depth = 0;
	while (base.kind == TYPE_POINTER && base.base_type) {
		ptr_depth++;
		base = *(base.base_type);
	}
	char base_buf[32];
	if (base.kind == TYPE_CHAR) {
		snprintf(base_buf, sizeof(base_buf), "%schar", base.is_unsigned ? "unsigned " : "");
	}
	else if (base.kind == TYPE_SHORT) {
		snprintf(base_buf, sizeof(base_buf), "%sshort", base.is_unsigned ? "unsigned " : "");
	}
	else if (base.kind == TYPE_FLOAT) {
		snprintf(base_buf, sizeof(base_buf), "float");
	}
	else if (base.kind == TYPE_DOUBLE) {
		snprintf(base_buf, sizeof(base_buf), "double");
	}
	else if (base.kind == TYPE_STRUCT) {
		snprintf(base_buf, sizeof(base_buf), "struct %.20s", base.struct_name[0] ? base.struct_name : "anon");
	}
	else if (base.kind == TYPE_UNION) {
		snprintf(base_buf, sizeof(base_buf), "union %.20s", base.struct_name[0] ? base.struct_name : "anon");
	}
	else if (base.kind == TYPE_FUNC) {
		snprintf(base_buf, sizeof(base_buf), "fn");
	}
	else {
		snprintf(base_buf, sizeof(base_buf), "%sint", base.is_unsigned ? "unsigned " : "");
	}
	snprintf(out, max_len, "%s", base_buf);
	for (int p = 0; p < ptr_depth && strlen(out) + 2 < max_len; p++) {
		strcat(out, "*");
	}
	if (t.is_array && strlen(out) + 8 < max_len) {
		char dim_buf[16];
		snprintf(dim_buf, sizeof(dim_buf), "[%d]", t.dimensions[0]);
		strncat(out, dim_buf, max_len - strlen(out) - 1);
	}
}

static Symbol* resolve_ident_symbol(ASTNode* node) {
	if (!node) return NULL;
	if (node->sym) return node->sym;
	return lookup_symbol(node->name);
}

#define MAX_SPILLS 8192 
static int spill_base_offset = 0;

#define MAX_LITERAL_BUFFER 512
typedef struct {
	int id;
	int is_float; // 0 = string, 1 = float, 2 = double
	double float_val;
	char str_val[512]; // Sized character array buffer bounds protection
	int str_len;
} LiteralEntry;

static LiteralEntry literal_pool[MAX_LITERAL_BUFFER];
static int literal_pool_count = 0;

void add_buffered_double(int id, double val) {
	if (literal_pool_count >= MAX_LITERAL_BUFFER) return;
	literal_pool[literal_pool_count].id = id;
	literal_pool[literal_pool_count].is_float = 2;
	literal_pool[literal_pool_count].float_val = val;
	literal_pool_count++;
}

void add_buffered_float(int id, double val) {
	if (literal_pool_count >= MAX_LITERAL_BUFFER) return;
	literal_pool[literal_pool_count].id = id;
	literal_pool[literal_pool_count].is_float = 1;
	literal_pool[literal_pool_count].float_val = val;
	literal_pool_count++;
}

void add_buffered_string(int id, const char* str, int len) {
	if (literal_pool_count >= MAX_LITERAL_BUFFER) return;
	if (len > 511) len = 511;
	literal_pool[literal_pool_count].id = id;
	literal_pool[literal_pool_count].is_float = 0;
	memcpy(literal_pool[literal_pool_count].str_val, str, len);
	literal_pool[literal_pool_count].str_val[len] = '\0';
	literal_pool[literal_pool_count].str_len = len;
	literal_pool_count++;
}

void emit_external_declarations(void) {
	Symbol* sym = sym_table;
	emit_begin_externs();
	while (sym) {
		if (sym->is_extern) {
			if (!sym->is_global_var) {
				emit_extern_proc(sym->name);
			}
			else if (sym->type.is_array || sym->type.kind == TYPE_STRUCT || sym->type.kind == TYPE_UNION) {
				emit_extern_data(sym->asm_label, 1, 0, 0);
			}
			else if (sym->type.kind == TYPE_CHAR && sym->type.base_type == NULL) {
				emit_extern_data(sym->asm_label, 1, 0, 0);
			}
			else if (sym->type.kind == TYPE_FLOAT && sym->type.base_type == NULL) {
				emit_extern_data(sym->asm_label, 4, 1, 0);
			}
			else if (sym->type.kind == TYPE_SHORT && sym->type.base_type == NULL) {
				emit_extern_data(sym->asm_label, 2, 0, 0);
			}
			else if (sym->type.kind == TYPE_DOUBLE && sym->type.base_type == NULL) {
				emit_extern_data(sym->asm_label, 8, 0, 1);
			}
			else {
				emit_extern_data(sym->asm_label, 4, 0, 0);
			}
		}
		sym = sym->next;
	}
}

void flush_global_data_segment(void) {
	if (literal_pool_count == 0) return;
	emit_begin_data_segment();
	for (int i = 0; i < literal_pool_count; i++) {
		char lbl[64];
		if (literal_pool[i].is_float == 2) {
			snprintf(lbl, sizeof(lbl), "dbl_lbl_%d", literal_pool[i].id);
			emit_data_scalar(lbl, 8, 1, 0, literal_pool[i].float_val);
		}
		else if (literal_pool[i].is_float == 1) {
			snprintf(lbl, sizeof(lbl), "flt_lbl_%d", literal_pool[i].id);
			emit_data_scalar(lbl, 4, 1, 0, literal_pool[i].float_val);
		}
		else {
			emit_data_string_literal(literal_pool[i].id, literal_pool[i].str_val, literal_pool[i].str_len);
		}
	}
}

void emit_global_variables(void) {
	Symbol* sym = sym_table;
	int has_globals = 0;
	while (sym) {
		if (sym->is_global_var && !sym->is_extern) { has_globals = 1; break; }
		sym = sym->next;
	}
	if (!has_globals) return;

	emit_begin_data_segment();
	sym = sym_table;
	while (sym) {
		if (sym->is_global_var && !sym->is_extern) {
			if (!sym->is_static) {
				emit_public_symbol(sym->asm_label);
			}

			if (sym->type.is_array || sym->type.kind == TYPE_STRUCT || sym->type.kind == TYPE_UNION) {
				if (sym->type.is_array && sym->type.dimensions[0] == 0) {
					sym->type.dimensions[0] = 1;
				}
				int total_bytes = get_type_size(sym->type);
				if (sym->init_elem_count > 0) {
					int has_relocs = 0;
					for (int i = 0; i < sym->init_elem_count; i++) {
						if (sym->init_elems[i].str_label[0] != '\0') {
							has_relocs = 1;
							break;
						}
					}

					if (has_relocs) {
						int cursor = 0;
						int first_line = 1;
						for (int i = 0; i < sym->init_elem_count; i++) {
							InitElem e = sym->init_elems[i];
							if (e.offset > cursor) {
								emit_data_zeros(first_line ? sym->asm_label : NULL, e.offset - cursor);
								first_line = 0;
								cursor = e.offset;
							}
							const char* prefix = first_line ? sym->asm_label : NULL;
							first_line = 0;
							if (e.str_label[0] != '\0') {
								emit_data_reloc(prefix, e.str_label);
							}
							else {
								emit_data_scalar(prefix, e.size, e.is_float, e.int_val, e.float_val);
							}
							cursor = e.offset + e.size;
						}
						if (cursor < total_bytes) {
							emit_data_zeros(first_line ? sym->asm_label : NULL, total_bytes - cursor);
						}
					}
					else {
						unsigned char* raw = (unsigned char*)calloc(1, total_bytes);
						for (int i = 0; i < sym->init_elem_count; i++) {
							InitElem e = sym->init_elems[i];
							if (e.offset + e.size <= total_bytes) {
								if (e.size == 1) {
									raw[e.offset] = (unsigned char)(e.int_val & 0xFF);
								}
								else if (e.size == 2) {
									unsigned short s = (unsigned short)(e.int_val & 0xFFFF);
									memcpy(raw + e.offset, &s, 2);
								}
								else if (e.size == 8) {
									double d = e.float_val;
									memcpy(raw + e.offset, &d, 8);
								}
								else if (e.is_float) {
									float f = (float)e.float_val;
									memcpy(raw + e.offset, &f, 4);
								}
								else {
									memcpy(raw + e.offset, &e.int_val, 4);
								}
							}
						}
						emit_data_bytes(sym->asm_label, raw, total_bytes);
						free(raw);
					}
				}
				else {
					emit_data_zeros(sym->asm_label, total_bytes);
				}
			}
			else if (sym->type.kind == TYPE_CHAR && sym->type.base_type == NULL) {
				emit_data_scalar(sym->asm_label, 1, 0, sym->has_init ? sym->init_int : 0, 0.0);
			}
			else if (sym->type.kind == TYPE_FLOAT) {
				emit_data_scalar(sym->asm_label, 4, 1, 0, sym->has_init ? sym->init_float : 0.0);
			}
			else if (sym->type.kind == TYPE_SHORT && sym->type.base_type == NULL) {
				emit_data_scalar(sym->asm_label, 2, 0, sym->has_init ? sym->init_int : 0, 0.0);
			}
			else if (sym->type.kind == TYPE_DOUBLE && sym->type.base_type == NULL) {
				emit_data_scalar(sym->asm_label, 8, 1, 0, sym->has_init ? sym->init_float : 0.0);
			}
			else if (sym->init_str_label[0] != '\0') {
				emit_data_reloc(sym->asm_label, sym->init_str_label);
			}
			else {
				emit_data_scalar(sym->asm_label, 4, 0, sym->has_init ? sym->init_int : 0, 0.0);
			}
		}
		sym = sym->next;
	}
}

// Virtual Register Allocator (prevents physical register collisions across nested spills)
#define MAX_VREGS 256

typedef struct {
	int active;       // 1 if live
	int hw_reg;       // 0..2 if resident in eax/ecx/edx, -1 if spilled to stack
	int spill_offset; // >0 [ebp - offset] when spilled
} VReg;

static VReg vregs[MAX_VREGS];
static int hw_owner[3] = { -1, -1, -1 }; // vreg ID owning eax/ecx/edx, or -1 if free
static int reg_map[3] = { 0, 0, 0 };     // 0 = free, 1 = occupied, 2 = pinned
static int spill_stack_offset = 0;

static MemAddr symbol_mem_addr(Symbol* sym, int extra_disp) {
	if (sym->is_global_var) return mem_sym(sym->asm_label, extra_disp);
	return mem_ebp(sym->offset + extra_disp);
}

static int allocate_double_temp(void) {
	spill_stack_offset = (spill_stack_offset + 7) & ~7; // 8-byte align
	spill_stack_offset += 8;
	if (spill_stack_offset - spill_base_offset > MAX_SPILLS) {
		fprintf(stderr, "Backend Error: Register/double spill area exhausted.\n");
		exit(1);
	}
	return spill_stack_offset;
}

static int is_double_scalar(DataType t) {
	return (t.kind == TYPE_DOUBLE && t.base_type == NULL && !t.is_array);
}

static int is_float_scalar(DataType t) {
	return (t.kind == TYPE_FLOAT && t.base_type == NULL && !t.is_array);
}

static int is_short_scalar(DataType t) {
	return (t.kind == TYPE_SHORT && t.base_type == NULL && !t.is_array);
}

static int is_char_scalar(DataType t) {
	return (t.kind == TYPE_CHAR && t.base_type == NULL && !t.is_array);
}

static int is_int_scalar(DataType t) {
	return ((t.kind == TYPE_INT || t.kind == TYPE_SHORT || t.kind == TYPE_CHAR) && t.base_type == NULL && !t.is_array);
}

static void emit_bitfield_normalize(HwReg reg, DataType t) {
	if (t.bit_width <= 0 || t.bit_width >= 32) return;
	int shift = 32 - t.bit_width;
	emit_shl_ri(reg, shift);
	if (t.is_unsigned) emit_shr_ri(reg, shift);
	else               emit_sar_ri(reg, shift);
}

static void emit_narrow_extend(HwReg reg, DataType t) {
	if (t.bit_width > 0) {
		emit_bitfield_normalize(reg, t);
		return;
	}
	if (is_char_scalar(t)) {
		if (t.is_unsigned) emit_movzx_rr(reg, reg, 1);
		else               emit_movsx_rr(reg, reg, 1);
	}
	else if (is_short_scalar(t)) {
		if (t.is_unsigned) emit_movzx_rr(reg, reg, 2);
		else               emit_movsx_rr(reg, reg, 2);
	}
}

static int is_struct_or_union_val(DataType t) {
	return ((t.kind == TYPE_STRUCT || t.kind == TYPE_UNION) && t.base_type == NULL && !t.is_array);
}

static int allocate_struct_temp(int byte_size) {
	int aligned = (byte_size + 7) & ~7;
	spill_stack_offset = (spill_stack_offset + 7) & ~7;
	spill_stack_offset += aligned;
	if (spill_stack_offset - spill_base_offset > MAX_SPILLS) {
		fprintf(stderr, "Backend Error: Struct/spill area exhausted.\n");
		exit(1);
	}
	return spill_stack_offset;
}

static void emit_memcpy_regs(HwReg hw_dst, HwReg hw_src, int byte_count) {
	if (byte_count <= 0) return;
	emit_push_r(HW_ESI);
	emit_push_r(HW_EDI);
	emit_push_r(HW_ECX);
	if (hw_src == HW_ECX) {
		emit_mov_rr(HW_ESI, HW_ECX);
		emit_mov_rr(HW_EDI, hw_dst);
	}
	else {
		emit_mov_rr(HW_EDI, hw_dst);
		emit_mov_rr(HW_ESI, hw_src);
	}
	emit_mov_ri(HW_ECX, byte_count);
	emit_rep_movsb();
	emit_pop_r(HW_ECX);
	emit_pop_r(HW_EDI);
	emit_pop_r(HW_ESI);
}

static void emit_scalar_load_mem(HwReg hw_reg, DataType t, MemAddr addr) {
	if (is_char_scalar(t)) {
		if (t.is_unsigned) emit_movzx_rm(hw_reg, addr, 1);
		else               emit_movsx_rm(hw_reg, addr, 1);
	}
	else if (is_short_scalar(t)) {
		if (t.is_unsigned) emit_movzx_rm(hw_reg, addr, 2);
		else               emit_movsx_rm(hw_reg, addr, 2);
	}
	else {
		emit_mov_rm(hw_reg, addr, 4);
	}
	if (t.bit_width > 0 && t.bit_width < 32) {
		int left_shift = 32 - (t.bit_offset + t.bit_width);
		if (left_shift > 0) emit_shl_ri(hw_reg, left_shift);
		if (t.is_unsigned) emit_shr_ri(hw_reg, 32 - t.bit_width);
		else               emit_sar_ri(hw_reg, 32 - t.bit_width);
	}
}

static void emit_scalar_store_mem(HwReg hw_reg, DataType t, MemAddr addr) {
	if (t.bit_width > 0 && t.bit_width < 32) {
		unsigned int field_mask = ((unsigned int)1 << t.bit_width) - (unsigned int)1;
		unsigned int clear_mask = ~(field_mask << t.bit_offset);
		emit_push_r(HW_ESI);
		emit_push_r(HW_EDI);
		if (is_char_scalar(t))       emit_movzx_rm(HW_ESI, addr, 1);
		else if (is_short_scalar(t)) emit_movzx_rm(HW_ESI, addr, 2);
		else                         emit_mov_rm(HW_ESI, addr, 4);
		emit_and_ri(HW_ESI, (int)clear_mask);
		emit_mov_rr(HW_EDI, hw_reg);
		emit_and_ri(HW_EDI, (int)field_mask);
		if (t.bit_offset > 0) emit_shl_ri(HW_EDI, t.bit_offset);
		emit_or_rr(HW_ESI, HW_EDI);
		if (is_char_scalar(t)) {
			emit_lea_rm(HW_EDI, addr);
			emit_push_r(HW_EAX);
			emit_mov_rr(HW_EAX, HW_ESI);
			emit_mov_mr(mem_reg(HW_EDI, 0), HW_EAX, 1);
			emit_pop_r(HW_EAX);
		}
		else if (is_short_scalar(t)) {
			emit_mov_mr(addr, HW_ESI, 2);
		}
		else {
			emit_mov_mr(addr, HW_ESI, 4);
		}
		emit_pop_r(HW_EDI);
		emit_pop_r(HW_ESI);
		return;
	}
	if (is_char_scalar(t)) {
		emit_mov_mr(addr, hw_reg, 1);
	}
	else if (is_short_scalar(t)) {
		emit_mov_mr(addr, hw_reg, 2);
	}
	else {
		emit_mov_mr(addr, hw_reg, 4);
	}
}

static void emit_double_load_xmm0(int tmp_offset) {
	emit_movsd_xm(0, mem_ebp(-tmp_offset));
}

static void emit_double_store_xmm0(int tmp_offset) {
	emit_movsd_mx(mem_ebp(-tmp_offset), 0);
}

static void reset_register_pool(void) {
	for (int i = 0; i < MAX_VREGS; i++) {
		vregs[i].active = 0;
		vregs[i].hw_reg = -1;
		vregs[i].spill_offset = 0;
	}
	for (int i = 0; i < 3; i++) {
		hw_owner[i] = -1;
		reg_map[i] = 0;
	}
}

static HwReg spill_hw_reg(int hw) {
	int owner = hw_owner[hw];
	if (owner >= 0 && vregs[owner].active && vregs[owner].hw_reg == hw) {
		spill_stack_offset += 4;
		if (spill_stack_offset - spill_base_offset > MAX_SPILLS) {
			fprintf(stderr, "Backend Error: Register spill area exhausted.\n");
			exit(1);
		}
		vregs[owner].hw_reg = -1;
		vregs[owner].spill_offset = spill_stack_offset;
		emit_comment("--- REGISTER SPILL OUT TRIGGERED ---");
		emit_mov_mr(mem_ebp(-spill_stack_offset), (HwReg)hw, 4);
	}
	hw_owner[hw] = -1;
	reg_map[hw] = 0;
	return (HwReg)hw;
}
static HwReg alloc_hw_reg(void) {
	for (int i = 0; i < 3; i++) {
		if (hw_owner[i] == -1 && reg_map[i] == 0) {
			return (HwReg)i;
		}
	}
	for (int i = 2; i >= 0; i--) {
		if (reg_map[i] != 2) {
			return spill_hw_reg(i);
		}
	}
	return spill_hw_reg(2);
}
int allocate_register(void) {
	int v = -1;
	for (int i = 0; i < MAX_VREGS; i++) {
		if (!vregs[i].active) { v = i; break; }
	}
	if (v == -1) {
		fprintf(stderr, "Backend Error: Virtual register pool exhausted.\n");
		exit(1);
	}
	HwReg hw = alloc_hw_reg();
	vregs[v].active = 1;
	vregs[v].hw_reg = (int)hw;
	vregs[v].spill_offset = 0;
	hw_owner[(int)hw] = v;
	reg_map[(int)hw] = 1;
	return v;
}
void free_register(int v) {
	if (v < 0 || v >= MAX_VREGS || !vregs[v].active) return;
	int hw = vregs[v].hw_reg;
	if (hw >= 0 && hw < 3 && hw_owner[hw] == v) {
		hw_owner[hw] = -1;
		reg_map[hw] = 0;
	}
	vregs[v].active = 0;
	vregs[v].hw_reg = -1;
	vregs[v].spill_offset = 0;
}
static void free_expr_result(ASTNode* expr) {
	if (!expr) return;
	if (is_double_scalar(expr->type)) return;
	if (expr->int_val >= 0 && expr->int_val < MAX_VREGS) {
		free_register(expr->int_val);
		expr->int_val = -1;
	}
}
HwReg ensure_register_loaded(int v) {
	if (v < 0 || v >= MAX_VREGS || !vregs[v].active) return HW_EAX;
	if (vregs[v].hw_reg >= 0 && vregs[v].hw_reg < 3) {
		return (HwReg)vregs[v].hw_reg;
	}
	HwReg hw = alloc_hw_reg();
	emit_comment("--- REGISTER UN-SPILL RECOVERY ---");
	emit_mov_rm(hw, mem_ebp(-vregs[v].spill_offset), 4);
	vregs[v].hw_reg = (int)hw;
	vregs[v].spill_offset = 0;
	hw_owner[(int)hw] = v;
	reg_map[(int)hw] = 1;
	return hw;
}

static int label_id = 0;
int gen_label(void) { return label_id++; }

static void emit_int_to_double(int dst_xmm, HwReg src, int is_unsigned) {
	emit_cvtsi2sd(dst_xmm, src);
	if (is_unsigned) {
		int lbl_const = gen_label();
		int lbl_done = gen_label();
		char lbl_name[64];
		snprintf(lbl_name, sizeof(lbl_name), "u32_f64_%d", lbl_const);
		emit_inline_real8("u32_f64", lbl_const, 4294967296.0);
		emit_cmp_ri(src, 0);
		emit_jcc(CC_GE, lbl_done);
		emit_addsd_xm(dst_xmm, mem_sym(lbl_name, 0));
		emit_label(lbl_done);
	}
}

static void emit_int_to_float(int dst_xmm, HwReg src, int is_unsigned) {
	if (is_unsigned) {
		emit_int_to_double(dst_xmm, src, 1);
		emit_cvtsd2ss(dst_xmm, dst_xmm);
	}
	else {
		emit_cvtsi2ss(dst_xmm, src);
	}
}

static void emit_double_to_int(HwReg dst, int src_xmm, int is_unsigned) {
	if (!is_unsigned) {
		emit_cvttsd2si(dst, src_xmm);
		return;
	}
	int lbl_const = gen_label();
	int lbl_big = gen_label();
	int lbl_done = gen_label();
	char lbl_name[64];
	snprintf(lbl_name, sizeof(lbl_name), "f64_u31_%d", lbl_const);
	emit_inline_real8("f64_u31", lbl_const, 2147483648.0);
	emit_sub_ri(HW_ESP, 8);
	emit_movsd_mx(mem_reg(HW_ESP, 0), src_xmm);
	emit_movsd_xm(2, mem_reg(HW_ESP, 0));
	emit_add_ri(HW_ESP, 8);
	emit_movsd_xm(3, mem_sym(lbl_name, 0));
	emit_ucomisd(2, 3);
	emit_jcc(CC_AE, lbl_big);
	emit_cvttsd2si(dst, 2);
	emit_jmp(lbl_done);
	emit_label(lbl_big);
	emit_subsd_xm(2, mem_sym(lbl_name, 0));
	emit_cvttsd2si(dst, 2);
	emit_add_ri(dst, 1073741824);
	emit_add_ri(dst, 1073741824);
	emit_label(lbl_done);
}

static void emit_float_to_int(HwReg dst, int src_xmm, int is_unsigned) {
	if (is_unsigned) {
		emit_cvtss2sd(2, src_xmm);
		emit_double_to_int(dst, 2, 1);
	}
	else {
		emit_cvttss2si(dst, src_xmm);
	}
}

static void emit_fp_compare(int op, int is_double, HwReg hw_dst) {
	if (op == TOKEN_LESS || op == TOKEN_LESS_EQUAL) {
		if (is_double) emit_ucomisd(1, 0);
		else           emit_ucomiss(1, 0);
		emit_setcc(op == TOKEN_LESS ? CC_A : CC_AE, hw_dst);
		emit_movzx_rr(hw_dst, hw_dst, 1);
	}
	else if (op == TOKEN_GREATER || op == TOKEN_GREATER_EQUAL) {
		if (is_double) emit_ucomisd(0, 1);
		else           emit_ucomiss(0, 1);
		emit_setcc(op == TOKEN_GREATER ? CC_A : CC_AE, hw_dst);
		emit_movzx_rr(hw_dst, hw_dst, 1);
	}
	else {
		int prev_pin = reg_map[hw_dst];
		reg_map[hw_dst] = 2;
		int v_tmp = allocate_register();
		HwReg hw_tmp = ensure_register_loaded(v_tmp);
		reg_map[hw_dst] = prev_pin;
		if (is_double) emit_ucomisd(0, 1);
		else           emit_ucomiss(0, 1);
		if (op == TOKEN_EQUAL) {
			emit_setcc(CC_E, hw_dst);
			emit_setcc(CC_NP, hw_tmp);
			emit_and_rr(hw_dst, hw_tmp);
		}
		else {
			emit_setcc(CC_NE, hw_dst);
			emit_setcc(CC_P, hw_tmp);
			emit_or_rr(hw_dst, hw_tmp);
		}
		emit_movzx_rr(hw_dst, hw_dst, 1);
		free_register(v_tmp);
	}
}

static void emit_fp_is_nonzero(int is_double, HwReg hw_dst, int negate) {
	if (is_double) emit_xorpd_xx(1, 1);
	else           emit_xorps_xx(1, 1);
	emit_fp_compare(negate ? TOKEN_EQUAL : TOKEN_NOT_EQUAL, is_double, hw_dst);
}

static void emit_fp_branch_zero(int is_double, int target_lbl, int jump_if_zero) {
	if (is_double) {
		emit_xorpd_xx(1, 1);
		emit_ucomisd(0, 1);
	}
	else {
		emit_xorps_xx(1, 1);
		emit_ucomiss(0, 1);
	}
	if (jump_if_zero) {
		int l_nonzero = gen_label();
		emit_jcc(CC_P, l_nonzero);
		emit_jcc(CC_E, target_lbl);
		emit_label(l_nonzero);
	}
	else {
		emit_jcc(CC_P, target_lbl);
		emit_jcc(CC_NE, target_lbl);
	}
}
typedef struct { int cond_lbl; int end_lbl; } LoopFrame;
static LoopFrame loop_stack[32];
static int loop_stack_top = 0;

#define MAX_GOTO_LABELS 256
typedef struct {
	char name[64];
	int asm_label_id;
	int is_defined;
} GotoLabel;

static GotoLabel goto_labels[MAX_GOTO_LABELS];
static int goto_label_count = 0;

static void reset_goto_labels(void) {
	goto_label_count = 0;
}

static int get_or_create_goto_label(const char* name) {
	for (int i = 0; i < goto_label_count; i++) {
		if (strcmp(goto_labels[i].name, name) == 0) {
			return i;
		}
	}
	if (goto_label_count >= MAX_GOTO_LABELS) {
		fprintf(stderr, "Backend Error: Too many goto labels in function (max %d).\n", MAX_GOTO_LABELS);
		exit(1);
	}
	int idx = goto_label_count++;
	strncpy(goto_labels[idx].name, name, sizeof(goto_labels[idx].name) - 1);
	goto_labels[idx].name[sizeof(goto_labels[idx].name) - 1] = '\0';
	goto_labels[idx].asm_label_id = gen_label();
	goto_labels[idx].is_defined = 0;
	return idx;
}

void reset_codegen_state(void) {
	literal_pool_count = 0;
	label_id = 0;
	reset_goto_labels();
}

static int get_array_element_size(DataType type) {
	if (type.kind == TYPE_POINTER || type.base_type != NULL) {
		return 4;
	}
	DataType elem_type = type;
	elem_type.is_array = 0;
	elem_type.dim_count = 0;
	return get_type_size(elem_type);
}
static int get_array_outer_stride(DataType type) {
	if (type.is_array && type.dim_count > 1) {
		DataType sub = type;
		for (int d = 0; d < sub.dim_count - 1; d++) {
			sub.dimensions[d] = sub.dimensions[d + 1];
		}
		sub.dim_count--;
		return get_type_size(sub);
	}
	return get_array_element_size(type);
}
void compile_array_offset(ASTNode* node, int* dim, Symbol* sym, int* v_out) {
	if (node->left->kind == AST_ARRAY_ACCESS) {
		compile_array_offset(node->left, dim, sym, v_out);
		(*dim)++;
		int v_mul = allocate_register();
		HwReg hw_mul = ensure_register_loaded(v_mul);
		emit_mov_ri(hw_mul, sym->type.dimensions[*dim]);
		reg_map[hw_mul] = 2;
		HwReg hw_out = ensure_register_loaded(*v_out);
		reg_map[hw_mul] = 1;
		emit_imul_rr(hw_out, hw_mul);
		free_register(v_mul);
		emit_code(node->right);
		hw_out = ensure_register_loaded(*v_out);
		reg_map[hw_out] = 2;
		HwReg hw_next = ensure_register_loaded(node->right->int_val);
		reg_map[hw_out] = 1;
		emit_add_rr(hw_out, hw_next);
		free_register(node->right->int_val);
	}
	else {
		*dim = 0;
		emit_code(node->right);
		*v_out = node->right->int_val;
	}
}
static int get_pointer_stride(DataType type);
static int emit_subscript_address(ASTNode* node, DataType* out_elem_type) {
	ASTNode* base = node;
	while (base->left && base->left->kind == AST_ARRAY_ACCESS) {
		base = base->left;
	}
	if (base->left && base->left->kind == AST_IDENT) {
		Symbol* sym = resolve_ident_symbol(base->left);
		if (sym && sym->type.is_array) {
			int dim = 0, v_off = -1;
			compile_array_offset(node, &dim, sym, &v_off);
			HwReg hw_off = ensure_register_loaded(v_off);
			for (int rem_d = dim + 1; rem_d < sym->type.dim_count; rem_d++) {
				emit_imul_ri(hw_off, sym->type.dimensions[rem_d]);
			}
			int elem_size = get_array_element_size(sym->type);
			if (elem_size == 4) {
				emit_shl_ri(hw_off, 2);
			}
			else if (elem_size != 1) {
				emit_imul_ri(hw_off, elem_size);
			}
			int v_ad = allocate_register();
			HwReg hw_ad = ensure_register_loaded(v_ad);
			reg_map[hw_ad] = 2;
			hw_off = ensure_register_loaded(v_off);
			reg_map[hw_ad] = 1;
			emit_lea_rm(hw_ad, symbol_mem_addr(sym, 0));
			emit_add_rr(hw_ad, hw_off);
			free_register(v_off);
			if (out_elem_type) {
				*out_elem_type = sym->type;
				if (sym->type.dim_count > dim + 1) {
					int rem = sym->type.dim_count - (dim + 1);
					for (int d = 0; d < rem; d++) {
						out_elem_type->dimensions[d] = sym->type.dimensions[dim + 1 + d];
					}
					out_elem_type->dim_count = rem;
					out_elem_type->is_array = 1;
				}
				else {
					out_elem_type->is_array = 0;
					out_elem_type->dim_count = 0;
				}
			}
			return v_ad;
		}
	}
	emit_code(node->left);
	int v_base = node->left->int_val;
	emit_code(node->right);
	int v_idx = node->right->int_val;
	HwReg hw_base = ensure_register_loaded(v_base);
	reg_map[hw_base] = 2;
	HwReg hw_idx = ensure_register_loaded(v_idx);
	reg_map[hw_base] = 1;
	int stride = get_pointer_stride(node->left->type);
	if (stride == 4) {
		emit_shl_ri(hw_idx, 2);
	}
	else if (stride > 1) {
		emit_imul_ri(hw_idx, stride);
	}
	emit_add_rr(hw_base, hw_idx);
	free_register(v_idx);
	if (out_elem_type) {
		if (node->left->type.kind == TYPE_POINTER && node->left->type.base_type != NULL) {
			*out_elem_type = *(node->left->type.base_type);
		}
		else if (node->left->type.is_array) {
			*out_elem_type = node->left->type;
			if (out_elem_type->dim_count > 1) {
				for (int d = 0; d < out_elem_type->dim_count - 1; d++) {
					out_elem_type->dimensions[d] = out_elem_type->dimensions[d + 1];
				}
				out_elem_type->dim_count--;
			}
			else {
				out_elem_type->is_array = 0;
				out_elem_type->dim_count = 0;
			}
		}
		else {
			*out_elem_type = node->type;
		}
	}
	return v_base;
}
static int get_pointer_stride(DataType type) {
	if (type.kind == TYPE_POINTER && type.base_type != NULL) {
		return get_type_size(*(type.base_type));
	}
	if (type.is_array) {
		return get_array_outer_stride(type);
	}
	return 1;
}
static int emit_dot_base_address(ASTNode* member_node, int* out_total_offset, DataType* out_type);
static int emit_lvalue_address(ASTNode* target, DataType* out_type, const char* op_desc) {
	int v_addr = -1;
	DataType val_type = target->type;
	if (target->kind == AST_IDENT) {
		Symbol* sym = resolve_ident_symbol(target);
		if (!sym) { fprintf(stderr, "Semantic Error: '%s' undefined.\n", target->name); exit(1); }
		if (sym->is_register) { fprintf(stderr, "Semantic Error: Address of register '%s'.\n", sym->name); exit(1); }
		val_type = sym->type;
		v_addr = allocate_register();
		HwReg hw_addr = ensure_register_loaded(v_addr);
		emit_lea_rm(hw_addr, symbol_mem_addr(sym, 0));
	}
	else if (target->kind == AST_ARRAY_ACCESS) {
		v_addr = emit_subscript_address(target, &val_type);
	}
	else if (target->kind == AST_MEMBER_ACCESS) {
		int calc_off = 0;
		if (target->op == TOKEN_ARROW) {
			resolve_member_offset(target, &calc_off, &val_type);
			emit_code(target->left);
			v_addr = target->left->int_val;
			HwReg hw_ptr = ensure_register_loaded(v_addr);
			emit_lea_rm(hw_ptr, mem_reg(hw_ptr, calc_off));
		}
		else {
			int v_arr_base = emit_dot_base_address(target, &calc_off, &val_type);
			if (v_arr_base != -1) {
				v_addr = v_arr_base;
				HwReg hw_addr = ensure_register_loaded(v_addr);
				if (calc_off != 0) {
					emit_add_ri(hw_addr, calc_off);
				}
			}
			else {
				resolve_member_offset(target, &calc_off, &val_type);
				ASTNode* root_id = target;
				while (root_id && root_id->kind == AST_MEMBER_ACCESS) root_id = root_id->left;
				Symbol* s_sym = (root_id && root_id->kind == AST_IDENT) ? resolve_ident_symbol(root_id) : NULL;
				v_addr = allocate_register();
				HwReg hw_addr = ensure_register_loaded(v_addr);
				if (s_sym && s_sym->is_global_var)
					emit_lea_rm(hw_addr, mem_sym(s_sym->asm_label, calc_off - s_sym->offset));
				else
					emit_lea_rm(hw_addr, mem_ebp(calc_off));
			}
		}
	}
	else if (target->kind == AST_UNOP && target->op == TOKEN_STAR) {
		ASTNode* addr_node = target->left;
		if (addr_node && addr_node->kind == AST_UNOP && addr_node->op == TOKEN_TYPEDEF) {
			addr_node = addr_node->left;
		}
		emit_code(addr_node);
		v_addr = addr_node->int_val;
		if (target->left->type.kind == TYPE_POINTER && target->left->type.base_type != NULL) {
			val_type = *(target->left->type.base_type);
		}
	}
	else {
		fprintf(stderr, "Semantic Error: Lvalue required for %s.\n", op_desc);
		exit(1);
	}
	if (out_type) *out_type = val_type;
	return v_addr;
}
static void emit_inc_dec(ASTNode* node, int is_inc, int is_postfix) {
	DataType val_type;
	int v_addr = emit_lvalue_address(node->left, &val_type, "++/--");
	if (is_double_scalar(val_type)) {
		HwReg hw_addr = ensure_register_loaded(v_addr);
		int old_tmp = allocate_double_temp();
		int new_tmp = allocate_double_temp();
		int lbl = gen_label();
		char lbl_name[64];
		snprintf(lbl_name, sizeof(lbl_name), "inc_dbl_one_%d", lbl);
		emit_inline_real8("inc_dbl_one", lbl, 1.0);
		emit_movsd_xm(0, mem_reg(hw_addr, 0));
		if (is_postfix) {
			emit_double_store_xmm0(old_tmp);
		}
		if (is_inc) emit_addsd_xm(0, mem_sym(lbl_name, 0));
		else        emit_subsd_xm(0, mem_sym(lbl_name, 0));
		emit_movsd_mx(mem_reg(hw_addr, 0), 0);
		if (!is_postfix) {
			emit_double_store_xmm0(new_tmp);
		}
		free_register(v_addr);
		node->int_val = is_postfix ? old_tmp : new_tmp;
		node->type = val_type;
		return;
	}
	int v_val = allocate_register();
	HwReg hw_val = ensure_register_loaded(v_val);
	reg_map[hw_val] = 2;
	HwReg hw_addr = ensure_register_loaded(v_addr);
	reg_map[hw_val] = 1;
	emit_scalar_load_mem(hw_val, val_type, mem_reg(hw_addr, 0));
	int v_ret = is_postfix ? allocate_register() : v_val;
	if (is_postfix) {
		HwReg hw_ret = ensure_register_loaded(v_ret);
		reg_map[hw_ret] = 2;
		hw_val = ensure_register_loaded(v_val);
		reg_map[hw_ret] = 1;
		emit_mov_rr(hw_ret, hw_val);
	}
	int stride = 1;
	if (val_type.kind == TYPE_POINTER || val_type.base_type != NULL) {
		stride = get_pointer_stride(val_type);
	}
	hw_val = ensure_register_loaded(v_val);
	if (val_type.kind == TYPE_FLOAT && val_type.base_type == NULL) {
		int lbl = gen_label();
		char lbl_name[64];
		snprintf(lbl_name, sizeof(lbl_name), "inc_one_%d", lbl);
		emit_inline_real4("inc_one", lbl, 1.0);
		emit_movd_xr(0, hw_val);
		if (is_inc) emit_addss_xm(0, mem_sym(lbl_name, 0));
		else        emit_subss_xm(0, mem_sym(lbl_name, 0));
		emit_movd_rx(hw_val, 0);
	}
	else {
		if (is_inc) emit_add_ri(hw_val, stride);
		else        emit_sub_ri(hw_val, stride);
	}
	reg_map[hw_val] = 2;
	hw_addr = ensure_register_loaded(v_addr);
	reg_map[hw_val] = 1;
	emit_scalar_store_mem(hw_val, val_type, mem_reg(hw_addr, 0));
	if (!is_postfix && val_type.bit_width > 0) {
		emit_bitfield_normalize(hw_val, val_type);
	}
	free_register(v_addr);
	if (is_postfix) free_register(v_val);
	node->int_val = v_ret;
	node->type = val_type;
	node->type.bit_width = 0;
	node->type.bit_offset = 0;
}
static int emit_dot_base_address(ASTNode* member_node, int* out_total_offset, DataType* out_type) {
	ASTNode* root = member_node;
	while (root && root->kind == AST_MEMBER_ACCESS && root->op == TOKEN_PERIOD) {
		root = root->left;
	}
	if (root && root->kind != AST_IDENT) {
		int v_base = -1;
		if (root->kind == AST_ARRAY_ACCESS ||
			(root->kind == AST_MEMBER_ACCESS && root->op == TOKEN_ARROW)) {
			ASTNode* addr_node = create_node(AST_UNOP);
			addr_node->op = TOKEN_AMP;
			addr_node->left = root;
			emit_code(addr_node);
			v_base = addr_node->int_val;
			free(addr_node);
		}
		else {
			emit_code(root);
			v_base = root->int_val;
		}
		int inner_offset = 0;
		DataType cur_type = root->type;
		ASTNode* chain[32];
		int depth = 0;
		for (ASTNode* cur = member_node; cur != root && depth < 32; cur = cur->left) {
			chain[depth++] = cur;
		}
		for (int i = depth - 1; i >= 0; i--) {
			struct StructEnv* env = lookup_struct(cur_type.struct_name);
			if (!env) {
				fprintf(stderr, "Semantic Error: Structure '%s' undefined.\n", cur_type.struct_name);
				exit(1);
			}
			Member* m = env->members;
			while (m && strcmp(m->name, chain[i]->name) != 0) m = m->next;
			if (!m) {
				fprintf(stderr, "Semantic Error: Member '%s' not found.\n", chain[i]->name);
				exit(1);
			}
			inner_offset += m->offset;
			cur_type = m->type;
		}
		*out_total_offset = inner_offset;
		*out_type = cur_type;
		return v_base;
	}
	return -1;
}
static void reclaim_unused_double_temps(void) {
	if (hw_owner[0] == -1 && hw_owner[1] == -1 && hw_owner[2] == -1) {
		spill_stack_offset = spill_base_offset;
	}
}
static void emit_cond_branch(ASTNode* cond_expr, int target_lbl, int jump_if_zero) {
	emit_code(cond_expr);
	if (is_double_scalar(cond_expr->type)) {
		emit_double_load_xmm0(cond_expr->int_val);
		emit_fp_branch_zero(1, target_lbl, jump_if_zero);
	}
	else if (is_float_scalar(cond_expr->type)) {
		HwReg hw_cond = ensure_register_loaded(cond_expr->int_val);
		emit_movd_xr(0, hw_cond);
		free_register(cond_expr->int_val);
		emit_fp_branch_zero(0, target_lbl, jump_if_zero);
	}
	else {
		HwReg hw_cond = ensure_register_loaded(cond_expr->int_val);
		emit_cmp_ri(hw_cond, 0);
		emit_jcc(jump_if_zero ? CC_E : CC_NE, target_lbl);
		free_register(cond_expr->int_val);
	}
}
static void collect_switch_cases(ASTNode* node, HwReg hw_cond, int* l_default) {
	ASTNode* cur = node;
	while (cur) {
		if (cur->kind == AST_CASE) {
			cur->op = gen_label();
			emit_cmp_ri(hw_cond, cur->int_val);
			emit_jcc(CC_E, cur->op);
		}
		else if (cur->kind == AST_DEFAULT) {
			cur->op = gen_label();
			*l_default = cur->op;
		}
		else if (cur->kind == AST_SWITCH) {
			/* Nested switch manages its own case/default labels. */
		}
		else if (cur->kind == AST_BLOCK || cur->kind == AST_WHILE ||
				 cur->kind == AST_DO_WHILE || cur->kind == AST_FOR) {
			collect_switch_cases(cur->body, hw_cond, l_default);
		}
		else if (cur->kind == AST_IF) {
			collect_switch_cases(cur->body, hw_cond, l_default);
			if (cur->else_body) {
				collect_switch_cases(cur->else_body, hw_cond, l_default);
			}
		}
		else if (cur->kind == AST_LABEL) {
			if (cur->left) {
				collect_switch_cases(cur->left, hw_cond, l_default);
			}
		}
		cur = cur->next;
	}
}

void emit_code(ASTNode* node) {
	if (!node) return;
	switch (node->kind) {
	case AST_COMMA: {
		emit_code(node->left);
		free_expr_result(node->left);
		emit_code(node->right);
		node->int_val = node->right->int_val;
		node->type = node->right->type;
		break;
	}
	case AST_TERNARY: {
		int l_false = gen_label();
		int l_end = gen_label();
		emit_cond_branch(node->cond, l_false, 1);
		if (is_double_scalar(node->type)) {
			int out_tmp = allocate_double_temp();
			emit_code(node->left);
			emit_double_load_xmm0(node->left->int_val);
			emit_double_store_xmm0(out_tmp);
			emit_jmp(l_end);
			emit_label(l_false);
			emit_code(node->right);
			emit_double_load_xmm0(node->right->int_val);
			emit_double_store_xmm0(out_tmp);
			emit_label(l_end);
			node->int_val = out_tmp;
		}
		else {
			int v_out = allocate_register();
			emit_code(node->left);
			HwReg hw_out = ensure_register_loaded(v_out);
			reg_map[hw_out] = 2;
			HwReg hw_true = ensure_register_loaded(node->left->int_val);
			reg_map[hw_out] = 1;
			if (hw_true != hw_out) {
				emit_mov_rr(hw_out, hw_true);
			}
			free_register(node->left->int_val);
			emit_jmp(l_end);
			emit_label(l_false);
			emit_code(node->right);
			hw_out = ensure_register_loaded(v_out);
			reg_map[hw_out] = 2;
			HwReg hw_false = ensure_register_loaded(node->right->int_val);
			reg_map[hw_out] = 1;
			if (hw_false != hw_out) {
				emit_mov_rr(hw_out, hw_false);
			}
			free_register(node->right->int_val);
			emit_label(l_end);
			node->int_val = v_out;
		}
		break;
	}
	case AST_POST_INC:
	case AST_POST_DEC: {
		emit_inc_dec(node, node->kind == AST_POST_INC, 1);
		break;
	}
	case AST_STRUCT_DECL:
	case AST_UNION_DECL:
	case AST_VAR_DECL:
		break;

	case AST_FUNC_DECL: {
		reset_register_pool();
		reset_goto_labels();
		spill_base_offset = node->int_val;
		spill_stack_offset = node->int_val;
		current_func_cleanup_bytes = node->param_bytes;
		current_func_ret_type = node->type;
		if (current_func_ret_type.kind == TYPE_FUNC && current_func_ret_type.base_type) {
			current_func_ret_type = *(current_func_ret_type.base_type);
		}
		int func_exit_lbl = gen_label();
		node->op = func_exit_lbl;
		Symbol* fn = lookup_symbol(node->name);
		int total_frame = node->int_val + MAX_SPILLS;
		int probe_lbl = (total_frame >= 4096) ? gen_label() : -1;
		int done_lbl = (total_frame >= 4096) ? gen_label() : -1;
		int dbg_fn_idx = emit_debug_func_begin(node->name, node->src_file, node->src_line);
		emit_begin_func(node->name, (fn && fn->is_static), total_frame, probe_lbl, done_lbl);
		emit_code(node->body);
		for (int i = 0; i < goto_label_count; i++) {
			if (!goto_labels[i].is_defined) {
				fprintf(stderr, "Semantic Error: Label '%s' used in goto but not defined in function '%s'.\n",
					goto_labels[i].name, node->name);
				exit(1);
			}
		}
		if (dbg_fn_idx >= 0) {
			Symbol* s = sym_table;
			while (s) {
				if (s->is_local && s->name[0] != '\0') {
					char tbuf[32];
					format_debug_type(s->type, tbuf, sizeof(tbuf));
					int sz = get_type_size(s->type);
					emit_debug_local(dbg_fn_idx, s->name, tbuf, s->offset, sz > 0 ? sz : 4);
				}
				s = s->next;
			}
		}
		emit_end_func(node->name, current_func_cleanup_bytes);
		emit_debug_func_end(dbg_fn_idx);
		current_func_cleanup_bytes = 0;
		break;
	}

	case AST_IDENT: {
		Symbol* sym = resolve_ident_symbol(node);
		if (!sym) { fprintf(stderr, "Semantic Error: '%s' unresolved.\n", node->name); exit(1); }
		node->type = sym->type;
		if (sym->type.kind == TYPE_FUNC) {
			int v = allocate_register();
			HwReg hw = ensure_register_loaded(v);
			emit_mov_sym_addr(hw, sym->name);
			node->type = make_pointer_to(sym->type);
			node->int_val = v;
			break;
		}
		if (sym->type.is_array) {
			int v = allocate_register();
			HwReg hw = ensure_register_loaded(v);
			emit_lea_rm(hw, symbol_mem_addr(sym, 0));
			DataType elem = sym->type;
			elem.is_array = 0;
			elem.dim_count = 0;
			node->type = make_pointer_to(elem);
			node->int_val = v;
			break;
		}
		if (is_struct_or_union_val(sym->type)) {
			int v = allocate_register();
			HwReg hw = ensure_register_loaded(v);
			emit_lea_rm(hw, symbol_mem_addr(sym, 0));
			node->type = sym->type;
			node->int_val = v;
			break;
		}
		MemAddr addr = symbol_mem_addr(sym, 0);
		if (is_double_scalar(sym->type)) {
			int tmp = allocate_double_temp();
			emit_movsd_xm(0, addr);
			emit_double_store_xmm0(tmp);
			node->int_val = tmp;
		}
		else {
			int v = allocate_register();
			HwReg hw = ensure_register_loaded(v);
			emit_scalar_load_mem(hw, sym->type, addr);
			node->int_val = v;
		}
		break;
	}
	case AST_LITERAL: {
		if (node->type.kind == TYPE_DOUBLE) {
			int lbl = gen_label();
			add_buffered_double(lbl, node->float_val);
			int tmp = allocate_double_temp();
			char lbl_name[64];
			snprintf(lbl_name, sizeof(lbl_name), "dbl_lbl_%d", lbl);
			emit_movsd_xm(0, mem_sym(lbl_name, 0));
			emit_double_store_xmm0(tmp);
			node->int_val = tmp;
		}
		else {
			int v = allocate_register();
			HwReg hw = ensure_register_loaded(v);
			if (node->type.kind == TYPE_INT) {
				emit_mov_ri(hw, node->int_val);
			}
			else if (node->type.kind == TYPE_FLOAT) {
				int lbl = gen_label();
				add_buffered_float(lbl, node->float_val);
				char lbl_name[64];
				snprintf(lbl_name, sizeof(lbl_name), "flt_lbl_%d", lbl);
				emit_mov_rm(hw, mem_sym(lbl_name, 0), 4);
			}
			else if (node->type.kind == TYPE_POINTER) {
				int lbl = gen_label();
				add_buffered_string(lbl, node->name, node->int_val);
				char lbl_name[64];
				snprintf(lbl_name, sizeof(lbl_name), "str_lbl_%d", lbl);
				emit_lea_sym_direct(hw, lbl_name);
			}
			node->int_val = v;
		}
		break;
	}
	case AST_BINOP: {
		if (node->op == TOKEN_LOGAND || node->op == TOKEN_LOGOR) {
			int shortcut_label = gen_label();
			int end_label = gen_label();
			int jump_if_zero = (node->op == TOKEN_LOGAND) ? 1 : 0;
			emit_cond_branch(node->left, shortcut_label, jump_if_zero);
			int v_out = allocate_register();
			emit_code(node->right);
			if (is_double_scalar(node->right->type)) {
				HwReg hw_out = ensure_register_loaded(v_out);
				emit_double_load_xmm0(node->right->int_val);
				emit_fp_is_nonzero(1, hw_out, 0);
			}
			else if (is_float_scalar(node->right->type)) {
				HwReg hw_r = ensure_register_loaded(node->right->int_val);
				emit_movd_xr(0, hw_r);
				free_register(node->right->int_val);
				HwReg hw_out = ensure_register_loaded(v_out);
				emit_fp_is_nonzero(0, hw_out, 0);
			}
			else {
				HwReg hw_out = ensure_register_loaded(v_out);
				reg_map[hw_out] = 2;
				HwReg hw_r = ensure_register_loaded(node->right->int_val);
				reg_map[hw_out] = 1;
				emit_cmp_ri(hw_r, 0);
				emit_setcc(CC_NE, hw_out);
				emit_movzx_rr(hw_out, hw_out, 1);
				free_register(node->right->int_val);
			}
			HwReg hw_out_end = ensure_register_loaded(v_out);
			emit_jmp(end_label);
			emit_label(shortcut_label);
			emit_mov_ri(hw_out_end, (node->op == TOKEN_LOGAND) ? 0 : 1);
			emit_label(end_label);
			node->int_val = v_out;
			node->type.kind = TYPE_INT;
			node->type.is_unsigned = 0;
			break;
		}
		int is_double = (is_double_scalar(node->left->type) || is_double_scalar(node->right->type) || is_double_scalar(node->type));
		if (is_double) {
			emit_code(node->left);
			int off_l = node->left->int_val;
			emit_code(node->right);
			int off_r = node->right->int_val;
			emit_double_load_xmm0(off_l);
			emit_movsd_xm(1, mem_ebp(-off_r));
			if (node->op == TOKEN_LESS || node->op == TOKEN_GREATER ||
				node->op == TOKEN_LESS_EQUAL || node->op == TOKEN_GREATER_EQUAL ||
				node->op == TOKEN_EQUAL || node->op == TOKEN_NOT_EQUAL) {
				int v = allocate_register();
				HwReg hw = ensure_register_loaded(v);
				emit_fp_compare(node->op, 1, hw);
				node->int_val = v;
				node->type.kind = TYPE_INT;
				node->type.is_unsigned = 0;
			}
			else {
				if (node->op == TOKEN_PLUS)       emit_addsd_xx(0, 1);
				else if (node->op == TOKEN_MINUS) emit_subsd_xx(0, 1);
				else if (node->op == TOKEN_STAR)  emit_mulsd_xx(0, 1);
				else if (node->op == TOKEN_SLASH) emit_divsd_xx(0, 1);
				int out_tmp = allocate_double_temp();
				emit_double_store_xmm0(out_tmp);
				node->int_val = out_tmp;
				node->type.kind = TYPE_DOUBLE;
			}
			break;
		}
		int is_float = (is_float_scalar(node->left->type) || is_float_scalar(node->right->type) || is_float_scalar(node->type));
		emit_code(node->left);
		int vl = node->left->int_val;
		emit_code(node->right);
		int vr = node->right->int_val;
		HwReg rl = ensure_register_loaded(vl);
		reg_map[rl] = 2;
		HwReg rr = ensure_register_loaded(vr);
		reg_map[rl] = 1;
		if (!is_float) {
			int left_is_ptr = (node->left->type.kind == TYPE_POINTER || node->left->type.base_type != NULL || node->left->type.is_array);
			int right_is_ptr = (node->right->type.kind == TYPE_POINTER || node->right->type.base_type != NULL || node->right->type.is_array);
			int is_unsigned = (node->type.is_unsigned || node->left->type.is_unsigned || node->right->type.is_unsigned ||
				left_is_ptr || right_is_ptr);
			if (node->op == TOKEN_PLUS) {
				if (left_is_ptr && !right_is_ptr) {
					int stride = get_pointer_stride(node->left->type);
					if (stride == 4) emit_shl_ri(rr, 2);
					else if (stride > 1) emit_imul_ri(rr, stride);
					emit_add_rr(rl, rr);
				}
				else if (!left_is_ptr && right_is_ptr) {
					int stride = get_pointer_stride(node->right->type);
					if (stride == 4) emit_shl_ri(rl, 2);
					else if (stride > 1) emit_imul_ri(rl, stride);
					emit_add_rr(rl, rr);
				}
				else {
					emit_add_rr(rl, rr);
				}
			}
			else if (node->op == TOKEN_MINUS) {
				if (left_is_ptr && !right_is_ptr) {
					int stride = get_pointer_stride(node->left->type);
					if (stride == 4) emit_shl_ri(rr, 2);
					else if (stride > 1) emit_imul_ri(rr, stride);
					emit_sub_rr(rl, rr);
				}
				else if (left_is_ptr && right_is_ptr) {
					emit_sub_rr(rl, rr);
					int stride = get_pointer_stride(node->left->type);
					if (stride == 4) {
						emit_sar_ri(rl, 2);
					}
					else if (stride > 1) {
						int ext_eax = (hw_owner[0] != -1 && rl != HW_EAX && rr != HW_EAX);
						int ext_edx = (hw_owner[2] != -1 && rl != HW_EDX && rr != HW_EDX);
						if (ext_eax) emit_push_r(HW_EAX);
						if (ext_edx) emit_push_r(HW_EDX);
						if (rl != HW_EAX) emit_mov_rr(HW_EAX, rl);
						emit_cdq();
						emit_mov_ri(HW_ECX, stride);
						emit_idiv_r(HW_ECX);
						if (rl != HW_EAX) emit_mov_rr(rl, HW_EAX);
						if (ext_edx) emit_pop_r(HW_EDX);
						if (ext_eax) emit_pop_r(HW_EAX);
					}
				}
				else {
					emit_sub_rr(rl, rr);
				}
			}
			else if (node->op == TOKEN_STAR) {
				emit_imul_rr(rl, rr);
			}
			else if (node->op == TOKEN_AMP) {
				emit_and_rr(rl, rr);
			}
			else if (node->op == TOKEN_BITOR) {
				emit_or_rr(rl, rr);
			}
			else if (node->op == TOKEN_BITXOR) {
				emit_xor_rr(rl, rr);
			}
			else if (node->op == TOKEN_LSHIFT || node->op == TOKEN_RSHIFT) {
				int is_lshift = (node->op == TOKEN_LSHIFT);
				int is_logical_rshift = (!is_lshift && node->left->type.is_unsigned);
				int save_ecx = (hw_owner[1] != -1 && rl != HW_ECX && rr != HW_ECX);
				if (save_ecx) emit_push_r(HW_ECX);
				if (rl == HW_ECX) {
					HwReg tmp_reg = (rr == HW_EAX) ? HW_EDX : HW_EAX;
					emit_push_r(tmp_reg);
					emit_mov_rr(tmp_reg, HW_ECX);
					emit_mov_rr(HW_ECX, rr);
					if (is_lshift) emit_shl_cl(tmp_reg);
					else if (is_logical_rshift) emit_shr_cl(tmp_reg);
					else emit_sar_cl(tmp_reg);
					emit_mov_rr(HW_ECX, tmp_reg);
					emit_pop_r(tmp_reg);
				}
				else {
					if (rr != HW_ECX) emit_mov_rr(HW_ECX, rr);
					if (is_lshift) emit_shl_cl(rl);
					else if (is_logical_rshift) emit_shr_cl(rl);
					else emit_sar_cl(rl);
				}
				if (save_ecx) emit_pop_r(HW_ECX);
			}
			else if (node->op == TOKEN_SLASH || node->op == TOKEN_PERCENT) {
				int save_eax = (hw_owner[0] != -1 && rl != HW_EAX);
				int save_edx = (hw_owner[2] != -1 && rl != HW_EDX);
				if (save_eax) emit_push_r(HW_EAX);
				if (save_edx) emit_push_r(HW_EDX);
				if (rl != HW_EAX) emit_mov_rr(HW_EAX, rl);
				if (is_unsigned) emit_xor_rr(HW_EDX, HW_EDX);
				else             emit_cdq();
				if (rr == HW_EAX) {
					MemAddr m = mem_reg(HW_ESP, save_edx ? 4 : 0);
					if (is_unsigned) emit_div_m(m);
					else             emit_idiv_m(m);
				}
				else if (rr == HW_EDX) {
					MemAddr m = mem_reg(HW_ESP, 0);
					if (is_unsigned) emit_div_m(m);
					else             emit_idiv_m(m);
				}
				else {
					if (is_unsigned) emit_div_r(rr);
					else             emit_idiv_r(rr);
				}
				if (node->op == TOKEN_SLASH) {
					if (rl != HW_EAX) emit_mov_rr(rl, HW_EAX);
				}
				else {
					if (rl != HW_EDX) emit_mov_rr(rl, HW_EDX);
				}
				if (save_edx) emit_pop_r(HW_EDX);
				if (save_eax) emit_pop_r(HW_EAX);
				free_register(vr);
				node->int_val = vl;
			}
			else if (node->op == TOKEN_LESS || node->op == TOKEN_GREATER ||
				node->op == TOKEN_LESS_EQUAL || node->op == TOKEN_GREATER_EQUAL ||
				node->op == TOKEN_EQUAL || node->op == TOKEN_NOT_EQUAL) {
				emit_cmp_rr(rl, rr);
				CondCode cc = CC_E;
				if (node->op == TOKEN_EQUAL)              cc = CC_E;
				else if (node->op == TOKEN_NOT_EQUAL)     cc = CC_NE;
				else if (node->op == TOKEN_LESS)          cc = is_unsigned ? CC_B : CC_L;
				else if (node->op == TOKEN_LESS_EQUAL)    cc = is_unsigned ? CC_BE : CC_LE;
				else if (node->op == TOKEN_GREATER)       cc = is_unsigned ? CC_A : CC_G;
				else if (node->op == TOKEN_GREATER_EQUAL) cc = is_unsigned ? CC_AE : CC_GE;
				emit_setcc(cc, rl);
				emit_movzx_rr(rl, rl, 1);
			}
			if (node->op != TOKEN_SLASH && node->op != TOKEN_PERCENT) {
				free_register(vr);
				node->int_val = vl;
			}
		}
		else {
			if (is_int_scalar(node->left->type)) {
				emit_int_to_float(0, rl, node->left->type.is_unsigned);
			}
			else {
				emit_movd_xr(0, rl);
			}
			if (is_int_scalar(node->right->type)) {
				emit_int_to_float(1, rr, node->right->type.is_unsigned);
			}
			else {
				emit_movd_xr(1, rr);
			}
			free_register(vr);
			if (node->op == TOKEN_LESS || node->op == TOKEN_GREATER ||
				node->op == TOKEN_LESS_EQUAL || node->op == TOKEN_GREATER_EQUAL ||
				node->op == TOKEN_EQUAL || node->op == TOKEN_NOT_EQUAL) {
				emit_fp_compare(node->op, 0, rl);
				node->int_val = vl;
				node->type.kind = TYPE_INT;
				node->type.is_unsigned = 0;
			}
			else {
				if (node->op == TOKEN_PLUS)       emit_addss_xx(0, 1);
				else if (node->op == TOKEN_MINUS) emit_subss_xx(0, 1);
				else if (node->op == TOKEN_STAR)  emit_mulss_xx(0, 1);
				else if (node->op == TOKEN_SLASH) emit_divss_xx(0, 1);
				emit_movd_rx(rl, 0);
				node->int_val = vl;
				node->type.kind = TYPE_FLOAT;
			}
		}
		break;
	}
	case AST_ARRAY_ACCESS: {
		DataType elem_type;
		int v_ad = emit_subscript_address(node, &elem_type);
		HwReg hw_ad = ensure_register_loaded(v_ad);
		if (elem_type.is_array) {
			DataType decayed = elem_type;
			if (decayed.dim_count > 1) {
				for (int d = 0; d < decayed.dim_count - 1; d++) {
					decayed.dimensions[d] = decayed.dimensions[d + 1];
				}
				decayed.dim_count--;
			}
			else {
				decayed.is_array = 0;
				decayed.dim_count = 0;
			}
			node->type = make_pointer_to(decayed);
			node->int_val = v_ad;
		}
		else if (is_struct_or_union_val(elem_type)) {
			node->type = elem_type;
			node->int_val = v_ad;
		}
		else if (is_double_scalar(elem_type)) {
			node->type = elem_type;
			int tmp = allocate_double_temp();
			emit_movsd_xm(0, mem_reg(hw_ad, 0));
			emit_double_store_xmm0(tmp);
			free_register(v_ad);
			node->int_val = tmp;
		}
		else {
			node->type = elem_type;
			emit_scalar_load_mem(hw_ad, elem_type, mem_reg(hw_ad, 0));
			node->int_val = v_ad;
		}
		break;
	}
	case AST_ASSIGN: {
		node->int_val = -1;
		if (is_struct_or_union_val(node->left->type)) {
			int copy_size = get_type_size(node->left->type);
			emit_code(node->right);
			int v_src = node->right->int_val;
			int v_dst = -1;
			if (node->left->kind == AST_IDENT) {
				Symbol* sym = resolve_ident_symbol(node->left);
				if (!sym) {
					fprintf(stderr, "Backend Error: Struct assignment target '%s' not found.\n", node->left->name);
					exit(1);
				}
				v_dst = allocate_register();
				HwReg hw_dst = ensure_register_loaded(v_dst);
				emit_lea_rm(hw_dst, symbol_mem_addr(sym, 0));
			}
			else if (node->left->kind == AST_UNOP && node->left->op == TOKEN_STAR) {
				ASTNode* addr_node = node->left->left;
				if (addr_node && addr_node->kind == AST_UNOP && addr_node->op == TOKEN_TYPEDEF) {
					addr_node = addr_node->left;
				}
				emit_code(addr_node);
				v_dst = addr_node->int_val;
			}
			else if (node->left->kind == AST_MEMBER_ACCESS) {
				DataType target_type;
				int calculated_offset = 0;
				if (node->left->op == TOKEN_ARROW) {
					emit_code(node->left->left);
					v_dst = node->left->left->int_val;
					HwReg hw_ptr = ensure_register_loaded(v_dst);
					resolve_member_offset(node->left, &calculated_offset, &target_type);
					if (calculated_offset != 0) {
						emit_add_ri(hw_ptr, calculated_offset);
					}
				}
				else {
					int v_arr_base = emit_dot_base_address(node->left, &calculated_offset, &target_type);
					if (v_arr_base != -1) {
						v_dst = v_arr_base;
						HwReg hw_arr_base = ensure_register_loaded(v_dst);
						if (calculated_offset != 0) {
							emit_add_ri(hw_arr_base, calculated_offset);
						}
					}
					else {
						ASTNode* root_id = node->left;
						while (root_id && root_id->kind == AST_MEMBER_ACCESS) root_id = root_id->left;
						Symbol* struct_sym = (root_id && root_id->kind == AST_IDENT) ? resolve_ident_symbol(root_id) : NULL;
						resolve_member_offset(node->left, &calculated_offset, &target_type);
						v_dst = allocate_register();
						HwReg hw_dst = ensure_register_loaded(v_dst);
						if (struct_sym && struct_sym->is_global_var)
							emit_lea_rm(hw_dst, mem_sym(struct_sym->asm_label, calculated_offset - struct_sym->offset));
						else
							emit_lea_rm(hw_dst, mem_ebp(calculated_offset));
					}
				}
			}
			else if (node->left->kind == AST_ARRAY_ACCESS) {
				DataType elem_type;
				v_dst = emit_subscript_address(node->left, &elem_type);
			}
			else {
				fprintf(stderr, "Backend Error: Unsupported l-value in struct assignment.\n");
				exit(1);
			}
			HwReg hw_dst = ensure_register_loaded(v_dst);
			reg_map[hw_dst] = 2;
			HwReg hw_src = ensure_register_loaded(v_src);
			reg_map[hw_dst] = 1;
			emit_memcpy_regs(hw_dst, hw_src, copy_size);
			free_register(v_src);
			node->type = node->left->type;
			node->int_val = v_dst;
			break;
		}
		if (node->left->kind == AST_IDENT && node->right->kind == AST_UNOP && node->right->op == TOKEN_AMP &&
			node->right->left->kind == AST_IDENT) {
			Symbol* right_sym = resolve_ident_symbol(node->right->left);
			Symbol* left_sym = resolve_ident_symbol(node->left);
			if (!right_sym || !left_sym) {
				fprintf(stderr, "Backend Error: Symbol resolution failure during reference mapping.\n");
				exit(1);
			}
			if (right_sym->is_register) {
				fprintf(stderr, "Semantic Error: Address of register variable '%s' requested.\n", right_sym->name);
				exit(1);
			}
			int v_addr = allocate_register();
			HwReg hw_addr = ensure_register_loaded(v_addr);
			if (right_sym->type.kind == TYPE_FUNC) emit_mov_sym_addr(hw_addr, right_sym->name);
			else                                   emit_lea_rm(hw_addr, symbol_mem_addr(right_sym, 0));
			emit_mov_mr(symbol_mem_addr(left_sym, 0), hw_addr, 4);
			node->int_val = v_addr;
			return;
		}
		ASTNode* rhs_node = node->right;
		int rhs_is_dbl = is_double_scalar(rhs_node->type);
		int lhs_is_dbl = is_double_scalar(node->left->type);
		emit_code(rhs_node);
		int rv = rhs_node->int_val;
		if (lhs_is_dbl && !rhs_is_dbl) {
			HwReg hw_rv = ensure_register_loaded(rv);
			int tmp = allocate_double_temp();
			if (rhs_node->type.kind == TYPE_FLOAT) {
				emit_movd_xr(0, hw_rv);
				emit_cvtss2sd(0, 0);
			}
			else {
				emit_int_to_double(0, hw_rv, rhs_node->type.is_unsigned);
			}
			emit_double_store_xmm0(tmp);
			free_register(rv);
			rv = tmp;
		}
		else if (!lhs_is_dbl && rhs_is_dbl) {
			int v_conv = allocate_register();
			HwReg hw_conv = ensure_register_loaded(v_conv);
			emit_double_load_xmm0(rv);
			if (node->left->type.kind == TYPE_FLOAT && node->left->type.base_type == NULL) {
				emit_cvtsd2ss(0, 0);
				emit_movd_rx(hw_conv, 0);
			}
			else {
				emit_double_to_int(hw_conv, 0, node->left->type.is_unsigned);
			}
			rv = v_conv;
		}
		else if (!lhs_is_dbl && node->left->type.kind == TYPE_FLOAT && node->left->type.base_type == NULL &&
			is_int_scalar(rhs_node->type)) {
			HwReg hw_rv = ensure_register_loaded(rv);
			emit_int_to_float(0, hw_rv, rhs_node->type.is_unsigned);
			emit_movd_rx(hw_rv, 0);
		}
		else if (!lhs_is_dbl && is_int_scalar(node->left->type) && is_float_scalar(rhs_node->type)) {
			HwReg hw_rv = ensure_register_loaded(rv);
			emit_movd_xr(0, hw_rv);
			emit_float_to_int(hw_rv, 0, node->left->type.is_unsigned);
		}
		if (node->left->kind == AST_IDENT) {
			Symbol* sym = resolve_ident_symbol(node->left);
			if (!sym) {
				fprintf(stderr, "\n; Backend Error: Assignment target variable '%s' not found!\n", node->left->name);
				exit(1);
			}
			MemAddr addr = symbol_mem_addr(sym, 0);
			if (lhs_is_dbl) {
				emit_double_load_xmm0(rv);
				emit_movsd_mx(addr, 0);
			}
			else {
				HwReg hw_rv = ensure_register_loaded(rv);
				emit_scalar_store_mem(hw_rv, sym->type, addr);
			}
		}
		else if (node->left->kind == AST_UNOP && node->left->op == TOKEN_STAR) {
			ASTNode* addr_node = node->left->left;
			if (addr_node && addr_node->kind == AST_UNOP && addr_node->op == TOKEN_TYPEDEF) {
				addr_node = addr_node->left;
			}
			emit_code(addr_node);
			HwReg hw_addr = ensure_register_loaded(addr_node->int_val);
			if (lhs_is_dbl) {
				emit_double_load_xmm0(rv);
				emit_movsd_mx(mem_reg(hw_addr, 0), 0);
			}
			else {
				reg_map[hw_addr] = 2;
				HwReg hw_rv = ensure_register_loaded(rv);
				reg_map[hw_addr] = 1;
				emit_scalar_store_mem(hw_rv, node->left->type, mem_reg(hw_addr, 0));
				if (node->left->type.bit_width > 0) emit_bitfield_normalize(hw_rv, node->left->type);
			}
			free_register(addr_node->int_val);
		}
		else if (node->left->kind == AST_MEMBER_ACCESS) {
			DataType target_type;
			int calculated_offset = 0;
			if (node->left->op == TOKEN_ARROW) {
				emit_code(node->left->left);
				HwReg hw_ptr = ensure_register_loaded(node->left->left->int_val);
				resolve_member_offset(node->left, &calculated_offset, &target_type);
				MemAddr addr = mem_reg(hw_ptr, calculated_offset);
				if (lhs_is_dbl) {
					emit_double_load_xmm0(rv);
					emit_movsd_mx(addr, 0);
				}
				else {
					reg_map[hw_ptr] = 2;
					HwReg hw_rv = ensure_register_loaded(rv);
					reg_map[hw_ptr] = 1;
					emit_scalar_store_mem(hw_rv, target_type, addr);
					if (target_type.bit_width > 0) emit_bitfield_normalize(hw_rv, target_type);
				}
				free_register(node->left->left->int_val);
			}
			else {
				int v_arr_base = emit_dot_base_address(node->left, &calculated_offset, &target_type);
				if (v_arr_base != -1) {
					HwReg hw_arr_base = ensure_register_loaded(v_arr_base);
					MemAddr addr = mem_reg(hw_arr_base, calculated_offset);
					if (lhs_is_dbl) {
						emit_double_load_xmm0(rv);
						emit_movsd_mx(addr, 0);
					}
					else {
						reg_map[hw_arr_base] = 2;
						HwReg hw_rv = ensure_register_loaded(rv);
						reg_map[hw_arr_base] = 1;
						emit_scalar_store_mem(hw_rv, target_type, addr);
						if (target_type.bit_width > 0) emit_bitfield_normalize(hw_rv, target_type);
					}
					free_register(v_arr_base);
				}
				else {
					ASTNode* root_id = node->left;
					while (root_id && root_id->kind == AST_MEMBER_ACCESS) root_id = root_id->left;
					Symbol* struct_sym = (root_id && root_id->kind == AST_IDENT) ? resolve_ident_symbol(root_id) : NULL;
					resolve_member_offset(node->left, &calculated_offset, &target_type);
					MemAddr addr = (struct_sym && struct_sym->is_global_var)
						? mem_sym(struct_sym->asm_label, calculated_offset - struct_sym->offset)
						: mem_ebp(calculated_offset);
					if (lhs_is_dbl) {
						emit_double_load_xmm0(rv);
						emit_movsd_mx(addr, 0);
					}
					else {
						HwReg hw_rv = ensure_register_loaded(rv);
						emit_scalar_store_mem(hw_rv, target_type, addr);
						if (target_type.bit_width > 0) emit_bitfield_normalize(hw_rv, target_type);
					}
				}
			}
		}
		else if (node->left->kind == AST_ARRAY_ACCESS) {
			DataType elem_type;
			int v_ad = emit_subscript_address(node->left, &elem_type);
			HwReg hw_ad = ensure_register_loaded(v_ad);
			if (lhs_is_dbl) {
				emit_double_load_xmm0(rv);
				emit_movsd_mx(mem_reg(hw_ad, 0), 0);
			}
			else {
				reg_map[hw_ad] = 2;
				HwReg hw_rv = ensure_register_loaded(rv);
				reg_map[hw_ad] = 1;
				emit_scalar_store_mem(hw_rv, elem_type, mem_reg(hw_ad, 0));
			}
			free_register(v_ad);
		}
		node->type = node->left->type;
		node->type.bit_width = 0;
		node->type.bit_offset = 0;
		node->int_val = rv;
		break;
	}
	case AST_COMPOUND_ASSIGN: {
		DataType lhs_type;
		int v_addr = emit_lvalue_address(node->left, &lhs_type, "compound assignment");
		emit_code(node->right);
		DataType rhs_type = node->right->type;
		if (is_double_scalar(lhs_type) || is_double_scalar(rhs_type)) {
			int off_r = node->right->int_val;
			if (!is_double_scalar(rhs_type)) {
				HwReg hw_r = ensure_register_loaded(node->right->int_val);
				off_r = allocate_double_temp();
				if (is_float_scalar(rhs_type)) {
					emit_movd_xr(0, hw_r);
					emit_cvtss2sd(0, 0);
				}
				else {
					emit_int_to_double(0, hw_r, rhs_type.is_unsigned);
				}
				emit_double_store_xmm0(off_r);
				free_register(node->right->int_val);
			}
			HwReg hw_addr = ensure_register_loaded(v_addr);
			if (is_double_scalar(lhs_type)) {
				emit_movsd_xm(0, mem_reg(hw_addr, 0));
			}
			else if (is_float_scalar(lhs_type)) {
				emit_movss_xm(0, mem_reg(hw_addr, 0));
				emit_cvtss2sd(0, 0);
			}
			else {
				reg_map[hw_addr] = 2;
				int v_l = allocate_register();
				HwReg hw_l = ensure_register_loaded(v_l);
				reg_map[hw_addr] = 1;
				emit_scalar_load_mem(hw_l, lhs_type, mem_reg(hw_addr, 0));
				emit_int_to_double(0, hw_l, lhs_type.is_unsigned);
				free_register(v_l);
			}
			emit_movsd_xm(1, mem_ebp(-off_r));
			if (node->op == TOKEN_PLUS)       emit_addsd_xx(0, 1);
			else if (node->op == TOKEN_MINUS) emit_subsd_xx(0, 1);
			else if (node->op == TOKEN_STAR)  emit_mulsd_xx(0, 1);
			else if (node->op == TOKEN_SLASH) emit_divsd_xx(0, 1);
			hw_addr = ensure_register_loaded(v_addr);
			if (is_double_scalar(lhs_type)) {
				int out_tmp = allocate_double_temp();
				emit_movsd_mx(mem_reg(hw_addr, 0), 0);
				emit_double_store_xmm0(out_tmp);
				free_register(v_addr);
				node->int_val = out_tmp;
			}
			else {
				reg_map[hw_addr] = 2;
				int v_res = allocate_register();
				HwReg hw_res = ensure_register_loaded(v_res);
				reg_map[hw_addr] = 1;
				if (is_float_scalar(lhs_type)) {
					emit_cvtsd2ss(0, 0);
					emit_movd_rx(hw_res, 0);
				}
				else {
					emit_double_to_int(hw_res, 0, lhs_type.is_unsigned);
				}
				emit_scalar_store_mem(hw_res, lhs_type, mem_reg(hw_addr, 0));
				emit_narrow_extend(hw_res, lhs_type);
				free_register(v_addr);
				node->int_val = v_res;
			}
			node->type = lhs_type;
			break;
		}
		if (is_float_scalar(lhs_type) || is_float_scalar(rhs_type)) {
			int vr = node->right->int_val;
			HwReg hw_addr = ensure_register_loaded(v_addr);
			reg_map[hw_addr] = 2;
			int v_res = allocate_register();
			HwReg hw_res = ensure_register_loaded(v_res);
			reg_map[hw_addr] = 1;
			emit_scalar_load_mem(hw_res, lhs_type, mem_reg(hw_addr, 0));
			if (is_int_scalar(lhs_type)) emit_int_to_float(0, hw_res, lhs_type.is_unsigned);
			else                         emit_movd_xr(0, hw_res);
			HwReg hw_r = ensure_register_loaded(vr);
			if (is_int_scalar(rhs_type)) emit_int_to_float(1, hw_r, rhs_type.is_unsigned);
			else                         emit_movd_xr(1, hw_r);
			free_register(vr);
			if (node->op == TOKEN_PLUS)       emit_addss_xx(0, 1);
			else if (node->op == TOKEN_MINUS) emit_subss_xx(0, 1);
			else if (node->op == TOKEN_STAR)  emit_mulss_xx(0, 1);
			else if (node->op == TOKEN_SLASH) emit_divss_xx(0, 1);
			hw_res = ensure_register_loaded(v_res);
			if (is_float_scalar(lhs_type)) emit_movd_rx(hw_res, 0);
			else                           emit_float_to_int(hw_res, 0, lhs_type.is_unsigned);
			reg_map[hw_res] = 2;
			hw_addr = ensure_register_loaded(v_addr);
			reg_map[hw_res] = 1;
			emit_scalar_store_mem(hw_res, lhs_type, mem_reg(hw_addr, 0));
			emit_narrow_extend(hw_res, lhs_type);
			free_register(v_addr);
			node->int_val = v_res;
			node->type = lhs_type;
			break;
		}
		int vr = node->right->int_val;
		HwReg hw_addr = ensure_register_loaded(v_addr);
		reg_map[hw_addr] = 2;
		int v_val = allocate_register();
		HwReg rl = ensure_register_loaded(v_val);
		reg_map[hw_addr] = 1;
		emit_scalar_load_mem(rl, lhs_type, mem_reg(hw_addr, 0));
		reg_map[rl] = 2;
		HwReg rr = ensure_register_loaded(vr);
		reg_map[rl] = 1;
		int lhs_is_ptr = (lhs_type.kind == TYPE_POINTER || lhs_type.base_type != NULL);
		int lhs_u32 = (lhs_type.is_unsigned && !is_char_scalar(lhs_type) && !is_short_scalar(lhs_type));
		int rhs_u32 = (rhs_type.is_unsigned && !is_char_scalar(rhs_type) && !is_short_scalar(rhs_type));
		int is_unsigned = (lhs_u32 || rhs_u32 || lhs_is_ptr);
		if (node->op == TOKEN_PLUS) {
			if (lhs_is_ptr) {
				int stride = get_pointer_stride(lhs_type);
				if (stride == 4) emit_shl_ri(rr, 2);
				else if (stride > 1) emit_imul_ri(rr, stride);
			}
			emit_add_rr(rl, rr);
		}
		else if (node->op == TOKEN_MINUS) {
			if (lhs_is_ptr) {
				int stride = get_pointer_stride(lhs_type);
				if (stride == 4) emit_shl_ri(rr, 2);
				else if (stride > 1) emit_imul_ri(rr, stride);
			}
			emit_sub_rr(rl, rr);
		}
		else if (node->op == TOKEN_STAR) {
			emit_imul_rr(rl, rr);
		}
		else if (node->op == TOKEN_AMP) {
			emit_and_rr(rl, rr);
		}
		else if (node->op == TOKEN_BITOR) {
			emit_or_rr(rl, rr);
		}
		else if (node->op == TOKEN_BITXOR) {
			emit_xor_rr(rl, rr);
		}
		else if (node->op == TOKEN_LSHIFT || node->op == TOKEN_RSHIFT) {
			int is_lshift = (node->op == TOKEN_LSHIFT);
			int is_logical_rshift = (!is_lshift && lhs_u32);
			int save_ecx = (hw_owner[1] != -1 && rl != HW_ECX && rr != HW_ECX);
			if (save_ecx) emit_push_r(HW_ECX);
			if (rl == HW_ECX) {
				HwReg tmp_reg = (rr == HW_EAX) ? HW_EDX : HW_EAX;
				emit_push_r(tmp_reg);
				emit_mov_rr(tmp_reg, HW_ECX);
				emit_mov_rr(HW_ECX, rr);
				if (is_lshift) emit_shl_cl(tmp_reg);
				else if (is_logical_rshift) emit_shr_cl(tmp_reg);
				else emit_sar_cl(tmp_reg);
				emit_mov_rr(HW_ECX, tmp_reg);
				emit_pop_r(tmp_reg);
			}
			else {
				if (rr != HW_ECX) emit_mov_rr(HW_ECX, rr);
				if (is_lshift) emit_shl_cl(rl);
				else if (is_logical_rshift) emit_shr_cl(rl);
				else emit_sar_cl(rl);
			}
			if (save_ecx) emit_pop_r(HW_ECX);
		}
		else if (node->op == TOKEN_SLASH || node->op == TOKEN_PERCENT) {
			int save_eax = (hw_owner[0] != -1 && rl != HW_EAX);
			int save_edx = (hw_owner[2] != -1 && rl != HW_EDX);
			if (save_eax) emit_push_r(HW_EAX);
			if (save_edx) emit_push_r(HW_EDX);
			if (rl != HW_EAX) emit_mov_rr(HW_EAX, rl);
			if (is_unsigned) emit_xor_rr(HW_EDX, HW_EDX);
			else             emit_cdq();
			if (rr == HW_EAX) {
				MemAddr m = mem_reg(HW_ESP, save_edx ? 4 : 0);
				if (is_unsigned) emit_div_m(m);
				else             emit_idiv_m(m);
			}
			else if (rr == HW_EDX) {
				MemAddr m = mem_reg(HW_ESP, 0);
				if (is_unsigned) emit_div_m(m);
				else             emit_idiv_m(m);
			}
			else {
				if (is_unsigned) emit_div_r(rr);
				else             emit_idiv_r(rr);
			}
			if (node->op == TOKEN_SLASH) {
				if (rl != HW_EAX) emit_mov_rr(rl, HW_EAX);
			}
			else {
				if (rl != HW_EDX) emit_mov_rr(rl, HW_EDX);
			}
			if (save_edx) emit_pop_r(HW_EDX);
			if (save_eax) emit_pop_r(HW_EAX);
		}
		free_register(vr);
		rl = ensure_register_loaded(v_val);
		reg_map[rl] = 2;
		hw_addr = ensure_register_loaded(v_addr);
		reg_map[rl] = 1;
		emit_scalar_store_mem(rl, lhs_type, mem_reg(hw_addr, 0));
		emit_narrow_extend(rl, lhs_type);
		free_register(v_addr);
		node->int_val = v_val;
		node->type = lhs_type;
		node->type.bit_width = 0;
		node->type.bit_offset = 0;
		break;
	}
	case AST_UNOP: {
		if (node->op == TOKEN_INC || node->op == TOKEN_DEC) {
			emit_inc_dec(node, node->op == TOKEN_INC, 0);
			break;
		}
		if (node->op == TOKEN_FLOAT_LIT) {
			emit_code(node->left);
			int v_dest = allocate_register();
			HwReg hw_dest = ensure_register_loaded(v_dest);
			reg_map[hw_dest] = 2;
			HwReg hw_l = ensure_register_loaded(node->left->int_val);
			reg_map[hw_dest] = 1;
			emit_int_to_float(0, hw_l, node->left->type.is_unsigned);
			emit_movd_rx(hw_dest, 0);
			free_register(node->left->int_val);
			node->int_val = v_dest;
			break;
		}
		if (node->op == TOKEN_DOUBLE) {
			emit_code(node->left);
			int out_tmp = allocate_double_temp();
			HwReg hw_l = ensure_register_loaded(node->left->int_val);
			if (node->left->type.kind == TYPE_FLOAT) {
				emit_movd_xr(0, hw_l);
				emit_cvtss2sd(0, 0);
			}
			else {
				emit_int_to_double(0, hw_l, node->left->type.is_unsigned);
			}
			free_register(node->left->int_val);
			emit_double_store_xmm0(out_tmp);
			node->int_val = out_tmp;
			break;
		}
		if (node->op == TOKEN_AMP) {
			if (node->left->kind == AST_IDENT) {
				Symbol* sym = resolve_ident_symbol(node->left);
				if (!sym) { fprintf(stderr, "Semantic Error: %s undefined.\n", node->left->name); exit(1); }
				if (sym->is_register) {
					fprintf(stderr, "Semantic Error: Address of register variable '%s' requested.\n", sym->name);
					exit(1);
				}
				int v = allocate_register();
				HwReg hw = ensure_register_loaded(v);
				if (sym->type.kind == TYPE_FUNC) emit_mov_sym_addr(hw, sym->name);
				else                             emit_lea_rm(hw, symbol_mem_addr(sym, 0));
				node->int_val = v;
			}
			else if (node->left->kind == AST_ARRAY_ACCESS) {
				DataType elem_type;
				node->int_val = emit_subscript_address(node->left, &elem_type);
			}
			else if (node->left->kind == AST_MEMBER_ACCESS) {
				DataType target_type;
				int calc_off = 0;
				if (node->left->op == TOKEN_ARROW) {
					resolve_member_offset(node->left, &calc_off, &target_type);
					emit_code(node->left->left);
					int v_ptr = node->left->left->int_val;
					HwReg hw_ptr = ensure_register_loaded(v_ptr);
					emit_lea_rm(hw_ptr, mem_reg(hw_ptr, calc_off));
					node->int_val = v_ptr;
				}
				else {
					int v_arr_base = emit_dot_base_address(node->left, &calc_off, &target_type);
					if (v_arr_base != -1) {
						HwReg hw_arr_base = ensure_register_loaded(v_arr_base);
						if (calc_off != 0) emit_add_ri(hw_arr_base, calc_off);
						node->int_val = v_arr_base;
					}
					else {
						resolve_member_offset(node->left, &calc_off, &target_type);
						int v = allocate_register();
						HwReg hw = ensure_register_loaded(v);
						ASTNode* root_id = node->left;
						while (root_id && root_id->kind == AST_MEMBER_ACCESS) root_id = root_id->left;
						Symbol* s_sym = (root_id && root_id->kind == AST_IDENT) ? resolve_ident_symbol(root_id) : NULL;
						if (s_sym && s_sym->is_global_var)
							emit_lea_rm(hw, mem_sym(s_sym->asm_label, calc_off - s_sym->offset));
						else
							emit_lea_rm(hw, mem_ebp(calc_off));
						node->int_val = v;
					}
				}
			}
			else {
				fprintf(stderr, "Backend Error: Lvalue required for '&'.\n");
				exit(1);
			}
			break;
		}
		emit_code(node->left);
		int vl = node->left->int_val;
		if (node->op == TOKEN_TYPEDEF) {
			DataTypeKind from_type = node->left->type.kind;
			DataTypeKind to_type = node->type.kind;
			if (node->left->type.base_type != NULL || from_type == TYPE_POINTER) from_type = TYPE_INT;
			int target_is_pointer_cast = (node->type.base_type != NULL || to_type == TYPE_POINTER || node->type.is_array);
			if (target_is_pointer_cast) to_type = TYPE_INT;
			if (to_type == TYPE_DOUBLE && !target_is_pointer_cast) {
				if (from_type == TYPE_DOUBLE) {
					node->int_val = vl;
				}
				else {
					int out_tmp = allocate_double_temp();
					HwReg hw_l = ensure_register_loaded(vl);
					if (from_type == TYPE_FLOAT) {
						emit_movd_xr(0, hw_l);
						emit_cvtss2sd(0, 0);
					}
					else {
						emit_int_to_double(0, hw_l, node->left->type.is_unsigned);
					}
					free_register(vl);
					emit_double_store_xmm0(out_tmp);
					node->int_val = out_tmp;
				}
				break;
			}
			if (from_type == TYPE_DOUBLE) {
				int v_dest = allocate_register();
				HwReg hw_dest = ensure_register_loaded(v_dest);
				emit_double_load_xmm0(vl);
				if (to_type == TYPE_FLOAT) {
					emit_cvtsd2ss(0, 0);
					emit_movd_rx(hw_dest, 0);
				}
				else {
					emit_double_to_int(hw_dest, 0, node->type.is_unsigned);
					if (to_type == TYPE_CHAR) {
						if (node->type.is_unsigned) emit_movzx_rr(hw_dest, hw_dest, 1);
						else                       emit_movsx_rr(hw_dest, hw_dest, 1);
					}
					else if (to_type == TYPE_SHORT) {
						if (node->type.is_unsigned) emit_movzx_rr(hw_dest, hw_dest, 2);
						else                       emit_movsx_rr(hw_dest, hw_dest, 2);
					}
				}
				node->int_val = v_dest;
				break;
			}
			HwReg hw_l = ensure_register_loaded(vl);
			if ((from_type == TYPE_INT || from_type == TYPE_SHORT || from_type == TYPE_CHAR) && to_type == TYPE_FLOAT) {
				emit_int_to_float(0, hw_l, node->left->type.is_unsigned);
				emit_movd_rx(hw_l, 0);
			}
			else if (from_type == TYPE_FLOAT && (to_type == TYPE_INT || to_type == TYPE_SHORT || to_type == TYPE_CHAR)) {
				emit_movd_xr(0, hw_l);
				emit_float_to_int(hw_l, 0, node->type.is_unsigned);
			}
			if (to_type == TYPE_CHAR && !target_is_pointer_cast) {
				if (node->type.is_unsigned) emit_movzx_rr(hw_l, hw_l, 1);
				else                       emit_movsx_rr(hw_l, hw_l, 1);
			}
			else if (to_type == TYPE_SHORT && !target_is_pointer_cast) {
				if (node->type.is_unsigned) emit_movzx_rr(hw_l, hw_l, 2);
				else                       emit_movsx_rr(hw_l, hw_l, 2);
			}
			node->int_val = vl;
			break;
		}
		if (node->op == TOKEN_STAR) {
			if (node->left->type.kind == TYPE_POINTER && node->left->type.base_type &&
				node->left->type.base_type->kind == TYPE_FUNC) {
				node->int_val = vl;
				break;
			}
			if (is_struct_or_union_val(node->type)) {
				node->int_val = vl;
				break;
			}
			HwReg hw_addr = ensure_register_loaded(vl);
			if (is_double_scalar(node->type)) {
				int tmp = allocate_double_temp();
				emit_movsd_xm(0, mem_reg(hw_addr, 0));
				emit_double_store_xmm0(tmp);
				free_register(vl);
				node->int_val = tmp;
			}
			else {
				emit_scalar_load_mem(hw_addr, node->type, mem_reg(hw_addr, 0));
				node->int_val = vl;
			}
		}
		else if (node->op == TOKEN_MINUS) {
			if (is_double_scalar(node->type)) {
				int lbl = gen_label();
				int out_tmp = allocate_double_temp();
				char lbl_name[64];
				snprintf(lbl_name, sizeof(lbl_name), "dbl_neg_mask_%d", lbl);
				emit_inline_real8("dbl_neg_mask", lbl, -1.0);
				emit_double_load_xmm0(vl);
				emit_mulsd_xm(0, mem_sym(lbl_name, 0));
				emit_double_store_xmm0(out_tmp);
				node->int_val = out_tmp;
			}
			else {
				HwReg hw_l = ensure_register_loaded(vl);
				if (node->type.kind == TYPE_FLOAT) {
					int lbl = gen_label();
					char lbl_name[64];
					snprintf(lbl_name, sizeof(lbl_name), "neg_mask_%d", lbl);
					emit_inline_real4("neg_mask", lbl, -1.0);
					emit_movss_xm(1, mem_sym(lbl_name, 0));
					emit_movd_xr(0, hw_l);
					emit_mulss_xx(0, 1);
					emit_movd_rx(hw_l, 0);
				}
				else {
					emit_neg_r(hw_l);
				}
				node->int_val = vl;
			}
		}
		else if (node->op == TOKEN_NOT) {
			if (is_double_scalar(node->left->type)) {
				int v = allocate_register();
				HwReg hw = ensure_register_loaded(v);
				emit_double_load_xmm0(vl);
				emit_fp_is_nonzero(1, hw, 1);
				node->int_val = v;
			}
			else if (is_float_scalar(node->left->type)) {
				HwReg hw_l = ensure_register_loaded(vl);
				emit_movd_xr(0, hw_l);
				emit_fp_is_nonzero(0, hw_l, 1);
				node->int_val = vl;
			}
			else {
				HwReg hw_l = ensure_register_loaded(vl);
				emit_cmp_ri(hw_l, 0);
				emit_setcc(CC_E, hw_l);
				emit_movzx_rr(hw_l, hw_l, 1);
				node->int_val = vl;
			}
			node->type.kind = TYPE_INT;
			node->type.is_unsigned = 0;
		}
		else if (node->op == TOKEN_BITNOT) {
			HwReg hw_l = ensure_register_loaded(vl);
			emit_not_r(hw_l);
			node->int_val = vl;
		}
		break;
	}
	case AST_IF: {
		int l_else = gen_label(), l_end = gen_label();
		if (node->src_line > 0) emit_debug_line(node->src_file, node->src_line);
		emit_cond_branch(node->cond, l_else, 1);
		if (node->body && node->body->kind != AST_BLOCK && node->body->src_line > 0) {
			emit_debug_line(node->body->src_file, node->body->src_line);
		}
		emit_code(node->body);
		free_expr_result(node->body);
		emit_jmp(l_end);
		emit_label(l_else);
		if (node->else_body) {
			if (node->else_body->kind != AST_BLOCK && node->else_body->src_line > 0) {
				emit_debug_line(node->else_body->src_file, node->else_body->src_line);
			}
			emit_code(node->else_body);
			free_expr_result(node->else_body);
		}
		emit_label(l_end);
		break;
	}
	case AST_BLOCK: {
		ASTNode* s = node->body;
		while (s) {
			if (s->kind != AST_VAR_DECL && s->kind != AST_BLOCK &&
				s->kind != AST_STRUCT_DECL && s->kind != AST_UNION_DECL &&
				s->src_line > 0) {
				emit_debug_line(s->src_file, s->src_line);
			}
			emit_code(s);
			if (s->kind == AST_CALL || s->kind == AST_BINOP || s->kind == AST_LITERAL ||
				s->kind == AST_IDENT || s->kind == AST_ASSIGN || s->kind == AST_COMPOUND_ASSIGN ||
				s->kind == AST_UNOP || s->kind == AST_POST_INC || s->kind == AST_POST_DEC ||
				s->kind == AST_TERNARY || s->kind == AST_COMMA) {
				free_expr_result(s);
			}
			reset_register_pool();
			reclaim_unused_double_temps();
			s = s->next;
		}
		break;
	}
	case AST_WHILE: {
		int l_co = gen_label(), l_en = gen_label();
		loop_stack[loop_stack_top].cond_lbl = l_co;
		loop_stack[loop_stack_top].end_lbl = l_en;
		loop_stack_top++;
		emit_label(l_co);
		if (node->src_line > 0) emit_debug_line(node->src_file, node->src_line);
		reset_register_pool();
		emit_cond_branch(node->cond, l_en, 1);
		if (node->body && node->body->kind != AST_BLOCK && node->body->src_line > 0) {
			emit_debug_line(node->body->src_file, node->body->src_line);
		}
		emit_code(node->body);
		emit_jmp(l_co);
		emit_label(l_en);
		loop_stack_top--;
		break;
	}
	case AST_DO_WHILE: {
		int l_body = gen_label(), l_cond = gen_label(), l_end = gen_label();
		loop_stack[loop_stack_top].cond_lbl = l_cond;
		loop_stack[loop_stack_top].end_lbl = l_end;
		loop_stack_top++;
		emit_label(l_body);
		if (node->body && node->body->kind != AST_BLOCK && node->body->src_line > 0) {
			emit_debug_line(node->body->src_file, node->body->src_line);
		}
		emit_code(node->body);
		emit_label(l_cond);
		if (node->cond && node->cond->src_line > 0) emit_debug_line(node->cond->src_file, node->cond->src_line);
		else if (node->src_line > 0) emit_debug_line(node->src_file, node->src_line);
		reset_register_pool();
		emit_cond_branch(node->cond, l_body, 0);
		emit_label(l_end);
		loop_stack_top--;
		break;
	}
	case AST_FOR: {
		int l_co = gen_label(), l_st = gen_label(), l_en = gen_label();
		if (node->left) {
			if (node->left->src_line > 0) emit_debug_line(node->left->src_file, node->left->src_line);
			emit_code(node->left);
			free_expr_result(node->left);
		}
		loop_stack[loop_stack_top].cond_lbl = l_st;
		loop_stack[loop_stack_top].end_lbl = l_en;
		loop_stack_top++;
		emit_label(l_co);
		if (node->cond && node->cond->src_line > 0) emit_debug_line(node->cond->src_file, node->cond->src_line);
		else if (node->src_line > 0) emit_debug_line(node->src_file, node->src_line);
		reset_register_pool();
		if (node->cond) {
			emit_cond_branch(node->cond, l_en, 1);
		}
		if (node->body && node->body->kind != AST_BLOCK && node->body->src_line > 0) {
			emit_debug_line(node->body->src_file, node->body->src_line);
		}
		emit_code(node->body);
		emit_label(l_st);
		if (node->right) {
			if (node->right->src_line > 0) emit_debug_line(node->right->src_file, node->right->src_line);
			emit_code(node->right);
			free_expr_result(node->right);
		}
		emit_jmp(l_co);
		emit_label(l_en);
		loop_stack_top--;
		break;
	}

	case AST_BREAK:
		if (node->src_line > 0) emit_debug_line(node->src_file, node->src_line);
		emit_jmp(loop_stack[loop_stack_top - 1].end_lbl);
		break;
	case AST_CONTINUE: {
		if (node->src_line > 0) emit_debug_line(node->src_file, node->src_line);
		int target_lbl = -1;
		for (int i = loop_stack_top - 1; i >= 0; i--) {
			if (loop_stack[i].cond_lbl != -1) {
				target_lbl = loop_stack[i].cond_lbl;
				break;
			}
		}
		if (target_lbl == -1) {
			fprintf(stderr, "Semantic Error: 'continue' statement not within a loop.\n");
			exit(1);
		}
		emit_jmp(target_lbl);
		break;
	}

	case AST_RETURN: {
		if (node->src_line > 0) emit_debug_line(node->src_file, node->src_line);
		if (node->left) {
			emit_code(node->left);
			if (is_struct_or_union_val(node->left->type)) {
				int sz = get_type_size(node->left->type);
				HwReg hw_src = ensure_register_loaded(node->left->int_val);
				if (sz <= 4) {
					emit_mov_rm(HW_EAX, mem_reg(hw_src, 0), 4);
				}
				else if (sz <= 8) {
					if (hw_src == HW_EAX) {
						emit_mov_rm(HW_EDX, mem_reg(HW_EAX, 4), 4);
						emit_mov_rm(HW_EAX, mem_reg(HW_EAX, 0), 4);
					}
					else {
						emit_mov_rm(HW_EAX, mem_reg(hw_src, 0), 4);
						emit_mov_rm(HW_EDX, mem_reg(hw_src, 4), 4);
					}
				}
				else {
					reg_map[hw_src] = 2;
					int v_dst = allocate_register();
					HwReg hw_dst = ensure_register_loaded(v_dst);
					reg_map[hw_src] = 1;
					emit_mov_rm(hw_dst, mem_ebp(8), 4);
					emit_memcpy_regs(hw_dst, hw_src, sz);
					emit_mov_rm(HW_EAX, mem_ebp(8), 4);
					free_register(v_dst);
				}
				free_register(node->left->int_val);
			}
			else if (is_double_scalar(current_func_ret_type)) {
				if (is_double_scalar(node->left->type)) {
					emit_fld_m64(mem_ebp(-node->left->int_val));
				}
				else {
					HwReg hw_val = ensure_register_loaded(node->left->int_val);
					if (is_float_scalar(node->left->type)) {
						emit_movd_xr(0, hw_val);
						emit_cvtss2sd(0, 0);
					}
					else {
						emit_int_to_double(0, hw_val, node->left->type.is_unsigned);
					}
					emit_sub_ri(HW_ESP, 8);
					emit_movsd_mx(mem_reg(HW_ESP, 0), 0);
					emit_fld_m64(mem_reg(HW_ESP, 0));
					emit_add_ri(HW_ESP, 8);
					free_register(node->left->int_val);
				}
			}
			else if (is_float_scalar(current_func_ret_type)) {
				if (is_double_scalar(node->left->type)) {
					emit_double_load_xmm0(node->left->int_val);
					emit_cvtsd2ss(0, 0);
					emit_movd_rx(HW_EAX, 0);
					emit_sub_ri(HW_ESP, 4);
					emit_mov_mr(mem_reg(HW_ESP, 0), HW_EAX, 4);
					emit_fld_m32(mem_reg(HW_ESP, 0));
					emit_add_ri(HW_ESP, 4);
				}
				else if (is_float_scalar(node->left->type)) {
					HwReg hw_val = ensure_register_loaded(node->left->int_val);
					emit_sub_ri(HW_ESP, 4);
					emit_mov_mr(mem_reg(HW_ESP, 0), hw_val, 4);
					emit_fld_m32(mem_reg(HW_ESP, 0));
					emit_add_ri(HW_ESP, 4);
					free_register(node->left->int_val);
				}
				else {
					HwReg hw_val = ensure_register_loaded(node->left->int_val);
					emit_int_to_float(0, hw_val, node->left->type.is_unsigned);
					emit_movd_rx(HW_EAX, 0);
					emit_sub_ri(HW_ESP, 4);
					emit_mov_mr(mem_reg(HW_ESP, 0), HW_EAX, 4);
					emit_fld_m32(mem_reg(HW_ESP, 0));
					emit_add_ri(HW_ESP, 4);
					free_register(node->left->int_val);
				}
			}
			else {
				if (is_double_scalar(node->left->type)) {
					emit_double_load_xmm0(node->left->int_val);
					emit_double_to_int(HW_EAX, 0, current_func_ret_type.is_unsigned);
				}
				else if (is_float_scalar(node->left->type)) {
					HwReg hw_val = ensure_register_loaded(node->left->int_val);
					emit_movd_xr(0, hw_val);
					emit_float_to_int(HW_EAX, 0, current_func_ret_type.is_unsigned);
					free_register(node->left->int_val);
				}
				else {
					HwReg hw_val = ensure_register_loaded(node->left->int_val);
					if (hw_val != HW_EAX) emit_mov_rr(HW_EAX, hw_val);
					free_register(node->left->int_val);
				}
				emit_narrow_extend(HW_EAX, current_func_ret_type);
			}
		}
		emit_func_epilogue_ret(current_func_cleanup_bytes);
		break;
	}

	case AST_CALL: {
		ASTNode* args_array[32] = { 0 };
		int count = 0;
		ASTNode* arg = node->left;
		while (arg && count < 32) {
			args_array[count++] = arg;
			arg = arg->next;
		}
		int saved_hw_owners[3];
		for (int i = 0; i < 3; i++) {
			saved_hw_owners[i] = hw_owner[i];
			if (hw_owner[i] != -1) {
				emit_push_r((HwReg)i);
				hw_owner[i] = -1;
				reg_map[i] = 0;
			}
		}
		Symbol* callee_sym = (!node->is_indirect) ? resolve_ident_symbol(node) : NULL;
		DataType callee_type;
		int has_callee_type = 0;
		memset(&callee_type, 0, sizeof(callee_type));
		if (!node->is_indirect && callee_sym) {
			callee_type = callee_sym->type;
			has_callee_type = 1;
		}
		else if (node->is_indirect && node->right) {
			DataType t = node->right->type;
			while (t.kind == TYPE_POINTER && t.base_type) t = *(t.base_type);
			callee_type = t;
			has_callee_type = 1;
		}
		int total_stack_bytes = 0;
		for (int i = count - 1; i >= 0; i--) {
			ASTNode* curr_arg = args_array[i];
			emit_code(curr_arg);
			DataType arg_type = curr_arg->type;
			if (curr_arg->kind == AST_IDENT) {
				Symbol* sym = resolve_ident_symbol(curr_arg);
				if (sym) arg_type = sym->type;
			}
			DataTypeKind arg_kind = arg_type.kind;
			int arg_is_ptr = (arg_type.base_type != NULL || arg_type.is_array);
			int has_fixed_param = (has_callee_type && callee_type.kind == TYPE_FUNC &&
				callee_type.has_prototype && i < callee_type.param_count &&
				callee_type.param_types != NULL);

			if (!arg_is_ptr && (arg_kind == TYPE_STRUCT || arg_kind == TYPE_UNION)) {
				int sz = get_type_size(arg_type);
				int aligned_sz = (sz + 3) & ~3;
				HwReg hw_src = ensure_register_loaded(curr_arg->int_val);
				emit_sub_ri(HW_ESP, aligned_sz);
				emit_push_r(HW_ESI);
				emit_push_r(HW_EDI);
				emit_push_r(HW_ECX);
				emit_mov_rr(HW_ESI, hw_src);
				emit_lea_rm(HW_EDI, mem_reg(HW_ESP, 12));
				emit_mov_ri(HW_ECX, sz);
				emit_rep_movsb();
				emit_pop_r(HW_ECX);
				emit_pop_r(HW_EDI);
				emit_pop_r(HW_ESI);
				total_stack_bytes += aligned_sz;
				free_register(curr_arg->int_val);
			}
			else if (has_fixed_param) {
				DataType param_type = callee_type.param_types[i];
				if (is_double_scalar(param_type)) {
					if (arg_kind == TYPE_DOUBLE && !arg_is_ptr) {
						emit_double_load_xmm0(curr_arg->int_val);
					}
					else if (arg_kind == TYPE_FLOAT && !arg_is_ptr) {
						HwReg hw_val = ensure_register_loaded(curr_arg->int_val);
						emit_movd_xr(0, hw_val);
						emit_cvtss2sd(0, 0);
						free_register(curr_arg->int_val);
					}
					else {
						HwReg hw_val = ensure_register_loaded(curr_arg->int_val);
						emit_int_to_double(0, hw_val, arg_type.is_unsigned);
						free_register(curr_arg->int_val);
					}
					emit_sub_ri(HW_ESP, 8);
					emit_movsd_mx(mem_reg(HW_ESP, 0), 0);
					total_stack_bytes += 8;
				}
				else if (is_float_scalar(param_type)) {
					if (arg_kind == TYPE_DOUBLE && !arg_is_ptr) {
						int v_tmp = allocate_register();
						HwReg hw_tmp = ensure_register_loaded(v_tmp);
						emit_double_load_xmm0(curr_arg->int_val);
						emit_cvtsd2ss(0, 0);
						emit_movd_rx(hw_tmp, 0);
						emit_push_r(hw_tmp);
						free_register(v_tmp);
					}
					else if (arg_kind == TYPE_FLOAT && !arg_is_ptr) {
						HwReg hw_val = ensure_register_loaded(curr_arg->int_val);
						emit_push_r(hw_val);
						free_register(curr_arg->int_val);
					}
					else {
						HwReg hw_val = ensure_register_loaded(curr_arg->int_val);
						emit_int_to_float(0, hw_val, arg_type.is_unsigned);
						emit_movd_rx(hw_val, 0);
						emit_push_r(hw_val);
						free_register(curr_arg->int_val);
					}
					total_stack_bytes += 4;
				}
				else {
					if (arg_kind == TYPE_DOUBLE && !arg_is_ptr) {
						int v_tmp = allocate_register();
						HwReg hw_tmp = ensure_register_loaded(v_tmp);
						emit_double_load_xmm0(curr_arg->int_val);
						emit_double_to_int(hw_tmp, 0, param_type.is_unsigned);
						emit_narrow_extend(hw_tmp, param_type);
						emit_push_r(hw_tmp);
						free_register(v_tmp);
					}
					else if (arg_kind == TYPE_FLOAT && !arg_is_ptr) {
						HwReg hw_val = ensure_register_loaded(curr_arg->int_val);
						emit_movd_xr(0, hw_val);
						emit_float_to_int(hw_val, 0, param_type.is_unsigned);
						emit_narrow_extend(hw_val, param_type);
						emit_push_r(hw_val);
						free_register(curr_arg->int_val);
					}
					else {
						HwReg hw_val = ensure_register_loaded(curr_arg->int_val);
						emit_narrow_extend(hw_val, param_type);
						emit_push_r(hw_val);
						free_register(curr_arg->int_val);
					}
					total_stack_bytes += 4;
				}
			}
			else if (arg_kind == TYPE_DOUBLE && !arg_is_ptr) {
				emit_double_load_xmm0(curr_arg->int_val);
				emit_sub_ri(HW_ESP, 8);
				emit_movsd_mx(mem_reg(HW_ESP, 0), 0);
				total_stack_bytes += 8;
			}
			else if (arg_kind == TYPE_FLOAT && !arg_is_ptr) {
				HwReg hw_val = ensure_register_loaded(curr_arg->int_val);
				emit_movd_xr(0, hw_val);
				emit_cvtss2sd(0, 0);
				emit_sub_ri(HW_ESP, 8);
				emit_movsd_mx(mem_reg(HW_ESP, 0), 0);
				total_stack_bytes += 8;
				free_register(curr_arg->int_val);
			}
			else {
				HwReg hw_val = ensure_register_loaded(curr_arg->int_val);
				emit_push_r(hw_val);
				total_stack_bytes += 4;
				free_register(curr_arg->int_val);
			}
		}

		DataType ret_t = node->type;
		if (callee_sym && callee_sym->type.kind == TYPE_FUNC && callee_sym->type.base_type) {
			ret_t = *(callee_sym->type.base_type);
		}
		int returns_struct = is_struct_or_union_val(ret_t);
		int struct_ret_size = returns_struct ? get_type_size(ret_t) : 0;
		int struct_ret_tmp = -1;

		if (returns_struct && struct_ret_size > 8) {
			struct_ret_tmp = allocate_struct_temp(struct_ret_size);
			int v_sret = allocate_register();
			HwReg hw_sret = ensure_register_loaded(v_sret);
			emit_lea_rm(hw_sret, mem_ebp(-struct_ret_tmp));
			emit_push_r(hw_sret);
			free_register(v_sret);
			total_stack_bytes += 4;
		}

		int call_is_stdcall = 0;
		if (node->is_indirect) {
			DataType t = node->right->type;
			while (t.kind == TYPE_POINTER && t.base_type) t = *(t.base_type);
			if (t.kind == TYPE_FUNC && t.is_stdcall) call_is_stdcall = 1;
			emit_code(node->right);
			HwReg hw_fn = ensure_register_loaded(node->right->int_val);
			emit_call_indirect(hw_fn);
			free_register(node->right->int_val);
		}
		else {
			if (callee_sym && (callee_sym->is_stdcall || callee_sym->type.is_stdcall)) {
				call_is_stdcall = 1;
			}
			emit_call_direct(node->name);
		}
		if (total_stack_bytes > 0 && !call_is_stdcall) {
			emit_add_ri(HW_ESP, total_stack_bytes);
		}

		for (int i = 0; i < 3; i++) {
			if (hw_owner[i] != -1) {
				spill_hw_reg(i);
			}
		}

		int returns_double = is_double_scalar(ret_t);
		int returns_float = (!returns_double) && (ret_t.kind == TYPE_FLOAT && ret_t.base_type == NULL);

		if (returns_double) {
			int out_tmp = allocate_double_temp();
			emit_fstp_m64(mem_ebp(-out_tmp));
			for (int i = 2; i >= 0; i--) {
				if (saved_hw_owners[i] != -1) {
					emit_pop_r((HwReg)i);
					int owner = saved_hw_owners[i];
					vregs[owner].hw_reg = i;
					vregs[owner].spill_offset = 0;
					hw_owner[i] = owner;
					reg_map[i] = 1;
				}
			}
			node->type.kind = TYPE_DOUBLE;
			node->int_val = out_tmp;
		}
		else {
			int v_ret = -1;
			for (int i = 0; i < MAX_VREGS; i++) {
				if (!vregs[i].active) { v_ret = i; break; }
			}
			if (v_ret == -1) { fprintf(stderr, "Backend Error: Virtual register pool exhausted.\n"); exit(1); }

			if (returns_struct && struct_ret_size <= 8) {
				struct_ret_tmp = allocate_struct_temp(struct_ret_size);
				emit_mov_mr(mem_ebp(-struct_ret_tmp), HW_EAX, 4);
				if (struct_ret_size > 4) {
					emit_mov_mr(mem_ebp(-(struct_ret_tmp - 4)), HW_EDX, 4);
				}
				emit_lea_rm(HW_EAX, mem_ebp(-struct_ret_tmp));
			}
			else if (returns_float) {
				emit_sub_ri(HW_ESP, 4);
				emit_fstp_m32(mem_reg(HW_ESP, 0));
				emit_mov_rm(HW_EAX, mem_reg(HW_ESP, 0), 4);
				emit_add_ri(HW_ESP, 4);
				node->type.kind = TYPE_FLOAT;
			}
			else if (!returns_struct) {
				if (is_char_scalar(ret_t)) {
					if (ret_t.is_unsigned) emit_movzx_rr(HW_EAX, HW_EAX, 1);
					else                   emit_movsx_rr(HW_EAX, HW_EAX, 1);
				}
				else if (is_short_scalar(ret_t)) {
					if (ret_t.is_unsigned) emit_movzx_rr(HW_EAX, HW_EAX, 2);
					else                   emit_movsx_rr(HW_EAX, HW_EAX, 2);
				}
			}

			vregs[v_ret].active = 1;
			vregs[v_ret].hw_reg = 0;
			vregs[v_ret].spill_offset = 0;
			hw_owner[0] = v_ret;
			reg_map[0] = 1;
			if (saved_hw_owners[0] != -1) {
				spill_hw_reg(0);
			}
			for (int i = 2; i >= 0; i--) {
				if (saved_hw_owners[i] != -1) {
					emit_pop_r((HwReg)i);
					int owner = saved_hw_owners[i];
					vregs[owner].hw_reg = i;
					vregs[owner].spill_offset = 0;
					hw_owner[i] = owner;
					reg_map[i] = 1;
				}
			}
			node->type = ret_t;
			node->int_val = v_ret;
		}
		break;
	}

	case AST_MEMBER_ACCESS: {
		DataType target_type;
		int calculated_offset = 0;
		if (node->op == TOKEN_ARROW) {
			emit_code(node->left);
			HwReg hw_ptr = ensure_register_loaded(node->left->int_val);
			resolve_member_offset(node, &calculated_offset, &target_type);
			MemAddr addr = mem_reg(hw_ptr, calculated_offset);
			if (target_type.is_array || is_struct_or_union_val(target_type)) {
				emit_lea_rm(hw_ptr, addr);
				node->int_val = node->left->int_val;
			}
			else if (is_double_scalar(target_type)) {
				int tmp = allocate_double_temp();
				emit_movsd_xm(0, addr);
				emit_double_store_xmm0(tmp);
				free_register(node->left->int_val);
				node->int_val = tmp;
			}
			else {
				emit_scalar_load_mem(hw_ptr, target_type, addr);
				target_type.bit_width = 0;
				target_type.bit_offset = 0;
				node->int_val = node->left->int_val;
			}
			node->type = target_type;
			break;
		}
		else {
			int v_arr_base = emit_dot_base_address(node, &calculated_offset, &target_type);
			if (v_arr_base != -1) {
				HwReg hw_arr_base = ensure_register_loaded(v_arr_base);
				MemAddr addr = mem_reg(hw_arr_base, calculated_offset);
				if (target_type.is_array || is_struct_or_union_val(target_type)) {
					emit_lea_rm(hw_arr_base, addr);
					node->int_val = v_arr_base;
				}
				else if (is_double_scalar(target_type)) {
					int tmp = allocate_double_temp();
					emit_movsd_xm(0, addr);
					emit_double_store_xmm0(tmp);
					free_register(v_arr_base);
					node->int_val = tmp;
				}
				else {
					emit_scalar_load_mem(hw_arr_base, target_type, addr);
					target_type.bit_width = 0;
					target_type.bit_offset = 0;
					node->int_val = v_arr_base;
				}
			}
			else {
				ASTNode* root_id = node;
				while (root_id && root_id->kind == AST_MEMBER_ACCESS) root_id = root_id->left;
				Symbol* struct_sym = (root_id && root_id->kind == AST_IDENT) ? resolve_ident_symbol(root_id) : NULL;
				resolve_member_offset(node, &calculated_offset, &target_type);
				MemAddr addr = (struct_sym && struct_sym->is_global_var)
					? mem_sym(struct_sym->asm_label, calculated_offset - struct_sym->offset)
					: mem_ebp(calculated_offset);
				if (target_type.is_array || is_struct_or_union_val(target_type)) {
					int v = allocate_register();
					HwReg hw = ensure_register_loaded(v);
					emit_lea_rm(hw, addr);
					node->int_val = v;
				}
				else if (is_double_scalar(target_type)) {
					int tmp = allocate_double_temp();
					emit_movsd_xm(0, addr);
					emit_double_store_xmm0(tmp);
					node->int_val = tmp;
				}
				else {
					int v = allocate_register();
					HwReg hw = ensure_register_loaded(v);
					emit_scalar_load_mem(hw, target_type, addr);
					target_type.bit_width = 0;
					target_type.bit_offset = 0;
					node->int_val = v;
				}
			}
			node->type = target_type;
			break;
		}
	}

	case AST_GOTO: {
		if (node->src_line > 0) emit_debug_line(node->src_file, node->src_line);
		int idx = get_or_create_goto_label(node->name);
		emit_jmp(goto_labels[idx].asm_label_id);
		break;
	}

	case AST_LABEL: {
		int idx = get_or_create_goto_label(node->name);
		if (goto_labels[idx].is_defined) {
			fprintf(stderr, "Semantic Error: Duplicate label '%s'.\n", node->name);
			exit(1);
		}
		goto_labels[idx].is_defined = 1;
		reset_register_pool();
		emit_label(goto_labels[idx].asm_label_id);
		if (node->left) {
			if (node->left->kind != AST_VAR_DECL && node->left->kind != AST_BLOCK && node->left->src_line > 0) {
				emit_debug_line(node->left->src_file, node->left->src_line);
			}
			emit_code(node->left);
			if (node->left->kind == AST_CALL || node->left->kind == AST_BINOP ||
				node->left->kind == AST_LITERAL || node->left->kind == AST_IDENT ||
				node->left->kind == AST_ASSIGN || node->left->kind == AST_COMPOUND_ASSIGN ||
				node->left->kind == AST_UNOP || node->left->kind == AST_POST_INC ||
				node->left->kind == AST_POST_DEC || node->left->kind == AST_TERNARY ||
				node->left->kind == AST_COMMA) {
				free_expr_result(node->left);
			}
		}
		break;
	}

	case AST_CASE:
	case AST_DEFAULT: {
		reset_register_pool();
		emit_label(node->op);
		if (node->src_line > 0) emit_debug_line(node->src_file, node->src_line);
		break;
	}

	case AST_SWITCH: {
		if (node->src_line > 0) emit_debug_line(node->src_file, node->src_line);
		int l_end = gen_label();
		int l_default = -1;
		loop_stack[loop_stack_top].cond_lbl = -1;
		loop_stack[loop_stack_top].end_lbl = l_end;
		loop_stack_top++;
		emit_code(node->left);
		HwReg hw_cond = ensure_register_loaded(node->left->int_val);
		emit_comment("--- BEGIN SWITCH JUMP CASCADE ---");
		collect_switch_cases(node->body, hw_cond, &l_default);
		free_register(node->left->int_val);
		if (l_default != -1) emit_jmp(l_default);
		else                 emit_jmp(l_end);
		emit_comment("--- BEGIN SWITCH BODY EXECUTION ---");
		if (node->body) {
			emit_code(node->body);
		}
		emit_label(l_end);
		loop_stack_top--;
		break;
	}
	}
}