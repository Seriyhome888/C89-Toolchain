// --- START OF FILE ide_editor.c ---

// ide_editor.c — RichEdit50W Syntax Colorizer, Multi-Tab Manager, and Owner-Drawn Breakpoint Gutter
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "ide.h"
#include "resource.h"
#include "../shared/c89dbg_reader.h"
#include <commdlg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#ifndef EM_GETZOOM
#define EM_GETZOOM (WM_USER + 224)
#endif

static const char* C89_KEYWORDS[] = {
    "auto", "break", "case", "const", "continue", "default", "do",
    "else", "enum", "extern", "for", "goto", "if", "register", "return",
    "sizeof", "static", "struct", "switch", "typedef", "union", "volatile", "while", NULL
};

static const char* C89_TYPES[] = {
    "char", "double", "float", "int", "long", "short", "signed", "unsigned", "void",
    "uint32_t", "int32_t", "uint16_t", "uint8_t", "DWORD", "BYTE", "HANDLE", NULL
};

static const char* ASM_MNEMONICS[] = {
    "mov", "push", "pop", "add", "sub", "inc", "dec", "xor", "or", "and",
    "not", "neg", "mul", "div", "imul", "idiv", "cdq", "shl", "shr", "cmp",
    "call", "ret", "jmp", "je", "jz", "jne", "jnz", "jl", "jg", "section",
    "global", "extern", "equ", "db", "dw", "dd", NULL
};

static const char* ASM_REGS[] = {
    "eax", "ebx", "ecx", "edx", "esp", "ebp", "esi", "edi",
    "ax", "bx", "cx", "dx", "al", "bl", "cl", "dl", NULL
};

static int WordInList(const char* word, int len, const char** list) {
    for (int i = 0; list[i] != NULL; i++) {
        if ((int)strlen(list[i]) == len && _strnicmp(word, list[i], (size_t)len) == 0) {
            return 1;
        }
    }
    return 0;
}

static IDEDocLanguage DetectLangFromPath(const char* path) {
    const char* dot = strrchr(path, '.');
    if (!dot) return DOC_LANG_OTHER;
    if (_stricmp(dot, ".c") == 0) return DOC_LANG_C89;
    if (_stricmp(dot, ".h") == 0) return DOC_LANG_HEADER;
    if (_stricmp(dot, ".asm") == 0 || _stricmp(dot, ".s") == 0) return DOC_LANG_ASM;
    return DOC_LANG_OTHER;
}

static const char* BaseNamePtr(const char* path) {
    const char* s1 = strrchr(path, '\\');
    const char* s2 = strrchr(path, '/');
    const char* p = s1 > s2 ? s1 : s2;
    return p ? (p + 1) : path;
}

