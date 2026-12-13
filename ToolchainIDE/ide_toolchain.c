// ide_toolchain.c — Out-of-Process Compiler/Assembler Runner (CreatePipe) & COFF .obj Binary Inspector
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "ide.h"
#include "resource.h"
#include <shlobj.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")

#pragma pack(push, 1)
typedef struct {
    uint16_t Machine;
    uint16_t NumberOfSections;
    uint32_t TimeDateStamp;
    uint32_t PointerToSymbolTable;
    uint32_t NumberOfSymbols;
    uint16_t SizeOfOptionalHeader;
    uint16_t Characteristics;
} IDE_COFFHeader;

typedef struct {
    char     Name[8];
    uint32_t VirtualSize;
    uint32_t VirtualAddress;
    uint32_t SizeOfRawData;
    uint32_t PointerToRawData;
    uint32_t PointerToRelocations;
    uint32_t PointerToLinenumbers;
    uint16_t NumberOfRelocations;
    uint16_t NumberOfLinenumbers;
    uint32_t Characteristics;
} IDE_COFFSectionHeader;

typedef struct {
    uint32_t VirtualAddress;
    uint32_t SymbolTableIndex;
    uint16_t Type;
} IDE_COFFReloc;

typedef struct {
    union {
        char ShortName[8];
        struct {
            uint32_t Zeroes;
            uint32_t Offset;
        } LongName;
    } Name;
    uint32_t Value;
    int16_t  SectionNumber;
    uint16_t Type;
    uint8_t  StorageClass;
    uint8_t  NumberOfAuxSymbols;
} IDE_COFFSymbol;
#pragma pack(pop)

static void PostBuildLog(const char* text) {
    char* copy = _strdup(text);
    if (copy && g_ide.hwndMain) {
        PostMessageA(g_ide.hwndMain, WM_APP_BUILD_LOG, 0, (LPARAM)copy);
    } else {
        free(copy);
    }
}

static void PostRunLog(const char* text) {
    char* copy = _strdup(text);
    if (copy && g_ide.hwndMain) {
        PostMessageA(g_ide.hwndMain, WM_APP_RUN_LOG, 0, (LPARAM)copy);
    } else {
        free(copy);
    }
}

static void PostRunLogCrlf(const char* raw, DWORD len, bool* last_cr) {
    char* out = (char*)malloc((size_t)len * 2 + 1);
    if (!out) return;
    size_t j = 0;
    for (DWORD i = 0; i < len; i++) {
        char c = raw[i];
        if (c == '\n') {
            if (!(*last_cr)) out[j++] = '\r';
            out[j++] = '\n';
            *last_cr = false;
        } else {
            out[j++] = c;
            *last_cr = (c == '\r');
        }
    }
    out[j] = '\0';
    if (j > 0) PostRunLog(out);
    free(out);
}

static void SwapExt(const char* src, const char* ext, char* dst, size_t max_len) {
    strncpy(dst, src, max_len - 8);
    dst[max_len - 8] = '\0';
    char* dot = strrchr(dst, '.');
    char* slash = strrchr(dst, '\\');
    if (dot && (!slash || dot > slash)) {
        strcpy(dot, ext);
    } else {
        strcat(dst, ext);
    }
}

