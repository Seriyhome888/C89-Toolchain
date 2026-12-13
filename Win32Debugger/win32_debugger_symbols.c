// win32_debugger_symbols.c — Standalone Win32/WOW64 Console Debugger with DbgHelp + .c89dbg Support
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>

#pragma comment(lib, "dbghelp.lib")
#include <dbghelp.h>

#include "../shared/c89dbg_reader.h"

#ifndef STATUS_WX86_BREAKPOINT
#define STATUS_WX86_BREAKPOINT ((DWORD)0x4000001FL)
#endif
#ifndef STATUS_WX86_SINGLE_STEP
#define STATUS_WX86_SINGLE_STEP ((DWORD)0x4000001EL)
#endif

#define MAX_BREAKPOINTS 64

// Symbol Tag definitions from CVCONST.H
enum SymTagEnum {
	SymTagNull, SymTagExe, SymTagCompiland, SymTagCompilandDetails, SymTagCompilandEnv,
	SymTagFunction, SymTagBlock, SymTagData, SymTagAnnotation, SymTagLabel,
	SymTagPublicSymbol, SymTagUDT, SymTagEnum, SymTagFunctionType, SymTagPointerType,
	SymTagArrayType, SymTagBaseType, SymTagTypedef, SymTagBaseClass, SymTagFriend,
	SymTagFunctionArgType, SymTagFuncDebugStart, SymTagFuncDebugEnd, SymTagUsingNamespace,
	SymTagVTableShape, SymTagVTable, SymTagCustom, SymTagThunk, SymTagCustomType,
	SymTagManagedType, SymTagDimension
};

typedef struct {
	void* address;
	BYTE original_byte;
	bool is_set;
	bool is_temporary;
	int src_line;
	char src_file[260];
} Breakpoint;

typedef struct {
	DWORD64 ip;
	DWORD64 sp;
	DWORD64 bp;
	DWORD   eflags;
	DWORD64 dr0;
	DWORD64 dr6;
	DWORD64 dr7;
	DWORD   ptr_size;
} TargetRegs;

// Global debugger states
Breakpoint g_breakpoints[MAX_BREAKPOINTS] = { 0 };
bool g_is_single_stepping = false;
bool g_symbols_initialized = false;
bool g_target_is_x86 = true;
bool g_loader_bp_seen = false;
int g_rearm_bp_idx = -1;
DWORD64 g_base_address = 0;
void* g_watched_address = NULL;
char g_target_exe_path[MAX_PATH] = { 0 };
C89DbgInfo g_c89dbg = { 0 };

typedef struct {
	const char* target_name;
	DWORD64 address;
	DWORD type_id;
	DWORD64 mod_base;
	DWORD flags;
	DWORD register_id;
	bool found;
} FindVariableContext;

bool ReadTargetMemory(void* process_handle, void* address, void* buffer, size_t size)
{
	SIZE_T bytes_read = 0;
	return ReadProcessMemory((HANDLE)process_handle, address, buffer, size, &bytes_read) && (bytes_read == size);
}

bool WriteTargetMemory(void* process_handle, void* address, const void* buffer, size_t size)
{
	HANDLE hProc = (HANDLE)process_handle;
	DWORD old_prot = 0;
	bool changed_prot = VirtualProtectEx(hProc, address, size, PAGE_EXECUTE_READWRITE, &old_prot) != FALSE;
	SIZE_T bytes_written = 0;
	bool ok = WriteProcessMemory(hProc, address, buffer, size, &bytes_written) && (bytes_written == size);
	if (changed_prot) {
		DWORD dummy = 0;
		VirtualProtectEx(hProc, address, size, old_prot, &dummy);
	}
	if (ok) {
		FlushInstructionCache(hProc, address, size);
	}
	return ok;
}

static bool DetectTargetIsX86(HANDLE process_handle, DWORD64 base_addr)
{
#ifdef _WIN64
	BOOL is_wow64 = FALSE;
	if (IsWow64Process(process_handle, &is_wow64) && is_wow64) {
		return true;
	}
	if (base_addr != 0) {
		BYTE hdr[0x200] = { 0 };
		if (ReadTargetMemory(process_handle, (void*)(ULONG_PTR)base_addr, hdr, sizeof(hdr))) {
			if (hdr[0] == 'M' && hdr[1] == 'Z') {
				DWORD pe_off = *(DWORD*)(hdr + 0x3C);
				if (pe_off + 6 < sizeof(hdr)) {
					WORD machine = *(WORD*)(hdr + pe_off + 4);
					if (machine == 0x014C) return true;
					if (machine == 0x8664) return false;
				}
			}
		}
	}
	return false;
#else
	(void)process_handle;
	(void)base_addr;
	return true;
#endif
}

static bool GetTargetRegs(HANDLE thread_handle, TargetRegs* out)
{
	memset(out, 0, sizeof(*out));
#ifdef _WIN64
	if (g_target_is_x86) {
		WOW64_CONTEXT wctx;
		memset(&wctx, 0, sizeof(wctx));
		wctx.ContextFlags = WOW64_CONTEXT_FULL | WOW64_CONTEXT_DEBUG_REGISTERS;
		if (!Wow64GetThreadContext(thread_handle, &wctx)) return false;
		out->ip = (DWORD64)wctx.Eip;
		out->sp = (DWORD64)wctx.Esp;
		out->bp = (DWORD64)wctx.Ebp;
		out->eflags = wctx.EFlags;
		out->dr0 = (DWORD64)wctx.Dr0;
		out->dr6 = (DWORD64)wctx.Dr6;
		out->dr7 = (DWORD64)wctx.Dr7;
		out->ptr_size = 4;
		return true;
	}
	CONTEXT ctx;
	memset(&ctx, 0, sizeof(ctx));
	ctx.ContextFlags = CONTEXT_FULL | CONTEXT_DEBUG_REGISTERS;
	if (!GetThreadContext(thread_handle, &ctx)) return false;
	out->ip = ctx.Rip;
	out->sp = ctx.Rsp;
	out->bp = ctx.Rbp;
	out->eflags = ctx.EFlags;
	out->dr0 = ctx.Dr0;
	out->dr6 = ctx.Dr6;
	out->dr7 = ctx.Dr7;
	out->ptr_size = 8;
	return true;
#else
	CONTEXT ctx;
	memset(&ctx, 0, sizeof(ctx));
	ctx.ContextFlags = CONTEXT_FULL | CONTEXT_DEBUG_REGISTERS;
	if (!GetThreadContext(thread_handle, &ctx)) return false;
	out->ip = (DWORD64)ctx.Eip;
	out->sp = (DWORD64)ctx.Esp;
	out->bp = (DWORD64)ctx.Ebp;
	out->eflags = ctx.EFlags;
	out->dr0 = (DWORD64)ctx.Dr0;
	out->dr6 = (DWORD64)ctx.Dr6;
	out->dr7 = (DWORD64)ctx.Dr7;
	out->ptr_size = 4;
	return true;
#endif
}

static bool SetTargetIPAndTF(HANDLE thread_handle, bool set_ip, DWORD64 new_ip, bool change_tf, bool tf_enable)
{
#ifdef _WIN64
	if (g_target_is_x86) {
		WOW64_CONTEXT wctx;
		memset(&wctx, 0, sizeof(wctx));
		wctx.ContextFlags = WOW64_CONTEXT_CONTROL;
		if (!Wow64GetThreadContext(thread_handle, &wctx)) return false;
		if (set_ip) wctx.Eip = (DWORD)new_ip;
		if (change_tf) {
			if (tf_enable) wctx.EFlags |= 0x100;
			else wctx.EFlags &= ~0x100;
		}
		return Wow64SetThreadContext(thread_handle, &wctx) != FALSE;
	}
	CONTEXT ctx;
	memset(&ctx, 0, sizeof(ctx));
	ctx.ContextFlags = CONTEXT_CONTROL;
	if (!GetThreadContext(thread_handle, &ctx)) return false;
	if (set_ip) ctx.Rip = new_ip;
	if (change_tf) {
		if (tf_enable) ctx.EFlags |= 0x100;
		else ctx.EFlags &= ~0x100;
	}
	return SetThreadContext(thread_handle, &ctx) != FALSE;
#else
	CONTEXT ctx;
	memset(&ctx, 0, sizeof(ctx));
	ctx.ContextFlags = CONTEXT_CONTROL;
	if (!GetThreadContext(thread_handle, &ctx)) return false;
	if (set_ip) ctx.Eip = (DWORD)new_ip;
	if (change_tf) {
		if (tf_enable) ctx.EFlags |= 0x100;
		else ctx.EFlags &= ~0x100;
	}
	return SetThreadContext(thread_handle, &ctx) != FALSE;
#endif
}