static void ColorRange(HWND hwndEdit, LONG start, LONG end, COLORREF color, bool bold) {
    CHARRANGE cr = { start, end };
    SendMessageA(hwndEdit, EM_EXSETSEL, 0, (LPARAM)&cr);
    CHARFORMAT2A cf;
    memset(&cf, 0, sizeof(cf));
    cf.cbSize = sizeof(cf);
    cf.dwMask = CFM_COLOR | CFM_BOLD;
    cf.crTextColor = color;
    cf.dwEffects = bold ? CFE_BOLD : 0;
    SendMessageA(hwndEdit, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
}

void IDE_RecolorEditor(void) {
    if (!g_ide.hwndEditor || !g_ide.editor_is_richedit || g_ide.active_tab < 0) return;

    GETTEXTLENGTHEX gtl = { GTL_NUMCHARS, CP_ACP };
    LONG text_len = (LONG)SendMessageA(g_ide.hwndEditor, EM_GETTEXTLENGTHEX, (WPARAM)&gtl, 0);
    if (text_len <= 0 || text_len > 262144) return;

    char* buf = (char*)calloc((size_t)text_len + 2, 1);
    if (!buf) return;

    GETTEXTEX gt;
    memset(&gt, 0, sizeof(gt));
    gt.cb = (DWORD)(text_len + 2);
    gt.flags = GT_DEFAULT;
    gt.codepage = CP_ACP;
    LRESULT copied = SendMessageA(g_ide.hwndEditor, EM_GETTEXTEX, (WPARAM)&gt, (LPARAM)buf);
    if (copied <= 0) {
        free(buf);
        return;
    }
    if ((LONG)copied < text_len) text_len = (LONG)copied;

    CHARRANGE saved_sel = { 0, 0 };
    SendMessageA(g_ide.hwndEditor, EM_EXGETSEL, 0, (LPARAM)&saved_sel);
    POINT saved_scroll = { 0, 0 };
    SendMessageA(g_ide.hwndEditor, EM_GETSCROLLPOS, 0, (LPARAM)&saved_scroll);

    SendMessageA(g_ide.hwndEditor, WM_SETREDRAW, FALSE, 0);
    g_ide.updating_editor = true;

    // Reset all text to base foreground
    ColorRange(g_ide.hwndEditor, 0, text_len, g_ide.theme.text_primary, false);

    IDEDocLanguage lang = g_ide.tabs[g_ide.active_tab].lang;
    LONG i = 0;
    while (i < text_len) {
        char c = buf[i];

        // Comments
        if (lang == DOC_LANG_ASM && c == ';') {
            LONG start = i;
            while (i < text_len && buf[i] != '\r' && buf[i] != '\n') i++;
            ColorRange(g_ide.hwndEditor, start, i, g_ide.theme.syntax_cmt, false);
            continue;
        }
        if (lang != DOC_LANG_ASM && c == '/' && i + 1 < text_len && buf[i + 1] == '/') {
            LONG start = i;
            while (i < text_len && buf[i] != '\r' && buf[i] != '\n') i++;
            ColorRange(g_ide.hwndEditor, start, i, g_ide.theme.syntax_cmt, false);
            continue;
        }
        if (lang != DOC_LANG_ASM && c == '/' && i + 1 < text_len && buf[i + 1] == '*') {
            LONG start = i;
            i += 2;
            while (i + 1 < text_len && !(buf[i] == '*' && buf[i + 1] == '/')) i++;
            if (i + 1 < text_len) i += 2;
            else i = text_len;
            ColorRange(g_ide.hwndEditor, start, i, g_ide.theme.syntax_cmt, false);
            continue;
        }

        // Preprocessor # lines
        if (lang != DOC_LANG_ASM && c == '#') {
            LONG start = i;
            while (i < text_len && buf[i] != '\r' && buf[i] != '\n') i++;
            ColorRange(g_ide.hwndEditor, start, i, g_ide.theme.syntax_kw, true);
            continue;
        }

        // String / char literals
        if (c == '"' || c == '\'') {
            char quote = c;
            LONG start = i++;
            while (i < text_len && buf[i] != '\r' && buf[i] != '\n') {
                if (buf[i] == '\\' && i + 1 < text_len) {
                    i += 2;
                    continue;
                }
                if (buf[i] == quote) {
                    i++;
                    break;
                }
                i++;
            }
            ColorRange(g_ide.hwndEditor, start, i, g_ide.theme.syntax_str, false);
            continue;
        }

        // Numbers (hex/dec)
        if (isdigit((unsigned char)c) && (i == 0 || !isalnum((unsigned char)buf[i - 1]) && buf[i - 1] != '_')) {
            LONG start = i;
            while (i < text_len && (isxdigit((unsigned char)buf[i]) || buf[i] == 'x' || buf[i] == 'X' || buf[i] == '.')) {
                i++;
            }
            ColorRange(g_ide.hwndEditor, start, i, g_ide.theme.syntax_num, false);
            continue;
        }

        // Identifiers / keywords
        if (isalpha((unsigned char)c) || c == '_' || (lang == DOC_LANG_ASM && c == '.')) {
            LONG start = i;
            while (i < text_len && (isalnum((unsigned char)buf[i]) || buf[i] == '_' || (lang == DOC_LANG_ASM && buf[i] == '.'))) {
                i++;
            }
            if (i == start) {
                i++;
                continue;
            }
            int wlen = (int)(i - start);
            if (lang == DOC_LANG_ASM) {
                if (WordInList(buf + start, wlen, ASM_MNEMONICS)) {
                    ColorRange(g_ide.hwndEditor, start, i, g_ide.theme.syntax_kw, true);
                }
                else if (WordInList(buf + start, wlen, ASM_REGS)) {
                    ColorRange(g_ide.hwndEditor, start, i, g_ide.theme.syntax_type, false);
                }
            }
            else {
                if (WordInList(buf + start, wlen, C89_KEYWORDS)) {
                    ColorRange(g_ide.hwndEditor, start, i, g_ide.theme.syntax_kw, true);
                }
                else if (WordInList(buf + start, wlen, C89_TYPES)) {
                    ColorRange(g_ide.hwndEditor, start, i, g_ide.theme.syntax_type, false);
                }
            }
            continue;
        }

        i++;
    }

    SendMessageA(g_ide.hwndEditor, EM_EXSETSEL, 0, (LPARAM)&saved_sel);
    SendMessageA(g_ide.hwndEditor, EM_SETSCROLLPOS, 0, (LPARAM)&saved_scroll);
    g_ide.updating_editor = false;
    SendMessageA(g_ide.hwndEditor, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(g_ide.hwndEditor, NULL, FALSE);
    InvalidateRect(g_ide.hwndGutter, NULL, FALSE);
    free(buf);
}

void IDE_SyncActiveTabBuffer(void) {
    if (g_ide.active_tab < 0 || g_ide.active_tab >= g_ide.tab_count || !g_ide.hwndEditor) return;
    IDEEditorTab* tab = &g_ide.tabs[g_ide.active_tab];
    LONG len = 0;
    if (g_ide.editor_is_richedit) {
        GETTEXTLENGTHEX gtl = { GTL_USECRLF | GTL_NUMBYTES, CP_ACP };
        len = (LONG)SendMessageA(g_ide.hwndEditor, EM_GETTEXTLENGTHEX, (WPARAM)&gtl, 0);
    }
    else {
        len = (LONG)GetWindowTextLengthA(g_ide.hwndEditor);
    }
    if (len < 0) len = 0;

    free(tab->cached_text);
    tab->cached_text = (char*)malloc((size_t)len + 2);
    if (tab->cached_text) {
        if (g_ide.editor_is_richedit) {
            GETTEXTEX gt;
            memset(&gt, 0, sizeof(gt));
            gt.cb = (DWORD)(len + 2);
            gt.flags = GT_USECRLF;
            gt.codepage = CP_ACP;
            SendMessageA(g_ide.hwndEditor, EM_GETTEXTEX, (WPARAM)&gt, (LPARAM)tab->cached_text);
        }
        else {
            GetWindowTextA(g_ide.hwndEditor, tab->cached_text, (int)len + 1);
        }
    }
}

void IDE_UpdateTabLabel(int index) {
    if (index < 0 || index >= g_ide.tab_count || !g_ide.hwndTabEditor) return;
    IDEEditorTab* tab = &g_ide.tabs[index];
    char label[80];
    snprintf(label, sizeof(label), "%s%s   ", tab->dirty ? "*" : "", tab->title);
    TCITEMA tci;
    memset(&tci, 0, sizeof(tci));
    tci.mask = TCIF_TEXT;
    tci.pszText = label;
    TabCtrl_SetItem(g_ide.hwndTabEditor, index, &tci);
    InvalidateRect(g_ide.hwndTabEditor, NULL, FALSE);
}

void IDE_SwitchTab(int index) {
    if (index < 0 || index >= g_ide.tab_count) return;
    if (g_ide.active_tab == index) {
        TabCtrl_SetCurSel(g_ide.hwndTabEditor, index);
        return;
    }
    if (g_ide.active_tab >= 0 && g_ide.active_tab != index) {
        IDE_SyncActiveTabBuffer();
    }
    g_ide.active_tab = index;
    TabCtrl_SetCurSel(g_ide.hwndTabEditor, index);

    g_ide.updating_editor = true;
    SendMessageA(g_ide.hwndEditor, EM_SETREADONLY, FALSE, 0);
    SetWindowTextA(g_ide.hwndEditor, g_ide.tabs[index].cached_text ? g_ide.tabs[index].cached_text : "");
    g_ide.updating_editor = false;

    IDE_RecolorEditor();
    IDE_UpdateLineColumnStatus();
    if (g_ide.hwndTabEditor) InvalidateRect(g_ide.hwndTabEditor, NULL, FALSE);
}

bool IDE_CloseTab(int index) {
    if (index < 0 || index >= g_ide.tab_count) return false;

    if (g_ide.tabs[index].dirty) {
        if (g_ide.active_tab != index) {
            IDE_SwitchTab(index);
        }
        char prompt[256];
        snprintf(prompt, sizeof(prompt), "Save changes to %s before closing?",
            g_ide.tabs[index].title[0] ? g_ide.tabs[index].title : "Untitled");
        int ans = MessageBoxA(g_ide.hwndMain, prompt, "Unsaved Changes",
            MB_YESNOCANCEL | MB_ICONQUESTION);
        if (ans == IDCANCEL) return false;
        if (ans == IDYES) {
            if (!IDE_SaveActiveDocument(false)) return false;
        }
    }
    else if (g_ide.active_tab >= 0 && g_ide.active_tab != index) {
        IDE_SyncActiveTabBuffer();
    }

    int prev_active = g_ide.active_tab;
    bool was_active = (index == prev_active);

    free(g_ide.tabs[index].cached_text);
    g_ide.tabs[index].cached_text = NULL;

    for (int i = index; i + 1 < g_ide.tab_count; i++) {
        g_ide.tabs[i] = g_ide.tabs[i + 1];
    }
    g_ide.tab_count--;
    memset(&g_ide.tabs[g_ide.tab_count], 0, sizeof(IDEEditorTab));

    g_ide.tab_close_hover = -1;
    g_ide.tab_close_pressed = -1;
    TabCtrl_DeleteItem(g_ide.hwndTabEditor, index);

    if (g_ide.tab_count == 0) {
        g_ide.active_tab = -1;
        g_ide.updating_editor = true;
        SetWindowTextA(g_ide.hwndEditor, "");
        SendMessageA(g_ide.hwndEditor, EM_SETREADONLY, TRUE, 0);
        g_ide.updating_editor = false;
        IDE_UpdateStatusBar();
        if (g_ide.hwndGutter) InvalidateRect(g_ide.hwndGutter, NULL, FALSE);
        if (g_ide.hwndTabEditor) InvalidateRect(g_ide.hwndTabEditor, NULL, TRUE);
    }
    else if (was_active) {
        int new_active = (index < g_ide.tab_count) ? index : (g_ide.tab_count - 1);
        g_ide.active_tab = -1;
        IDE_SwitchTab(new_active);
    }
    else {
        int new_active = (index < prev_active) ? (prev_active - 1) : prev_active;
        g_ide.active_tab = new_active;
        TabCtrl_SetCurSel(g_ide.hwndTabEditor, new_active);
        IDE_UpdateStatusBar();
        if (g_ide.hwndTabEditor) InvalidateRect(g_ide.hwndTabEditor, NULL, FALSE);
    }
    return true;
}

bool IDE_CloseOtherTabs(int keep_index) {
    if (keep_index < 0 || keep_index >= g_ide.tab_count) return false;
    for (int i = g_ide.tab_count - 1; i > keep_index; i--) {
        if (!IDE_CloseTab(i)) return false;
    }
    for (int i = keep_index - 1; i >= 0; i--) {
        if (!IDE_CloseTab(i)) return false;
    }
    return true;
}

bool IDE_CloseAllTabs(void) {
    while (g_ide.tab_count > 0) {
        if (!IDE_CloseTab(g_ide.tab_count - 1)) return false;
    }
    return true;
}

static int AddOrActivateTab(const char* path, const char* title, IDEDocLanguage lang, const char* content) {
    if (path && path[0]) {
        for (int i = 0; i < g_ide.tab_count; i++) {
            if (_stricmp(g_ide.tabs[i].path, path) == 0) {
                IDE_SwitchTab(i);
                return i;
            }
        }
    }
    if (g_ide.tab_count >= IDE_MAX_TABS) return -1;

    int idx = g_ide.tab_count++;
    IDEEditorTab* tab = &g_ide.tabs[idx];
    memset(tab, 0, sizeof(*tab));
    if (path) strncpy(tab->path, path, MAX_PATH - 1);
    strncpy(tab->title, title, sizeof(tab->title) - 1);
    tab->lang = lang;
    tab->cached_text = _strdup(content ? content : "");

    char label[80];
    snprintf(label, sizeof(label), "%s   ", tab->title);
    TCITEMA item;
    memset(&item, 0, sizeof(item));
    item.mask = TCIF_TEXT;
    item.pszText = label;
    TabCtrl_InsertItem(g_ide.hwndTabEditor, idx, &item);

    IDE_SwitchTab(idx);
    return idx;
}

void IDE_OpenDocumentFile(const char* path) {
    if (!path || !path[0]) return;
    for (int i = 0; i < g_ide.tab_count; i++) {
        if (_stricmp(g_ide.tabs[i].path, path) == 0) {
            IDE_SwitchTab(i);
            return;
        }
    }
    FILE* f = fopen(path, "rb");
    if (!f) {
        IDE_AppendLogText(g_ide.hwndBuildLog, "[-] Failed to open source file.\r\n");
        return;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0) sz = 0;
    if (sz > 1024 * 1024) sz = 1024 * 1024;

    char* text = (char*)malloc((size_t)sz + 1);
    if (text) {
        size_t rd = fread(text, 1, (size_t)sz, f);
        text[rd] = '\0';
        AddOrActivateTab(path, BaseNamePtr(path), DetectLangFromPath(path), text);
        free(text);
    }
    fclose(f);
}

void IDE_NewSampleDocument(IDEDocLanguage lang) {
    static int untitled_seq = 1;
    char title[64];
    char full_path[MAX_PATH];

    if (lang == DOC_LANG_ASM) {
        const char* asm_sample =
            "section .data\n"
            "banner_msg: db \"WIN32_IDE_OK\", 0\n"
            "\n"
            "section .text\n"
            "global _main\n"
            "\n"
            "sum_range:\n"
            "    push ebp\n"
            "    mov ebp, esp\n"
            "    mov ecx, [ebp + 8]\n"
            "    xor eax, eax\n"
            "loop_start:\n"
            "    cmp ecx, 0\n"
            "    je loop_done\n"
            "    add eax, ecx\n"
            "    dec ecx\n"
            "    jmp loop_start\n"
            "loop_done:\n"
            "    pop ebp\n"
            "    ret\n"
            "\n"
            "_main:\n"
            "    push ebp\n"
            "    mov ebp, esp\n"
            "    mov edx, banner_msg\n"
            "    push 5\n"
            "    call sum_range\n"
            "    add esp, 4\n"
            "    pop ebp\n"
            "    ret\n";
        snprintf(title, sizeof(title), "target_%d.asm", untitled_seq++);
        snprintf(full_path, sizeof(full_path), "%s\\%s", g_ide.workspace_dir, title);
        AddOrActivateTab(full_path, title, DOC_LANG_ASM, asm_sample);
    }
    else {
        const char* c_sample =
            "#include <stdio.h>\n"
            "\n"
            "struct PlayerStats {\n"
            "    int id;\n"
            "    int hp;\n"
            "};\n"
            "\n"
            "int compute_bonus(int base, int level) {\n"
            "    int bonus = base + level * 15;\n"
            "    return bonus;\n"
            "}\n"
            "\n"
            "int main() {\n"
            "    int score = 100;\n"
            "    int *score_ptr = &score;\n"
            "    struct PlayerStats player = { 1, 250 };\n"
            "    int levels[3] = { 10, 20, 30 };\n"
            "    int total = compute_bonus(score, levels[1]);\n"
            "    *score_ptr = total + player.hp;\n"
            "    printf(\"Final Score: %d\\n\", score);\n"
            "    return 0;\n"
            "}\n";
        snprintf(title, sizeof(title), "target_%d.c", untitled_seq++);
        snprintf(full_path, sizeof(full_path), "%s\\%s", g_ide.workspace_dir, title);
        AddOrActivateTab(full_path, title, DOC_LANG_C89, c_sample);
    }

    IDE_SaveActiveDocument(false);
    IDE_RefreshProjectTree();
}

bool IDE_SaveActiveDocument(bool save_as) {
    if (g_ide.active_tab < 0 || g_ide.active_tab >= g_ide.tab_count) return false;
    IDE_SyncActiveTabBuffer();
    IDEEditorTab* tab = &g_ide.tabs[g_ide.active_tab];

    if (save_as || tab->path[0] == '\0') {
        OPENFILENAMEA ofn;
        char file_buf[MAX_PATH];
        strncpy(file_buf, tab->path[0] ? tab->path : tab->title, MAX_PATH - 1);
        file_buf[MAX_PATH - 1] = '\0';
        memset(&ofn, 0, sizeof(ofn));
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = g_ide.hwndMain;
        ofn.lpstrFilter = "C89 / x86 ASM Files (*.c;*.h;*.asm)\0*.c;*.h;*.asm\0All Files (*.*)\0*.*\0";
        ofn.lpstrFile = file_buf;
        ofn.nMaxFile = MAX_PATH;
        ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
        if (!GetSaveFileNameA(&ofn)) return false;

        strncpy(tab->path, file_buf, MAX_PATH - 1);
        strncpy(tab->title, BaseNamePtr(file_buf), sizeof(tab->title) - 1);
        tab->lang = DetectLangFromPath(tab->path);
        IDE_UpdateTabLabel(g_ide.active_tab);
    }

    FILE* f = fopen(tab->path, "wb");
    if (!f) {
        IDE_AppendLogText(g_ide.hwndBuildLog, "[-] Failed writing file to disk.\r\n");
        return false;
    }
    if (tab->cached_text) {
        fwrite(tab->cached_text, 1, strlen(tab->cached_text), f);
    }
    fclose(f);
    tab->dirty = false;
    IDE_UpdateTabLabel(g_ide.active_tab);
    IDE_RefreshProjectTree();
    IDE_UpdateStatusBar();
    return true;
}

void IDE_UpdateLineColumnStatus(void) {
    IDE_UpdateStatusBar();
    if (g_ide.hwndGutter) InvalidateRect(g_ide.hwndGutter, NULL, FALSE);
}

void IDE_ScrollEditorToLine(int line_one_based) {
    if (!g_ide.hwndEditor || line_one_based < 1) return;
    int zero_line = line_one_based - 1;
    LONG char_idx = (LONG)SendMessageA(g_ide.hwndEditor, EM_LINEINDEX, (WPARAM)zero_line, 0);
    if (char_idx >= 0) {
        if (g_ide.editor_is_richedit) {
            CHARRANGE cr = { char_idx, char_idx };
            SendMessageA(g_ide.hwndEditor, EM_EXSETSEL, 0, (LPARAM)&cr);
        }
        else {
            SendMessageA(g_ide.hwndEditor, EM_SETSEL, (WPARAM)char_idx, (LPARAM)char_idx);
        }
        SendMessageA(g_ide.hwndEditor, EM_SCROLLCARET, 0, 0);
    }
    InvalidateRect(g_ide.hwndGutter, NULL, FALSE);
}

static const char* GetActiveTabFileRef(void) {
    if (g_ide.active_tab < 0 || g_ide.active_tab >= g_ide.tab_count) return "";
    IDEEditorTab* tab = &g_ide.tabs[g_ide.active_tab];
    return tab->path[0] ? tab->path : tab->title;
}

static bool HasPendingBp(const IDEDebugSnapshot* snap, const char* file, int line) {
    if (!snap || line < 1) return false;
    for (int i = 0; i < snap->pending_bp_count; i++) {
        if (snap->pending_bps[i].line != line) continue;
        if (!file || !file[0] || !snap->pending_bps[i].file[0]) return true;
        if (c89dbg_same_file(snap->pending_bps[i].file, file)) return true;
    }
    return false;
}

void IDE_ToggleLineBreakpoint(int line_one_based) {
    if (line_one_based < 1) return;
    const char* file_ref = GetActiveTabFileRef();
    bool now_set = false;
    bool is_active = false;
    bool is_paused = false;

    EnterCriticalSection(&g_ide.dbg_lock);
    int found_idx = -1;
    for (int i = 0; i < g_ide.dbg_snap.pending_bp_count; i++) {
        if (g_ide.dbg_snap.pending_bps[i].line == line_one_based &&
            ((!file_ref[0] && !g_ide.dbg_snap.pending_bps[i].file[0]) ||
                c89dbg_same_file(g_ide.dbg_snap.pending_bps[i].file, file_ref))) {
            found_idx = i;
            break;
        }
    }
    if (found_idx >= 0) {
        for (int j = found_idx; j + 1 < g_ide.dbg_snap.pending_bp_count; j++) {
            g_ide.dbg_snap.pending_bps[j] = g_ide.dbg_snap.pending_bps[j + 1];
        }
        g_ide.dbg_snap.pending_bp_count--;
        now_set = false;
        g_ide.bp_sync_dirty = true;
    }
    else if (g_ide.dbg_snap.pending_bp_count < IDE_MAX_PENDING_BPS) {
        IDEPendingBp* pb = &g_ide.dbg_snap.pending_bps[g_ide.dbg_snap.pending_bp_count++];
        memset(pb, 0, sizeof(*pb));
        strncpy(pb->file, file_ref, sizeof(pb->file) - 1);
        pb->line = line_one_based;
        now_set = true;
        g_ide.bp_sync_dirty = true;
    }
    else {
        now_set = false;
    }
    is_active = g_ide.dbg_snap.active;
    is_paused = g_ide.dbg_snap.paused;
    LeaveCriticalSection(&g_ide.dbg_lock);

    const char* short_name = file_ref[0] ? BaseNamePtr(file_ref) : "buffer";
    char msg[256];
    snprintf(msg, sizeof(msg), "[*] Breakpoint %s on %s:%d%s.\r\n",
        now_set ? "armed" : "cleared", short_name, line_one_based,
        is_active ? " (syncing)" : "");
    IDE_AppendLogText(g_ide.hwndDbgrLog, msg);

    if (is_active && is_paused) {
        IDE_DebuggerSendCommand(DBG_CMD_SYNC_BPS, "");
    }
    InvalidateRect(g_ide.hwndGutter, NULL, FALSE);
}

static void GetGutterMetrics(HWND hwndGutter, int* out_first_vis, int* out_start_y, int* out_line_h, int* out_total_lines) {
    int first_vis = (int)SendMessageA(g_ide.hwndEditor, EM_GETFIRSTVISIBLELINE, 0, 0);
    int total_lines = (int)SendMessageA(g_ide.hwndEditor, EM_GETLINECOUNT, 0, 0);
    if (total_lines < 1) total_lines = 1;

    HDC hdc = GetDC(g_ide.hwndEditor);
    HFONT old_font = (HFONT)SelectObject(hdc, g_ide.hFontMono);
    TEXTMETRICA tm;
    GetTextMetricsA(hdc, &tm);
    SelectObject(hdc, old_font);
    ReleaseDC(g_ide.hwndEditor, hdc);

    int line_h = tm.tmHeight > 0 ? tm.tmHeight : 16;
    if (g_ide.editor_is_richedit) {
        DWORD z_num = 0, z_den = 0;
        if (SendMessageA(g_ide.hwndEditor, EM_GETZOOM, (WPARAM)&z_num, (LPARAM)&z_den) && z_num > 0 && z_den > 0) {
            line_h = MulDiv(line_h, (int)z_num, (int)z_den);
        }
    }

    int text_len = 0;
    if (g_ide.editor_is_richedit) {
        GETTEXTLENGTHEX gtl = { GTL_NUMCHARS, CP_ACP };
        text_len = (int)SendMessageA(g_ide.hwndEditor, EM_GETTEXTLENGTHEX, (WPARAM)&gtl, 0);
    }
    else {
        text_len = GetWindowTextLengthA(g_ide.hwndEditor);
    }

    int start_y = 2;
    RECT ed_rc = { 0 };
    if (SendMessageA(g_ide.hwndEditor, EM_GETRECT, 0, (LPARAM)&ed_rc)) {
        POINT top_pt = { ed_rc.left, ed_rc.top };
        MapWindowPoints(g_ide.hwndEditor, hwndGutter, &top_pt, 1);
        start_y = top_pt.y;
    }

    int c0 = (int)SendMessageA(g_ide.hwndEditor, EM_LINEINDEX, (WPARAM)first_vis, 0);
    if (c0 >= 0 && c0 < text_len) {
        POINT pt0 = { 0, 0 };
        if (g_ide.editor_is_richedit) {
            POINTL ptl = { 0, 0 };
            SendMessageA(g_ide.hwndEditor, EM_POSFROMCHAR, (WPARAM)&ptl, (LPARAM)c0);
            pt0.x = ptl.x;
            pt0.y = ptl.y;
        }
        else {
            LRESULT r = SendMessageA(g_ide.hwndEditor, EM_POSFROMCHAR, (WPARAM)c0, 0);
            pt0.x = (short)LOWORD(r);
            pt0.y = (short)HIWORD(r);
        }
        MapWindowPoints(g_ide.hwndEditor, hwndGutter, &pt0, 1);
        start_y = pt0.y;

        if (first_vis + 1 < total_lines) {
            int c1 = (int)SendMessageA(g_ide.hwndEditor, EM_LINEINDEX, (WPARAM)(first_vis + 1), 0);
            if (c1 > c0 && c1 < text_len) {
                POINT pt1 = { 0, 0 };
                if (g_ide.editor_is_richedit) {
                    POINTL ptl1 = { 0, 0 };
                    SendMessageA(g_ide.hwndEditor, EM_POSFROMCHAR, (WPARAM)&ptl1, (LPARAM)c1);
                    pt1.x = ptl1.x;
                    pt1.y = ptl1.y;
                }
                else {
                    LRESULT r1 = SendMessageA(g_ide.hwndEditor, EM_POSFROMCHAR, (WPARAM)c1, 0);
                    pt1.x = (short)LOWORD(r1);
                    pt1.y = (short)HIWORD(r1);
                }
                MapWindowPoints(g_ide.hwndEditor, hwndGutter, &pt1, 1);
                if (pt1.y - pt0.y > 4) line_h = pt1.y - pt0.y;
            }
        }
    }
    else if (first_vis > 0) {
        int cp = (int)SendMessageA(g_ide.hwndEditor, EM_LINEINDEX, (WPARAM)(first_vis - 1), 0);
        if (cp >= 0 && cp < text_len) {
            POINT ptp = { 0, 0 };
            if (g_ide.editor_is_richedit) {
                POINTL ptlp = { 0, 0 };
                SendMessageA(g_ide.hwndEditor, EM_POSFROMCHAR, (WPARAM)&ptlp, (LPARAM)cp);
                ptp.x = ptlp.x;
                ptp.y = ptlp.y;
            }
            else {
                LRESULT rp = SendMessageA(g_ide.hwndEditor, EM_POSFROMCHAR, (WPARAM)cp, 0);
                ptp.x = (short)LOWORD(rp);
                ptp.y = (short)HIWORD(rp);
            }
            MapWindowPoints(g_ide.hwndEditor, hwndGutter, &ptp, 1);
            start_y = ptp.y + line_h;
        }
    }

    if (line_h < 8) line_h = 16;
    *out_first_vis = first_vis;
    *out_start_y = start_y;
    *out_line_h = line_h;
    *out_total_lines = total_lines;
}

static LRESULT CALLBACK GutterWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;

    case WM_MOUSEWHEEL:
        if (g_ide.hwndEditor) {
            return SendMessageA(g_ide.hwndEditor, WM_MOUSEWHEEL, wParam, lParam);
        }
        return 0;

    case WM_LBUTTONDOWN: {
        if (g_ide.active_tab < 0 || g_ide.active_tab >= g_ide.tab_count || !g_ide.hwndEditor) return 0;
        int y = (int)(short)HIWORD(lParam);
        int first_vis = 0, start_y = 2, line_h = 16, total_lines = 1;
        GetGutterMetrics(hwnd, &first_vis, &start_y, &line_h, &total_lines);

        int rel = (y >= start_y)
            ? ((y - start_y) / line_h)
            : -((start_y - y + line_h - 1) / line_h);
        int clicked_line = first_vis + rel + 1;
        if (clicked_line >= 1 && clicked_line <= total_lines) {
            IDE_ToggleLineBreakpoint(clicked_line);
        }
        return 0;
    }

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);

        int w = rc.right - rc.left;
        int h = rc.bottom - rc.top;
        HDC mem_dc = CreateCompatibleDC(hdc);
        HBITMAP mem_bmp = CreateCompatibleBitmap(hdc, w > 0 ? w : 1, h > 0 ? h : 1);
        HBITMAP old_bmp = (HBITMAP)SelectObject(mem_dc, mem_bmp);

        HBRUSH bg = CreateSolidBrush(g_ide.theme.bg_panel);
        FillRect(mem_dc, &rc, bg);
        DeleteObject(bg);

        HPEN pen = CreatePen(PS_SOLID, 1, g_ide.theme.border);
        HPEN old_pen = (HPEN)SelectObject(mem_dc, pen);
        MoveToEx(mem_dc, rc.right - 1, 0, NULL);
        LineTo(mem_dc, rc.right - 1, rc.bottom);
        SelectObject(mem_dc, old_pen);
        DeleteObject(pen);

        if (g_ide.hwndEditor && g_ide.active_tab >= 0 && g_ide.active_tab < g_ide.tab_count) {
            int first_vis = 0, y = 2, line_h = 16, total_lines = 1;
            GetGutterMetrics(hwnd, &first_vis, &y, &line_h, &total_lines);

            HFONT old_font = (HFONT)SelectObject(mem_dc, g_ide.hFontMono);
            SetBkMode(mem_dc, TRANSPARENT);

            IDEDebugSnapshot snap;
            EnterCriticalSection(&g_ide.dbg_lock);
            snap = g_ide.dbg_snap;
            LeaveCriticalSection(&g_ide.dbg_lock);

            const char* tab_file = GetActiveTabFileRef();
            bool same_cur_file = (snap.current_file[0] == '\0' || !tab_file[0] || c89dbg_same_file(snap.current_file, tab_file));

            int line = first_vis + 1;
            while (y < rc.bottom && line <= total_lines) {
                char num_buf[16];
                snprintf(num_buf, sizeof(num_buf), "%d", line);

                bool is_cur = (snap.active && snap.paused && same_cur_file && (int)snap.current_line == line);
                bool has_bp = HasPendingBp(&snap, tab_file, line);

                if (has_bp) {
                    int cy = y + line_h / 2;
                    HBRUSH bp_br = CreateSolidBrush(RGB(220, 38, 38));
                    HBRUSH old_br = (HBRUSH)SelectObject(mem_dc, bp_br);
                    HPEN bp_pen = (HPEN)GetStockObject(NULL_PEN);
                    HPEN old_bp_pen = (HPEN)SelectObject(mem_dc, bp_pen);
                    Ellipse(mem_dc, 5, cy - 5, 16, cy + 6);
                    SelectObject(mem_dc, old_bp_pen);
                    SelectObject(mem_dc, old_br);
                    DeleteObject(bp_br);
                }

                if (is_cur) {
                    int cy = y + line_h / 2;
                    HBRUSH cur_br = CreateSolidBrush(RGB(59, 130, 246));
                    RECT cur_rc = { 16, cy - 4, 23, cy + 4 };
                    FillRect(mem_dc, &cur_rc, cur_br);
                    DeleteObject(cur_br);
                    SetTextColor(mem_dc, g_ide.theme.text_primary);
                }
                else {
                    SetTextColor(mem_dc, g_ide.theme.text_muted);
                }

                RECT txt_rc = { 18, y, rc.right - 6, y + line_h };
                DrawTextA(mem_dc, num_buf, -1, &txt_rc, DT_RIGHT | DT_SINGLELINE | DT_VCENTER);

                y += line_h;
                line++;
            }
            SelectObject(mem_dc, old_font);
        }

        BitBlt(hdc, 0, 0, w, h, mem_dc, 0, 0, SRCCOPY);
        SelectObject(mem_dc, old_bmp);
        DeleteObject(mem_bmp);
        DeleteDC(mem_dc);

        EndPaint(hwnd, &ps);
        return 0;
    }
    default:
        return DefWindowProcA(hwnd, msg, wParam, lParam);
    }
}

