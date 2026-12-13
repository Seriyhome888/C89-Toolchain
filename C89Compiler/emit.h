#ifndef EMIT_H
#define EMIT_H

// FIX C4996: Disable Microsoft strict legacy string function warnings globally
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <stdio.h>
#include "pe_linker.h"

typedef enum {
	EMIT_MODE_ASM,
	EMIT_MODE_OBJ
} EmitMode;

typedef enum {
	HW_EAX = 0,
	HW_ECX = 1,
	HW_EDX = 2,
	HW_EBX = 3,
	HW_ESP = 4,
	HW_EBP = 5,
	HW_ESI = 6,
	HW_EDI = 7
} HwReg;

typedef enum {
	CC_E,   // == (sete / je)
	CC_NE,  // != (setne / jne)
	CC_L,   // <  signed (setl / jl)
	CC_LE,  // <= signed (setle / jle)
	CC_G,   // >  signed (setg / jg)
	CC_GE,  // >= signed (setge / jge)
	CC_B,   // <  unsigned / float (setb / jb)
	CC_BE,  // <= unsigned / float (setbe / jbe)
	CC_A,   // >  unsigned / float (seta / ja)
	CC_AE,  // >= unsigned / float (setae / jae)
	CC_P,   // parity / unordered NaN (setp / jp)
	CC_NP   // not parity / ordered (setnp / jnp)
} CondCode;

typedef struct {
	int is_symbol;          // 1 = [symbol + disp], 0 = [base_reg + disp]
	HwReg base_reg;         // Used when is_symbol == 0
	const char* sym_name;   // Used when is_symbol == 1
	int disp;               // Byte offset (signed)
} MemAddr;

MemAddr mem_ebp(int signed_offset);
MemAddr mem_reg(HwReg base, int disp);
MemAddr mem_sym(const char* label, int disp);

// Lifecycle & Directives
void emit_init(EmitMode mode);
void emit_set_obj_output(const char* filename);
void emit_begin_module(void);
void emit_end_module(void);
void emit_begin_func(const char* name, int is_static, int total_frame, int probe_lbl, int done_lbl);
void emit_capture_obj_module(PeObjModule* out_mod);
void emit_end_func(const char* name, int callee_cleanup_bytes); 
void emit_label(int label_id);
void emit_comment(const char* text);

// Debug Line, Function, and Local Symbol Tracking (.c89dbg map)
int emit_debug_func_begin(const char* name, const char* file, int start_line);
void emit_debug_func_end(int func_idx);
void emit_debug_line(const char* file, int line);
void emit_debug_local(int func_idx, const char* name, const char* type_name, int ebp_offset, int size);

// Inline Constant Helpers (for float/double negation and +/- 1.0)
void emit_inline_real4(const char* prefix, int id, double val);
void emit_inline_real8(const char* prefix, int id, double val);

// Data & Symbol Directives
void emit_begin_externs(void);
void emit_extern_proc(const char* name);
void emit_extern_data(const char* label, int elem_size, int is_float, int is_double);
void emit_begin_data_segment(void);
void emit_public_symbol(const char* label);
void emit_data_zeros(const char* label, int byte_count);
void emit_data_bytes(const char* label, const unsigned char* data, int len);
void emit_data_string_literal(int id, const char* str, int len);
void emit_data_reloc(const char* label, const char* target_label);
void emit_data_scalar(const char* label, int size, int is_float, int int_val, double float_val);

// Core GPR Instructions
void emit_mov_rr(HwReg dst, HwReg src);
void emit_mov_ri(HwReg dst, int imm);
void emit_mov_rm(HwReg dst, MemAddr addr, int size);
void emit_mov_mr(MemAddr addr, HwReg src, int size);
void emit_movsx_rm(HwReg dst, MemAddr addr, int src_size);
void emit_movzx_rm(HwReg dst, MemAddr addr, int src_size);
void emit_movsx_rr(HwReg dst, HwReg src, int src_size);
void emit_movzx_rr(HwReg dst, HwReg src, int src_size);
void emit_lea_rm(HwReg dst, MemAddr addr);
void emit_lea_sym_direct(HwReg dst, const char* sym_name); // lea reg, str_lbl_N
void emit_mov_sym_addr(HwReg dst, const char* sym_name);   // mov reg, offset sym