static void PrintCurrentLocation(HANDLE process_handle, DWORD64 ip)
{
	DWORD64 base = g_base_address ? g_base_address : (DWORD64)g_c89dbg.image_base;
	if (g_c89dbg.loaded && ip >= base) {
		uint32_t rva = (uint32_t)(ip - base);
		const C89DbgFunc* fn = c89dbg_find_func_by_rva(&g_c89dbg, rva);
		const char* file = NULL;
		int line = 0;
		if (c89dbg_find_addr_line(&g_c89dbg, rva, &file, &line)) {
			printf("    Location: %s() at %s:%d (0x%I64X)\n",
				fn ? fn->name : "?", file ? c89dbg_basename(file) : "?", line, ip);
			return;
		}
	}
	if (g_symbols_initialized) {
		IMAGEHLP_LINE64 li;
		memset(&li, 0, sizeof(li));
		li.SizeOfStruct = sizeof(li);
		DWORD disp = 0;
		if (SymGetLineFromAddr64(process_handle, ip, &disp, &li)) {
			printf("    Location: %s:%lu (0x%I64X)\n",
				li.FileName ? c89dbg_basename(li.FileName) : "?", li.LineNumber, ip);
		}
	}
}

void DumpSymbolData(HANDLE process_handle, DWORD64 mod_base, DWORD type_id, DWORD64 absolute_address, DWORD flags, const char* sym_name)
{
	(void)flags;
	DWORD sym_tag = 0;
	SymGetTypeInfo(process_handle, mod_base, type_id, TI_GET_SYMTAG, &sym_tag);

	// --- CASE 1: Arrays ---
	if (sym_tag == SymTagArrayType)
	{
		DWORD count = 0;
		DWORD type_id_child = 0;
		DWORD64 element_size = 0;

		SymGetTypeInfo(process_handle, mod_base, type_id, TI_GET_COUNT, &count);
		SymGetTypeInfo(process_handle, mod_base, type_id, TI_GET_TYPEID, &type_id_child);
		SymGetTypeInfo(process_handle, mod_base, type_id_child, TI_GET_LENGTH, &element_size);

		if (count == 0) count = 5;
		if (element_size == 0 || element_size > 8) element_size = 4;

		printf("    %s = [ ", sym_name);
		for (DWORD i = 0; i < count; i++)
		{
			int element_val = 0;
			void* elem_addr = (BYTE*)(ULONG_PTR)absolute_address + (i * element_size);

			if (ReadTargetMemory(process_handle, elem_addr, &element_val, (size_t)element_size))
			{
				printf("%d ", element_val);
			}
			else
			{
				break;
			}
		}

		printf("] (Array of %lu elements)\n", count);
		return;
	}

	// --- CASE 2: Structs and Unions (UDT) ---
	if (sym_tag == SymTagUDT)
	{
		DWORD children_count = 0;
		SymGetTypeInfo(process_handle, mod_base, type_id, TI_GET_CHILDRENCOUNT, &children_count);

		printf("    %s = Struct/Union (Members: %lu) at 0x%I64X:\n    {\n", sym_name, children_count, absolute_address);
		if (children_count == 0)
		{
			printf("        <empty>\n    }\n");
			return;
		}

		DWORD find_children_size = sizeof(TI_FINDCHILDREN_PARAMS) + (children_count * sizeof(ULONG));
		TI_FINDCHILDREN_PARAMS* pParams = (TI_FINDCHILDREN_PARAMS*)malloc(find_children_size);
		if (!pParams) return;

		ZeroMemory(pParams, find_children_size);
		pParams->Count = children_count;

		if (SymGetTypeInfo(process_handle, mod_base, type_id, TI_FINDCHILDREN, pParams))
		{
			for (DWORD i = 0; i < children_count; i++)
			{
				ULONG child_id = pParams->ChildId[i];
				WCHAR* child_name_w = NULL;
				DWORD member_offset = 0;
				DWORD member_type_id = 0;
				DWORD64 member_size = 0;
				DWORD member_sym_tag = 0;

				SymGetTypeInfo(process_handle, mod_base, child_id, TI_GET_SYMNAME, &child_name_w);
				SymGetTypeInfo(process_handle, mod_base, child_id, TI_GET_OFFSET, &member_offset);
				SymGetTypeInfo(process_handle, mod_base, child_id, TI_GET_TYPEID, &member_type_id);
				SymGetTypeInfo(process_handle, mod_base, member_type_id, TI_GET_LENGTH, &member_size);
				SymGetTypeInfo(process_handle, mod_base, member_type_id, TI_GET_SYMTAG, &member_sym_tag);

				void* member_absolute_addr = (BYTE*)(ULONG_PTR)absolute_address + member_offset;

				if (child_name_w)
				{
					wprintf(L"        .%ls [Offset: +%lu, Size: %I64u]: ", child_name_w, member_offset, member_size);

					if (member_sym_tag == SymTagBaseType)
					{
						long long scalar_value = 0;
						if (ReadTargetMemory(process_handle, member_absolute_addr, &scalar_value, (size_t)member_size))
						{
							if (member_size == 1) printf("%d\n", (char)scalar_value);
							else if (member_size == 2) printf("%d\n", (short)scalar_value);
							else if (member_size == 4) printf("%d\n", (int)scalar_value);
							else printf("%I64d\n", scalar_value);
						}
						else printf("<failed read>\n");
					}
					else if (member_sym_tag == SymTagPointerType)
					{
						DWORD64 target_pointer_value = 0;
						size_t psz = g_target_is_x86 ? 4 : (size_t)member_size;
						if (ReadTargetMemory(process_handle, member_absolute_addr, &target_pointer_value, psz))
						{
							if (g_target_is_x86) target_pointer_value &= 0xFFFFFFFFULL;
							DWORD ptr_child_type_id = 0;
							DWORD64 ptr_child_size = 0;
							SymGetTypeInfo(process_handle, mod_base, member_type_id, TI_GET_TYPEID, &ptr_child_type_id);
							SymGetTypeInfo(process_handle, mod_base, ptr_child_type_id, TI_GET_LENGTH, &ptr_child_size);

							if (ptr_child_size == 1)
							{
								char str_buffer[64] = { 0 };
								bool read_any = false;
								for (size_t k = 0; k < sizeof(str_buffer) - 1; k++)
								{
									char b = 0;
									if (ReadTargetMemory(process_handle, (void*)((DWORD_PTR)target_pointer_value + k), &b, 1))
									{
										read_any = true;
										str_buffer[k] = b;
										if (b == '\0') break;
									}
									else break;
								}
								if (read_any) printf("0x%I64X -> \"%s\"\n", target_pointer_value, str_buffer);
								else printf("0x%I64X -> <unmapped>\n", target_pointer_value);
							}
							else
							{
								printf("0x%I64X -> points to size %I64u\n", target_pointer_value, ptr_child_size);
							}
						}
						else printf("<failed read pointer>\n");
					}
					else printf("<complex child struct>\n");

					LocalFree(child_name_w);
				}
			}
		}
		printf("    }\n");
		free(pParams);
		return;
	}

	// --- CASE 3: Pointers and Scalars ---
	DWORD child_type_id = 0;
	DWORD64 child_size = 0;
	SymGetTypeInfo(process_handle, mod_base, type_id, TI_GET_TYPEID, &child_type_id);
	SymGetTypeInfo(process_handle, mod_base, child_type_id, TI_GET_LENGTH, &child_size);

	if (sym_tag == SymTagPointerType)
	{
		DWORD64 target_pointer_value = 0;
		size_t psz = g_target_is_x86 ? 4 : sizeof(void*);
		if (ReadTargetMemory(process_handle, (void*)(ULONG_PTR)absolute_address, &target_pointer_value, psz))
		{
			if (g_target_is_x86) target_pointer_value &= 0xFFFFFFFFULL;
			if (child_size == 1)
			{
				char str_buffer[64] = { 0 };
				for (size_t k = 0; k < sizeof(str_buffer) - 1; k++)
				{
					char b = 0;
					if (ReadTargetMemory(process_handle, (void*)((DWORD_PTR)target_pointer_value + k), &b, 1))
					{
						str_buffer[k] = b;
						if (b == '\0') break;
					}
					else break;
				}
				printf("    %s (char*) = 0x%I64X -> \"%s\"\n", sym_name, target_pointer_value, str_buffer);
			}
			else
			{
				printf("    %s (pointer) = 0x%I64X\n", sym_name, target_pointer_value);
			}
		}
		return;
	}

	int scalar_value = 0;
	if (ReadTargetMemory(process_handle, (void*)(ULONG_PTR)absolute_address, &scalar_value, sizeof(scalar_value)))
	{
		printf("    %s = %d\n", sym_name, scalar_value);
	}
}

