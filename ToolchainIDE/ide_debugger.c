// --- START OF FILE ide_debugger.c ---

// ide_debugger.c — Integrated Win32/WOW64 Debug API + DbgHelp + .c89dbg Engine for Desktop IDE
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "ide.h"
#include "resource.h"
#include "../shared/c89dbg_reader.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef STATUS_WX86_BREAKPOINT
#define STATUS_WX86_BREAKPOINT ((DWORD)0x4000001FL)
#endif
#ifndef STATUS_WX86_SINGLE_STEP
#define STATUS_WX86_SINGLE_STEP ((DWORD)0x4000001EL)
#endif

static void PostDbgLog(const char* text) {
    char* copy = _strdup(text);
    if (copy && g_ide.hwndMain) {
        PostMessageA(g_ide.hwndMain, WM_APP_DEBUG_LOG, 0, (LPARAM)copy);
    }
    else {
        free(copy);
    }
}

static void PostMemLog(const char* text) {
    char* copy = _strdup(text);
    if (copy && g_ide.hwndMain) {
        PostMessageA(g_ide.hwndMain, WM_APP_MEM_LOG, 0, (LPARAM)copy);
    }
    else {
        free(copy);
    }
}

typedef struct {
    HANDLE          hProcess;
    HANDLE          hThread;
    DWORD64         mod_base;
    bool            symbols_ok;
    bool            target_is_x86;
    bool            loader_bp_seen;
    bool            wow64_loader_bp_seen;
    bool            single_stepping;
    int             rearm_bp_idx;
    void* watched_addr;
    IDEBreakpoint   breakpoints[IDE_MAX_BREAKPOINTS];
    bool            stop_requested;
    char            exe_path[MAX_PATH];
    C89DbgInfo      dbg_info;
} DebugSessionCtx;

typedef struct {
    DWORD64 ip;
    DWORD64 sp;
    DWORD64 bp;
    DWORD64 ax;
    DWORD64 bx;
    DWORD64 cx;
    DWORD64 dx;
    DWORD   eflags;
    DWORD64 dr0;
    DWORD64 dr6;
    DWORD64 dr7;
    DWORD   ptr_size;
} IDEDbgRegs;

typedef struct {
    const char* target_name;
    DWORD64     address;
    DWORD       type_id;
    DWORD64     mod_base;
    DWORD       flags;
    DWORD       register_id;
    bool        found;
} FindVarCtx;

typedef struct {
    DebugSessionCtx* ctx;
    IDEDebugSnapshot* snap;
    const IDEDbgRegs* regs;
} EnumLocalsUiCtx;

static bool ReadTargetMem(HANDLE hProc, DWORD64 addr, void* buf, size_t size) {
    SIZE_T rd = 0;
    return ReadProcessMemory(hProc, (LPCVOID)(ULONG_PTR)addr, buf, size, &rd) && (rd == size);
}

static bool WriteTargetMem(HANDLE hProc, void* addr, const void* buf, size_t size) {
    DWORD old_prot = 0;
    bool changed = VirtualProtectEx(hProc, addr, size, PAGE_EXECUTE_READWRITE, &old_prot) != FALSE;
    SIZE_T wr = 0;
    bool ok = WriteProcessMemory(hProc, addr, buf, size, &wr) && (wr == size);
    if (changed) {
        DWORD dummy = 0;
        VirtualProtectEx(hProc, addr, size, old_prot, &dummy);
    }
    if (ok) {
        FlushInstructionCache(hProc, addr, size);
    }
    return ok;
}