void IDE_InspectCoffFile(const char* obj_path) {
    FILE* f = fopen(obj_path, "rb");
    if (!f) {
        IDE_SetEditTextPreserve(g_ide.hwndAsmCoffView, "Unable to open COFF .obj artifact for inspection.\r\n");
        return;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < (long)sizeof(IDE_COFFHeader)) {
        fclose(f);
        return;
    }

    uint8_t* raw = (uint8_t*)malloc((size_t)sz);
    if (!raw) {
        fclose(f);
        return;
    }
    fread(raw, 1, (size_t)sz, f);
    fclose(f);

    const IDE_COFFHeader* hdr = (const IDE_COFFHeader*)raw;
    size_t cap = 65536;
    char* out = (char*)malloc(cap);
    if (!out) {
        free(raw);
        return;
    }

    size_t pos = 0;
    pos += snprintf(out + pos, cap - pos,
        "COFF Object Inspection: %s (%ld bytes)\r\n"
        "Machine: 0x%04X | Sections: %u | PointerToSymbolTable: 0x%08X | NumberOfSymbols: %u\r\n\r\n",
        obj_path, sz, hdr->Machine, hdr->NumberOfSections,
        hdr->PointerToSymbolTable, hdr->NumberOfSymbols);

    const IDE_COFFSectionHeader* secs = (const IDE_COFFSectionHeader*)(raw + sizeof(IDE_COFFHeader));
    for (uint16_t s = 0; s < hdr->NumberOfSections && pos + 256 < cap; s++) {
        char sname[9];
        memcpy(sname, secs[s].Name, 8);
        sname[8] = '\0';
        pos += snprintf(out + pos, cap - pos,
            "Section [%u] %-8s | RawSize: %u B | PtrRaw: 0x%04X | PtrRelocs: 0x%04X (%u relocs) | Flags: 0x%08X\r\n",
            s + 1, sname, secs[s].SizeOfRawData, secs[s].PointerToRawData,
            secs[s].PointerToRelocations, secs[s].NumberOfRelocations, secs[s].Characteristics);

        if (secs[s].NumberOfRelocations > 0 && secs[s].PointerToRelocations > 0) {
            const IDE_COFFReloc* rels = (const IDE_COFFReloc*)(raw + secs[s].PointerToRelocations);
            for (uint16_t r = 0; r < secs[s].NumberOfRelocations && pos + 128 < cap; r++) {
                pos += snprintf(out + pos, cap - pos,
                    "    Reloc[%u]: VA=0x%08X SymIdx=%u Type=0x%04X (%s)\r\n",
                    r, rels[r].VirtualAddress, rels[r].SymbolTableIndex, rels[r].Type,
                    rels[r].Type == 0x0006 ? "IMAGE_REL_I386_DIR32" :
                    rels[r].Type == 0x0014 ? "IMAGE_REL_I386_REL32" : "OTHER");
            }
        }
    }

    if (hdr->PointerToSymbolTable > 0 && hdr->PointerToSymbolTable < (uint32_t)sz) {
        const IDE_COFFSymbol* syms = (const IDE_COFFSymbol*)(raw + hdr->PointerToSymbolTable);
        uint32_t strtab_off = hdr->PointerToSymbolTable + hdr->NumberOfSymbols * (uint32_t)sizeof(IDE_COFFSymbol);
        const char* strtab = (strtab_off + 4 <= (uint32_t)sz) ? (const char*)(raw + strtab_off) : NULL;

        pos += snprintf(out + pos, cap - pos, "\r\nCOFF Symbols (%u):\r\n", hdr->NumberOfSymbols);
        for (uint32_t i = 0; i < hdr->NumberOfSymbols && pos + 160 < cap; i++) {
            char sym_name[128];
            if (syms[i].Name.LongName.Zeroes == 0 && strtab) {
                uint32_t off = syms[i].Name.LongName.Offset;
                if (strtab_off + off < (uint32_t)sz) {
                    strncpy(sym_name, strtab + off, sizeof(sym_name) - 1);
                    sym_name[sizeof(sym_name) - 1] = '\0';
                } else {
                    strcpy(sym_name, "<out-of-range>");
                }
            } else {
                memcpy(sym_name, syms[i].Name.ShortName, 8);
                sym_name[8] = '\0';
            }

            pos += snprintf(out + pos, cap - pos,
                "  [%3u] %-24s | Sec=%2d | Val=0x%08X | Type=0x%04X | Class=%u\r\n",
                i, sym_name, syms[i].SectionNumber, syms[i].Value, syms[i].Type, syms[i].StorageClass);
        }
    }

    IDE_SetEditTextPreserve(g_ide.hwndAsmCoffView, out);
    free(out);
    free(raw);
}