typedef struct {
	HANDLE process_handle;
	TargetRegs regs;
	DWORD64 mod_base;
	int count;
} DumpLocalsContext;

BOOL CALLBACK EnumAllLocalsCallback(PSYMBOL_INFO pSymInfo, ULONG SymbolSize, PVOID UserContext)
{
	(void)SymbolSize;
	DumpLocalsContext* context = (DumpLocalsContext*)UserContext;

	if (pSymInfo->Flags & SYMFLAG_CLR_TOKEN) return TRUE;
	if (pSymInfo->Flags & SYMFLAG_FUNCTION) return TRUE;

	DWORD64 absolute_address = 0;

	if (pSymInfo->Flags & SYMFLAG_REGREL) {
		int signed_displacement = (int)(pSymInfo->Address & 0xFFFFFFFF);
		if (g_target_is_x86) {
			int ebp_base = (int)(DWORD)context->regs.bp;
			int esp_base = (int)(DWORD)context->regs.sp;
			if (pSymInfo->Register == 21 || pSymInfo->Register == 23 || pSymInfo->Register == 7) {
				absolute_address = (DWORD64)(DWORD)(esp_base + signed_displacement);
			}
			else {
				absolute_address = (DWORD64)(DWORD)(ebp_base + signed_displacement);
			}
		}
		else {
			if (pSymInfo->Register == 335 || pSymInfo->Register == 23 || pSymInfo->Register == 7) {
				absolute_address = (DWORD64)((int64_t)context->regs.sp + (int64_t)signed_displacement);
			}
			else {
				absolute_address = (DWORD64)((int64_t)context->regs.bp + (int64_t)signed_displacement);
			}
		}
	}
	else if (pSymInfo->Flags & SYMFLAG_REGISTER) {
		printf("    %s = <Stored inside CPU register>\n", pSymInfo->Name);
		context->count++;
		return TRUE;
	}
	else {
		absolute_address = pSymInfo->Address;
	}

	context->count++;
	DumpSymbolData(context->process_handle, pSymInfo->ModBase, pSymInfo->TypeIndex, absolute_address, pSymInfo->Flags, pSymInfo->Name);
	return TRUE;
}

void PrintLocalVariables(HANDLE process_handle, HANDLE thread_handle)
{
	TargetRegs regs;
	if (!GetTargetRegs(thread_handle, &regs)) return;

	printf("[*] Dumping all local variables inside active stack layer:\n");

	if (g_symbols_initialized) {
		IMAGEHLP_STACK_FRAME sf = { 0 };
		sf.InstructionOffset = regs.ip;
		sf.FrameOffset = regs.bp;
		sf.StackOffset = regs.sp;
		SymSetContext(process_handle, &sf, NULL);

		DumpLocalsContext context = { process_handle, regs, 0, 0 };
		if (SymEnumSymbols(process_handle, 0, NULL, EnumAllLocalsCallback, &context) && context.count > 0) {
			return;
		}
	}

	if (g_c89dbg.loaded) {
		DWORD64 base = g_base_address ? g_base_address : (DWORD64)g_c89dbg.image_base;
		uint32_t rva = (regs.ip >= base) ? (uint32_t)(regs.ip - base) : 0;
		const C89DbgFunc* fn = c89dbg_find_func_by_rva(&g_c89dbg, rva);
		if (fn) {
			int found = 0;
			int32_t ebp_base = (int32_t)(DWORD)regs.bp;
			for (int i = 0; i < g_c89dbg.local_count; i++) {
				const C89DbgLocal* loc = &g_c89dbg.locals[i];
				if (loc->func_index != fn->index) continue;
				found++;
				DWORD32 addr32 = (DWORD32)(ebp_base + loc->ebp_offset);
				int32_t val = 0;
				if (strstr(loc->type_name, "*") != NULL) {
					DWORD32 ptr32 = 0;
					if (ReadTargetMemory(process_handle, (void*)(ULONG_PTR)addr32, &ptr32, 4)) {
						printf("    %s (%s) @ 0x%08X = 0x%08X\n", loc->name, loc->type_name, addr32, ptr32);
					}
				}
				else if (loc->size == 1) {
					signed char c = 0;
					if (ReadTargetMemory(process_handle, (void*)(ULONG_PTR)addr32, &c, 1)) {
						printf("    %s (%s) @ 0x%08X = %d\n", loc->name, loc->type_name, addr32, (int)c);
					}
				}
				else if (loc->size == 2) {
					short s = 0;
					if (ReadTargetMemory(process_handle, (void*)(ULONG_PTR)addr32, &s, 2)) {
						printf("    %s (%s) @ 0x%08X = %d\n", loc->name, loc->type_name, addr32, (int)s);
					}
				}
				else {
					if (ReadTargetMemory(process_handle, (void*)(ULONG_PTR)addr32, &val, 4)) {
						printf("    %s (%s) @ 0x%08X = %d (0x%08X)\n", loc->name, loc->type_name, addr32, val, (unsigned int)val);
					}
				}
			}
			if (found > 0) return;
		}
	}

	printf("    <no local symbols available at current IP>\n");
}

BOOL CALLBACK EnumSymbolsCallback(PSYMBOL_INFO pSymInfo, ULONG SymbolSize, PVOID UserContext)
{
	(void)SymbolSize;
	FindVariableContext* context = (FindVariableContext*)UserContext;
	if (strcmp(pSymInfo->Name, context->target_name) == 0)
	{
		context->address = pSymInfo->Address;
		context->type_id = pSymInfo->TypeIndex;
		context->mod_base = pSymInfo->ModBase;
		context->flags = pSymInfo->Flags;
		context->register_id = pSymInfo->Register;
		context->found = true;
		return FALSE;
	}
	return TRUE;
}

bool AddBreakpointExtended(HANDLE process_handle, void* address, bool is_temp, const char* file, int line)
{
	for (int i = 0; i < MAX_BREAKPOINTS; i++)
	{
		if (g_breakpoints[i].is_set && g_breakpoints[i].address == address) return true;
	}
	for (int i = 0; i < MAX_BREAKPOINTS; i++)
	{
		if (!g_breakpoints[i].is_set)
		{
			BYTE original = 0;
			if (ReadTargetMemory(process_handle, address, &original, 1))
			{
				BYTE int3_opcode = 0xCC;
				if (WriteTargetMemory(process_handle, address, &int3_opcode, 1))
				{
					g_breakpoints[i].address = address;
					g_breakpoints[i].original_byte = original;
					g_breakpoints[i].is_set = true;
					g_breakpoints[i].is_temporary = is_temp;
					g_breakpoints[i].src_line = line;
					g_breakpoints[i].src_file[0] = '\0';
					if (file) strncpy(g_breakpoints[i].src_file, file, sizeof(g_breakpoints[i].src_file) - 1);
					return true;
				}
			}
			break;
		}
	}
	return false;
}

bool AddBreakpoint(HANDLE process_handle, void* address)
{
	return AddBreakpointExtended(process_handle, address, false, NULL, 0);
}

void SetSingleStepTrap(HANDLE thread_handle, bool enable)
{
	SetTargetIPAndTF(thread_handle, false, 0, true, enable);
}