static bool DetectTargetIsX86(HANDLE hProc, DWORD64 base_addr) {
#ifdef _WIN64
    BOOL is_wow64 = FALSE;
    if (IsWow64Process(hProc, &is_wow64) && is_wow64) {
        return true;
    }
    if (base_addr != 0) {
        BYTE hdr[0x200] = { 0 };
        if (ReadTargetMem(hProc, base_addr, hdr, sizeof(hdr))) {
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
    (void)hProc;
    (void)base_addr;
    return true;
#endif
}

static bool GetDbgRegs(const DebugSessionCtx* ctx, IDEDbgRegs* out) {
    memset(out, 0, sizeof(*out));
#ifdef _WIN64
    if (ctx->target_is_x86) {
        WOW64_CONTEXT wctx;
        memset(&wctx, 0, sizeof(wctx));
        wctx.ContextFlags = WOW64_CONTEXT_FULL | WOW64_CONTEXT_DEBUG_REGISTERS;
        if (!Wow64GetThreadContext(ctx->hThread, &wctx)) return false;
        out->ip = (DWORD64)wctx.Eip;
        out->sp = (DWORD64)wctx.Esp;
        out->bp = (DWORD64)wctx.Ebp;
        out->ax = (DWORD64)wctx.Eax;
        out->bx = (DWORD64)wctx.Ebx;
        out->cx = (DWORD64)wctx.Ecx;
        out->dx = (DWORD64)wctx.Edx;
        out->eflags = wctx.EFlags;
        out->dr0 = (DWORD64)wctx.Dr0;
        out->dr6 = (DWORD64)wctx.Dr6;
        out->dr7 = (DWORD64)wctx.Dr7;
        out->ptr_size = 4;
        return true;
    }
    CONTEXT tc;
    memset(&tc, 0, sizeof(tc));
    tc.ContextFlags = CONTEXT_FULL | CONTEXT_DEBUG_REGISTERS;
    if (!GetThreadContext(ctx->hThread, &tc)) return false;
    out->ip = tc.Rip;
    out->sp = tc.Rsp;
    out->bp = tc.Rbp;
    out->ax = tc.Rax;
    out->bx = tc.Rbx;
    out->cx = tc.Rcx;
    out->dx = tc.Rdx;
    out->eflags = tc.EFlags;
    out->dr0 = tc.Dr0;
    out->dr6 = tc.Dr6;
    out->dr7 = tc.Dr7;
    out->ptr_size = 8;
    return true;
#else
    CONTEXT tc;
    memset(&tc, 0, sizeof(tc));
    tc.ContextFlags = CONTEXT_FULL | CONTEXT_DEBUG_REGISTERS;
    if (!GetThreadContext(ctx->hThread, &tc)) return false;
    out->ip = (DWORD64)tc.Eip;
    out->sp = (DWORD64)tc.Esp;
    out->bp = (DWORD64)tc.Ebp;
    out->ax = (DWORD64)tc.Eax;
    out->bx = (DWORD64)tc.Ebx;
    out->cx = (DWORD64)tc.Ecx;
    out->dx = (DWORD64)tc.Edx;
    out->eflags = tc.EFlags;
    out->dr0 = (DWORD64)tc.Dr0;
    out->dr6 = (DWORD64)tc.Dr6;
    out->dr7 = (DWORD64)tc.Dr7;
    out->ptr_size = 4;
    return true;
#endif
}

static bool SetDbgIPAndTF(const DebugSessionCtx* ctx, bool set_ip, DWORD64 new_ip, bool change_tf, bool tf_enable) {
#ifdef _WIN64
    if (ctx->target_is_x86) {
        WOW64_CONTEXT wctx;
        memset(&wctx, 0, sizeof(wctx));
        wctx.ContextFlags = WOW64_CONTEXT_CONTROL;
        if (!Wow64GetThreadContext(ctx->hThread, &wctx)) return false;
        if (set_ip) wctx.Eip = (DWORD)new_ip;
        if (change_tf) {
            if (tf_enable) wctx.EFlags |= 0x100;
            else wctx.EFlags &= ~0x100;
        }
        return Wow64SetThreadContext(ctx->hThread, &wctx) != FALSE;
    }
    CONTEXT tc;
    memset(&tc, 0, sizeof(tc));
    tc.ContextFlags = CONTEXT_CONTROL;
    if (!GetThreadContext(ctx->hThread, &tc)) return false;
    if (set_ip) tc.Rip = new_ip;
    if (change_tf) {
        if (tf_enable) tc.EFlags |= 0x100;
        else tc.EFlags &= ~0x100;
    }
    return SetThreadContext(ctx->hThread, &tc) != FALSE;
#else
    CONTEXT tc;
    memset(&tc, 0, sizeof(tc));
    tc.ContextFlags = CONTEXT_CONTROL;
    if (!GetThreadContext(ctx->hThread, &tc)) return false;
    if (set_ip) tc.Eip = (DWORD)new_ip;
    if (change_tf) {
        if (tf_enable) tc.EFlags |= 0x100;
        else tc.EFlags &= ~0x100;
    }
    return SetThreadContext(ctx->hThread, &tc) != FALSE;
#endif
}

static bool SetDbgWatchpointDR0(const DebugSessionCtx* ctx, DWORD64 addr) {
#ifdef _WIN64
    if (ctx->target_is_x86) {
        WOW64_CONTEXT wctx;
        memset(&wctx, 0, sizeof(wctx));
        wctx.ContextFlags = WOW64_CONTEXT_DEBUG_REGISTERS;
        if (!Wow64GetThreadContext(ctx->hThread, &wctx)) return false;
        wctx.Dr0 = (DWORD)addr;
        wctx.Dr6 = 0;
        wctx.Dr7 = 0x000D0001u;
        return Wow64SetThreadContext(ctx->hThread, &wctx) != FALSE;
    }
    CONTEXT tc;
    memset(&tc, 0, sizeof(tc));
    tc.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (!GetThreadContext(ctx->hThread, &tc)) return false;
    tc.Dr0 = addr;
    tc.Dr6 = 0;
    tc.Dr7 = 0x000D0001ULL;
    return SetThreadContext(ctx->hThread, &tc) != FALSE;
#else
    CONTEXT tc;
    memset(&tc, 0, sizeof(tc));
    tc.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (!GetThreadContext(ctx->hThread, &tc)) return false;
    tc.Dr0 = (DWORD)addr;
    tc.Dr6 = 0;
    tc.Dr7 = 0x000D0001u;
    return SetThreadContext(ctx->hThread, &tc) != FALSE;
#endif
}

static void ClearDbgWatchpointDR0(const DebugSessionCtx* ctx) {
#ifdef _WIN64
    if (ctx->target_is_x86) {
        WOW64_CONTEXT wctx;
        memset(&wctx, 0, sizeof(wctx));
        wctx.ContextFlags = WOW64_CONTEXT_DEBUG_REGISTERS;
        if (Wow64GetThreadContext(ctx->hThread, &wctx)) {
            wctx.Dr0 = 0;
            wctx.Dr6 &= ~0x1u;
            wctx.Dr7 = 0;
            Wow64SetThreadContext(ctx->hThread, &wctx);
        }
        return;
    }
#endif
    CONTEXT tc;
    memset(&tc, 0, sizeof(tc));
    tc.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (GetThreadContext(ctx->hThread, &tc)) {
        tc.Dr0 = 0;
        tc.Dr6 &= ~0x1ULL;
        tc.Dr7 = 0;
        SetThreadContext(ctx->hThread, &tc);
    }
}

static bool AddBreakpointSlot(DebugSessionCtx* ctx, void* addr, DWORD line_no, const char* file, bool is_temp, bool is_user) {
    for (int i = 0; i < IDE_MAX_BREAKPOINTS; i++) {
        if (ctx->breakpoints[i].is_set && ctx->breakpoints[i].address == addr) {
            if (is_user) ctx->breakpoints[i].is_user_bp = true;
            if (!is_temp) ctx->breakpoints[i].is_temporary = false;
            if (line_no > 0) ctx->breakpoints[i].line_number = line_no;
            if (file && file[0]) strncpy(ctx->breakpoints[i].file, file, MAX_PATH - 1);
            return true;
        }
    }
    for (int i = 0; i < IDE_MAX_BREAKPOINTS; i++) {
        if (!ctx->breakpoints[i].is_set) {
            BYTE orig = 0;
            if (!ReadTargetMem(ctx->hProcess, (DWORD64)(ULONG_PTR)addr, &orig, 1)) return false;
            BYTE cc = 0xCC;
            if (!WriteTargetMem(ctx->hProcess, addr, &cc, 1)) return false;

            memset(&ctx->breakpoints[i], 0, sizeof(ctx->breakpoints[i]));
            ctx->breakpoints[i].address = addr;
            ctx->breakpoints[i].line_number = line_no;
            if (file && file[0]) strncpy(ctx->breakpoints[i].file, file, MAX_PATH - 1);
            ctx->breakpoints[i].original_byte = orig;
            ctx->breakpoints[i].is_set = true;
            ctx->breakpoints[i].is_temporary = is_temp;
            ctx->breakpoints[i].is_user_bp = is_user;
            return true;
        }
    }
    return false;
}

static int FindBreakpointAt(DebugSessionCtx* ctx, void* addr) {
    for (int i = 0; i < IDE_MAX_BREAKPOINTS; i++) {
        if (ctx->breakpoints[i].is_set && ctx->breakpoints[i].address == addr) return i;
    }
    return -1;
}

static bool RestoreBreakpointByte(DebugSessionCtx* ctx, int idx) {
    if (idx < 0 || idx >= IDE_MAX_BREAKPOINTS || !ctx->breakpoints[idx].is_set) return false;
    return WriteTargetMem(ctx->hProcess, ctx->breakpoints[idx].address,
        &ctx->breakpoints[idx].original_byte, 1);
}

static void RemoveBreakpointSlot(DebugSessionCtx* ctx, int idx) {
    if (idx < 0 || idx >= IDE_MAX_BREAKPOINTS || !ctx->breakpoints[idx].is_set) return;
    RestoreBreakpointByte(ctx, idx);
    if (ctx->rearm_bp_idx == idx) {
        ctx->rearm_bp_idx = -1;
    }
    memset(&ctx->breakpoints[idx], 0, sizeof(ctx->breakpoints[idx]));
}

static bool ResolveSourceLocationToAddress(DebugSessionCtx* ctx, const char* file, int line,
    void** out_addr, int* out_actual_line, const char** out_file) {
    if (out_actual_line) *out_actual_line = line;
    if (out_file) *out_file = file;

    DWORD64 base = ctx->mod_base ? ctx->mod_base : (DWORD64)ctx->dbg_info.image_base;
    if (ctx->dbg_info.loaded && base != 0) {
        uint32_t rva = 0;
        int actual_ln = line;
        if (c89dbg_find_line_rva(&ctx->dbg_info, file, line, &rva, &actual_ln)) {
            if (out_addr) *out_addr = (void*)(ULONG_PTR)(base + (DWORD64)rva);
            if (out_actual_line) *out_actual_line = actual_ln;
            return true;
        }
    }

    if (ctx->symbols_ok) {
        IMAGEHLP_LINE64 li;
        memset(&li, 0, sizeof(li));
        li.SizeOfStruct = sizeof(li);
        LONG disp = 0;
        if (SymGetLineFromName64(ctx->hProcess, NULL, file, (DWORD)line, &disp, &li)) {
            if (out_addr) *out_addr = (void*)(ULONG_PTR)li.Address;
            if (out_actual_line) *out_actual_line = (int)li.LineNumber;
            if (out_file && li.FileName) *out_file = li.FileName;
            return true;
        }
    }
    return false;
}

static void SyncPendingBreakpoints(DebugSessionCtx* ctx) {
    IDEPendingBp desired[IDE_MAX_PENDING_BPS];
    int desired_count = 0;

    EnterCriticalSection(&g_ide.dbg_lock);
    desired_count = g_ide.dbg_snap.pending_bp_count;
    if (desired_count > IDE_MAX_PENDING_BPS) desired_count = IDE_MAX_PENDING_BPS;
    if (desired_count > 0) {
        memcpy(desired, g_ide.dbg_snap.pending_bps, sizeof(IDEPendingBp) * (size_t)desired_count);
    }
    g_ide.bp_sync_dirty = false;
    LeaveCriticalSection(&g_ide.dbg_lock);

    void* resolved_addrs[IDE_MAX_PENDING_BPS];
    int resolved_lines[IDE_MAX_PENDING_BPS];
    bool resolved_ok[IDE_MAX_PENDING_BPS];
    memset(resolved_addrs, 0, sizeof(resolved_addrs));
    memset(resolved_lines, 0, sizeof(resolved_lines));
    memset(resolved_ok, 0, sizeof(resolved_ok));

    for (int d = 0; d < desired_count; d++) {
        void* addr = NULL;
        int actual_ln = desired[d].line;
        if (ResolveSourceLocationToAddress(ctx, desired[d].file, desired[d].line, &addr, &actual_ln, NULL)) {
            resolved_addrs[d] = addr;
            resolved_lines[d] = actual_ln;
            resolved_ok[d] = true;
        }
    }

    // Clear user breakpoints no longer in desired list
    for (int i = 0; i < IDE_MAX_BREAKPOINTS; i++) {
        if (!ctx->breakpoints[i].is_set || ctx->breakpoints[i].is_temporary || !ctx->breakpoints[i].is_user_bp) {
            continue;
        }
        bool keep = false;
        for (int d = 0; d < desired_count; d++) {
            if (resolved_ok[d] && resolved_addrs[d] == ctx->breakpoints[i].address) {
                keep = true;
                break;
            }
        }
        if (!keep) {
            RemoveBreakpointSlot(ctx, i);
        }
    }

    // Arm newly requested user breakpoints
    int armed_now = 0;
    for (int d = 0; d < desired_count; d++) {
        if (!resolved_ok[d]) {
            char msg[320];
            snprintf(msg, sizeof(msg), "[-] Could not resolve breakpoint at %s:%d.\r\n",
                desired[d].file[0] ? c89dbg_basename(desired[d].file) : "?", desired[d].line);
            PostDbgLog(msg);
            continue;
        }
        bool already = (FindBreakpointAt(ctx, resolved_addrs[d]) != -1);
        if (AddBreakpointSlot(ctx, resolved_addrs[d], (DWORD)resolved_lines[d], desired[d].file, false, true) && !already) {
            armed_now++;
            char msg[320];
            snprintf(msg, sizeof(msg), "[+] Breakpoint armed at %s:%d -> 0x%08llX\r\n",
                desired[d].file[0] ? c89dbg_basename(desired[d].file) : "?",
                resolved_lines[d], (unsigned long long)(ULONG_PTR)resolved_addrs[d]);
            PostDbgLog(msg);
        }
    }
    (void)armed_now;
}

static BOOL CALLBACK FindVarCallback(PSYMBOL_INFO pSym, ULONG symSize, PVOID userCtx) {
    (void)symSize;
    FindVarCtx* fc = (FindVarCtx*)userCtx;
    if (pSym->NameLen > 0 && _stricmp(pSym->Name, fc->target_name) == 0) {
        fc->address = pSym->Address;
        fc->type_id = pSym->TypeIndex;
        fc->mod_base = pSym->ModBase;
        fc->flags = pSym->Flags;
        fc->register_id = pSym->Register;
        fc->found = true;
        return FALSE;
    }
    return TRUE;
}

static bool ResolveLocalAddress(DebugSessionCtx* ctx, const IDEDbgRegs* regs, const char* var_name,
    DWORD64* abs_addr_out, DWORD* type_id_out, DWORD64* mod_base_out, int* c89_size_out) {
    if (c89_size_out) *c89_size_out = 4;

    if (ctx->symbols_ok) {
        IMAGEHLP_STACK_FRAME sf;
        memset(&sf, 0, sizeof(sf));
        sf.InstructionOffset = regs->ip;
        sf.StackOffset = regs->sp;
        sf.FrameOffset = regs->bp;
        SymSetContext(ctx->hProcess, &sf, NULL);

        FindVarCtx fc;
        memset(&fc, 0, sizeof(fc));
        fc.target_name = var_name;
        SymEnumSymbols(ctx->hProcess, 0, NULL, FindVarCallback, &fc);
        if (fc.found) {
            DWORD64 abs_addr = fc.address;
            if (fc.flags & SYMFLAG_REGREL) {
                int32_t disp = (int32_t)(fc.address & 0xFFFFFFFF);
                DWORD64 base_reg = (fc.register_id == 335 || fc.register_id == 21 || fc.register_id == 23 || fc.register_id == 7) ? regs->sp : regs->bp;
                abs_addr = (DWORD64)((int64_t)base_reg + (int64_t)disp);
            }
            if (abs_addr_out) *abs_addr_out = abs_addr;
            if (type_id_out) *type_id_out = fc.type_id;
            if (mod_base_out) *mod_base_out = fc.mod_base;
            return true;
        }
    }

    if (ctx->dbg_info.loaded) {
        DWORD64 base = ctx->mod_base ? ctx->mod_base : (DWORD64)ctx->dbg_info.image_base;
        if (regs->ip >= base) {
            uint32_t rva = (uint32_t)(regs->ip - base);
            const C89DbgFunc* fn = c89dbg_find_func_by_rva(&ctx->dbg_info, rva);
            if (fn) {
                for (int i = 0; i < ctx->dbg_info.local_count; i++) {
                    const C89DbgLocal* loc = &ctx->dbg_info.locals[i];
                    if (loc->func_index == fn->index && _stricmp(loc->name, var_name) == 0) {
                        DWORD64 abs_addr = (DWORD64)((int64_t)regs->bp + (int64_t)loc->ebp_offset);
                        if (abs_addr_out) *abs_addr_out = abs_addr;
                        if (type_id_out) *type_id_out = 0;
                        if (mod_base_out) *mod_base_out = base;
                        if (c89_size_out) *c89_size_out = loc->size > 0 ? loc->size : 4;
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

static BOOL CALLBACK CollectLocalsCallback(PSYMBOL_INFO pSym, ULONG symSize, PVOID userCtx) {
    EnumLocalsUiCtx* u = (EnumLocalsUiCtx*)userCtx;
    if (u->snap->local_count >= IDE_MAX_LOCALS) return FALSE;
    if (pSym->Flags & SYMFLAG_FUNCTION) return TRUE;

    IDELocalSymbol* item = &u->snap->locals[u->snap->local_count++];
    memset(item, 0, sizeof(*item));
    strncpy(item->name, pSym->Name, sizeof(item->name) - 1);
    item->size = symSize > 0 ? symSize : 4;
    item->signed_disp = (int32_t)(pSym->Address & 0xFFFFFFFF);

    DWORD64 abs_addr = pSym->Address;
    if (pSym->Flags & SYMFLAG_REGREL) {
        DWORD64 base = (pSym->Register == 335 || pSym->Register == 21 || pSym->Register == 23 || pSym->Register == 7) ? u->regs->sp : u->regs->bp;
        abs_addr = (DWORD64)((int64_t)base + (int64_t)item->signed_disp);
    }
    item->address = abs_addr;

    DWORD tag = 0;
    SymGetTypeInfo(u->ctx->hProcess, pSym->ModBase, pSym->TypeIndex, TI_GET_SYMTAG, &tag);
    if (tag == 14) { // SymTagPointerType
        strcpy(item->type_name, "ptr");
        DWORD64 ptr_val = 0;
        if (ReadTargetMem(u->ctx->hProcess, abs_addr, &ptr_val, u->regs->ptr_size)) {
            snprintf(item->value_preview, sizeof(item->value_preview), "0x%08llX", (unsigned long long)ptr_val);
        }
    }
    else if (tag == 15) { // SymTagArrayType
        strcpy(item->type_name, "array");
        int32_t v0 = 0;
        if (ReadTargetMem(u->ctx->hProcess, abs_addr, &v0, sizeof(v0))) {
            snprintf(item->value_preview, sizeof(item->value_preview), "[0]=%d ...", v0);
        }
    }
    else if (tag == 11) { // SymTagUDT
        strcpy(item->type_name, "struct");
        strcpy(item->value_preview, "{ UDT }");
    }
    else {
        strcpy(item->type_name, "scalar");
        int32_t val = 0;
        if (ReadTargetMem(u->ctx->hProcess, abs_addr, &val, sizeof(val))) {
            snprintf(item->value_preview, sizeof(item->value_preview), "%d (0x%08X)", val, (uint32_t)val);
        }
    }
    return TRUE;
}

static void CaptureDebugSnapshot(DebugSessionCtx* ctx, bool paused) {
    IDEDbgRegs regs;
    if (!GetDbgRegs(ctx, &regs)) {
        memset(&regs, 0, sizeof(regs));
        regs.ptr_size = ctx->target_is_x86 ? 4 : 8;
    }

    IDEDebugSnapshot next;
    memset(&next, 0, sizeof(next));
    next.active = true;
    next.paused = paused;
    next.mod_base = ctx->mod_base;
    memcpy(next.breakpoints, ctx->breakpoints, sizeof(next.breakpoints));

    EnterCriticalSection(&g_ide.dbg_lock);
    next.pending_bp_count = g_ide.dbg_snap.pending_bp_count;
    if (next.pending_bp_count > IDE_MAX_PENDING_BPS) next.pending_bp_count = IDE_MAX_PENDING_BPS;
    if (next.pending_bp_count > 0) {
        memcpy(next.pending_bps, g_ide.dbg_snap.pending_bps, sizeof(IDEPendingBp) * (size_t)next.pending_bp_count);
    }
    LeaveCriticalSection(&g_ide.dbg_lock);

    next.eip = regs.ip;
    next.esp = regs.sp;
    next.ebp = regs.bp;
    next.eax = regs.ax;
    next.ebx = regs.bx;
    next.ecx = regs.cx;
    next.edx = regs.dx;
    next.eflags = regs.eflags;
    next.dr0 = regs.dr0;
    next.dr6 = regs.dr6;
    next.dr7 = regs.dr7;

    DWORD64 base = ctx->mod_base ? ctx->mod_base : (DWORD64)ctx->dbg_info.image_base;
    if (ctx->dbg_info.loaded && next.eip >= base) {
        uint32_t rva = (uint32_t)(next.eip - base);
        const char* dbg_file = NULL;
        int dbg_line = 0;
        if (c89dbg_find_addr_line(&ctx->dbg_info, rva, &dbg_file, &dbg_line)) {
            next.current_line = (DWORD)dbg_line;
            if (dbg_file) strncpy(next.current_file, dbg_file, MAX_PATH - 1);
        }
    }

    if (next.current_line == 0 && ctx->symbols_ok) {
        IMAGEHLP_LINE64 line_info;
        DWORD line_disp = 0;
        memset(&line_info, 0, sizeof(line_info));
        line_info.SizeOfStruct = sizeof(line_info);
        if (SymGetLineFromAddr64(ctx->hProcess, next.eip, &line_disp, &line_info)) {
            next.current_line = line_info.LineNumber;
            if (line_info.FileName) {
                strncpy(next.current_file, line_info.FileName, MAX_PATH - 1);
            }
        }
    }

    // Call stack: StackWalk64 (WOW64-safe) + .c89dbg symbol fallback + EBP chain fallback
    STACKFRAME64 sf;
    memset(&sf, 0, sizeof(sf));
    DWORD machine = IMAGE_FILE_MACHINE_I386;
#ifdef _WIN64
    WOW64_CONTEXT walk_wctx;
    CONTEXT walk_ctx;
    void* walk_ctx_ptr = NULL;
    if (ctx->target_is_x86) {
        memset(&walk_wctx, 0, sizeof(walk_wctx));
        walk_wctx.ContextFlags = WOW64_CONTEXT_FULL;
        Wow64GetThreadContext(ctx->hThread, &walk_wctx);
        machine = IMAGE_FILE_MACHINE_I386;
        sf.AddrPC.Offset = regs.ip;
        sf.AddrFrame.Offset = regs.bp;
        sf.AddrStack.Offset = regs.sp;
        walk_ctx_ptr = &walk_wctx;
    }
    else {
        memset(&walk_ctx, 0, sizeof(walk_ctx));
        walk_ctx.ContextFlags = CONTEXT_FULL;
        GetThreadContext(ctx->hThread, &walk_ctx);
        machine = IMAGE_FILE_MACHINE_AMD64;
        sf.AddrPC.Offset = regs.ip;
        sf.AddrFrame.Offset = regs.bp;
        sf.AddrStack.Offset = regs.sp;
        walk_ctx_ptr = &walk_ctx;
    }
#else
    CONTEXT walk_ctx;
    memset(&walk_ctx, 0, sizeof(walk_ctx));
    walk_ctx.ContextFlags = CONTEXT_FULL;
    GetThreadContext(ctx->hThread, &walk_ctx);
    void* walk_ctx_ptr = &walk_ctx;
    sf.AddrPC.Offset = regs.ip;
    sf.AddrFrame.Offset = regs.bp;
    sf.AddrStack.Offset = regs.sp;
#endif
    sf.AddrPC.Mode = AddrModeFlat;
    sf.AddrFrame.Mode = AddrModeFlat;
    sf.AddrStack.Mode = AddrModeFlat;

    BYTE sym_buf[sizeof(SYMBOL_INFO) + 128];
    PSYMBOL_INFO pSym = (PSYMBOL_INFO)sym_buf;
    for (int f = 0; f < IDE_MAX_FRAMES; f++) {
        if (!StackWalk64(machine, ctx->hProcess, ctx->hThread, &sf, walk_ctx_ptr, NULL,
            SymFunctionTableAccess64, SymGetModuleBase64, NULL)) break;
        if (sf.AddrPC.Offset == 0) break;

        IDEStackFrame* fr = &next.frames[next.frame_count++];
        memset(fr, 0, sizeof(*fr));
        fr->eip = sf.AddrPC.Offset;
        fr->ebp = sf.AddrFrame.Offset;
        fr->return_addr = sf.AddrReturn.Offset;

        bool named = false;
        if (ctx->dbg_info.loaded && fr->eip >= base) {
            const C89DbgFunc* fn = c89dbg_find_func_by_rva(&ctx->dbg_info, (uint32_t)(fr->eip - base));
            if (fn) {
                strncpy(fr->function_name, fn->name, sizeof(fr->function_name) - 1);
                fr->displacement = fr->eip - (base + fn->start_rva);
                named = true;
            }
        }
        if (!named && ctx->symbols_ok) {
            memset(pSym, 0, sizeof(sym_buf));
            pSym->SizeOfStruct = sizeof(SYMBOL_INFO);
            pSym->MaxNameLen = 120;
            DWORD64 disp64 = 0;
            if (SymFromAddr(ctx->hProcess, sf.AddrPC.Offset, &disp64, pSym)) {
                strncpy(fr->function_name, pSym->Name, sizeof(fr->function_name) - 1);
                fr->displacement = disp64;
                named = true;
            }
        }
        if (!named) {
            strcpy(fr->function_name, "<unknown>");
        }
    }

    if (next.frame_count == 0 && ctx->dbg_info.loaded) {
        DWORD64 cur_pc = regs.ip;
        DWORD64 cur_bp = regs.bp;
        for (int f = 0; f < IDE_MAX_FRAMES && cur_pc != 0; f++) {
            IDEStackFrame* fr = &next.frames[next.frame_count++];
            memset(fr, 0, sizeof(*fr));
            fr->eip = cur_pc;
            fr->ebp = cur_bp;
            if (cur_pc >= base) {
                const C89DbgFunc* fn = c89dbg_find_func_by_rva(&ctx->dbg_info, (uint32_t)(cur_pc - base));
                if (fn) {
                    strncpy(fr->function_name, fn->name, sizeof(fr->function_name) - 1);
                    fr->displacement = cur_pc - (base + fn->start_rva);
                }
                else {
                    strcpy(fr->function_name, "<unknown>");
                }
            }
            else {
                strcpy(fr->function_name, "<external>");
            }
            if (cur_bp < 0x1000) break;
            DWORD prev_bp = 0, ret_pc = 0;
            if (!ReadTargetMem(ctx->hProcess, cur_bp, &prev_bp, 4) ||
                !ReadTargetMem(ctx->hProcess, cur_bp + 4, &ret_pc, 4)) break;
            fr->return_addr = ret_pc;
            if (prev_bp <= cur_bp) break;
            cur_bp = prev_bp;
            cur_pc = ret_pc;
        }
    }

    // Enumerate locals in active frame
    if (ctx->symbols_ok) {
        IMAGEHLP_STACK_FRAME im_sf;
        memset(&im_sf, 0, sizeof(im_sf));
        im_sf.InstructionOffset = next.eip;
        im_sf.StackOffset = next.esp;
        im_sf.FrameOffset = next.ebp;
        SymSetContext(ctx->hProcess, &im_sf, NULL);

        EnumLocalsUiCtx el_ctx = { ctx, &next, &regs };
        SymEnumSymbols(ctx->hProcess, 0, NULL, CollectLocalsCallback, &el_ctx);
    }

    if (next.local_count == 0 && ctx->dbg_info.loaded && next.eip >= base) {
        uint32_t rva = (uint32_t)(next.eip - base);
        const C89DbgFunc* fn = c89dbg_find_func_by_rva(&ctx->dbg_info, rva);
        if (fn) {
            for (int i = 0; i < ctx->dbg_info.local_count && next.local_count < IDE_MAX_LOCALS; i++) {
                const C89DbgLocal* loc = &ctx->dbg_info.locals[i];
                if (loc->func_index != fn->index) continue;

                IDELocalSymbol* item = &next.locals[next.local_count++];
                memset(item, 0, sizeof(*item));
                strncpy(item->name, loc->name, sizeof(item->name) - 1);
                strncpy(item->type_name, loc->type_name, sizeof(item->type_name) - 1);
                item->size = (DWORD)(loc->size > 0 ? loc->size : 4);
                item->signed_disp = loc->ebp_offset;
                item->address = (DWORD64)((int64_t)next.ebp + (int64_t)loc->ebp_offset);

                if (strchr(loc->type_name, '*') != NULL) {
                    DWORD32 pval = 0;
                    if (ReadTargetMem(ctx->hProcess, item->address, &pval, 4)) {
                        snprintf(item->value_preview, sizeof(item->value_preview), "0x%08X", (unsigned int)pval);
                    }
                }
                else if (loc->size == 1) {
                    signed char cv = 0;
                    if (ReadTargetMem(ctx->hProcess, item->address, &cv, 1)) {
                        snprintf(item->value_preview, sizeof(item->value_preview), "%d ('%c')",
                            (int)cv, (cv >= 32 && cv < 127) ? cv : '.');
                    }
                }
                else if (loc->size == 2) {
                    int16_t sv = 0;
                    if (ReadTargetMem(ctx->hProcess, item->address, &sv, 2)) {
                        snprintf(item->value_preview, sizeof(item->value_preview), "%d (0x%04X)",
                            (int)sv, (unsigned int)(uint16_t)sv);
                    }
                }
                else {
                    int32_t iv = 0;
                    if (ReadTargetMem(ctx->hProcess, item->address, &iv, 4)) {
                        snprintf(item->value_preview, sizeof(item->value_preview), "%d (0x%08X)", iv, (uint32_t)iv);
                    }
                }
            }
        }
    }

    EnterCriticalSection(&g_ide.dbg_lock);
    g_ide.dbg_snap = next;
    LeaveCriticalSection(&g_ide.dbg_lock);

    PostMessageA(g_ide.hwndMain, WM_APP_DEBUG_STATE, 0, 0);
}

static bool HandleInteractiveConsoleCmd(DebugSessionCtx* ctx, const char* raw_cmd, bool* resume_exec) {
    *resume_exec = false;
    char cmd[64] = { 0 };
    char arg1[128] = { 0 };
    char arg2[128] = { 0 };
    sscanf(raw_cmd, "%63s %127s %127s", cmd, arg1, arg2);

    IDEDbgRegs regs;
    if (!GetDbgRegs(ctx, &regs)) {
        memset(&regs, 0, sizeof(regs));
        regs.ptr_size = ctx->target_is_x86 ? 4 : 8;
    }

    if (strcmp(cmd, "c") == 0) {
        ctx->single_stepping = false;
        *resume_exec = true;
        return true;
    }
    if (strcmp(cmd, "si") == 0) {
        ctx->single_stepping = true;
        SetDbgIPAndTF(ctx, false, 0, true, true);
        *resume_exec = true;
        return true;
    }
    if (strcmp(cmd, "so") == 0) {
        BYTE ins[2] = { 0, 0 };
        if (ReadTargetMem(ctx->hProcess, regs.ip, ins, 2) && ins[0] == 0xE8) {
            AddBreakpointSlot(ctx, (void*)(ULONG_PTR)(regs.ip + 5), 0, NULL, true, false);
            PostDbgLog("[*] Step Over: temporary 0xCC injected past CALL (+5).\r\n");
        }
        else {
            ctx->single_stepping = true;
            SetDbgIPAndTF(ctx, false, 0, true, true);
        }
        *resume_exec = true;
        return true;
    }
    if (strcmp(cmd, "out") == 0) {
        DWORD64 ret_addr = 0;
        if (regs.ptr_size == 4) {
            DWORD ret32 = 0;
            if (ReadTargetMem(ctx->hProcess, regs.bp + 4, &ret32, 4)) ret_addr = ret32;
        }
        else {
            ReadTargetMem(ctx->hProcess, regs.bp + 8, &ret_addr, 8);
        }
        if (ret_addr) {
            AddBreakpointSlot(ctx, (void*)(ULONG_PTR)ret_addr, 0, NULL, true, false);
            PostDbgLog("[*] Step Out: temporary 0xCC injected at return address.\r\n");
        }
        *resume_exec = true;
        return true;
    }
    if (strcmp(cmd, "r") == 0) {
        char buf[256];
        if (regs.ptr_size == 4) {
            snprintf(buf, sizeof(buf),
                "EIP=%08lX ESP=%08lX EBP=%08lX EAX=%08lX ECX=%08lX EDX=%08lX EBX=%08lX EFlags=%08lX\r\n",
                (DWORD)regs.ip, (DWORD)regs.sp, (DWORD)regs.bp,
                (DWORD)regs.ax, (DWORD)regs.cx, (DWORD)regs.dx, (DWORD)regs.bx, regs.eflags);
        }
        else {
            snprintf(buf, sizeof(buf),
                "RIP=%016llX RSP=%016llX RBP=%016llX RAX=%016llX EFlags=%08lX\r\n",
                (unsigned long long)regs.ip, (unsigned long long)regs.sp,
                (unsigned long long)regs.bp, (unsigned long long)regs.ax, regs.eflags);
        }
        PostDbgLog(buf);
        return true;
    }
    if (strcmp(cmd, "bp") == 0 && arg1[0]) {
        DWORD line = 0;
        const char* file = NULL;
        void* addr = NULL;
        int actual_line = 0;

        if (arg2[0]) {
            file = arg1;
            line = (DWORD)strtoul(arg2, NULL, 10);
        }
        else if (arg1[0] >= '0' && arg1[0] <= '9') {
            line = (DWORD)strtoul(arg1, NULL, 10);
        }
        else if (ctx->dbg_info.loaded) {
            const C89DbgFunc* fn = c89dbg_find_func_by_name(&ctx->dbg_info, arg1);
            if (fn) {
                DWORD64 base = ctx->mod_base ? ctx->mod_base : (DWORD64)ctx->dbg_info.image_base;
                addr = (void*)(ULONG_PTR)(base + fn->start_rva);
                actual_line = fn->start_line;
                file = fn->file;
            }
        }

        if (!addr && line > 0) {
            ResolveSourceLocationToAddress(ctx, file, (int)line, &addr, &actual_line, &file);
        }
        if (addr) {
            bool ok = AddBreakpointSlot(ctx, addr, (DWORD)actual_line, file, false, true);
            if (ok && actual_line > 0) {
                EnterCriticalSection(&g_ide.dbg_lock);
                bool exists = false;
                for (int i = 0; i < g_ide.dbg_snap.pending_bp_count; i++) {
                    if (g_ide.dbg_snap.pending_bps[i].line == actual_line &&
                        (!file || !file[0] || c89dbg_same_file(g_ide.dbg_snap.pending_bps[i].file, file))) {
                        exists = true;
                        break;
                    }
                }
                if (!exists && g_ide.dbg_snap.pending_bp_count < IDE_MAX_PENDING_BPS) {
                    IDEPendingBp* pb = &g_ide.dbg_snap.pending_bps[g_ide.dbg_snap.pending_bp_count++];
                    memset(pb, 0, sizeof(*pb));
                    if (file) strncpy(pb->file, file, sizeof(pb->file) - 1);
                    pb->line = actual_line;
                }
                LeaveCriticalSection(&g_ide.dbg_lock);
            }
            char msg[220];
            snprintf(msg, sizeof(msg), "[%s] Breakpoint at line %d -> 0x%08llX\r\n",
                ok ? "+" : "-", actual_line, (unsigned long long)(ULONG_PTR)addr);
            PostDbgLog(msg);
            CaptureDebugSnapshot(ctx, true);
        }
        else {
            PostDbgLog("[-] Could not resolve target breakpoint address.\r\n");
        }
        return true;
    }
    if (strcmp(cmd, "wp") == 0 && arg1[0]) {
        DWORD64 addr = 0;
        if (ResolveLocalAddress(ctx, &regs, arg1, &addr, NULL, NULL, NULL)) {
            if (SetDbgWatchpointDR0(ctx, addr)) {
                ctx->watched_addr = (void*)(ULONG_PTR)addr;
                char msg[160];
                snprintf(msg, sizeof(msg), "[+] DR0 write watchpoint armed on '%s' (0x%08llX)\r\n",
                    arg1, (unsigned long long)addr);
                PostDbgLog(msg);
                CaptureDebugSnapshot(ctx, true);
            }
            else {
                PostDbgLog("[-] Failed writing debug registers (DR0/DR7).\r\n");
            }
        }
        else {
            PostDbgLog("[-] Variable not found in active frame.\r\n");
        }
        return true;
    }
    if (strcmp(cmd, "print") == 0 && arg1[0]) {
        bool deref = (arg1[0] == '*');
        const char* vname = deref ? (arg1 + 1) : arg1;
        DWORD64 addr = 0;
        if (ResolveLocalAddress(ctx, &regs, vname, &addr, NULL, NULL, NULL)) {
            if (deref) {
                DWORD64 pval = 0;
                if (ReadTargetMem(ctx->hProcess, addr, &pval, regs.ptr_size)) {
                    addr = pval;
                }
            }
            int32_t val = 0;
            if (ReadTargetMem(ctx->hProcess, addr, &val, sizeof(val))) {
                char msg[160];
                snprintf(msg, sizeof(msg), "  %s @ 0x%08llX = %d (0x%08X)\r\n",
                    arg1, (unsigned long long)addr, val, (uint32_t)val);
                PostDbgLog(msg);
            }
        }
        else {
            PostDbgLog("[-] Unable to resolve local symbol in active frame.\r\n");
        }
        return true;
    }
    if (strcmp(cmd, "set") == 0 && arg1[0] && arg2[0]) {
        DWORD64 addr = 0;
        if (ResolveLocalAddress(ctx, &regs, arg1, &addr, NULL, NULL, NULL)) {
            int32_t new_val = atoi(arg2);
            WriteTargetMem(ctx->hProcess, (LPVOID)(ULONG_PTR)addr, &new_val, sizeof(new_val));
            char msg[160];
            snprintf(msg, sizeof(msg), "[+] Set '%s' = %d\r\n", arg1, new_val);
            PostDbgLog(msg);
            CaptureDebugSnapshot(ctx, true);
        }
        else {
            PostDbgLog("[-] Variable not found.\r\n");
        }
        return true;
    }
    if (strcmp(cmd, "x") == 0 && arg1[0]) {
        DWORD64 addr = 0;
        bool resolved = false;
        if (_stricmp(arg1, "esp") == 0 || _stricmp(arg1, "rsp") == 0) { addr = regs.sp; resolved = true; }
        else if (_stricmp(arg1, "ebp") == 0 || _stricmp(arg1, "rbp") == 0) { addr = regs.bp; resolved = true; }
        else if (_stricmp(arg1, "eip") == 0 || _stricmp(arg1, "rip") == 0) { addr = regs.ip; resolved = true; }
        else if (_stricmp(arg1, "eax") == 0 || _stricmp(arg1, "rax") == 0) { addr = regs.ax; resolved = true; }
        else if (_stricmp(arg1, "ebx") == 0 || _stricmp(arg1, "rbx") == 0) { addr = regs.bx; resolved = true; }
        else if (_stricmp(arg1, "ecx") == 0 || _stricmp(arg1, "rcx") == 0) { addr = regs.cx; resolved = true; }
        else if (_stricmp(arg1, "edx") == 0 || _stricmp(arg1, "rdx") == 0) { addr = regs.dx; resolved = true; }
        else {
            char* endp = NULL;
            DWORD64 parsed = strtoull(arg1, &endp, 16);
            if (endp && endp != arg1 && *endp == '\0') {
                addr = parsed;
                resolved = true;
            }
            else {
                bool deref = (arg1[0] == '*');
                const char* vname = (arg1[0] == '&' || arg1[0] == '*') ? (arg1 + 1) : arg1;
                if (ResolveLocalAddress(ctx, &regs, vname, &addr, NULL, NULL, NULL)) {
                    if (deref) {
                        DWORD64 pval = 0;
                        if (ReadTargetMem(ctx->hProcess, addr, &pval, regs.ptr_size)) {
                            addr = pval;
                        }
                    }
                    resolved = true;
                }
            }
        }

        if (!resolved || addr == 0) {
            char err_msg[256];
            snprintf(err_msg, sizeof(err_msg), "[-] Invalid or unresolved memory address '%s'.\r\n", arg1);
            PostDbgLog(err_msg);
            PostMemLog(err_msg);
            return true;
        }

        int len = arg2[0] ? atoi(arg2) : 64;
        if (len < 16) len = 16;
        if (len > 256) len = 256;
        BYTE mem[256];
        SIZE_T rd = 0;
        if (!ReadProcessMemory(ctx->hProcess, (LPCVOID)(ULONG_PTR)addr, mem, (SIZE_T)len, &rd) || rd == 0) {
            // Retry byte-by-byte up to page boundary if the requested span crosses an unmapped page
            rd = 0;
            for (int k = 0; k < len; k++) {
                BYTE b = 0;
                SIZE_T one = 0;
                if (ReadProcessMemory(ctx->hProcess, (LPCVOID)(ULONG_PTR)(addr + (DWORD64)k), &b, 1, &one) && one == 1) {
                    mem[rd++] = b;
                }
                else {
                    break;
                }
            }
        }
        if (rd > 0) {
            char line[160];
            for (SIZE_T off = 0; off < rd; off += 16) {
                int pos = snprintf(line, sizeof(line), "%08llX  ", (unsigned long long)(addr + off));
                for (SIZE_T j = 0; j < 16; j++) {
                    if (off + j < rd) pos += snprintf(line + pos, sizeof(line) - pos, "%02X ", mem[off + j]);
                    else pos += snprintf(line + pos, sizeof(line) - pos, "   ");
                    if (j == 7) pos += snprintf(line + pos, sizeof(line) - pos, " ");
                }
                pos += snprintf(line + pos, sizeof(line) - pos, " |");
                for (SIZE_T j = 0; j < 16 && off + j < rd; j++) {
                    unsigned char ch = mem[off + j];
                    line[pos++] = (ch >= 32 && ch <= 126) ? (char)ch : '.';
                }
                snprintf(line + pos, sizeof(line) - pos, "|\r\n");
                PostDbgLog(line);
                PostMemLog(line);
            }
        }
        else {
            DWORD err = GetLastError();
            char err_msg[256];
            snprintf(err_msg, sizeof(err_msg),
                "[-] ReadProcessMemory failed at 0x%08llX (Win32 Error %lu).\r\n",
                (unsigned long long)addr, err);
            PostDbgLog(err_msg);
            PostMemLog(err_msg);
        }
        return true;
    }

    PostDbgLog("[?] Commands: c, si, so, out, r, bp <line|file line|func>, wp <var>, print <var>, set <var> <val>, x <hex|reg|var> [len]\r\n");
    return false;
}

static void WaitAndProcessGuiCommands(DebugSessionCtx* ctx) {
    CaptureDebugSnapshot(ctx, true);
    for (;;) {
        WaitForSingleObject(g_ide.dbg_cmd_event, INFINITE);

        EnterCriticalSection(&g_ide.dbg_lock);
        IDEDebugCommandKind cmd = g_ide.pending_cmd;
        char cmd_text[256];
        strncpy(cmd_text, g_ide.pending_console_line, sizeof(cmd_text) - 1);
        cmd_text[sizeof(cmd_text) - 1] = '\0';
        g_ide.pending_cmd = DBG_CMD_NONE;
        LeaveCriticalSection(&g_ide.dbg_lock);

        if (cmd == DBG_CMD_STOP) {
            ctx->stop_requested = true;
            TerminateProcess(ctx->hProcess, 1);
            return;
        }
        if (cmd == DBG_CMD_SYNC_BPS) {
            SyncPendingBreakpoints(ctx);
            CaptureDebugSnapshot(ctx, true);
            continue;
        }
        bool resume = false;
        if (cmd == DBG_CMD_CONTINUE) HandleInteractiveConsoleCmd(ctx, "c", &resume);
        else if (cmd == DBG_CMD_STEP_INTO) HandleInteractiveConsoleCmd(ctx, "si", &resume);
        else if (cmd == DBG_CMD_STEP_OVER) HandleInteractiveConsoleCmd(ctx, "so", &resume);
        else if (cmd == DBG_CMD_STEP_OUT) HandleInteractiveConsoleCmd(ctx, "out", &resume);
        else if (cmd == DBG_CMD_EVAL_CONSOLE) HandleInteractiveConsoleCmd(ctx, cmd_text, &resume);

        if (resume) {
            EnterCriticalSection(&g_ide.dbg_lock);
            g_ide.dbg_snap.paused = false;
            LeaveCriticalSection(&g_ide.dbg_lock);
            PostMessageA(g_ide.hwndMain, WM_APP_DEBUG_STATE, 0, 0);
            return;
        }
    }
}

typedef struct {
    HANDLE hReadPipe;
} DbgPipeCtx;

static DWORD WINAPI DbgPipeReaderThread(LPVOID param) {
    DbgPipeCtx* p = (DbgPipeCtx*)param;
    char buf[1024];
    DWORD bytes_read = 0;
    bool last_cr = false;
    while (ReadFile(p->hReadPipe, buf, sizeof(buf) - 1, &bytes_read, NULL) && bytes_read > 0) {
        char* out = (char*)malloc((size_t)bytes_read * 2 + 1);
        if (out) {
            size_t j = 0;
            for (DWORD i = 0; i < bytes_read; i++) {
                char c = buf[i];
                if (c == '\n') {
                    if (!last_cr) out[j++] = '\r';
                    out[j++] = '\n';
                    last_cr = false;
                }
                else {
                    out[j++] = c;
                    last_cr = (c == '\r');
                }
            }
            out[j] = '\0';
            if (j > 0) {
                PostDbgLog(out);
                char* copy2 = _strdup(out);
                if (copy2 && g_ide.hwndMain) {
                    PostMessageA(g_ide.hwndMain, WM_APP_RUN_LOG, 0, (LPARAM)copy2);
                }
                else {
                    free(copy2);
                }
            }
            free(out);
        }
    }
    CloseHandle(p->hReadPipe);
    free(p);
    return 0;
}

static DWORD WINAPI DebugWorkerThread(LPVOID param) {
    DebugSessionCtx* ctx = (DebugSessionCtx*)param;
    ctx->rearm_bp_idx = -1;

    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;

    HANDLE hReadPipe = NULL, hWritePipe = NULL;
    HANDLE hNullIn = INVALID_HANDLE_VALUE;
    HANDLE hPipeThread = NULL;

    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);

    BOOL inherit = FALSE;
    DWORD create_flags = DEBUG_PROCESS | DEBUG_ONLY_THIS_PROCESS;
    if (CreatePipe(&hReadPipe, &hWritePipe, &sa, 0)) {
        SetHandleInformation(hReadPipe, HANDLE_FLAG_INHERIT, 0);
        hNullIn = CreateFileA("NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
            &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        si.hStdOutput = hWritePipe;
        si.hStdError = hWritePipe;
        si.hStdInput = (hNullIn != INVALID_HANDLE_VALUE) ? hNullIn : GetStdHandle(STD_INPUT_HANDLE);
        inherit = TRUE;
        create_flags |= CREATE_NO_WINDOW;
    }

    if (!CreateProcessA(ctx->exe_path, NULL, NULL, NULL, inherit,
        create_flags, NULL, g_ide.workspace_dir, &si, &pi)) {
        PostDbgLog("[-] CreateProcessA(DEBUG_PROCESS) failed for target executable.\r\n");
        if (hNullIn != INVALID_HANDLE_VALUE) CloseHandle(hNullIn);
        if (hWritePipe) CloseHandle(hWritePipe);
        if (hReadPipe) CloseHandle(hReadPipe);
        PostMessageA(g_ide.hwndMain, WM_APP_DEBUG_EXITED, 1, 0);
        c89dbg_free(&ctx->dbg_info);
        free(ctx);
        return 1;
    }

    if (hNullIn != INVALID_HANDLE_VALUE) CloseHandle(hNullIn);
    if (hWritePipe) CloseHandle(hWritePipe);
    if (hReadPipe) {
        DbgPipeCtx* pctx = (DbgPipeCtx*)malloc(sizeof(DbgPipeCtx));
        if (pctx) {
            pctx->hReadPipe = hReadPipe;
            hPipeThread = CreateThread(NULL, 0, DbgPipeReaderThread, pctx, 0, NULL);
            if (!hPipeThread) {
                CloseHandle(hReadPipe);
                free(pctx);
            }
        }
        else {
            CloseHandle(hReadPipe);
        }
    }

    ctx->hProcess = pi.hProcess;
    ctx->hThread = pi.hThread;

    char start_msg[512];
    snprintf(start_msg, sizeof(start_msg), "[+] Attached to PID %lu: %s\r\n", pi.dwProcessId, ctx->exe_path);
    PostDbgLog(start_msg);

    DEBUG_EVENT ev;
    DWORD exit_code = 0;
    bool running = true;

    while (running) {
        BOOL got = WaitForDebugEvent(&ev, 50);
        if (!got) {
            DWORD err = GetLastError();
            if (err == ERROR_SEM_TIMEOUT) {
                bool need_sync = false;
                bool need_stop = false;
                EnterCriticalSection(&g_ide.dbg_lock);
                need_sync = g_ide.bp_sync_dirty;
                need_stop = (g_ide.pending_cmd == DBG_CMD_STOP) || ctx->stop_requested;
                LeaveCriticalSection(&g_ide.dbg_lock);

                if (need_stop) {
                    TerminateProcess(ctx->hProcess, 1);
                }
                else if (need_sync) {
                    SuspendThread(ctx->hThread);
                    SyncPendingBreakpoints(ctx);
                    ResumeThread(ctx->hThread);
                }
                continue;
            }
            break;
        }

        DWORD cont = DBG_CONTINUE;

        switch (ev.dwDebugEventCode) {
        case CREATE_PROCESS_DEBUG_EVENT: {
            HANDLE hFile = ev.u.CreateProcessInfo.hFile;
            DWORD64 base = (DWORD64)(ULONG_PTR)ev.u.CreateProcessInfo.lpBaseOfImage;
            ctx->mod_base = base;
            ctx->target_is_x86 = DetectTargetIsX86(ctx->hProcess, base);

            char sym_search[MAX_PATH * 2 + 4];
            char exe_dir_buf[MAX_PATH];
            strncpy(exe_dir_buf, ctx->exe_path, MAX_PATH - 1);
            exe_dir_buf[MAX_PATH - 1] = '\0';
            char* sl1 = strrchr(exe_dir_buf, '\\');
            char* sl2 = strrchr(exe_dir_buf, '/');
            char* sl = sl1 > sl2 ? sl1 : sl2;
            if (sl) {
                *sl = '\0';
                snprintf(sym_search, sizeof(sym_search), "%s;%s", exe_dir_buf, g_ide.workspace_dir);
            }
            else {
                snprintf(sym_search, sizeof(sym_search), "%s", g_ide.workspace_dir);
            }

            SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_DEFERRED_LOADS);
            if (SymInitialize(ctx->hProcess, sym_search, FALSE)) {
                DWORD fsize = hFile ? GetFileSize(hFile, NULL) : 0;
                DWORD64 sym_base = SymLoadModule64(ctx->hProcess, hFile, ctx->exe_path, NULL, base, fsize);
                if (sym_base != 0) {
                    ctx->mod_base = sym_base;
                    ctx->symbols_ok = true;
                }
            }
            if (hFile) CloseHandle(hFile);

            if (c89dbg_load_for_exe(ctx->exe_path, &ctx->dbg_info)) {
                char dbg_msg[192];
                snprintf(dbg_msg, sizeof(dbg_msg),
                    "[+] Loaded .c89dbg symbols (%d funcs, %d lines, %d locals, arch=%s).\r\n",
                    ctx->dbg_info.func_count, ctx->dbg_info.line_count, ctx->dbg_info.local_count,
                    ctx->target_is_x86 ? "x86/WOW64" : "x64");
                PostDbgLog(dbg_msg);
            }

            // Apply all gutter-armed breakpoints immediately
            SyncPendingBreakpoints(ctx);

            // If no user breakpoints are armed, automatically break at main() entry
            int pending_cnt = 0;
            EnterCriticalSection(&g_ide.dbg_lock);
            pending_cnt = g_ide.dbg_snap.pending_bp_count;
            LeaveCriticalSection(&g_ide.dbg_lock);

            if (pending_cnt == 0) {
                void* main_addr = NULL;
                int main_line = 0;
                const char* main_file = NULL;
                if (ctx->dbg_info.loaded) {
                    const C89DbgFunc* fn = c89dbg_find_func_by_name(&ctx->dbg_info, "main");
                    if (fn) {
                        uint32_t first_rva = fn->start_rva;
                        for (int i = 0; i < ctx->dbg_info.line_count; i++) {
                            if (ctx->dbg_info.lines[i].rva >= fn->start_rva &&
                                ctx->dbg_info.lines[i].rva < fn->end_rva) {
                                first_rva = ctx->dbg_info.lines[i].rva;
                                main_line = ctx->dbg_info.lines[i].line;
                                main_file = ctx->dbg_info.lines[i].file;
                                break;
                            }
                        }
                        if (main_line == 0) {
                            main_line = fn->start_line;
                            main_file = fn->file;
                        }
                        main_addr = (void*)(ULONG_PTR)(ctx->mod_base + (DWORD64)first_rva);
                    }
                }
                if (!main_addr && ctx->symbols_ok) {
                    BYTE sym_buf[sizeof(SYMBOL_INFO) + 128];
                    PSYMBOL_INFO pSym = (PSYMBOL_INFO)sym_buf;
                    memset(pSym, 0, sizeof(sym_buf));
                    pSym->SizeOfStruct = sizeof(SYMBOL_INFO);
                    pSym->MaxNameLen = 120;
                    if (SymFromName(ctx->hProcess, "main", pSym)) {
                        main_addr = (void*)(ULONG_PTR)pSym->Address;
                    }
                }
                if (main_addr) {
                    if (AddBreakpointSlot(ctx, main_addr, (DWORD)main_line, main_file, true, false)) {
                        char bp_msg[160];
                        snprintf(bp_msg, sizeof(bp_msg), "[+] Auto-armed entry breakpoint at main() -> 0x%08llX\r\n",
                            (unsigned long long)(ULONG_PTR)main_addr);
                        PostDbgLog(bp_msg);
                    }
                }
            }
            break;
        }
        case EXCEPTION_DEBUG_EVENT: {
            DWORD code = ev.u.Exception.ExceptionRecord.ExceptionCode;
            if (code == EXCEPTION_BREAKPOINT || code == STATUS_WX86_BREAKPOINT) {
                void* addr = ev.u.Exception.ExceptionRecord.ExceptionAddress;
                int idx = FindBreakpointAt(ctx, addr);
                if (idx != -1) {
                    RestoreBreakpointByte(ctx, idx);
                    SetDbgIPAndTF(ctx, true, (DWORD64)(ULONG_PTR)addr, false, false);

                    DWORD bp_line = ctx->breakpoints[idx].line_number;
                    char bp_file[MAX_PATH];
                    strncpy(bp_file, ctx->breakpoints[idx].file, MAX_PATH - 1);
                    bp_file[MAX_PATH - 1] = '\0';

                    if (ctx->breakpoints[idx].is_temporary) {
                        memset(&ctx->breakpoints[idx], 0, sizeof(ctx->breakpoints[idx]));
                    }
                    else {
                        ctx->rearm_bp_idx = idx;
                        SetDbgIPAndTF(ctx, false, 0, true, true);
                    }

                    char hit_msg[256];
                    if (bp_line > 0) {
                        snprintf(hit_msg, sizeof(hit_msg), "[+] Breakpoint hit at %s:%lu (0x%08llX).\r\n",
                            bp_file[0] ? c89dbg_basename(bp_file) : "source",
                            bp_line, (unsigned long long)(ULONG_PTR)addr);
                    }
                    else {
                        snprintf(hit_msg, sizeof(hit_msg), "[+] Breakpoint hit at 0x%08llX.\r\n",
                            (unsigned long long)(ULONG_PTR)addr);
                    }
                    PostDbgLog(hit_msg);
                    WaitAndProcessGuiCommands(ctx);
                }
                else if (code == EXCEPTION_BREAKPOINT && !ctx->loader_bp_seen) {
                    ctx->loader_bp_seen = true;
                    // Re-sync any breakpoints if symbols became ready
                    bool dirty = false;
                    EnterCriticalSection(&g_ide.dbg_lock);
                    dirty = g_ide.bp_sync_dirty;
                    LeaveCriticalSection(&g_ide.dbg_lock);
                    if (dirty) SyncPendingBreakpoints(ctx);
                }
                else if (code == STATUS_WX86_BREAKPOINT && ctx->target_is_x86 && !ctx->wow64_loader_bp_seen) {
                    ctx->wow64_loader_bp_seen = true;
                    bool dirty = false;
                    EnterCriticalSection(&g_ide.dbg_lock);
                    dirty = g_ide.bp_sync_dirty;
                    LeaveCriticalSection(&g_ide.dbg_lock);
                    if (dirty) SyncPendingBreakpoints(ctx);
                }
                else {
                    PostDbgLog("[+] Embedded debug breakpoint trap encountered.\r\n");
                    WaitAndProcessGuiCommands(ctx);
                }
            }
            else if (code == EXCEPTION_SINGLE_STEP || code == STATUS_WX86_SINGLE_STEP) {
                if (ctx->rearm_bp_idx != -1) {
                    if (ctx->breakpoints[ctx->rearm_bp_idx].is_set) {
                        BYTE cc = 0xCC;
                        WriteTargetMem(ctx->hProcess, ctx->breakpoints[ctx->rearm_bp_idx].address, &cc, 1);
                    }
                    ctx->rearm_bp_idx = -1;
                }
                IDEDbgRegs regs;
                bool watch_hit = false;
                if (GetDbgRegs(ctx, &regs)) {
                    watch_hit = (regs.dr6 & 0x1) != 0;
                }
                if (watch_hit) {
                    PostDbgLog("[HARDWARE WATCHPOINT TRIGGERED] DR0 memory write captured!\r\n");
                    ctx->watched_addr = NULL;
                    ClearDbgWatchpointDR0(ctx);
                    WaitAndProcessGuiCommands(ctx);
                }
                else if (ctx->single_stepping) {
                    ctx->single_stepping = false;
                    WaitAndProcessGuiCommands(ctx);
                }
            }
            else {
                cont = DBG_EXCEPTION_NOT_HANDLED;
            }
            break;
        }
        case EXIT_PROCESS_DEBUG_EVENT:
            exit_code = ev.u.ExitProcess.dwExitCode;
            running = false;
            break;
        default:
            break;
        }

        ContinueDebugEvent(ev.dwProcessId, ev.dwThreadId, cont);
    }

    if (ctx->symbols_ok) SymCleanup(ctx->hProcess);
    c89dbg_free(&ctx->dbg_info);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (hPipeThread) {
        WaitForSingleObject(hPipeThread, 1000);
        CloseHandle(hPipeThread);
    }

    char end_msg[128];
    snprintf(end_msg, sizeof(end_msg), "[*] Debuggee exited with code %lu.\r\n", exit_code);
    PostDbgLog(end_msg);
    PostMessageA(g_ide.hwndMain, WM_APP_DEBUG_EXITED, (WPARAM)exit_code, 0);
    free(ctx);
    return 0;
}

void IDE_DebuggerInit(void) {
    InitializeCriticalSection(&g_ide.dbg_lock);
    memset(&g_ide.dbg_snap, 0, sizeof(g_ide.dbg_snap));
    g_ide.dbg_cmd_event = CreateEventA(NULL, FALSE, FALSE, NULL);
}

void IDE_DebuggerShutdown(void) {
    if (g_ide.dbg_snap.active) {
        IDE_DebuggerSendCommand(DBG_CMD_STOP, "");
        if (g_ide.dbg_thread) {
            WaitForSingleObject(g_ide.dbg_thread, 1500);
            CloseHandle(g_ide.dbg_thread);
            g_ide.dbg_thread = NULL;
        }
    }
    if (g_ide.dbg_cmd_event) {
        CloseHandle(g_ide.dbg_cmd_event);
        g_ide.dbg_cmd_event = NULL;
    }
    DeleteCriticalSection(&g_ide.dbg_lock);
}

void IDE_DebuggerLaunchTarget(const char* exe_path) {
    if (!exe_path || !exe_path[0]) {
        IDE_AppendLogText(g_ide.hwndDbgrLog, "[-] Build a Win32 .exe first (Ctrl+B) before debugging.\r\n");
        return;
    }
    if (g_ide.dbg_snap.active) {
        IDE_DebuggerSendCommand(DBG_CMD_STOP, "");
        if (g_ide.dbg_thread) {
            WaitForSingleObject(g_ide.dbg_thread, 1500);
            CloseHandle(g_ide.dbg_thread);
            g_ide.dbg_thread = NULL;
        }
    }

    DebugSessionCtx* ctx = (DebugSessionCtx*)calloc(1, sizeof(DebugSessionCtx));
    if (!ctx) return;
    strncpy(ctx->exe_path, exe_path, MAX_PATH - 1);

    TabCtrl_SetCurSel(g_ide.hwndTabBottom, 2);
    ShowWindow(g_ide.hwndBuildLog, SW_HIDE);
    ShowWindow(g_ide.hwndAsmCoffView, SW_HIDE);
    ShowWindow(g_ide.hwndDbgrLog, SW_SHOW);
    ShowWindow(g_ide.hwndDbgrCmd, SW_SHOW);
    ShowWindow(g_ide.hwndDbgrRunBtn, SW_SHOW);
    ShowWindow(g_ide.hwndProgramOut, SW_HIDE);
    IDE_SetEditTextPreserve(g_ide.hwndProgramOut, "");

    g_ide.dbg_thread = CreateThread(NULL, 0, DebugWorkerThread, ctx, 0, NULL);
}

void IDE_DebuggerSendCommand(IDEDebugCommandKind cmd, const char* console_text) {
    if (!g_ide.dbg_snap.active) {
        IDE_AppendLogText(g_ide.hwndDbgrLog, "[-] No active debug session. Press F5 to launch target.\r\n");
        return;
    }
    EnterCriticalSection(&g_ide.dbg_lock);
    g_ide.pending_cmd = cmd;
    strncpy(g_ide.pending_console_line, console_text ? console_text : "", sizeof(g_ide.pending_console_line) - 1);
    g_ide.pending_console_line[sizeof(g_ide.pending_console_line) - 1] = '\0';
    LeaveCriticalSection(&g_ide.dbg_lock);
    SetEvent(g_ide.dbg_cmd_event);
}

void IDE_DebuggerArmWatchpointPrompt(void) {
    char cmd[260];
    GetWindowTextA(g_ide.hwndDbgrCmd, cmd, sizeof(cmd));
    if (cmd[0] == '\0') {
        IDE_AppendLogText(g_ide.hwndDbgrLog, "[*] Type 'wp <variable_name>' in the [dbgr]> input box to arm DR0 watchpoint.\r\n");
        SetFocus(g_ide.hwndDbgrCmd);
        return;
    }
    char wp_cmd[280];
    if (_strnicmp(cmd, "wp ", 3) == 0) strncpy(wp_cmd, cmd, sizeof(wp_cmd) - 1);
    else snprintf(wp_cmd, sizeof(wp_cmd), "wp %s", cmd);
    IDE_DebuggerSendCommand(DBG_CMD_EVAL_CONSOLE, wp_cmd);
}

static char g_last_auto_mem_addr[32] = "0x00000000";

void IDE_DebuggerReadMemoryToHex(const char* addr_text) {
    bool active = false, paused = false;
    DWORD64 esp = 0, eip = 0;
    EnterCriticalSection(&g_ide.dbg_lock);
    active = g_ide.dbg_snap.active;
    paused = g_ide.dbg_snap.paused;
    esp = g_ide.dbg_snap.esp;
    eip = g_ide.dbg_snap.eip;
    LeaveCriticalSection(&g_ide.dbg_lock);

    if (!active) {
        IDE_SetEditTextPreserve(g_ide.hwndMemHex, "Launch debugger (F5) to inspect live target process memory via ReadProcessMemory.");
        return;
    }
    if (!paused) {
        IDE_SetEditTextPreserve(g_ide.hwndMemHex, "Pause at a breakpoint before dumping target process memory.");
        return;
    }

    char resolved_buf[64];
    const char* target = addr_text;
    if (!target || !target[0] || _stricmp(target, "0x00000000") == 0) {
        DWORD64 fallback = esp ? esp : eip;
        snprintf(resolved_buf, sizeof(resolved_buf), "0x%08llX", (unsigned long long)fallback);
        target = resolved_buf;
        if (g_ide.hwndMemAddr) {
            strncpy(g_last_auto_mem_addr, target, sizeof(g_last_auto_mem_addr) - 1);
            g_last_auto_mem_addr[sizeof(g_last_auto_mem_addr) - 1] = '\0';
            SetWindowTextA(g_ide.hwndMemAddr, target);
        }
    }

    char cmd[128];
    snprintf(cmd, sizeof(cmd), "x %s 96", target);
    IDE_DebuggerSendCommand(DBG_CMD_EVAL_CONSOLE, cmd);
}

static void SetListRow(HWND hwndList, int row, const char* c0, const char* c1, const char* c2) {
    LVITEMA item;
    memset(&item, 0, sizeof(item));
    item.mask = LVIF_TEXT;
    item.iItem = row;
    item.pszText = (LPSTR)c0;
    ListView_InsertItem(hwndList, &item);
    if (c1) ListView_SetItemText(hwndList, row, 1, (LPSTR)c1);
    if (c2) ListView_SetItemText(hwndList, row, 2, (LPSTR)c2);
}

void IDE_RefreshDebuggerPanels(void) {
    IDEDebugSnapshot snap;
    EnterCriticalSection(&g_ide.dbg_lock);
    snap = g_ide.dbg_snap;
    LeaveCriticalSection(&g_ide.dbg_lock);

    ListView_DeleteAllItems(g_ide.hwndListRegs);
    char vbuf[64];
    snprintf(vbuf, sizeof(vbuf), "0x%08llX", (unsigned long long)snap.eip);
    SetListRow(g_ide.hwndListRegs, 0, "EIP", vbuf, snap.active ? (snap.paused ? "Paused" : "Running") : "Idle");
    snprintf(vbuf, sizeof(vbuf), "0x%08llX", (unsigned long long)snap.esp); SetListRow(g_ide.hwndListRegs, 1, "ESP", vbuf, "Stack");
    snprintf(vbuf, sizeof(vbuf), "0x%08llX", (unsigned long long)snap.ebp); SetListRow(g_ide.hwndListRegs, 2, "EBP", vbuf, "Frame");
    snprintf(vbuf, sizeof(vbuf), "0x%08llX", (unsigned long long)snap.eax); SetListRow(g_ide.hwndListRegs, 3, "EAX", vbuf, "");
    snprintf(vbuf, sizeof(vbuf), "0x%08llX", (unsigned long long)snap.ebx); SetListRow(g_ide.hwndListRegs, 4, "EBX", vbuf, "");
    snprintf(vbuf, sizeof(vbuf), "0x%08llX", (unsigned long long)snap.ecx); SetListRow(g_ide.hwndListRegs, 5, "ECX", vbuf, "");
    snprintf(vbuf, sizeof(vbuf), "0x%08llX", (unsigned long long)snap.edx); SetListRow(g_ide.hwndListRegs, 6, "EDX", vbuf, "");
    snprintf(vbuf, sizeof(vbuf), "0x%08lX", snap.eflags); SetListRow(g_ide.hwndListRegs, 7, "EFlags", vbuf, (snap.eflags & 0x100) ? "TF=1" : "TF=0");
    snprintf(vbuf, sizeof(vbuf), "0x%08llX", (unsigned long long)snap.dr0); SetListRow(g_ide.hwndListRegs, 8, "DR0", vbuf, snap.dr0 ? "Watch" : "Idle");

    ListView_DeleteAllItems(g_ide.hwndListStack);
    for (int i = 0; i < snap.frame_count; i++) {
        char a1[32], a2[64];
        snprintf(a1, sizeof(a1), "#%d", i);
        snprintf(a2, sizeof(a2), "0x%08llX (+0x%llX)",
            (unsigned long long)snap.frames[i].eip,
            (unsigned long long)snap.frames[i].displacement);
        SetListRow(g_ide.hwndListStack, i, a1, snap.frames[i].function_name, a2);
    }

    ListView_DeleteAllItems(g_ide.hwndListLocals);
    for (int i = 0; i < snap.local_count; i++) {
        SetListRow(g_ide.hwndListLocals, i, snap.locals[i].name, snap.locals[i].type_name, snap.locals[i].value_preview);
    }

    if (g_ide.hwndMemAddr) {
        char cur_addr[64] = { 0 };
        GetWindowTextA(g_ide.hwndMemAddr, cur_addr, sizeof(cur_addr));
        if (cur_addr[0] == '\0' || _stricmp(cur_addr, "0x00000000") == 0 ||
            strcmp(cur_addr, g_last_auto_mem_addr) == 0) {
            if (snap.active && snap.paused && (snap.esp != 0 || snap.eip != 0)) {
                DWORD64 addr = snap.esp ? snap.esp : snap.eip;
                snprintf(g_last_auto_mem_addr, sizeof(g_last_auto_mem_addr),
                    "0x%08llX", (unsigned long long)addr);
                SetWindowTextA(g_ide.hwndMemAddr, g_last_auto_mem_addr);
            }
            else if (!snap.active) {
                strcpy(g_last_auto_mem_addr, "0x00000000");
                SetWindowTextA(g_ide.hwndMemAddr, g_last_auto_mem_addr);
            }
        }
    }

    if (snap.paused && snap.current_line > 0) {
        if (snap.current_file[0]) {
            const char* active_path = (g_ide.active_tab >= 0 && g_ide.active_tab < g_ide.tab_count)
                ? (g_ide.tabs[g_ide.active_tab].path[0] ? g_ide.tabs[g_ide.active_tab].path : g_ide.tabs[g_ide.active_tab].title)
                : "";
            if (!c89dbg_same_file(snap.current_file, active_path)) {
                if (GetFileAttributesA(snap.current_file) != INVALID_FILE_ATTRIBUTES) {
                    IDE_OpenDocumentFile(snap.current_file);
                }
                else {
                    char ws_candidate[MAX_PATH];
                    snprintf(ws_candidate, sizeof(ws_candidate), "%s\\%s",
                        g_ide.workspace_dir, c89dbg_basename(snap.current_file));
                    if (GetFileAttributesA(ws_candidate) != INVALID_FILE_ATTRIBUTES) {
                        IDE_OpenDocumentFile(ws_candidate);
                    }
                }
            }
        }
        IDE_ScrollEditorToLine((int)snap.current_line);
    }
    IDE_UpdateStatusBar();
    InvalidateRect(g_ide.hwndGutter, NULL, FALSE);
}