static DWORD WINAPI BuildWorkerThread(LPVOID param) {
    IDEBuildJob* args = (IDEBuildJob*)param;

    char header[2304];
    snprintf(header, sizeof(header), "=== Toolchain Build: %s ===\r\nCommand: %s\r\n",
        args->source_path, args->cmd_line);
    PostBuildLog(header);

    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;

    HANDLE hReadPipe = NULL, hWritePipe = NULL;
    if (!CreatePipe(&hReadPipe, &hWritePipe, &sa, 0)) {
        PostBuildLog("[-] Failed creating stdout pipe.\r\n");
        PostMessageA(g_ide.hwndMain, WM_APP_BUILD_DONE, 1, (LPARAM)args);
        return 1;
    }
    SetHandleInformation(hReadPipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = hWritePipe;
    si.hStdError = hWritePipe;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    if (!CreateProcessA(NULL, args->cmd_line, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, g_ide.workspace_dir, &si, &pi)) {
        DWORD err = GetLastError();
        char emsg[512];
        snprintf(emsg, sizeof(emsg),
            "[-] Failed to launch '%s' (Win32 Error %lu).\r\n"
            "[*] Build the C89Compiler / X86Assembler projects in Visual Studio 2026 so c89cc.exe & x86asm.exe reside in %s.\r\n",
            args->tool_exe, err, g_ide.exe_dir);
        PostBuildLog(emsg);
        CloseHandle(hWritePipe);
        CloseHandle(hReadPipe);
        PostMessageA(g_ide.hwndMain, WM_APP_BUILD_DONE, 1, (LPARAM)args);
        return 1;
    }

    CloseHandle(hWritePipe);

    char pipe_buf[1024];
    DWORD bytes_read = 0;
    while (ReadFile(hReadPipe, pipe_buf, sizeof(pipe_buf) - 1, &bytes_read, NULL) && bytes_read > 0) {
        pipe_buf[bytes_read] = '\0';
        PostBuildLog(pipe_buf);
    }

    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(hReadPipe);

    char footer[256];
    snprintf(footer, sizeof(footer), "\r\n[%s] Build finished (exit code %lu) -> %s\r\n",
        exit_code == 0 ? "+" : "-", exit_code, args->output_path);
    PostBuildLog(footer);

    PostMessageA(g_ide.hwndMain, WM_APP_BUILD_DONE, (WPARAM)exit_code, (LPARAM)args);
    return 0;
}

static int DirExists(const char* path) {
    if (!path || !path[0]) return 0;
    DWORD attr = GetFileAttributesA(path);
    return (attr != INVALID_FILE_ATTRIBUTES) && (attr & FILE_ATTRIBUTE_DIRECTORY);
}

static void AppendQuotedFlagList(char* dst, size_t dst_cap, const char* flag, const char* raw_list) {
    if (!raw_list || !raw_list[0]) return;
    char copy[512];
    strncpy(copy, raw_list, sizeof(copy) - 1);
    copy[sizeof(copy) - 1] = '\0';

    char* ctx = NULL;
    char* tok = strtok_s(copy, ";", &ctx);
    while (tok) {
        while (*tok == ' ' || *tok == '\t' || *tok == '"') tok++;
        size_t len = strlen(tok);
        while (len > 0 && (tok[len - 1] == ' ' || tok[len - 1] == '\t' || tok[len - 1] == '"' || tok[len - 1] == '\\' || tok[len - 1] == '/')) {
            tok[--len] = '\0';
        }
        if (len > 0) {
            size_t cur = strlen(dst);
            if (cur + len + 10 < dst_cap) {
                snprintf(dst + cur, dst_cap - cur, " %s \"%s\"", flag, tok);
            }
        }
        tok = strtok_s(NULL, ";", &ctx);
    }
}

static void BuildCompilerFlags(char* flags_buf, size_t cap, bool include_linker_flags) {
    flags_buf[0] = '\0';

    // Auto-discover built-in C89 include folders
    const char* candidates[4] = { NULL, NULL, NULL, NULL };
    char p_exe_inc[MAX_PATH];
    char p_ws_inc[MAX_PATH];
    char p_sol_inc[MAX_PATH];
    snprintf(p_exe_inc, sizeof(p_exe_inc), "%s\\include", g_ide.exe_dir);
    snprintf(p_ws_inc, sizeof(p_ws_inc), "%s\\include", g_ide.workspace_dir);
    snprintf(p_sol_inc, sizeof(p_sol_inc), "%s\\..\\..\\..\\include", g_ide.exe_dir);
    candidates[0] = p_exe_inc;
    candidates[1] = p_ws_inc;
    candidates[2] = p_sol_inc;

    for (int i = 0; i < 3; i++) {
        if (candidates[i] && DirExists(candidates[i])) {
            size_t cur = strlen(flags_buf);
            if (cur + strlen(candidates[i]) + 10 < cap) {
                snprintf(flags_buf + cur, cap - cur, " -I \"%s\"", candidates[i]);
            }
        }
    }

    AppendQuotedFlagList(flags_buf, cap, "-I", g_ide.extra_include_dirs);
    if (include_linker_flags) {
        AppendQuotedFlagList(flags_buf, cap, "-L", g_ide.extra_lib_dirs);
        AppendQuotedFlagList(flags_buf, cap, "-l", g_ide.extra_libs);
    }
}

static void StartBuildOperation(IDEBuildOp op, bool auto_run_after) {
    if (g_ide.active_tab < 0 || g_ide.active_tab >= g_ide.tab_count) {
        IDE_AppendLogText(g_ide.hwndBuildLog, "[-] No active document to build.\r\n");
        return;
    }
    if (!IDE_SaveActiveDocument(false)) return;

    IDEEditorTab* tab = &g_ide.tabs[g_ide.active_tab];
    IDEBuildJob* args = (IDEBuildJob*)calloc(1, sizeof(IDEBuildJob));
    if (!args) return;
    args->op = op;
    args->auto_run_after = auto_run_after;
    strncpy(args->source_path, tab->path, MAX_PATH - 1);

    char extra_flags[1280];
    if (op == BUILD_OP_C89_ASM) {
        BuildCompilerFlags(extra_flags, sizeof(extra_flags), false);
        SwapExt(tab->path, ".asm", args->output_path, MAX_PATH);
        snprintf(args->tool_exe, MAX_PATH, "%s\\c89cc.exe", g_ide.exe_dir);
        snprintf(args->cmd_line, sizeof(args->cmd_line),
            "\"%s\"%s -S \"%s\" -o \"%s\"", args->tool_exe, extra_flags, args->source_path, args->output_path);
    } else if (op == BUILD_OP_C89_OBJ) {
        BuildCompilerFlags(extra_flags, sizeof(extra_flags), false);
        SwapExt(tab->path, ".obj", args->output_path, MAX_PATH);
        snprintf(args->tool_exe, MAX_PATH, "%s\\c89cc.exe", g_ide.exe_dir);
        snprintf(args->cmd_line, sizeof(args->cmd_line),
            "\"%s\"%s -c \"%s\" -o \"%s\"", args->tool_exe, extra_flags, args->source_path, args->output_path);
    } else if (op == BUILD_OP_C89_EXE) {
        BuildCompilerFlags(extra_flags, sizeof(extra_flags), true);
        SwapExt(tab->path, ".exe", args->output_path, MAX_PATH);
        snprintf(args->tool_exe, MAX_PATH, "%s\\c89cc.exe", g_ide.exe_dir);
        snprintf(args->cmd_line, sizeof(args->cmd_line),
            "\"%s\"%s \"%s\" -o \"%s\"", args->tool_exe, extra_flags, args->source_path, args->output_path);
    } else {
        SwapExt(tab->path, ".obj", args->output_path, MAX_PATH);
        snprintf(args->tool_exe, MAX_PATH, "%s\\x86asm.exe", g_ide.exe_dir);
        snprintf(args->cmd_line, sizeof(args->cmd_line),
            "\"%s\" \"%s\" \"%s\"", args->tool_exe, args->source_path, args->output_path);
    }

    TabCtrl_SetCurSel(g_ide.hwndTabBottom, 0);
    ShowWindow(g_ide.hwndBuildLog, SW_SHOW);
    ShowWindow(g_ide.hwndAsmCoffView, SW_HIDE);
    ShowWindow(g_ide.hwndDbgrLog, SW_HIDE);
    ShowWindow(g_ide.hwndDbgrCmd, SW_HIDE);
    ShowWindow(g_ide.hwndDbgrRunBtn, SW_HIDE);
    ShowWindow(g_ide.hwndProgramOut, SW_HIDE);

    HANDLE hThread = CreateThread(NULL, 0, BuildWorkerThread, args, 0, NULL);
    if (hThread) {
        CloseHandle(hThread);
    } else {
        free(args);
    }
}

void IDE_RunBuildOperation(IDEBuildOp op) {
    StartBuildOperation(op, false);
}

typedef struct {
    char exe_path[MAX_PATH];
} IDERunJob;

static DWORD WINAPI RunProgramThread(LPVOID param) {
    IDERunJob* job = (IDERunJob*)param;

    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;

    HANDLE hReadPipe = NULL, hWritePipe = NULL;
    if (!CreatePipe(&hReadPipe, &hWritePipe, &sa, 0)) {
        PostRunLog("[-] Failed creating stdout pipe for program execution.\r\n");
        PostMessageA(g_ide.hwndMain, WM_APP_RUN_DONE, 1, 0);
        free(job);
        return 1;
    }
    SetHandleInformation(hReadPipe, HANDLE_FLAG_INHERIT, 0);

    HANDLE hNullIn = CreateFileA("NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
        &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);

    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = hWritePipe;
    si.hStdError = hWritePipe;
    si.hStdInput = (hNullIn != INVALID_HANDLE_VALUE) ? hNullIn : GetStdHandle(STD_INPUT_HANDLE);

    char cmd_buf[MAX_PATH + 4];
    snprintf(cmd_buf, sizeof(cmd_buf), "\"%s\"", job->exe_path);

    ULONGLONG t0 = GetTickCount64();
    if (!CreateProcessA(job->exe_path, cmd_buf, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, g_ide.workspace_dir, &si, &pi)) {
        DWORD err = GetLastError();
        char emsg[512];
        snprintf(emsg, sizeof(emsg), "[-] Failed to start '%s' (Win32 Error %lu).\r\n", job->exe_path, err);
        PostRunLog(emsg);
        if (hNullIn != INVALID_HANDLE_VALUE) CloseHandle(hNullIn);
        CloseHandle(hWritePipe);
        CloseHandle(hReadPipe);
        PostMessageA(g_ide.hwndMain, WM_APP_RUN_DONE, err ? err : 1, 0);
        free(job);
        return 1;
    }

    if (hNullIn != INVALID_HANDLE_VALUE) CloseHandle(hNullIn);
    CloseHandle(hWritePipe);

    char pipe_buf[1024];
    DWORD bytes_read = 0;
    bool last_cr = false;
    while (ReadFile(hReadPipe, pipe_buf, sizeof(pipe_buf) - 1, &bytes_read, NULL) && bytes_read > 0) {
        PostRunLogCrlf(pipe_buf, bytes_read, &last_cr);
    }

    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exit_code = 0;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    ULONGLONG elapsed = GetTickCount64() - t0;

    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(hReadPipe);

    PostMessageA(g_ide.hwndMain, WM_APP_RUN_DONE, (WPARAM)exit_code, (LPARAM)(DWORD)elapsed);
    free(job);
    return 0;
}

void IDE_LaunchProgramOutput(const char* exe_path) {
    if (!exe_path || !exe_path[0] || GetFileAttributesA(exe_path) == INVALID_FILE_ATTRIBUTES) {
        IDE_AppendLogText(g_ide.hwndBuildLog, "[-] Executable not found. Build with Ctrl+B first.\r\n");
        return;
    }

    TabCtrl_SetCurSel(g_ide.hwndTabBottom, 3);
    ShowWindow(g_ide.hwndBuildLog, SW_HIDE);
    ShowWindow(g_ide.hwndAsmCoffView, SW_HIDE);
    ShowWindow(g_ide.hwndDbgrLog, SW_HIDE);
    ShowWindow(g_ide.hwndDbgrCmd, SW_HIDE);
    ShowWindow(g_ide.hwndDbgrRunBtn, SW_HIDE);
    ShowWindow(g_ide.hwndProgramOut, SW_SHOW);

    char hdr[MAX_PATH + 96];
    snprintf(hdr, sizeof(hdr), "=== Running: %s ===\r\n", exe_path);
    IDE_SetEditTextPreserve(g_ide.hwndProgramOut, hdr);

    IDERunJob* job = (IDERunJob*)calloc(1, sizeof(IDERunJob));
    if (!job) return;
    strncpy(job->exe_path, exe_path, MAX_PATH - 1);

    HANDLE hThread = CreateThread(NULL, 0, RunProgramThread, job, 0, NULL);
    if (hThread) {
        CloseHandle(hThread);
    } else {
        free(job);
    }
}

void IDE_RunActiveExecutable(void) {
    if (g_ide.active_tab >= 0 && g_ide.active_tab < g_ide.tab_count) {
        IDEEditorTab* tab = &g_ide.tabs[g_ide.active_tab];
        if (tab->lang == DOC_LANG_C89) {
            char exe_path[MAX_PATH];
            SwapExt(tab->path, ".exe", exe_path, sizeof(exe_path));

            WIN32_FILE_ATTRIBUTE_DATA src_info, exe_info;
            bool need_build = tab->dirty || !GetFileAttributesExA(exe_path, GetFileExInfoStandard, &exe_info);
            if (!need_build && GetFileAttributesExA(tab->path, GetFileExInfoStandard, &src_info)) {
                if (CompareFileTime(&src_info.ftLastWriteTime, &exe_info.ftLastWriteTime) > 0) {
                    need_build = true;
                }
            }

            if (need_build) {
                StartBuildOperation(BUILD_OP_C89_EXE, true);
            } else {
                strncpy(g_ide.last_exe_path, exe_path, MAX_PATH - 1);
                IDE_LaunchProgramOutput(exe_path);
            }
            return;
        }
    }

    if (g_ide.last_exe_path[0] && GetFileAttributesA(g_ide.last_exe_path) != INVALID_FILE_ATTRIBUTES) {
        IDE_LaunchProgramOutput(g_ide.last_exe_path);
    } else {
        IDE_AppendLogText(g_ide.hwndBuildLog, "[-] Open a C89 (.c) source file or build a .exe (Ctrl+B) before running.\r\n");
    }
}

void IDE_CleanOutputs(void) {
    char pattern[MAX_PATH];
    const char* exts[] = { "*.obj", "*.exe", "*.pdb", "*.ilk", "*.c89dbg" };
    int removed = 0;

    for (int i = 0; i < 5; i++) {
        snprintf(pattern, sizeof(pattern), "%s\\%s", g_ide.workspace_dir, exts[i]);
        WIN32_FIND_DATAA fd;
        HANDLE hFind = FindFirstFileA(pattern, &fd);
        if (hFind != INVALID_HANDLE_VALUE) {
            do {
                char del_path[MAX_PATH];
                snprintf(del_path, sizeof(del_path), "%s\\%s", g_ide.workspace_dir, fd.cFileName);
                if (DeleteFileA(del_path)) removed++;
            } while (FindNextFileA(hFind, &fd));
            FindClose(hFind);
        }
    }

    char msg[128];
    snprintf(msg, sizeof(msg), "[*] Clean workspace complete (%d artifact files removed).\r\n", removed);
    IDE_AppendLogText(g_ide.hwndBuildLog, msg);
    IDE_RefreshProjectTree();
}

static void GetPathsIniFile(char* out_path, size_t cap) {
    snprintf(out_path, cap, "%s\\ide_paths.ini", g_ide.workspace_dir);
}

void IDE_LoadPathsConfig(void) {
    char ini_path[MAX_PATH];
    GetPathsIniFile(ini_path, sizeof(ini_path));
    GetPrivateProfileStringA("Paths", "IncludeDirs", "", g_ide.extra_include_dirs, sizeof(g_ide.extra_include_dirs), ini_path);
    GetPrivateProfileStringA("Paths", "LibDirs", "", g_ide.extra_lib_dirs, sizeof(g_ide.extra_lib_dirs), ini_path);
    GetPrivateProfileStringA("Paths", "Libs", "", g_ide.extra_libs, sizeof(g_ide.extra_libs), ini_path);
}

void IDE_SavePathsConfig(void) {
    char ini_path[MAX_PATH];
    GetPathsIniFile(ini_path, sizeof(ini_path));
    WritePrivateProfileStringA("Paths", "IncludeDirs", g_ide.extra_include_dirs, ini_path);
    WritePrivateProfileStringA("Paths", "LibDirs", g_ide.extra_lib_dirs, ini_path);
    WritePrivateProfileStringA("Paths", "Libs", g_ide.extra_libs, ini_path);
}

typedef struct {
    HWND hwndDlg;
    HWND hwndEditInc;
    HWND hwndEditLib;
    HWND hwndEditDlls;
    bool done;
} PathsDlgState;

static void AppendFolderViaBrowse(HWND hwndOwner, HWND hwndEdit, const char* title) {
    BROWSEINFOA bi;
    memset(&bi, 0, sizeof(bi));
    bi.hwndOwner = hwndOwner;
    bi.lpszTitle = title;
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    LPITEMIDLIST pidl = SHBrowseForFolderA(&bi);
    if (pidl) {
        char folder[MAX_PATH] = { 0 };
        if (SHGetPathFromIDListA(pidl, folder) && folder[0]) {
            char existing[512] = { 0 };
            GetWindowTextA(hwndEdit, existing, sizeof(existing));
            if (existing[0]) {
                char merged[512];
                snprintf(merged, sizeof(merged), "%s;%s", existing, folder);
                SetWindowTextA(hwndEdit, merged);
            } else {
                SetWindowTextA(hwndEdit, folder);
            }
        }
        CoTaskMemFree(pidl);
    }
}

static LRESULT CALLBACK PathsDlgProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    PathsDlgState* st = (PathsDlgState*)GetWindowLongPtrA(hwnd, GWLP_USERDATA);
    switch (msg) {
    case WM_CREATE: {
        CREATESTRUCTA* cs = (CREATESTRUCTA*)lParam;
        st = (PathsDlgState*)cs->lpCreateParams;
        SetWindowLongPtrA(hwnd, GWLP_USERDATA, (LONG_PTR)st);
        return 0;
    }
    case WM_COMMAND: {
        WORD id = LOWORD(wParam);
        if (id == 601) {
            AppendFolderViaBrowse(hwnd, st->hwndEditInc, "Select C89 Include Directory (-I):");
            return 0;
        }
        if (id == 602) {
            AppendFolderViaBrowse(hwnd, st->hwndEditLib, "Select DLL / Library Directory (-L):");
            return 0;
        }
        if (id == IDOK) {
            GetWindowTextA(st->hwndEditInc, g_ide.extra_include_dirs, sizeof(g_ide.extra_include_dirs));
            GetWindowTextA(st->hwndEditLib, g_ide.extra_lib_dirs, sizeof(g_ide.extra_lib_dirs));
            GetWindowTextA(st->hwndEditDlls, g_ide.extra_libs, sizeof(g_ide.extra_libs));
            IDE_SavePathsConfig();
            IDE_AppendLogText(g_ide.hwndBuildLog, "[*] Updated Include (-I) and Linker (-L/-l) search paths.\r\n");
            st->done = true;
            DestroyWindow(hwnd);
            return 0;
        }
        if (id == IDCANCEL) {
            st->done = true;
            DestroyWindow(hwnd);
            return 0;
        }
        break;
    }
    case WM_CLOSE:
        if (st) st->done = true;
        DestroyWindow(hwnd);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wParam, lParam);
}