bool ResolveVariableDetails(HANDLE process_handle, HANDLE thread_handle, const char* var_name, DWORD64* out_address, DWORD* out_type_id, DWORD64* out_mod_base)
{
	TargetRegs regs;
	if (!GetTargetRegs(thread_handle, &regs)) return false;

	if (g_symbols_initialized) {
		IMAGEHLP_STACK_FRAME sf = { 0 };
		sf.InstructionOffset = regs.ip;
		sf.FrameOffset = regs.bp;
		sf.StackOffset = regs.sp;
		SymSetContext(process_handle, &sf, NULL);

		FindVariableContext search_ctx = { var_name, 0, 0, 0, 0, 0, false };
		if (SymEnumSymbols(process_handle, 0, NULL, EnumSymbolsCallback, &search_ctx) && search_ctx.found)
		{
			*out_type_id = search_ctx.type_id;
			*out_mod_base = search_ctx.mod_base;

			if (search_ctx.flags & SYMFLAG_REGREL)
			{
				int signed_displacement = (int)(search_ctx.address & 0xFFFFFFFF);
				if (g_target_is_x86) {
					int ebp_base = (int)(DWORD)regs.bp;
					int esp_base = (int)(DWORD)regs.sp;
					if (search_ctx.register_id == 21 || search_ctx.register_id == 23 || search_ctx.register_id == 7) {
						*out_address = (DWORD64)(DWORD)(esp_base + signed_displacement);
					}
					else {
						*out_address = (DWORD64)(DWORD)(ebp_base + signed_displacement);
					}
				}
				else {
					if (search_ctx.register_id == 335 || search_ctx.register_id == 23 || search_ctx.register_id == 7) {
						*out_address = (DWORD64)((int64_t)regs.sp + (int64_t)signed_displacement);
					}
					else {
						*out_address = (DWORD64)((int64_t)regs.bp + (int64_t)signed_displacement);
					}
				}
				return true;
			}

			if (search_ctx.flags & SYMFLAG_REGISTER)
			{
				printf("[-] Variable '%s' is stored purely inside a register and has no memory address.\n", var_name);
				return false;
			}

			*out_address = search_ctx.address;
			return true;
		}
	}

	if (g_c89dbg.loaded) {
		DWORD64 base = g_base_address ? g_base_address : (DWORD64)g_c89dbg.image_base;
		uint32_t rva = (regs.ip >= base) ? (uint32_t)(regs.ip - base) : 0;
		const C89DbgFunc* fn = c89dbg_find_func_by_rva(&g_c89dbg, rva);
		if (fn) {
			for (int i = 0; i < g_c89dbg.local_count; i++) {
				const C89DbgLocal* loc = &g_c89dbg.locals[i];
				if (loc->func_index == fn->index && strcmp(loc->name, var_name) == 0) {
					int32_t ebp_base = (int32_t)(DWORD)regs.bp;
					*out_address = (DWORD64)(DWORD)(ebp_base + loc->ebp_offset);
					*out_type_id = 0;
					*out_mod_base = 0;
					return true;
				}
			}
		}
	}
	return false;
}

void PrintVariableByName(HANDLE process_handle, HANDLE thread_handle, const char* express)
{
	bool dereference = false;
	const char* var_name = express;

	if (*express == '*') {
		dereference = true;
		var_name = express + 1;
	}

	DWORD64 absolute_address = 0;
	DWORD type_id = 0;
	DWORD64 mod_base = 0;

	if (!ResolveVariableDetails(process_handle, thread_handle, var_name, &absolute_address, &type_id, &mod_base))
	{
		printf("[-] Symbol variable '%s' could not be resolved in the current active local stack frame layer.\n", var_name);
		return;
	}

	if (mod_base == 0 && type_id == 0) {
		if (dereference) {
			DWORD32 ptr_val = 0;
			if (ReadTargetMemory(process_handle, (void*)(ULONG_PTR)absolute_address, &ptr_val, 4)) {
				int val = 0;
				if (ReadTargetMemory(process_handle, (void*)(ULONG_PTR)ptr_val, &val, 4)) {
					printf("[+] *%s (at 0x%08X) value: %d (0x%08X)\n", var_name, ptr_val, val, (unsigned int)val);
					return;
				}
			}
		}
		else {
			int scalar_value = 0;
			if (ReadTargetMemory(process_handle, (void*)(ULONG_PTR)absolute_address, &scalar_value, sizeof(scalar_value))) {
				printf("[+] Variable '%s' (at 0x%I64X) value: %d\n", var_name, absolute_address, scalar_value);
				return;
			}
		}
		printf("[-] Failed to read memory for '%s' at 0x%I64X\n", var_name, absolute_address);
		return;
	}

	DWORD sym_tag = 0;
	SymGetTypeInfo(process_handle, mod_base, type_id, TI_GET_SYMTAG, &sym_tag);

	if (sym_tag == SymTagArrayType)
	{
		DWORD count = 0;
		DWORD type_id_child = 0;
		SymGetTypeInfo(process_handle, mod_base, type_id, TI_GET_COUNT, &count);
		SymGetTypeInfo(process_handle, mod_base, type_id, TI_GET_TYPEID, &type_id_child);

		if (count == 0) count = 5;

		printf("[+] Variable '%s' resolved as Array (Elements: %lu) at Stack Pointer 0x%I64X:\n", var_name, count, absolute_address);
		printf("    Values: [ ");
		for (DWORD i = 0; i < count; i++) {
			int element_val = 0;
			void* elem_addr = (BYTE*)(ULONG_PTR)absolute_address + (i * sizeof(int));
			ReadTargetMemory(process_handle, elem_addr, &element_val, sizeof(element_val));
			printf("%d ", element_val);
		}
		printf("]\n");
		return;
	}

	if (sym_tag == SymTagPointerType || dereference)
	{
		DWORD64 target_pointer_value = 0;
		size_t psz = g_target_is_x86 ? 4 : sizeof(void*);
		if (!ReadTargetMemory(process_handle, (void*)(ULONG_PTR)absolute_address, &target_pointer_value, psz))
		{
			printf("[-] Failed to read pointer variable base value.\n");
			return;
		}
		if (g_target_is_x86) target_pointer_value &= 0xFFFFFFFFULL;

		DWORD child_type_id = 0;
		DWORD64 child_size = 0;
		SymGetTypeInfo(process_handle, mod_base, type_id, TI_GET_TYPEID, &child_type_id);
		SymGetTypeInfo(process_handle, mod_base, child_type_id, TI_GET_LENGTH, &child_size);

		if (child_size == 1 && !dereference)
		{
			char str_buffer[256] = { 0 };
			bool read_success = false;
			size_t bytes_gathered = 0;

			for (size_t i = 0; i < sizeof(str_buffer) - 1; i++)
			{
				char single_byte = 0;
				void* current_ptr = (BYTE*)(ULONG_PTR)target_pointer_value + i;

				if (ReadTargetMemory(process_handle, current_ptr, &single_byte, 1))
				{
					read_success = true;
					str_buffer[i] = single_byte;
					bytes_gathered++;
					if (single_byte == '\0') break;
				}
				else
				{
					break;
				}
			}

			if (read_success && bytes_gathered > 0)
			{
				printf("[+] Variable '%s' (char*) points to string: \"%s\" (at 0x%I64X)\n",
					var_name, str_buffer, target_pointer_value);
			}
			else
			{
				DWORD err = GetLastError();
				printf("[-] Complete failure reading string at 0x%I64X. Win32 Error Code: %lu\n",
					target_pointer_value, err);
			}
			return;
		}

		DWORD elements_to_print = 4;
		DWORD child_sym_tag = 0;
		SymGetTypeInfo(process_handle, mod_base, child_type_id, TI_GET_SYMTAG, &child_sym_tag);

		if (child_sym_tag == SymTagBaseType || dereference)
		{
			elements_to_print = 1;
		}
		if (child_size == 0 || child_size > 8) child_size = 4;

		if (elements_to_print == 1)
		{
			int scalar_val = 0;
			if (ReadTargetMemory(process_handle, (void*)(ULONG_PTR)target_pointer_value, &scalar_val, (size_t)child_size))
			{
				printf("[+] Variable '%s' (int*) points to value: %d (at 0x%I64X)\n", var_name, scalar_val, target_pointer_value);
			}
			else
			{
				printf("[-] Failed to read pointer destination memory at 0x%I64X\n", target_pointer_value);
			}
		}
		else
		{
			printf("[+] Variable '%s' resolved as Dynamic Array at 0x%I64X:\n", var_name, target_pointer_value);
			printf("    Values: [ ");
			for (DWORD i = 0; i < elements_to_print; i++)
			{
				void* elem_addr = (BYTE*)(ULONG_PTR)target_pointer_value + (i * child_size);
				int scalar_val = 0;
				if (ReadTargetMemory(process_handle, elem_addr, &scalar_val, (size_t)child_size))
				{
					printf("%d ", scalar_val);
				}
				else
				{
					break;
				}
			}
			printf("... ]\n");
		}
		return;
	}

	if (sym_tag == SymTagUDT)
	{
		DWORD children_count = 0;
		SymGetTypeInfo(process_handle, mod_base, type_id, TI_GET_CHILDRENCOUNT, &children_count);

		printf("[+] Variable '%s' resolved as Struct/Union (Members: %lu) at 0x%I64X:\n", var_name, children_count, absolute_address);

		if (children_count == 0)
		{
			printf("    { <empty or opaque type> }\n");
			return;
		}

		DWORD find_children_size = sizeof(TI_FINDCHILDREN_PARAMS) + (children_count * sizeof(ULONG));
		TI_FINDCHILDREN_PARAMS* pParams = (TI_FINDCHILDREN_PARAMS*)malloc(find_children_size);
		if (!pParams) return;

		ZeroMemory(pParams, find_children_size);
		pParams->Count = children_count;
		pParams->Start = 0;

		if (SymGetTypeInfo(process_handle, mod_base, type_id, TI_FINDCHILDREN, pParams))
		{
			printf("    {\n");

			for (DWORD i = 0; i < children_count; i++)
			{
				ULONG child_id = pParams->ChildId[i];

				WCHAR* child_name_w = NULL;
				SymGetTypeInfo(process_handle, mod_base, child_id, TI_GET_SYMNAME, &child_name_w);

				DWORD member_offset = 0;
				SymGetTypeInfo(process_handle, mod_base, child_id, TI_GET_OFFSET, &member_offset);

				DWORD member_type_id = 0;
				DWORD64 member_size = 0;
				SymGetTypeInfo(process_handle, mod_base, child_id, TI_GET_TYPEID, &member_type_id);
				SymGetTypeInfo(process_handle, mod_base, member_type_id, TI_GET_LENGTH, &member_size);

				DWORD member_sym_tag = 0;
				SymGetTypeInfo(process_handle, mod_base, member_type_id, TI_GET_SYMTAG, &member_sym_tag);

				void* member_absolute_addr = (BYTE*)(ULONG_PTR)absolute_address + member_offset;

				if (child_name_w)
				{
					wprintf(L"        .%ls [Offset: +%lu, Size: %I64u]: ", child_name_w, member_offset, member_size);

					if (member_sym_tag == SymTagBaseType)
					{
						long long scalar_value = 0;
						if (ReadTargetMemory(process_handle, member_absolute_addr, &scalar_value, (size_t)member_size))
						{
							if (member_size == 1) printf("%d\n", (char)scalar_value);
							else if (member_size == 2) printf("%d\n", (short)scalar_value);
							else if (member_size == 4) printf("%d\n", (int)scalar_value);
							else printf("%I64d\n", scalar_value);
						}
						else
						{
							printf("<failed to read base type>\n");
						}
					}
					else if (member_sym_tag == SymTagPointerType)
					{
						DWORD64 target_pointer_value = 0;
						size_t psz = g_target_is_x86 ? 4 : (size_t)member_size;
						if (ReadTargetMemory(process_handle, member_absolute_addr, &target_pointer_value, psz))
						{
							if (g_target_is_x86) target_pointer_value &= 0xFFFFFFFFULL;

							DWORD ptr_child_type_id = 0;
							DWORD64 ptr_child_size = 0;
							SymGetTypeInfo(process_handle, mod_base, member_type_id, TI_GET_TYPEID, &ptr_child_type_id);
							SymGetTypeInfo(process_handle, mod_base, ptr_child_type_id, TI_GET_LENGTH, &ptr_child_size);

							if (ptr_child_size == 1)
							{
								char str_buffer[256] = { 0 };
								bool read_any = false;

								for (size_t k = 0; k < sizeof(str_buffer) - 1; k++)
								{
									char b = 0;
									void* source_char_addr = (void*)((DWORD_PTR)target_pointer_value + k);

									if (ReadTargetMemory(process_handle, source_char_addr, &b, 1))
									{
										read_any = true;
										str_buffer[k] = b;
										if (b == '\0') break;
									}
									else
									{
										break;
									}
								}

								if (read_any) printf("0x%I64X -> \"%s\"\n", target_pointer_value, str_buffer);
								else printf("0x%I64X -> <unmapped/empty string>\n", target_pointer_value);
							}
							else
							{
								printf("0x%I64X -> pointing to type size %I64u\n", target_pointer_value, ptr_child_size);
							}
						}
						else
						{
							printf("<failed to read pointer address>\n");
						}
					}
					else
					{
						printf("<complex UDT nested structure>\n");
					}
				}

				if (child_name_w)
				{
					LocalFree(child_name_w);
				}
			}
			printf("    }\n");
		}

		free(pParams);
		return;
	}

	int scalar_value = 0;
	if (ReadTargetMemory(process_handle, (void*)(ULONG_PTR)absolute_address, &scalar_value, sizeof(scalar_value)))
	{
		printf("[+] Variable '%s' (at 0x%I64X) value: %d\n", var_name, absolute_address, scalar_value);
	}
}