void IDE_RegisterGutterClass(HINSTANCE hInst) {
    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = GutterWndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = "ToolchainGutterClass";
    wc.hCursor = LoadCursorA(NULL, IDC_HAND);
    RegisterClassA(&wc);
}

static void GetTabCloseButtonRect(const RECT* item_rc, RECT* out_rc) {
    int btn_sz = 14;
    int right_pad = 6;
    int h = item_rc->bottom - item_rc->top;
    out_rc->right = item_rc->right - right_pad;
    out_rc->left = out_rc->right - btn_sz;
    out_rc->top = item_rc->top + (h - btn_sz) / 2;
    out_rc->bottom = out_rc->top + btn_sz;
}

static int TabEditorHitTest(HWND hwndTab, int x, int y) {
    TCHITTESTINFO hti;
    memset(&hti, 0, sizeof(hti));
    hti.pt.x = x;
    hti.pt.y = y;
    return (int)SendMessageA(hwndTab, TCM_HITTEST, 0, (LPARAM)&hti);
}

static int TabEditorCloseHitTest(HWND hwndTab, int x, int y) {
    int idx = TabEditorHitTest(hwndTab, x, y);
    if (idx < 0 || idx >= g_ide.tab_count) return -1;
    RECT item_rc;
    if (!TabCtrl_GetItemRect(hwndTab, idx, &item_rc)) return -1;
    RECT close_rc;
    GetTabCloseButtonRect(&item_rc, &close_rc);
    POINT pt = { x, y };
    return PtInRect(&close_rc, pt) ? idx : -1;
}