void IDE_ShowPathsDialog(HWND hwndParent) {
    static bool cls_reg = false;
    if (!cls_reg) {
        WNDCLASSA wc;
        memset(&wc, 0, sizeof(wc));
        wc.lpfnWndProc = PathsDlgProc;
        wc.hInstance = g_ide.hInst;
        wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = "ToolchainPathsDialogClass";
        RegisterClassA(&wc);
        cls_reg = true;
    }

    PathsDlgState st;
    memset(&st, 0, sizeof(st));

    RECT prc = { 0 };
    GetWindowRect(hwndParent, &prc);
    int dlg_w = 560, dlg_h = 300;
    int x = prc.left + ((prc.right - prc.left) - dlg_w) / 2;
    int y = prc.top + ((prc.bottom - prc.top) - dlg_h) / 2;

    EnableWindow(hwndParent, FALSE);
    HWND dlg = CreateWindowExA(WS_EX_DLGMODALFRAME, "ToolchainPathsDialogClass",
        "Compiler Include (-I) & PE Linker (-L / -l) Paths",
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        x, y, dlg_w, dlg_h, hwndParent, NULL, g_ide.hInst, &st);
    st.hwndDlg = dlg;

    HWND c1 = CreateWindowExA(0, "STATIC", "Include Directories (-I, semicolon-separated; auto-includes exe\\include):",
        WS_CHILD | WS_VISIBLE, 16, 14, 515, 18, dlg, NULL, g_ide.hInst, NULL);
    st.hwndEditInc = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", g_ide.extra_include_dirs,
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 16, 34, 425, 24, dlg, NULL, g_ide.hInst, NULL);
    HWND b1 = CreateWindowExA(0, "BUTTON", "Browse...", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        448, 34, 84, 24, dlg, (HMENU)(UINT_PTR)601, g_ide.hInst, NULL);

    HWND c2 = CreateWindowExA(0, "STATIC", "DLL / Library Directories (-L, semicolon-separated):",
        WS_CHILD | WS_VISIBLE, 16, 70, 515, 18, dlg, NULL, g_ide.hInst, NULL);
    st.hwndEditLib = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", g_ide.extra_lib_dirs,
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 16, 90, 425, 24, dlg, NULL, g_ide.hInst, NULL);
    HWND b2 = CreateWindowExA(0, "BUTTON", "Browse...", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        448, 90, 84, 24, dlg, (HMENU)(UINT_PTR)602, g_ide.hInst, NULL);

    HWND c3 = CreateWindowExA(0, "STATIC", "Additional DLLs (-l, semicolon-separated, e.g. user32.dll;gdi32.dll):",
        WS_CHILD | WS_VISIBLE, 16, 126, 515, 18, dlg, NULL, g_ide.hInst, NULL);
    st.hwndEditDlls = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", g_ide.extra_libs,
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 16, 146, 516, 24, dlg, NULL, g_ide.hInst, NULL);

    HWND c4 = CreateWindowExA(0, "STATIC",
        "Note: Built-in pure C89 headers (<stdio.h>, <stdlib.h>, <string.h>, <stdint.h>, <math.h>) are bundled in include\\. Avoid MSVC/Windows Kits C11 headers.",
        WS_CHILD | WS_VISIBLE, 16, 182, 516, 34, dlg, NULL, g_ide.hInst, NULL);

    HWND bOk = CreateWindowExA(0, "BUTTON", "Save Paths", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
        346, 224, 90, 28, dlg, (HMENU)(UINT_PTR)IDOK, g_ide.hInst, NULL);
    HWND bCan = CreateWindowExA(0, "BUTTON", "Cancel", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        442, 224, 90, 28, dlg, (HMENU)(UINT_PTR)IDCANCEL, g_ide.hInst, NULL);

    HWND ctrls[] = { c1, st.hwndEditInc, b1, c2, st.hwndEditLib, b2, c3, st.hwndEditDlls, c4, bOk, bCan };
    for (int i = 0; i < 11; i++) SendMessageA(ctrls[i], WM_SETFONT, (WPARAM)g_ide.hFontUI, TRUE);

    MSG msg;
    while (!st.done && GetMessageA(&msg, NULL, 0, 0) > 0) {
        if (!IsDialogMessageA(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
    }

    EnableWindow(hwndParent, TRUE);
    SetForegroundWindow(hwndParent);
}