void ModifyVariableByName(HANDLE process_handle, HANDLE thread_handle, const char* var_name, int new_value)
{
	DWORD64 absolute_address = 0;
	DWORD type_id = 0;
	DWORD64 mod_base = 0;

	if (ResolveVariableDetails(process_handle, thread_handle, var_name, &absolute_address, &type_id, &mod_base))
	{
		if (WriteTargetMemory(process_handle, (void*)(ULONG_PTR)absolute_address, &new_value, sizeof(new_value)))
		{
			printf("[+] Successfully patched '%s' to value: %d\n", var_name, new_value);
		}
	}
	else {
		printf("[-] Variable '%s' not found in active frame.\n", var_name);
	}
}

void SetLineBreakpoint(HANDLE process_handle, const char* filename, int line_number)
{
	/* 1. Try .c89dbg sidecar line/function map first */
	if (g_c89dbg.loaded) {
		DWORD64 base = g_base_address ? g_base_address : (DWORD64)g_c89dbg.image_base;
		if (line_number > 0) {
			uint32_t rva = 0;
			int actual_line = 0;
			if (c89dbg_find_line_rva(&g_c89dbg, filename, line_number, &rva, &actual_line)) {
				void* bp_addr = (void*)(ULONG_PTR)(base + rva);
				if (AddBreakpointExtended(process_handle, bp_addr, false, filename, actual_line)) {
					printf("[+] Set line breakpoint at %s:%d (resolved line %d, Address: 0x%p)\n",
						filename ? filename : "*", line_number, actual_line, bp_addr);
					return;
				}
			}
		}
		else if (filename && filename[0]) {
			const C89DbgFunc* fn = c89dbg_find_func_by_name(&g_c89dbg, filename);
			if (fn) {
				void* bp_addr = (void*)(ULONG_PTR)(base + fn->start_rva);
				if (AddBreakpointExtended(process_handle, bp_addr, false, fn->file, fn->start_line)) {
					printf("[+] Set function breakpoint at %s() (%s:%d, Address: 0x%p)\n",
						fn->name, c89dbg_basename(fn->file), fn->start_line, bp_addr);
					return;
				}
			}
		}
	}

	/* 2. Fallback to DbgHelp PDB symbol engine */
	if (g_symbols_initialized) {
		if (line_number > 0) {
			IMAGEHLP_LINE64 line_info = { 0 };
			line_info.SizeOfStruct = sizeof(IMAGEHLP_LINE64);
			LONG displacement = 0;

			if (SymGetLineFromName64(process_handle, NULL, filename, line_number, &displacement, &line_info)) {
				void* bp_address = (void*)(ULONG_PTR)line_info.Address;
				if (AddBreakpointExtended(process_handle, bp_address, false, filename, (int)line_info.LineNumber)) {
					printf("[+] Successfully set line breakpoint at %s:%lu (Address: 0x%p)\n",
						filename ? filename : "*", line_info.LineNumber, bp_address);
					return;
				}
			}
		}
		else if (filename && filename[0]) {
			char buffer[sizeof(SYMBOL_INFO) + MAX_SYM_NAME];
			PSYMBOL_INFO pSym = (PSYMBOL_INFO)buffer;
			memset(buffer, 0, sizeof(buffer));
			pSym->SizeOfStruct = sizeof(SYMBOL_INFO);
			pSym->MaxNameLen = MAX_SYM_NAME;
			if (SymFromName(process_handle, filename, pSym)) {
				void* bp_address = (void*)(ULONG_PTR)pSym->Address;
				if (AddBreakpointExtended(process_handle, bp_address, false, NULL, 0)) {
					printf("[+] Successfully set function breakpoint at %s (Address: 0x%p)\n", filename, bp_address);
					return;
				}
			}
		}
	}

	printf("[-] Could not resolve breakpoint target (%s:%d).\n", filename ? filename : "<current>", line_number);
}