void IDE_DrawEditorTabItem(const DRAWITEMSTRUCT* dis) {
    if (!dis || !dis->hDC) return;
    int idx = (int)dis->itemID;
    if (idx < 0 || idx >= g_ide.tab_count) return;

    HDC hdc = dis->hDC;
    RECT rc = dis->rcItem;
    IDEEditorTab* tab = &g_ide.tabs[idx];
    bool selected = (idx == g_ide.active_tab);
    bool close_hover = (idx == g_ide.tab_close_hover);
    bool close_pressed = (idx == g_ide.tab_close_pressed);

    COLORREF bg = selected ? g_ide.theme.bg_editor : g_ide.theme.bg_panel;
    HBRUSH hBg = CreateSolidBrush(bg);
    FillRect(hdc, &rc, hBg);
    DeleteObject(hBg);

    HPEN hBorderPen = CreatePen(PS_SOLID, 1, g_ide.theme.border);
    HPEN old_pen = (HPEN)SelectObject(hdc, hBorderPen);
    MoveToEx(hdc, rc.right - 1, rc.top + 2, NULL);
    LineTo(hdc, rc.right - 1, rc.bottom - 2);
    SelectObject(hdc, old_pen);
    DeleteObject(hBorderPen);

    if (selected) {
        RECT accent_rc = { rc.left, rc.top, rc.right, rc.top + 2 };
        HBRUSH hAcc = CreateSolidBrush(g_ide.theme.accent);
        FillRect(hdc, &accent_rc, hAcc);
        DeleteObject(hAcc);
    }

    RECT item_rc = rc;
    if (dis->hwndItem) {
        TabCtrl_GetItemRect(dis->hwndItem, idx, &item_rc);
    }
    RECT close_rc;
    GetTabCloseButtonRect(&item_rc, &close_rc);

    char label[80];
    snprintf(label, sizeof(label), "%s%s", tab->dirty ? "*" : "", tab->title);
    RECT txt_rc = { rc.left + 8, rc.top + (selected ? 2 : 0), close_rc.left - 4, rc.bottom };
    HFONT old_font = (HFONT)SelectObject(hdc, g_ide.hFontUI);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, selected ? g_ide.theme.text_primary : g_ide.theme.text_muted);
    DrawTextA(hdc, label, -1, &txt_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    SelectObject(hdc, old_font);

    if (close_pressed || close_hover) {
        COLORREF btn_bg = close_pressed ? RGB(185, 28, 28) : RGB(220, 38, 38);
        HBRUSH hBtn = CreateSolidBrush(btn_bg);
        HPEN hNullPen = (HPEN)GetStockObject(NULL_PEN);
        HBRUSH old_br = (HBRUSH)SelectObject(hdc, hBtn);
        HPEN old_p = (HPEN)SelectObject(hdc, hNullPen);
        RoundRect(hdc, close_rc.left, close_rc.top, close_rc.right + 1, close_rc.bottom + 1, 4, 4);
        SelectObject(hdc, old_br);
        SelectObject(hdc, old_p);
        DeleteObject(hBtn);
    }

    COLORREF x_color = (close_hover || close_pressed)
        ? RGB(255, 255, 255)
        : (selected ? g_ide.theme.text_primary : g_ide.theme.text_muted);
    HPEN hXPen = CreatePen(PS_SOLID, 1, x_color);
    HPEN old_x_pen = (HPEN)SelectObject(hdc, hXPen);
    int cx = (close_rc.left + close_rc.right) / 2;
    int cy = (close_rc.top + close_rc.bottom) / 2;
    int r = 3;
    MoveToEx(hdc, cx - r, cy - r, NULL);
    LineTo(hdc, cx + r + 1, cy + r + 1);
    MoveToEx(hdc, cx + r, cy - r, NULL);
    LineTo(hdc, cx - r - 1, cy + r + 1);
    SelectObject(hdc, old_x_pen);
    DeleteObject(hXPen);
}