// ALU & Shifts
void emit_add_rr(HwReg dst, HwReg src);
void emit_add_ri(HwReg dst, int imm);
void emit_sub_rr(HwReg dst, HwReg src);
void emit_sub_ri(HwReg dst, int imm);
void emit_imul_rr(HwReg dst, HwReg src);
void emit_imul_ri(HwReg dst, int imm);
void emit_and_rr(HwReg dst, HwReg src);
void emit_and_ri(HwReg dst, int imm);
void emit_or_rr(HwReg dst, HwReg src);
void emit_xor_rr(HwReg dst, HwReg src);
void emit_shl_ri(HwReg dst, int imm);
void emit_shl_cl(HwReg dst);
void emit_shr_ri(HwReg dst, int imm);
void emit_shr_cl(HwReg dst);
void emit_sar_ri(HwReg dst, int imm);
void emit_sar_cl(HwReg dst);
void emit_neg_r(HwReg reg);
void emit_not_r(HwReg reg);
void emit_cdq(void);
void emit_idiv_r(HwReg divisor);
void emit_div_r(HwReg divisor);
void emit_idiv_m(MemAddr addr);
void emit_div_m(MemAddr addr);

// Comparisons & Branches
void emit_cmp_rr(HwReg lhs, HwReg rhs);
void emit_cmp_ri(HwReg lhs, int imm);
void emit_setcc(CondCode cc, HwReg dst_8bit);
void emit_jmp(int label_id);
void emit_jcc(CondCode cc, int label_id);

// Stack, Calls & Block Copy
void emit_push_r(HwReg reg);
void emit_pop_r(HwReg reg);
void emit_call_direct(const char* func_name);
void emit_call_indirect(HwReg target_reg);
void emit_func_epilogue_ret(int callee_cleanup_bytes);
void emit_rep_movsb(void);

// SSE2 & x87 Floating-Point Instructions
void emit_movss_xm(int xmm, MemAddr addr);
void emit_movsd_xm(int xmm, MemAddr addr);
void emit_movsd_mx(MemAddr addr, int xmm);
void emit_movd_xr(int xmm, HwReg src);
void emit_movd_rx(HwReg dst, int xmm);
void emit_addss_xx(int dst_xmm, int src_xmm);
void emit_subss_xx(int dst_xmm, int src_xmm);
void emit_mulss_xx(int dst_xmm, int src_xmm);
void emit_divss_xx(int dst_xmm, int src_xmm);
void emit_addss_xm(int dst_xmm, MemAddr addr);
void emit_subss_xm(int dst_xmm, MemAddr addr);
void emit_addsd_xx(int dst_xmm, int src_xmm);
void emit_subsd_xx(int dst_xmm, int src_xmm);
void emit_mulsd_xx(int dst_xmm, int src_xmm);
void emit_divsd_xx(int dst_xmm, int src_xmm);
void emit_addsd_xm(int dst_xmm, MemAddr addr);
void emit_subsd_xm(int dst_xmm, MemAddr addr);
void emit_mulsd_xm(int dst_xmm, MemAddr addr);
void emit_xorps_xx(int dst_xmm, int src_xmm);
void emit_xorpd_xx(int dst_xmm, int src_xmm);
void emit_comiss(int xmm1, int xmm2);
void emit_ucomiss(int xmm1, int xmm2);
void emit_comisd(int xmm1, int xmm2);
void emit_ucomisd(int xmm1, int xmm2);
void emit_cvtsi2ss(int dst_xmm, HwReg src);
void emit_cvttss2si(HwReg dst, int src_xmm);
void emit_cvtsi2sd(int dst_xmm, HwReg src);
void emit_cvttsd2si(HwReg dst, int src_xmm);
void emit_cvtss2sd(int dst_xmm, int src_xmm);
void emit_cvtsd2ss(int dst_xmm, int src_xmm);
void emit_fld_m32(MemAddr addr);
void emit_fld_m64(MemAddr addr);
void emit_fstp_m32(MemAddr addr);
void emit_fstp_m64(MemAddr addr);

#endif