void HandleStepOver(HANDLE process_handle, HANDLE thread_handle)
{
	TargetRegs regs;
	if (!GetTargetRegs(thread_handle, &regs)) return;

	BYTE instruction_buffer[4] = { 0 };
	void* current_ip = (void*)(ULONG_PTR)regs.ip;

	if (ReadTargetMemory(process_handle, current_ip, instruction_buffer, sizeof(instruction_buffer)))
	{
		BYTE opcode = instruction_buffer[0];
		if (opcode == 0xE8) {
			void* next_instruction = (void*)((BYTE*)current_ip + 5);
			AddBreakpointExtended(process_handle, next_instruction, true, NULL, 0);
			g_is_single_stepping = false;
			return;
		}
		else if (opcode == 0xFF && (instruction_buffer[1] & 0x38) == 0x10) {
			/* Indirect call: FF /2 (call reg = 2 bytes, call dword ptr [sym] = 6 bytes, call [ebp+disp8] = 3 bytes) */
			BYTE mod = (instruction_buffer[1] >> 6) & 3;
			BYTE rm = instruction_buffer[1] & 7;
			int len = 2;
			if (mod == 0 && rm == 5) len = 6;
			else if (mod == 1) len = (rm == 4) ? 4 : 3;
			else if (mod == 2) len = (rm == 4) ? 7 : 6;
			else if (mod == 0 && rm == 4) len = 3;
			void* next_instruction = (void*)((BYTE*)current_ip + len);
			AddBreakpointExtended(process_handle, next_instruction, true, NULL, 0);
			g_is_single_stepping = false;
			return;
		}
	}

	g_is_single_stepping = true;
	SetSingleStepTrap(thread_handle, true);
}

void HandleStepOut(HANDLE process_handle, HANDLE thread_handle)
{
	TargetRegs regs;
	if (!GetTargetRegs(thread_handle, &regs)) return;

	if (g_target_is_x86) {
		DWORD32 ret_addr_32 = 0;
		void* ebp_return_ptr = (void*)(ULONG_PTR)(regs.bp + 4);
		if (ReadTargetMemory(process_handle, ebp_return_ptr, &ret_addr_32, sizeof(ret_addr_32)) && ret_addr_32 != 0)
		{
			AddBreakpointExtended(process_handle, (void*)(ULONG_PTR)ret_addr_32, true, NULL, 0);
			g_is_single_stepping = false;
		}
	}
	else {
		DWORD64 return_address = 0;
		if (ReadTargetMemory(process_handle, (void*)(ULONG_PTR)(regs.bp + 8), &return_address, sizeof(return_address)) && return_address != 0)
		{
			AddBreakpointExtended(process_handle, (void*)(ULONG_PTR)return_address, true, NULL, 0);
			g_is_single_stepping = false;
		}
	}
}

void DumpMemoryHex(HANDLE process_handle, void* start_address, size_t dynamic_bytes)
{
	BYTE buffer[16];
	size_t rows = (dynamic_bytes + 15) / 16;

	printf("\n--- Memory Dump at 0x%p ---\n", start_address);

	for (size_t r = 0; r < rows; r++)
	{
		void* current_row_addr = (BYTE*)start_address + (r * 16);
		size_t bytes_to_read = (dynamic_bytes - (r * 16) < 16) ? (dynamic_bytes - (r * 16)) : 16;
		ZeroMemory(buffer, 16);
		if (!ReadTargetMemory(process_handle, current_row_addr, buffer, bytes_to_read))
		{
			printf("0x%p:  [Memory Read Failed]\n", current_row_addr);
			break;
		}

		printf("0x%p:  ", current_row_addr);
		for (size_t i = 0; i < 16; i++)
		{
			if (i < bytes_to_read)
				printf("%02X ", buffer[i]);
			else
				printf("   ");
			if (i == 7) printf(" ");
		}

		printf(" | ");
		for (size_t i = 0; i < bytes_to_read; i++)
		{
			char ch = (char)buffer[i];
			if (ch >= 32 && ch <= 126)
				printf("%c", ch);
			else
				printf(".");
		}

		printf("\n");
	}

	printf("----------------------------------------\n");
}

void PrintCallStackBacktrace(HANDLE process_handle, HANDLE thread_handle)
{
	STACKFRAME64 frame = { 0 };
	DWORD machine_type = g_target_is_x86 ? IMAGE_FILE_MACHINE_I386 : IMAGE_FILE_MACHINE_AMD64;
	DWORD64 base = g_base_address ? g_base_address : (DWORD64)g_c89dbg.image_base;

#ifdef _WIN64
	WOW64_CONTEXT wctx;
	CONTEXT ctx64;
	void* walk_ctx_ptr = NULL;
	if (g_target_is_x86) {
		memset(&wctx, 0, sizeof(wctx));
		wctx.ContextFlags = WOW64_CONTEXT_CONTROL | WOW64_CONTEXT_INTEGER;
		if (!Wow64GetThreadContext(thread_handle, &wctx)) return;
		frame.AddrPC.Offset = wctx.Eip;
		frame.AddrFrame.Offset = wctx.Ebp;
		frame.AddrStack.Offset = wctx.Esp;
		walk_ctx_ptr = &wctx;
	}
	else {
		memset(&ctx64, 0, sizeof(ctx64));
		ctx64.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
		if (!GetThreadContext(thread_handle, &ctx64)) return;
		frame.AddrPC.Offset = ctx64.Rip;
		frame.AddrFrame.Offset = ctx64.Rbp;
		frame.AddrStack.Offset = ctx64.Rsp;
		walk_ctx_ptr = &ctx64;
	}
#else
	CONTEXT ctx;
	memset(&ctx, 0, sizeof(ctx));
	ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
	if (!GetThreadContext(thread_handle, &ctx)) return;
	frame.AddrPC.Offset = ctx.Eip;
	frame.AddrFrame.Offset = ctx.Ebp;
	frame.AddrStack.Offset = ctx.Esp;
	void* walk_ctx_ptr = &ctx;
#endif

	frame.AddrPC.Mode = AddrModeFlat;
	frame.AddrFrame.Mode = AddrModeFlat;
	frame.AddrStack.Mode = AddrModeFlat;

	printf("\n--- Active Call Stack Backtrace ---\n");
	int frame_depth = 0;
	while (frame_depth < 32 &&
		StackWalk64(machine_type, process_handle, thread_handle, &frame, walk_ctx_ptr, NULL,
			SymFunctionTableAccess64, SymGetModuleBase64, NULL))
	{
		if (frame.AddrPC.Offset == 0) break;

		bool resolved = false;
		if (g_symbols_initialized) {
			char buffer[sizeof(SYMBOL_INFO) + MAX_SYM_NAME];
			PSYMBOL_INFO pSymbol = (PSYMBOL_INFO)buffer;
			memset(buffer, 0, sizeof(buffer));
			pSymbol->SizeOfStruct = sizeof(SYMBOL_INFO);
			pSymbol->MaxNameLen = MAX_SYM_NAME;
			DWORD64 displacement = 0;
			if (SymFromAddr(process_handle, frame.AddrPC.Offset, &displacement, pSymbol)) {
				printf("  [%d] 0x%I64X -> %s() + 0x%I64X\n", frame_depth++, frame.AddrPC.Offset, pSymbol->Name, displacement);
				resolved = true;
			}
		}
		if (!resolved && g_c89dbg.loaded && frame.AddrPC.Offset >= base) {
			uint32_t rva = (uint32_t)(frame.AddrPC.Offset - base);
			const C89DbgFunc* fn = c89dbg_find_func_by_rva(&g_c89dbg, rva);
			if (fn) {
				printf("  [%d] 0x%I64X -> %s() + 0x%X\n",
					frame_depth++, frame.AddrPC.Offset, fn->name, rva - fn->start_rva);
				resolved = true;
			}
		}
		if (!resolved) {
			printf("  [%d] 0x%I64X -> <unknown>\n", frame_depth++, frame.AddrPC.Offset);
		}
	}

	printf("-----------------------------------\n");
}