static WNDPROC g_origTabEditorProc = NULL;
static int g_tab_mid_pressed = -1;
static bool g_tab_tracking_mouse = false;

#define ID_CTX_TAB_CLOSE       1
#define ID_CTX_TAB_CLOSE_OTHER 2
#define ID_CTX_TAB_CLOSE_ALL   3
#define ID_CTX_TAB_SAVE        4

static LRESULT CALLBACK TabEditorSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_ERASEBKGND:
        if (g_ide.hBrushPanel || g_ide.hBrushBg) {
            RECT rc;
            GetClientRect(hwnd, &rc);
            FillRect((HDC)wParam, &rc, g_ide.hBrushPanel ? g_ide.hBrushPanel : g_ide.hBrushBg);
            return 1;
        }
        break;

    case WM_MOUSEMOVE: {
        if (!g_tab_tracking_mouse) {
            TRACKMOUSEEVENT tme;
            memset(&tme, 0, sizeof(tme));
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = hwnd;
            if (TrackMouseEvent(&tme)) g_tab_tracking_mouse = true;
        }
        int x = (int)(short)LOWORD(lParam);
        int y = (int)(short)HIWORD(lParam);
        int hover = TabEditorCloseHitTest(hwnd, x, y);
        if (hover != g_ide.tab_close_hover) {
            g_ide.tab_close_hover = hover;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        break;
    }

    case WM_MOUSELEAVE:
        g_tab_tracking_mouse = false;
        if (g_ide.tab_close_hover != -1) {
            g_ide.tab_close_hover = -1;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        break;

    case WM_LBUTTONDOWN: {
        int x = (int)(short)LOWORD(lParam);
        int y = (int)(short)HIWORD(lParam);
        int hit = TabEditorCloseHitTest(hwnd, x, y);
        if (hit >= 0) {
            g_ide.tab_close_pressed = hit;
            SetCapture(hwnd);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        break;
    }

    case WM_LBUTTONUP: {
        if (g_ide.tab_close_pressed >= 0) {
            int pressed = g_ide.tab_close_pressed;
            g_ide.tab_close_pressed = -1;
            ReleaseCapture();
            int x = (int)(short)LOWORD(lParam);
            int y = (int)(short)HIWORD(lParam);
            int hit = TabEditorCloseHitTest(hwnd, x, y);
            InvalidateRect(hwnd, NULL, FALSE);
            if (hit == pressed) {
                IDE_CloseTab(pressed);
            }
            return 0;
        }
        break;
    }

    case WM_CAPTURECHANGED:
        if (g_ide.tab_close_pressed >= 0) {
            g_ide.tab_close_pressed = -1;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        g_tab_mid_pressed = -1;
        break;

    case WM_MBUTTONDOWN: {
        int x = (int)(short)LOWORD(lParam);
        int y = (int)(short)HIWORD(lParam);
        g_tab_mid_pressed = TabEditorHitTest(hwnd, x, y);
        if (g_tab_mid_pressed >= 0) {
            SetCapture(hwnd);
            return 0;
        }
        break;
    }

    case WM_MBUTTONUP: {
        if (g_tab_mid_pressed >= 0) {
            int pressed = g_tab_mid_pressed;
            g_tab_mid_pressed = -1;
            ReleaseCapture();
            int x = (int)(short)LOWORD(lParam);
            int y = (int)(short)HIWORD(lParam);
            int hit = TabEditorHitTest(hwnd, x, y);
            if (hit == pressed) {
                IDE_CloseTab(pressed);
            }
            return 0;
        }
        break;
    }

    case WM_RBUTTONUP: {
        int x = (int)(short)LOWORD(lParam);
        int y = (int)(short)HIWORD(lParam);
        int hit = TabEditorHitTest(hwnd, x, y);
        if (hit >= 0 && hit < g_ide.tab_count) {
            HMENU hPop = CreatePopupMenu();
            if (hPop) {
                AppendMenuA(hPop, MF_STRING, ID_CTX_TAB_CLOSE, "&Close\tCtrl+W");
                AppendMenuA(hPop, MF_STRING | (g_ide.tab_count <= 1 ? MF_GRAYED : 0),
                    ID_CTX_TAB_CLOSE_OTHER, "Close &Others");
                AppendMenuA(hPop, MF_STRING, ID_CTX_TAB_CLOSE_ALL, "Close &All");
                AppendMenuA(hPop, MF_SEPARATOR, 0, NULL);
                AppendMenuA(hPop, MF_STRING, ID_CTX_TAB_SAVE, "&Save\tCtrl+S");

                POINT pt = { x, y };
                ClientToScreen(hwnd, &pt);
                UINT cmd = TrackPopupMenu(hPop, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
                    pt.x, pt.y, 0, g_ide.hwndMain, NULL);
                DestroyMenu(hPop);

                if (hit >= 0 && hit < g_ide.tab_count) {
                    if (cmd == ID_CTX_TAB_CLOSE) {
                        IDE_CloseTab(hit);
                    }
                    else if (cmd == ID_CTX_TAB_CLOSE_OTHER) {
                        IDE_CloseOtherTabs(hit);
                    }
                    else if (cmd == ID_CTX_TAB_CLOSE_ALL) {
                        IDE_CloseAllTabs();
                    }
                    else if (cmd == ID_CTX_TAB_SAVE) {
                        if (g_ide.active_tab != hit) IDE_SwitchTab(hit);
                        IDE_SaveActiveDocument(false);
                    }
                }
            }
            return 0;
        }
        break;
    }
    }
    return CallWindowProcA(g_origTabEditorProc, hwnd, msg, wParam, lParam);
}

void IDE_SubclassEditorTabControl(void) {
    if (!g_ide.hwndTabEditor || g_origTabEditorProc) return;
    g_origTabEditorProc = (WNDPROC)SetWindowLongPtrA(
        g_ide.hwndTabEditor, GWLP_WNDPROC, (LONG_PTR)TabEditorSubclassProc);
}

#define IDE_MAX_TEXT_SUBCLASSES 16

typedef struct {
    HWND    hwnd;
    WNDPROC orig_proc;
    bool    is_output_pane;
} IDETextSubclassEntry;

static IDETextSubclassEntry g_text_subclasses[IDE_MAX_TEXT_SUBCLASSES];
static int g_text_subclass_count = 0;

static int FindTextSubclassIndex(HWND hwnd) {
    for (int i = 0; i < g_text_subclass_count; i++) {
        if (g_text_subclasses[i].hwnd == hwnd) return i;
    }
    return -1;
}

static bool GetControlSelection(HWND hwnd, bool is_richedit) {
    if (is_richedit) {
        CHARRANGE cr = { 0, 0 };
        SendMessageA(hwnd, EM_EXGETSEL, 0, (LPARAM)&cr);
        return cr.cpMax > cr.cpMin;
    }
    else {
        DWORD s = 0, e = 0;
        SendMessageA(hwnd, EM_GETSEL, (WPARAM)&s, (LPARAM)&e);
        return e > s;
    }
}

static void CopyControlAllToClipboard(HWND hwnd) {
    if (!hwnd) return;
    int len = GetWindowTextLengthA(hwnd);
    if (len <= 0) return;
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, (SIZE_T)len + 1);
    if (!hMem) return;
    char* ptr = (char*)GlobalLock(hMem);
    if (!ptr) {
        GlobalFree(hMem);
        return;
    }
    GetWindowTextA(hwnd, ptr, len + 1);
    GlobalUnlock(hMem);
    if (OpenClipboard(g_ide.hwndMain ? g_ide.hwndMain : hwnd)) {
        EmptyClipboard();
        if (!SetClipboardData(CF_TEXT, hMem)) {
            GlobalFree(hMem);
        }
        CloseClipboard();
    }
    else {
        GlobalFree(hMem);
    }
}

static void SelectControlAllText(HWND hwnd, bool is_richedit) {
    if (is_richedit) {
        CHARRANGE cr = { 0, -1 };
        SendMessageA(hwnd, EM_EXSETSEL, 0, (LPARAM)&cr);
    }
    else {
        SendMessageA(hwnd, EM_SETSEL, 0, -1);
    }
}

static LRESULT CALLBACK TextContextSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    int idx = FindTextSubclassIndex(hwnd);
    WNDPROC orig = (idx >= 0) ? g_text_subclasses[idx].orig_proc : DefWindowProcA;
    bool is_output_pane = (idx >= 0) ? g_text_subclasses[idx].is_output_pane : false;
    bool is_richedit = (hwnd == g_ide.hwndEditor && g_ide.editor_is_richedit);

    if (hwnd == g_ide.hwndEditor) {
        if (msg == WM_VSCROLL || msg == WM_MOUSEWHEEL ||
            msg == EM_SCROLL || msg == EM_LINESCROLL ||
            msg == EM_SCROLLCARET || msg == EM_SETSCROLLPOS) {
            LRESULT res = CallWindowProcA(orig, hwnd, msg, wParam, lParam);
            if (g_ide.hwndGutter) {
                InvalidateRect(g_ide.hwndGutter, NULL, FALSE);
                UpdateWindow(g_ide.hwndGutter);
            }
            return res;
        }
    }

    if (msg == WM_KEYDOWN) {
        if (wParam == 'A' && (GetKeyState(VK_CONTROL) & 0x8000) && !(GetKeyState(VK_MENU) & 0x8000)) {
            SelectControlAllText(hwnd, is_richedit);
            return 0;
        }
    }
    else if (msg == WM_CONTEXTMENU) {
        SetFocus(hwnd);
        int sx = (int)(short)LOWORD(lParam);
        int sy = (int)(short)HIWORD(lParam);
        if (sx == -1 && sy == -1) {
            POINT pt = { 12, 12 };
            GetCaretPos(&pt);
            ClientToScreen(hwnd, &pt);
            sx = pt.x;
            sy = pt.y;
        }

        HMENU hPop = CreatePopupMenu();
        if (!hPop) return 0;

        bool has_sel = GetControlSelection(hwnd, is_richedit);
        bool has_text = (GetWindowTextLengthA(hwnd) > 0);
        LONG_PTR style = GetWindowLongPtrA(hwnd, GWL_STYLE);
        bool is_readonly = (style & ES_READONLY) != 0;

        if (is_output_pane) {
            if (has_sel) {
                AppendMenuA(hPop, MF_STRING, 1, "&Copy\tCtrl+C");
            }
            AppendMenuA(hPop, MF_STRING | (has_text ? MF_ENABLED : MF_GRAYED), 2, "Copy &All");
            AppendMenuA(hPop, MF_STRING | (has_text ? MF_ENABLED : MF_GRAYED), 3, "Select &All\tCtrl+A");
            AppendMenuA(hPop, MF_SEPARATOR, 0, NULL);
            AppendMenuA(hPop, MF_STRING | (has_text ? MF_ENABLED : MF_GRAYED), 4, "C&lear");

            UINT cmd = TrackPopupMenu(hPop, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
                sx, sy, 0, g_ide.hwndMain ? g_ide.hwndMain : hwnd, NULL);
            DestroyMenu(hPop);

            if (cmd == 1) {
                SendMessageA(hwnd, WM_COPY, 0, 0);
            }
            else if (cmd == 2) {
                CopyControlAllToClipboard(hwnd);
            }
            else if (cmd == 3) {
                SelectControlAllText(hwnd, is_richedit);
            }
            else if (cmd == 4) {
                SetWindowTextA(hwnd, "");
            }
            return 0;
        }

        if (hwnd == g_ide.hwndEditor && (g_ide.active_tab < 0 || g_ide.active_tab >= g_ide.tab_count)) {
            AppendMenuA(hPop, MF_STRING, 20, "New &C89 Source");
            AppendMenuA(hPop, MF_STRING, 21, "New x86 &Assembly");
            AppendMenuA(hPop, MF_STRING, 22, "&Open...\tCtrl+O");

            UINT cmd = TrackPopupMenu(hPop, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
                sx, sy, 0, g_ide.hwndMain ? g_ide.hwndMain : hwnd, NULL);
            DestroyMenu(hPop);

            if (cmd == 20) IDE_NewSampleDocument(DOC_LANG_C89);
            else if (cmd == 21) IDE_NewSampleDocument(DOC_LANG_ASM);
            else if (cmd == 22 && g_ide.hwndMain) SendMessageA(g_ide.hwndMain, WM_COMMAND, IDM_FILE_OPEN, 0);
            return 0;
        }

        bool can_edit = !is_readonly;
        bool can_undo = can_edit && (SendMessageA(hwnd, EM_CANUNDO, 0, 0) != 0);
        bool can_redo = can_edit && is_richedit && (SendMessageA(hwnd, EM_CANREDO, 0, 0) != 0);
        bool can_paste = can_edit && (IsClipboardFormatAvailable(CF_TEXT) || IsClipboardFormatAvailable(CF_UNICODETEXT));

        AppendMenuA(hPop, MF_STRING | (can_undo ? MF_ENABLED : MF_GRAYED), 10, "&Undo\tCtrl+Z");
        if (is_richedit) {
            AppendMenuA(hPop, MF_STRING | (can_redo ? MF_ENABLED : MF_GRAYED), 11, "&Redo\tCtrl+Y");
        }
        AppendMenuA(hPop, MF_SEPARATOR, 0, NULL);
        AppendMenuA(hPop, MF_STRING | ((can_edit && has_sel) ? MF_ENABLED : MF_GRAYED), 12, "Cu&t\tCtrl+X");
        AppendMenuA(hPop, MF_STRING | (has_sel ? MF_ENABLED : MF_GRAYED), 13, "&Copy\tCtrl+C");
        AppendMenuA(hPop, MF_STRING | (can_paste ? MF_ENABLED : MF_GRAYED), 14, "&Paste\tCtrl+V");
        AppendMenuA(hPop, MF_STRING | ((can_edit && has_sel) ? MF_ENABLED : MF_GRAYED), 15, "&Delete\tDel");
        AppendMenuA(hPop, MF_SEPARATOR, 0, NULL);
        AppendMenuA(hPop, MF_STRING | (has_text ? MF_ENABLED : MF_GRAYED), 16, "Select &All\tCtrl+A");

        if (hwnd == g_ide.hwndEditor) {
            AppendMenuA(hPop, MF_SEPARATOR, 0, NULL);
            AppendMenuA(hPop, MF_STRING, 17, "&Recolor Syntax");
            AppendMenuA(hPop, MF_STRING, 18, "Toggle &Breakpoint\tF9");
        }

        UINT cmd = TrackPopupMenu(hPop, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
            sx, sy, 0, g_ide.hwndMain ? g_ide.hwndMain : hwnd, NULL);
        DestroyMenu(hPop);

        if (cmd == 10) SendMessageA(hwnd, EM_UNDO, 0, 0);
        else if (cmd == 11) SendMessageA(hwnd, EM_REDO, 0, 0);
        else if (cmd == 12) SendMessageA(hwnd, WM_CUT, 0, 0);
        else if (cmd == 13) SendMessageA(hwnd, WM_COPY, 0, 0);
        else if (cmd == 14) SendMessageA(hwnd, WM_PASTE, 0, 0);
        else if (cmd == 15) SendMessageA(hwnd, WM_CLEAR, 0, 0);
        else if (cmd == 16) SelectControlAllText(hwnd, is_richedit);
        else if (cmd == 17) IDE_RecolorEditor();
        else if (cmd == 18 && g_ide.hwndMain) SendMessageA(g_ide.hwndMain, WM_COMMAND, IDM_DEBUG_TOGGLE_BP, 0);
        return 0;
    }

    return CallWindowProcA(orig, hwnd, msg, wParam, lParam);
}

void IDE_SubclassTextContextMenu(HWND hwnd, bool is_output_pane) {
    if (!hwnd || FindTextSubclassIndex(hwnd) >= 0) return;
    if (g_text_subclass_count >= IDE_MAX_TEXT_SUBCLASSES) return;
    WNDPROC orig = (WNDPROC)SetWindowLongPtrA(hwnd, GWLP_WNDPROC, (LONG_PTR)TextContextSubclassProc);
    if (orig) {
        g_text_subclasses[g_text_subclass_count].hwnd = hwnd;
        g_text_subclasses[g_text_subclass_count].orig_proc = orig;
        g_text_subclasses[g_text_subclass_count].is_output_pane = is_output_pane;
        g_text_subclass_count++;
    }
}