bool SetHardwareWatchpoint(HANDLE thread_handle, void* address)
{
#ifdef _WIN64
	if (g_target_is_x86) {
		WOW64_CONTEXT wctx;
		memset(&wctx, 0, sizeof(wctx));
		wctx.ContextFlags = WOW64_CONTEXT_DEBUG_REGISTERS;
		if (!Wow64GetThreadContext(thread_handle, &wctx)) return false;
		wctx.Dr0 = (DWORD)(ULONG_PTR)address;
		wctx.Dr6 = 0;
		wctx.Dr7 |= 0x000D0001u; /* L0=1, R/W0=01 (write), LEN0=11 (4-byte) */
		g_watched_address = address;
		return Wow64SetThreadContext(thread_handle, &wctx) != FALSE;
	}
	CONTEXT ctx;
	memset(&ctx, 0, sizeof(ctx));
	ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
	if (!GetThreadContext(thread_handle, &ctx)) return false;
	ctx.Dr0 = (DWORD64)(ULONG_PTR)address;
	ctx.Dr6 = 0;
	ctx.Dr7 |= 0x000D0001u;
	g_watched_address = address;
	return SetThreadContext(thread_handle, &ctx) != FALSE;
#else
	CONTEXT ctx;
	memset(&ctx, 0, sizeof(ctx));
	ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
	if (!GetThreadContext(thread_handle, &ctx)) return false;
	ctx.Dr0 = (DWORD32)(ULONG_PTR)address;
	ctx.Dr6 = 0;
	ctx.Dr7 |= 0x000D0001u;
	g_watched_address = address;
	return SetThreadContext(thread_handle, &ctx) != FALSE;
#endif
}

void ClearHardwareWatchpoint(HANDLE thread_handle)
{
#ifdef _WIN64
	if (g_target_is_x86) {
		WOW64_CONTEXT wctx;
		memset(&wctx, 0, sizeof(wctx));
		wctx.ContextFlags = WOW64_CONTEXT_DEBUG_REGISTERS;
		if (Wow64GetThreadContext(thread_handle, &wctx)) {
			wctx.Dr0 = 0;
			wctx.Dr6 &= ~0x1u;
			wctx.Dr7 &= ~0x000F0003u;
			Wow64SetThreadContext(thread_handle, &wctx);
		}
	}
	else {
		CONTEXT ctx;
		memset(&ctx, 0, sizeof(ctx));
		ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
		if (GetThreadContext(thread_handle, &ctx)) {
			ctx.Dr0 = 0;
			ctx.Dr6 &= ~0x1ULL;
			ctx.Dr7 &= ~0x000F0003ULL;
			SetThreadContext(thread_handle, &ctx);
		}
	}
#else
	CONTEXT ctx;
	memset(&ctx, 0, sizeof(ctx));
	ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
	if (GetThreadContext(thread_handle, &ctx))
	{
		ctx.Dr0 = 0;
		ctx.Dr6 &= ~0x1u;
		ctx.Dr7 &= ~0x000F0003u;
		SetThreadContext(thread_handle, &ctx);
	}
#endif
	g_watched_address = NULL;
}

void DebuggerConsolePrompt(HANDLE process_handle, HANDLE thread_handle)
{
	char line_buf[512];
	while (true)
	{
		printf("\n[dbgr]> ");
		fflush(stdout);
		if (!fgets(line_buf, sizeof(line_buf), stdin)) return;
		line_buf[strcspn(line_buf, "\r\n")] = '\0';

		char cmd[64] = { 0 };
		char arg1[260] = { 0 };
		char arg2[128] = { 0 };
		int n = sscanf(line_buf, "%63s %259s %127s", cmd, arg1, arg2);
		if (n <= 0) continue;

		if (strcmp(cmd, "help") == 0)
		{
			printf("Commands:\n"
				"  r             - Print registers\n"
				"  si            - Step Into\n"
				"  so            - Step Over\n"
				"  out           - Step Out\n"
				"  c             - Continue\n"
				"  bt            - Backtrace\n"
				"  x             - Hex dump (e.g., x 0x00AFFBF8 32)\n"
				"  print         - Evaluate variable / pointer (e.g., print score, print *ptr)\n"
				"  set           - Set value (e.g., set score 42)\n"
				"  bp            - Set breakpoint (bp target.c 27 | bp 27 | bp func)\n"
				"  bl            - List active breakpoints\n"
				"  wp            - Set hardware write watchpoint (e.g., wp variable_name)\n"
				"  info locals   - Print local scope variables\n");
		}
		else if (strcmp(cmd, "r") == 0)
		{
			TargetRegs regs;
			if (GetTargetRegs(thread_handle, &regs)) {
				if (g_target_is_x86) {
					printf("Registers: EIP=0x%08lX, ESP=0x%08lX, EBP=0x%08lX, EFlags=0x%08lX\n",
						(DWORD)regs.ip, (DWORD)regs.sp, (DWORD)regs.bp, regs.eflags);
				}
				else {
					printf("Registers: RIP=0x%I64X, RSP=0x%I64X, RBP=0x%I64X, EFlags=0x%08lX\n",
						regs.ip, regs.sp, regs.bp, regs.eflags);
				}
			}
		}
		else if (strcmp(cmd, "si") == 0)
		{
			g_is_single_stepping = true;
			SetSingleStepTrap(thread_handle, true);
			break;
		}
		else if (strcmp(cmd, "so") == 0)
		{
			HandleStepOver(process_handle, thread_handle);
			break;
		}
		else if (strcmp(cmd, "out") == 0)
		{
			HandleStepOut(process_handle, thread_handle);
			break;
		}
		else if (strcmp(cmd, "c") == 0)
		{
			g_is_single_stepping = false;
			break;
		}
		else if (strcmp(cmd, "bt") == 0)
		{
			PrintCallStackBacktrace(process_handle, thread_handle);
		}
		else if (strcmp(cmd, "x") == 0 && n >= 2)
		{
			unsigned long long raw_addr = strtoull(arg1, NULL, 0);
			size_t byte_count = (n >= 3) ? (size_t)strtoull(arg2, NULL, 0) : 64;
			DumpMemoryHex(process_handle, (void*)(ULONG_PTR)raw_addr, byte_count);
		}
		else if (strcmp(cmd, "bp") == 0 && n >= 2)
		{
			if (n >= 3) {
				SetLineBreakpoint(process_handle, arg1, atoi(arg2));
			}
			else {
				int line_num = atoi(arg1);
				if (line_num > 0) SetLineBreakpoint(process_handle, NULL, line_num);
				else SetLineBreakpoint(process_handle, arg1, 0);
			}
		}
		else if (strcmp(cmd, "bl") == 0)
		{
			printf("Active Breakpoints:\n");
			for (int i = 0; i < MAX_BREAKPOINTS; i++) {
				if (g_breakpoints[i].is_set) {
					printf("  [%d] 0x%p %s:%d%s\n", i, g_breakpoints[i].address,
						g_breakpoints[i].src_file[0] ? c89dbg_basename(g_breakpoints[i].src_file) : "",
						g_breakpoints[i].src_line,
						g_breakpoints[i].is_temporary ? " (temp)" : "");
				}
			}
		}
		else if (strcmp(cmd, "print") == 0 && n >= 2)
		{
			PrintVariableByName(process_handle, thread_handle, arg1);
		}
		else if (strcmp(cmd, "set") == 0 && n >= 3)
		{
			ModifyVariableByName(process_handle, thread_handle, arg1, atoi(arg2));
		}
		else if (strcmp(cmd, "wp") == 0 && n >= 2)
		{
			DWORD64 absolute_address = 0;
			DWORD dummy1 = 0;
			DWORD64 dummy2 = 0;
			if (ResolveVariableDetails(process_handle, thread_handle, arg1, &absolute_address, &dummy1, &dummy2))
			{
				if (SetHardwareWatchpoint(thread_handle, (void*)(ULONG_PTR)absolute_address))
				{
					printf("[+] Successfully armed CPU Debug Register DR0 watchpoint at 0x%I64X\n", absolute_address);
				}
			}
		}
		else if (strcmp(cmd, "locals") == 0 || (strcmp(cmd, "info") == 0 && n >= 2 && strcmp(arg1, "locals") == 0))
		{
			PrintLocalVariables(process_handle, thread_handle);
		}
		else
		{
			printf("[?] Unknown command '%s'. Type 'help' for available commands.\n", cmd);
		}
	}
}

int main(int argc, char* argv[])
{
	if (argc < 2) {
		fprintf(stderr, "Usage: %s <target.exe>\n", argv[0]);
		return 1;
	}

#ifdef _WIN32
	SetConsoleOutputCP(CP_UTF8);
#endif

	strncpy(g_target_exe_path, argv[1], sizeof(g_target_exe_path) - 1);
	g_target_exe_path[sizeof(g_target_exe_path) - 1] = '\0';

	STARTUPINFOA si;
	PROCESS_INFORMATION pi;
	ZeroMemory(&si, sizeof(si));
	si.cb = sizeof(si);
	ZeroMemory(&pi, sizeof(pi));
	char cmdLine[MAX_PATH + 8] = { 0 };
	sprintf_s(cmdLine, sizeof(cmdLine), "\"%s\"", argv[1]);
	BOOL success = CreateProcessA(NULL, cmdLine, NULL, NULL, FALSE, DEBUG_PROCESS | DEBUG_ONLY_THIS_PROCESS, NULL, NULL, &si, &pi);
	if (!success) {
		fprintf(stderr, "[-] CreateProcessA failed for '%s' (Error %lu)\n", argv[1], GetLastError());
		return 1;
	}

	DEBUG_EVENT de;
	bool keeps_debugging = true;
	while (keeps_debugging && WaitForDebugEvent(&de, INFINITE))
	{
		DWORD continue_status = DBG_CONTINUE;
		switch (de.dwDebugEventCode)
		{
		case CREATE_PROCESS_DEBUG_EVENT:
		{
			HANDLE hFile = de.u.CreateProcessInfo.hFile;
			g_base_address = (DWORD64)(ULONG_PTR)de.u.CreateProcessInfo.lpBaseOfImage;
			g_target_is_x86 = DetectTargetIsX86(pi.hProcess, g_base_address);

			SymSetOptions(SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES | SYMOPT_ALLOW_ABSOLUTE_SYMBOLS);
			if (SymInitialize(pi.hProcess, NULL, FALSE))
			{
				g_symbols_initialized = true;
				LARGE_INTEGER fileSize = { 0 };
				DWORD image_size = 0;
				if (hFile && GetFileSizeEx(hFile, &fileSize))
				{
					image_size = (DWORD)fileSize.LowPart;
				}
				if (SymLoadModule64(pi.hProcess, hFile, g_target_exe_path, NULL, g_base_address, image_size))
				{
					printf("[+] DbgHelp Symbol Engine initialized (Base=0x%I64X, Target=%s).\n",
						g_base_address, g_target_is_x86 ? "x86" : "x64");
				}
			}
			if (hFile) CloseHandle(hFile);

			if (c89dbg_load_for_exe(g_target_exe_path, &g_c89dbg)) {
				printf("[+] Loaded C89 debug map (.c89dbg): %d functions, %d line entries, %d locals.\n",
					g_c89dbg.func_count, g_c89dbg.line_count, g_c89dbg.local_count);
			}

			bool main_armed = false;
			if (g_symbols_initialized) {
				char buffer[sizeof(SYMBOL_INFO) + MAX_SYM_NAME];
				PSYMBOL_INFO pSymbol = (PSYMBOL_INFO)buffer;
				memset(buffer, 0, sizeof(buffer));
				pSymbol->SizeOfStruct = sizeof(SYMBOL_INFO);
				pSymbol->MaxNameLen = MAX_SYM_NAME;
				if (SymFromName(pi.hProcess, "main", pSymbol))
				{
					if (AddBreakpoint(pi.hProcess, (void*)(ULONG_PTR)pSymbol->Address)) {
						printf("[*] Pre-registered entry breakpoint at main() = 0x%I64X.\n", pSymbol->Address);
						main_armed = true;
					}
				}
			}
			if (!main_armed && g_c89dbg.loaded) {
				const C89DbgFunc* fn = c89dbg_find_func_by_name(&g_c89dbg, "main");
				if (fn) {
					void* main_addr = (void*)(ULONG_PTR)(g_base_address + fn->start_rva);
					if (AddBreakpointExtended(pi.hProcess, main_addr, false, fn->file, fn->start_line)) {
						printf("[*] Pre-registered entry breakpoint at main() (%s:%d) = 0x%p.\n",
							c89dbg_basename(fn->file), fn->start_line, main_addr);
					}
				}
			}
			break;
		}

		case EXCEPTION_DEBUG_EVENT:
		{
			DWORD exception_code = de.u.Exception.ExceptionRecord.ExceptionCode;
			void* exception_address = de.u.Exception.ExceptionRecord.ExceptionAddress;
			if (exception_code == EXCEPTION_BREAKPOINT || exception_code == STATUS_WX86_BREAKPOINT)
			{
				int hit_index = -1;
				for (int i = 0; i < MAX_BREAKPOINTS; i++)
				{
					if (g_breakpoints[i].is_set && g_breakpoints[i].address == exception_address)
					{
						hit_index = i;
						break;
					}
				}

				if (hit_index != -1)
				{
					WriteTargetMemory(pi.hProcess, g_breakpoints[hit_index].address, &g_breakpoints[hit_index].original_byte, 1);
					bool was_temporary = g_breakpoints[hit_index].is_temporary;
					void* saved_address = g_breakpoints[hit_index].address;
					if (was_temporary)
					{
						g_breakpoints[hit_index].address = NULL;
						g_breakpoints[hit_index].is_set = false;
						g_breakpoints[hit_index].is_temporary = false;
					}
					SetTargetIPAndTF(pi.hThread, true, (DWORD64)(ULONG_PTR)saved_address, false, false);
					if (!was_temporary)
						printf("\n[+] Breakpoint Hit at address: 0x%p\n", saved_address);
					else
						printf("\n[+] Step Complete at 0x%p.\n", saved_address);
					PrintCurrentLocation(pi.hProcess, (DWORD64)(ULONG_PTR)saved_address);

					DebuggerConsolePrompt(pi.hProcess, pi.hThread);
					if (!was_temporary && g_breakpoints[hit_index].is_set)
					{
						SetSingleStepTrap(pi.hThread, true);
						g_rearm_bp_idx = hit_index;
					}
				}
				else if (!g_loader_bp_seen)
				{
					g_loader_bp_seen = true;
					printf("\n[*] Windows Loader Stopped (0x%p). Type 'bp <file> <line>' or 'c' to run to main().\n", exception_address);
					DebuggerConsolePrompt(pi.hProcess, pi.hThread);
				}
			}
			else if (exception_code == EXCEPTION_SINGLE_STEP || exception_code == STATUS_WX86_SINGLE_STEP)
			{
				if (g_rearm_bp_idx != -1)
				{
					if (g_breakpoints[g_rearm_bp_idx].is_set && g_breakpoints[g_rearm_bp_idx].address != NULL)
					{
						BYTE int3_opcode = 0xCC;
						WriteTargetMemory(pi.hProcess, g_breakpoints[g_rearm_bp_idx].address, &int3_opcode, 1);
					}
					g_rearm_bp_idx = -1;
				}
				TargetRegs regs;
				if (GetTargetRegs(pi.hThread, &regs) && g_watched_address != NULL && (regs.dr6 & 0x1))
				{
					printf("\n[HARDWARE WATCHPOINT TRIGGERED] Memory write modification captured at 0x%p!\n", g_watched_address);
					ClearHardwareWatchpoint(pi.hThread);
					DebuggerConsolePrompt(pi.hProcess, pi.hThread);
				}
				if (g_is_single_stepping)
				{
					TargetRegs cur;
					if (GetTargetRegs(pi.hThread, &cur)) {
						PrintCurrentLocation(pi.hProcess, cur.ip);
					}
					DebuggerConsolePrompt(pi.hProcess, pi.hThread);
				}
				else
				{
					SetSingleStepTrap(pi.hThread, false);
				}
			}
			else
			{
				continue_status = DBG_EXCEPTION_NOT_HANDLED;
			}
			break;
		}

		case EXIT_PROCESS_DEBUG_EVENT:
			keeps_debugging = false;
			break;
		}

		ContinueDebugEvent(de.dwProcessId, de.dwThreadId, continue_status);
	}

	c89dbg_free(&g_c89dbg);
	if (g_symbols_initialized)
		SymCleanup(pi.hProcess);

	CloseHandle(pi.hProcess);
	CloseHandle(pi.hThread);
	return 0;
}
