// --- START OF FILE ide_main.c ---

// ide_main.c — Native Win32 Desktop C IDE Window, Panes, Menus, Project Explorer & Theme
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "ide.h"
#include "resource.h"
#include <commdlg.h>
#include <shlwapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "dbghelp.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

IDEAppState g_ide;
static HMODULE g_hRichEditDll = NULL;

void IDE_InitTheme(bool dark) {
    if (g_ide.hBrushBg) DeleteObject(g_ide.hBrushBg);
    if (g_ide.hBrushPanel) DeleteObject(g_ide.hBrushPanel);
    if (g_ide.hBrushEditor) DeleteObject(g_ide.hBrushEditor);

    g_ide.theme.dark_mode = dark;
    if (dark) {
        g_ide.theme.bg_window = RGB(11, 16, 27);
        g_ide.theme.bg_panel = RGB(17, 24, 39);
        g_ide.theme.bg_editor = RGB(10, 15, 26);
        g_ide.theme.border = RGB(30, 41, 59);
        g_ide.theme.text_primary = RGB(226, 232, 240);
        g_ide.theme.text_muted = RGB(148, 163, 184);
        g_ide.theme.accent = RGB(59, 130, 246);
        g_ide.theme.syntax_kw = RGB(96, 165, 250);
        g_ide.theme.syntax_type = RGB(52, 211, 153);
        g_ide.theme.syntax_str = RGB(251, 191, 36);
        g_ide.theme.syntax_num = RGB(192, 132, 252);
        g_ide.theme.syntax_cmt = RGB(100, 116, 139);
        g_ide.theme.syntax_reg = RGB(56, 189, 248);
    }
    else {
        g_ide.theme.bg_window = RGB(241, 245, 249);
        g_ide.theme.bg_panel = RGB(255, 255, 255);
        g_ide.theme.bg_editor = RGB(255, 255, 255);
        g_ide.theme.border = RGB(203, 213, 225);
        g_ide.theme.text_primary = RGB(15, 23, 42);
        g_ide.theme.text_muted = RGB(100, 116, 139);
        g_ide.theme.accent = RGB(37, 99, 235);
        g_ide.theme.syntax_kw = RGB(37, 99, 235);
        g_ide.theme.syntax_type = RGB(5, 150, 105);
        g_ide.theme.syntax_str = RGB(180, 83, 9);
        g_ide.theme.syntax_num = RGB(124, 58, 237);
        g_ide.theme.syntax_cmt = RGB(100, 116, 139);
        g_ide.theme.syntax_reg = RGB(2, 132, 199);
    }

    g_ide.hBrushBg = CreateSolidBrush(g_ide.theme.bg_window);
    g_ide.hBrushPanel = CreateSolidBrush(g_ide.theme.bg_panel);
    g_ide.hBrushEditor = CreateSolidBrush(g_ide.theme.bg_editor);
}

void IDE_ApplyThemeToControls(void) {
    if (g_ide.hwndEditor) {
        SendMessageA(g_ide.hwndEditor, EM_SETBKGNDCOLOR, 0, (LPARAM)g_ide.theme.bg_editor);
        IDE_RecolorEditor();
    }
    if (g_ide.hwndTree) {
        TreeView_SetBkColor(g_ide.hwndTree, g_ide.theme.bg_panel);
        TreeView_SetTextColor(g_ide.hwndTree, g_ide.theme.text_primary);
    }
    HWND lists[] = { g_ide.hwndListRegs, g_ide.hwndListStack, g_ide.hwndListLocals };
    for (int i = 0; i < 3; i++) {
        if (lists[i]) {
            ListView_SetBkColor(lists[i], g_ide.theme.bg_editor);
            ListView_SetTextBkColor(lists[i], g_ide.theme.bg_editor);
            ListView_SetTextColor(lists[i], g_ide.theme.text_primary);
        }
    }
    if (g_ide.hwndTabEditor) {
        InvalidateRect(g_ide.hwndTabEditor, NULL, TRUE);
    }
    if (g_ide.hwndGutter) {
        InvalidateRect(g_ide.hwndGutter, NULL, TRUE);
    }
    InvalidateRect(g_ide.hwndMain, NULL, TRUE);
}

void IDE_AppendLogText(HWND hwndEdit, const char* text) {
    if (!hwndEdit || !text) return;
    int len = GetWindowTextLengthA(hwndEdit);
    SendMessageA(hwndEdit, EM_SETSEL, (WPARAM)len, (LPARAM)len);
    SendMessageA(hwndEdit, EM_REPLACESEL, FALSE, (LPARAM)text);
    SendMessageA(hwndEdit, EM_SCROLLCARET, 0, 0);
}

void IDE_SetEditTextPreserve(HWND hwndEdit, const char* text) {
    if (!hwndEdit) return;
    SetWindowTextA(hwndEdit, text ? text : "");
}

void IDE_RefreshProjectTree(void) {
    if (!g_ide.hwndTree) return;
    TreeView_DeleteAllItems(g_ide.hwndTree);

    TVINSERTSTRUCTA root_ins;
    memset(&root_ins, 0, sizeof(root_ins));
    root_ins.hParent = TVI_ROOT;
    root_ins.hInsertAfter = TVI_LAST;
    root_ins.item.mask = TVIF_TEXT;
    root_ins.item.pszText = "Workspace Files";
    HTREEITEM hRoot = TreeView_InsertItem(g_ide.hwndTree, &root_ins);

    char pattern[MAX_PATH];
    snprintf(pattern, sizeof(pattern), "%s\\*.*", g_ide.workspace_dir);
    WIN32_FIND_DATAA fd;
    HANDLE hFind = FindFirstFileA(pattern, &fd);
    if (hFind != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            TVINSERTSTRUCTA item;
            memset(&item, 0, sizeof(item));
            item.hParent = hRoot;
            item.hInsertAfter = TVI_LAST;
            item.item.mask = TVIF_TEXT;
            item.item.pszText = fd.cFileName;
            TreeView_InsertItem(g_ide.hwndTree, &item);
        } while (FindNextFileA(hFind, &fd));
        FindClose(hFind);
    }
    TreeView_Expand(g_ide.hwndTree, hRoot, TVE_EXPAND);
}

static HTREEITEM GetTreeHitItem(HWND hwndTree, UINT* out_flags) {
    DWORD pos = GetMessagePos();
    POINT pt = { (int)(short)LOWORD(pos), (int)(short)HIWORD(pos) };
    ScreenToClient(hwndTree, &pt);
    TVHITTESTINFO ht;
    memset(&ht, 0, sizeof(ht));
    ht.pt = pt;
    HTREEITEM hItem = TreeView_HitTest(hwndTree, &ht);
    if (out_flags) *out_flags = ht.flags;
    return hItem;
}

static bool GetTreeItemPath(HWND hwndTree, HTREEITEM hItem, char* out_path, size_t out_sz) {
    if (!hItem || !out_path || out_sz == 0) return false;
    char fname[MAX_PATH] = { 0 };
    TVITEMA item;
    memset(&item, 0, sizeof(item));
    item.mask = TVIF_TEXT;
    item.hItem = hItem;
    item.pszText = fname;
    item.cchTextMax = MAX_PATH;
    if (!TreeView_GetItem(hwndTree, &item) || strcmp(fname, "Workspace Files") == 0 || fname[0] == '\0') {
        return false;
    }
    snprintf(out_path, out_sz, "%s\\%s", g_ide.workspace_dir, fname);
    return true;
}

void IDE_UpdateStatusBar(void) {
    if (!g_ide.hwndStatus) return;
    char p0[96] = "Ready";
    char p1[64] = "C89 / x86";
    char p2[64] = "Ln 1, Col 1";
    char p3[96] = "Debugger Idle";

    if (g_ide.active_tab >= 0 && g_ide.active_tab < g_ide.tab_count) {
        IDEEditorTab* tab = &g_ide.tabs[g_ide.active_tab];
        snprintf(p0, sizeof(p0), "%s%s", tab->title, tab->dirty ? "*" : "");
        strcpy(p1, tab->lang == DOC_LANG_ASM ? "x86 Intel ASM" : tab->lang == DOC_LANG_HEADER ? "C Header" : "C89 Source");
    }

    if (g_ide.hwndEditor) {
        int line = 0;
        int col = 1;
        if (g_ide.editor_is_richedit) {
            CHARRANGE cr = { 0, 0 };
            SendMessageA(g_ide.hwndEditor, EM_EXGETSEL, 0, (LPARAM)&cr);
            line = (int)SendMessageA(g_ide.hwndEditor, EM_EXLINEFROMCHAR, 0, cr.cpMin);
            int line_start = (int)SendMessageA(g_ide.hwndEditor, EM_LINEINDEX, (WPARAM)line, 0);
            col = cr.cpMin - line_start + 1;
        }
        else {
            DWORD sel_start = 0;
            SendMessageA(g_ide.hwndEditor, EM_GETSEL, (WPARAM)&sel_start, 0);
            line = (int)SendMessageA(g_ide.hwndEditor, EM_LINEFROMCHAR, (WPARAM)sel_start, 0);
            int line_start = (int)SendMessageA(g_ide.hwndEditor, EM_LINEINDEX, (WPARAM)line, 0);
            col = (int)sel_start - line_start + 1;
        }
        snprintf(p2, sizeof(p2), "Ln %d, Col %d", line + 1, col);
    }

    EnterCriticalSection(&g_ide.dbg_lock);
    if (g_ide.dbg_snap.active) {
        snprintf(p3, sizeof(p3), "%s | EIP 0x%08llX",
            g_ide.dbg_snap.paused ? "Paused" : "Running",
            (unsigned long long)g_ide.dbg_snap.eip);
    }
    else if (g_ide.dbg_snap.exited) {
        snprintf(p3, sizeof(p3), "Exited (%lu)", g_ide.dbg_snap.exit_code);
    }
    LeaveCriticalSection(&g_ide.dbg_lock);

    SendMessageA(g_ide.hwndStatus, SB_SETTEXTA, 0, (LPARAM)p0);
    SendMessageA(g_ide.hwndStatus, SB_SETTEXTA, 1, (LPARAM)p1);
    SendMessageA(g_ide.hwndStatus, SB_SETTEXTA, 2, (LPARAM)p2);
    SendMessageA(g_ide.hwndStatus, SB_SETTEXTA, 3, (LPARAM)p3);
}

void IDE_Relayout(void) {
    if (!g_ide.hwndMain) return;
    RECT rc;
    GetClientRect(g_ide.hwndMain, &rc);

    SendMessageA(g_ide.hwndToolbar, TB_AUTOSIZE, 0, 0);
    SendMessageA(g_ide.hwndStatus, WM_SIZE, 0, 0);

    RECT tb_rc = { 0 }, sb_rc = { 0 };
    GetWindowRect(g_ide.hwndToolbar, &tb_rc);
    GetWindowRect(g_ide.hwndStatus, &sb_rc);
    int top_y = tb_rc.bottom - tb_rc.top;
    int bot_h = sb_rc.bottom - sb_rc.top;
    int W = rc.right - rc.left;
    int H = (rc.bottom - rc.top) - top_y - bot_h;
    if (H < 200) H = 200;

    int lw = g_ide.left_pane_w;
    int rw = g_ide.right_pane_w;
    int cw = W - lw - rw;
    if (cw < 320) cw = 320;
    int bh = g_ide.bottom_pane_h;
    if (bh > H - 160) bh = H / 3;
    int eh = H - bh;

    int sb_parts[4] = { lw + 180, lw + 320, lw + 460, -1 };
    SendMessageA(g_ide.hwndStatus, SB_SETPARTS, 4, (LPARAM)sb_parts);

    MoveWindow(g_ide.hwndTree, 4, top_y + 4, lw - 8, H - 8, TRUE);

    int cx = lw + 2;
    int tab_h = 26;
    MoveWindow(g_ide.hwndTabEditor, cx, top_y + 4, cw - 4, tab_h, TRUE);
    MoveWindow(g_ide.hwndGutter, cx, top_y + 4 + tab_h, g_ide.gutter_w, eh - tab_h - 6, TRUE);
    MoveWindow(g_ide.hwndEditor, cx + g_ide.gutter_w, top_y + 4 + tab_h, cw - 4 - g_ide.gutter_w, eh - tab_h - 6, TRUE);

    int by = top_y + eh;
    MoveWindow(g_ide.hwndTabBottom, cx, by, cw - 4, tab_h, TRUE);
    int bbody_y = by + tab_h;
    int bbody_h = bh - tab_h - 4;
    MoveWindow(g_ide.hwndBuildLog, cx, bbody_y, cw - 4, bbody_h, TRUE);
    MoveWindow(g_ide.hwndAsmCoffView, cx, bbody_y, cw - 4, bbody_h, TRUE);
    MoveWindow(g_ide.hwndDbgrLog, cx, bbody_y, cw - 4, bbody_h - 28, TRUE);
    MoveWindow(g_ide.hwndDbgrCmd, cx, bbody_y + bbody_h - 24, cw - 78, 22, TRUE);
    MoveWindow(g_ide.hwndDbgrRunBtn, cx + cw - 74, bbody_y + bbody_h - 24, 70, 22, TRUE);
    MoveWindow(g_ide.hwndProgramOut, cx, bbody_y, cw - 4, bbody_h, TRUE);

    int rx = lw + cw + 2;
    MoveWindow(g_ide.hwndTabRight, rx, top_y + 4, rw - 6, tab_h, TRUE);
    int rbody_y = top_y + 4 + tab_h;
    int rbody_h = H - tab_h - 8;
    MoveWindow(g_ide.hwndListRegs, rx, rbody_y, rw - 6, rbody_h, TRUE);
    MoveWindow(g_ide.hwndListStack, rx, rbody_y, rw - 6, rbody_h, TRUE);
    MoveWindow(g_ide.hwndListLocals, rx, rbody_y, rw - 6, rbody_h, TRUE);
    MoveWindow(g_ide.hwndMemAddr, rx, rbody_y, rw - 76, 22, TRUE);
    MoveWindow(g_ide.hwndMemReadBtn, rx + rw - 72, rbody_y, 66, 22, TRUE);
    MoveWindow(g_ide.hwndMemHex, rx, rbody_y + 26, rw - 6, rbody_h - 26, TRUE);

    if (g_ide.hwndGutter) InvalidateRect(g_ide.hwndGutter, NULL, FALSE);
}

static void AddLvColumns(HWND lv, const char* c0, int w0, const char* c1, int w1, const char* c2, int w2) {
    ListView_SetExtendedListViewStyle(lv, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES);
    LVCOLUMNA col;
    memset(&col, 0, sizeof(col));
    col.mask = LVCF_TEXT | LVCF_WIDTH;
    col.pszText = (LPSTR)c0; col.cx = w0; ListView_InsertColumn(lv, 0, &col);
    col.pszText = (LPSTR)c1; col.cx = w1; ListView_InsertColumn(lv, 1, &col);
    col.pszText = (LPSTR)c2; col.cx = w2; ListView_InsertColumn(lv, 2, &col);
}

static void CreateIdeChildControls(HWND hwnd) {
    HINSTANCE hi = g_ide.hInst;
    g_ide.hFontUI = CreateFontA(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, "Segoe UI");
    g_ide.hFontMono = CreateFontA(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FIXED_PITCH, "Consolas");

    g_ide.hwndToolbar = CreateWindowExA(0, TOOLBARCLASSNAMEA, NULL,
        WS_CHILD | WS_VISIBLE | TBSTYLE_FLAT | TBSTYLE_TOOLTIPS | TBSTYLE_LIST, 0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR)IDC_TOOLBAR, hi, NULL);
    SendMessageA(g_ide.hwndToolbar, TB_BUTTONSTRUCTSIZE, (WPARAM)sizeof(TBBUTTON), 0);
    SendMessageA(g_ide.hwndToolbar, TB_SETMAXTEXTROWS, 1, 0);

    TBBUTTON btns[] = {
        { I_IMAGENONE, IDM_FILE_NEW_C,        TBSTATE_ENABLED, BTNS_AUTOSIZE,{ 0 }, 0, (INT_PTR)"New C89" },
        { I_IMAGENONE, IDM_FILE_NEW_ASM,      TBSTATE_ENABLED, BTNS_AUTOSIZE,{ 0 }, 0, (INT_PTR)"New ASM" },
        { I_IMAGENONE, IDM_FILE_SAVE,         TBSTATE_ENABLED, BTNS_AUTOSIZE,{ 0 }, 0, (INT_PTR)"Save" },
        { 0,           0,                     TBSTATE_ENABLED, BTNS_SEP,{ 0 }, 0, 0 },
        { I_IMAGENONE, IDM_BUILD_COMPILE_ASM, TBSTATE_ENABLED, BTNS_AUTOSIZE,{ 0 }, 0, (INT_PTR)"Emit ASM" },
        { I_IMAGENONE, IDM_BUILD_COMPILE_OBJ, TBSTATE_ENABLED, BTNS_AUTOSIZE,{ 0 }, 0, (INT_PTR)"Emit .obj" },
        { I_IMAGENONE, IDM_BUILD_LINK_EXE,    TBSTATE_ENABLED, BTNS_AUTOSIZE,{ 0 }, 0, (INT_PTR)"Build .exe" },
        { I_IMAGENONE, IDM_BUILD_RUN_EXE,     TBSTATE_ENABLED, BTNS_AUTOSIZE,{ 0 }, 0, (INT_PTR)"Run (Ctrl+F5)" },
        { I_IMAGENONE, IDM_BUILD_ASSEMBLE_OBJ,TBSTATE_ENABLED, BTNS_AUTOSIZE,{ 0 }, 0, (INT_PTR)"Asm .obj" },
        { I_IMAGENONE, IDM_BUILD_INCLUDE_PATHS,TBSTATE_ENABLED, BTNS_AUTOSIZE,{ 0 }, 0, (INT_PTR)"Paths (-I)" },
        { 0,           0,                     TBSTATE_ENABLED, BTNS_SEP,{ 0 }, 0, 0 },
        { I_IMAGENONE, IDM_DEBUG_START_STOP,  TBSTATE_ENABLED, BTNS_AUTOSIZE,{ 0 }, 0, (INT_PTR)"Debug (F5)" },
        { I_IMAGENONE, IDM_DEBUG_CONTINUE,    TBSTATE_ENABLED, BTNS_AUTOSIZE,{ 0 }, 0, (INT_PTR)"Continue" },
        { I_IMAGENONE, IDM_DEBUG_STEP_INTO,   TBSTATE_ENABLED, BTNS_AUTOSIZE,{ 0 }, 0, (INT_PTR)"Step In (F11)" },
        { I_IMAGENONE, IDM_DEBUG_STEP_OVER,   TBSTATE_ENABLED, BTNS_AUTOSIZE,{ 0 }, 0, (INT_PTR)"Step Over (F10)" },
        { I_IMAGENONE, IDM_DEBUG_STEP_OUT,    TBSTATE_ENABLED, BTNS_AUTOSIZE,{ 0 }, 0, (INT_PTR)"Step Out" }
    };
    SendMessageA(g_ide.hwndToolbar, TB_ADDBUTTONSA, (WPARAM)(sizeof(btns) / sizeof(btns[0])), (LPARAM)btns);
    SendMessageA(g_ide.hwndToolbar, TB_AUTOSIZE, 0, 0);

    g_ide.hwndStatus = CreateWindowExA(0, STATUSCLASSNAMEA, NULL,
        WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP, 0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR)IDC_STATUSBAR, hi, NULL);

    g_ide.hwndTree = CreateWindowExA(WS_EX_CLIENTEDGE, WC_TREEVIEWA, "",
        WS_CHILD | WS_VISIBLE | TVS_HASLINES | TVS_LINESATROOT | TVS_HASBUTTONS | TVS_SHOWSELALWAYS,
        0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR)IDC_TREE_PROJECT, hi, NULL);

    g_ide.hwndTabEditor = CreateWindowExA(0, WC_TABCONTROLA, "",
        WS_CHILD | WS_VISIBLE | TCS_TABS | TCS_OWNERDRAWFIXED, 0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR)IDC_TAB_EDITOR, hi, NULL);
    TabCtrl_SetPadding(g_ide.hwndTabEditor, 18, 4);
    TabCtrl_SetMinTabWidth(g_ide.hwndTabEditor, 92);
    IDE_SubclassEditorTabControl();

    g_ide.hwndGutter = CreateWindowExA(0, "ToolchainGutterClass", "",
        WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR)IDC_GUTTER_EDITOR, hi, NULL);

    DWORD ed_style = WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_AUTOHSCROLL | ES_NOHIDESEL | ES_WANTRETURN;
    g_ide.hwndEditor = CreateWindowExW(WS_EX_CLIENTEDGE, L"RICHEDIT50W", L"", ed_style,
        0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR)IDC_RICHEDIT_CODE, hi, NULL);
    if (g_ide.hwndEditor) {
        g_ide.editor_is_richedit = true;
    }
    else {
        if (!g_hRichEditDll) g_hRichEditDll = LoadLibraryA("Riched20.dll");
        g_ide.hwndEditor = CreateWindowExA(WS_EX_CLIENTEDGE, "RichEdit20A", "", ed_style,
            0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR)IDC_RICHEDIT_CODE, hi, NULL);
        if (g_ide.hwndEditor) {
            g_ide.editor_is_richedit = true;
        }
        else {
            g_ide.hwndEditor = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", "", ed_style,
                0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR)IDC_RICHEDIT_CODE, hi, NULL);
            g_ide.editor_is_richedit = false;
        }
    }
    if (g_ide.hwndEditor && g_ide.editor_is_richedit) {
        SendMessageA(g_ide.hwndEditor, EM_SETEVENTMASK, 0, ENM_CHANGE | ENM_SELCHANGE | ENM_SCROLL);
        SendMessageA(g_ide.hwndEditor, EM_SETTEXTMODE, TM_RICHTEXT | TM_MULTILEVELUNDO, 0);
    }

    g_ide.hwndTabBottom = CreateWindowExA(0, WC_TABCONTROLA, "",
        WS_CHILD | WS_VISIBLE | TCS_TABS, 0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR)IDC_TAB_BOTTOM, hi, NULL);
    TCITEMA bt; memset(&bt, 0, sizeof(bt)); bt.mask = TCIF_TEXT;
    bt.pszText = "Build Output";      TabCtrl_InsertItem(g_ide.hwndTabBottom, 0, &bt);
    bt.pszText = "COFF / MASM View";  TabCtrl_InsertItem(g_ide.hwndTabBottom, 1, &bt);
    bt.pszText = "Debugger Console";  TabCtrl_InsertItem(g_ide.hwndTabBottom, 2, &bt);
    bt.pszText = "Program Output";    TabCtrl_InsertItem(g_ide.hwndTabBottom, 3, &bt);

    g_ide.hwndBuildLog = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", "",
        WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
        0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR)IDC_EDIT_BUILD_LOG, hi, NULL);
    g_ide.hwndAsmCoffView = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", "",
        WS_CHILD | WS_VSCROLL | WS_HSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
        0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR)IDC_EDIT_ASM_COFF, hi, NULL);
    g_ide.hwndDbgrLog = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", "",
        WS_CHILD | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
        0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR)IDC_EDIT_DBGR_LOG, hi, NULL);
    g_ide.hwndDbgrCmd = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", "",
        WS_CHILD | ES_AUTOHSCROLL, 0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR)IDC_EDIT_DBGR_CMD, hi, NULL);
    g_ide.hwndDbgrRunBtn = CreateWindowExA(0, "BUTTON", "Run",
        WS_CHILD | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR)IDC_BTN_DBGR_RUN, hi, NULL);
    g_ide.hwndProgramOut = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", "",
        WS_CHILD | WS_VSCROLL | WS_HSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
        0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR)IDC_EDIT_PROGRAM_OUT, hi, NULL);

    g_ide.hwndTabRight = CreateWindowExA(0, WC_TABCONTROLA, "",
        WS_CHILD | WS_VISIBLE | TCS_TABS, 0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR)IDC_TAB_RIGHT, hi, NULL);
    bt.pszText = "Registers";   TabCtrl_InsertItem(g_ide.hwndTabRight, 0, &bt);
    bt.pszText = "Call Stack";  TabCtrl_InsertItem(g_ide.hwndTabRight, 1, &bt);
    bt.pszText = "Locals";      TabCtrl_InsertItem(g_ide.hwndTabRight, 2, &bt);
    bt.pszText = "Memory";      TabCtrl_InsertItem(g_ide.hwndTabRight, 3, &bt);

    g_ide.hwndListRegs = CreateWindowExA(WS_EX_CLIENTEDGE, WC_LISTVIEWA, "",
        WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL, 0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR)IDC_LIST_REGISTERS, hi, NULL);
    AddLvColumns(g_ide.hwndListRegs, "Reg", 70, "Value", 110, "Notes", 90);

    g_ide.hwndListStack = CreateWindowExA(WS_EX_CLIENTEDGE, WC_LISTVIEWA, "",
        WS_CHILD | LVS_REPORT | LVS_SINGLESEL, 0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR)IDC_LIST_CALLSTACK, hi, NULL);
    AddLvColumns(g_ide.hwndListStack, "#", 36, "Function", 125, "Address", 125);

    g_ide.hwndListLocals = CreateWindowExA(WS_EX_CLIENTEDGE, WC_LISTVIEWA, "",
        WS_CHILD | LVS_REPORT | LVS_SINGLESEL, 0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR)IDC_LIST_LOCALS, hi, NULL);
    AddLvColumns(g_ide.hwndListLocals, "Symbol", 90, "Type", 65, "Value", 125);

    g_ide.hwndMemAddr = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", "0x00000000",
        WS_CHILD | ES_AUTOHSCROLL, 0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR)IDC_EDIT_MEM_ADDR, hi, NULL);
    g_ide.hwndMemReadBtn = CreateWindowExA(0, "BUTTON", "Dump",
        WS_CHILD | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR)IDC_BTN_MEM_READ, hi, NULL);
    g_ide.hwndMemHex = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", "",
        WS_CHILD | WS_VSCROLL | WS_HSCROLL | ES_MULTILINE | ES_READONLY,
        0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR)IDC_EDIT_MEM_HEX, hi, NULL);

    HWND ui_ctrls[] = { g_ide.hwndTree, g_ide.hwndTabEditor, g_ide.hwndTabBottom, g_ide.hwndTabRight, g_ide.hwndDbgrRunBtn, g_ide.hwndMemReadBtn };
    for (int i = 0; i < 6; i++) SendMessageA(ui_ctrls[i], WM_SETFONT, (WPARAM)g_ide.hFontUI, TRUE);

    HWND mono_ctrls[] = { g_ide.hwndEditor, g_ide.hwndBuildLog, g_ide.hwndAsmCoffView, g_ide.hwndDbgrLog, g_ide.hwndDbgrCmd, g_ide.hwndProgramOut, g_ide.hwndListRegs, g_ide.hwndListStack, g_ide.hwndListLocals, g_ide.hwndMemAddr, g_ide.hwndMemHex };
    for (int i = 0; i < (int)(sizeof(mono_ctrls) / sizeof(mono_ctrls[0])); i++) SendMessageA(mono_ctrls[i], WM_SETFONT, (WPARAM)g_ide.hFontMono, TRUE);

    IDE_SubclassTextContextMenu(g_ide.hwndEditor, false);
    IDE_SubclassTextContextMenu(g_ide.hwndDbgrCmd, false);
    IDE_SubclassTextContextMenu(g_ide.hwndMemAddr, false);
    IDE_SubclassTextContextMenu(g_ide.hwndBuildLog, true);
    IDE_SubclassTextContextMenu(g_ide.hwndAsmCoffView, true);
    IDE_SubclassTextContextMenu(g_ide.hwndDbgrLog, true);
    IDE_SubclassTextContextMenu(g_ide.hwndProgramOut, true);
    IDE_SubclassTextContextMenu(g_ide.hwndMemHex, true);
}

static HWND GetActiveEditTarget(void) {
    HWND hFocus = GetFocus();
    if (hFocus == g_ide.hwndEditor ||
        hFocus == g_ide.hwndBuildLog ||
        hFocus == g_ide.hwndAsmCoffView ||
        hFocus == g_ide.hwndDbgrLog ||
        hFocus == g_ide.hwndDbgrCmd ||
        hFocus == g_ide.hwndProgramOut ||
        hFocus == g_ide.hwndMemAddr ||
        hFocus == g_ide.hwndMemHex) {
        return hFocus;
    }
    return g_ide.hwndEditor;
}

static LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE:
        g_ide.hwndMain = hwnd;
        IDE_InitTheme(true);
        CreateIdeChildControls(hwnd);
        IDE_ApplyThemeToControls();
        IDE_NewSampleDocument(DOC_LANG_C89);
        IDE_RefreshDebuggerPanels();
        IDE_Relayout();
        IDE_AppendLogText(g_ide.hwndBuildLog, "[*] C89 Toolchain Desktop IDE ready. Use Ctrl+B to compile & link, Ctrl+F5 to run, F5 to debug.\r\n");
        return 0;

    case WM_SIZE:
        IDE_Relayout();
        return 0;

    case WM_ERASEBKGND: {
        if (g_ide.hBrushBg) {
            RECT rc;
            GetClientRect(hwnd, &rc);
            FillRect((HDC)wParam, &rc, g_ide.hBrushBg);
            return 1;
        }
        break;
    }

    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC: {
        HDC hdc = (HDC)wParam;
        SetTextColor(hdc, g_ide.theme.text_primary);
        SetBkColor(hdc, g_ide.theme.bg_editor);
        return (LRESULT)g_ide.hBrushEditor;
    }

    case WM_DRAWITEM: {
        DRAWITEMSTRUCT* dis = (DRAWITEMSTRUCT*)lParam;
        if (dis && dis->CtlID == IDC_TAB_EDITOR) {
            IDE_DrawEditorTabItem(dis);
            return TRUE;
        }
        break;
    }

    case WM_INITMENUPOPUP: {
        HMENU hMenu = (HMENU)wParam;
        bool has_tab = (g_ide.active_tab >= 0 && g_ide.active_tab < g_ide.tab_count);
        bool multi_tabs = (g_ide.tab_count > 1);
        EnableMenuItem(hMenu, IDM_FILE_SAVE, MF_BYCOMMAND | (has_tab ? MF_ENABLED : MF_GRAYED));
        EnableMenuItem(hMenu, IDM_FILE_SAVEAS, MF_BYCOMMAND | (has_tab ? MF_ENABLED : MF_GRAYED));
        EnableMenuItem(hMenu, IDM_FILE_CLOSE, MF_BYCOMMAND | (has_tab ? MF_ENABLED : MF_GRAYED));
        EnableMenuItem(hMenu, IDM_FILE_CLOSE_OTHER, MF_BYCOMMAND | (multi_tabs ? MF_ENABLED : MF_GRAYED));
        EnableMenuItem(hMenu, IDM_FILE_CLOSE_ALL, MF_BYCOMMAND | (g_ide.tab_count > 0 ? MF_ENABLED : MF_GRAYED));

        HWND hEdit = GetActiveEditTarget();
        bool is_re = (hEdit == g_ide.hwndEditor && g_ide.editor_is_richedit);
        bool is_ro = !hEdit || ((GetWindowLongPtrA(hEdit, GWL_STYLE) & ES_READONLY) != 0);
        bool has_text = hEdit && (GetWindowTextLengthA(hEdit) > 0);
        bool has_sel = false;
        if (hEdit) {
            if (is_re) {
                CHARRANGE cr = { 0, 0 };
                SendMessageA(hEdit, EM_EXGETSEL, 0, (LPARAM)&cr);
                has_sel = (cr.cpMax > cr.cpMin);
            }
            else {
                DWORD s = 0, e = 0;
                SendMessageA(hEdit, EM_GETSEL, (WPARAM)&s, (LPARAM)&e);
                has_sel = (e > s);
            }
        }
        bool can_undo = !is_ro && hEdit && (SendMessageA(hEdit, EM_CANUNDO, 0, 0) != 0);
        bool can_redo = !is_ro && is_re && hEdit && (SendMessageA(hEdit, EM_CANREDO, 0, 0) != 0);
        bool can_paste = !is_ro && (IsClipboardFormatAvailable(CF_TEXT) || IsClipboardFormatAvailable(CF_UNICODETEXT));

        EnableMenuItem(hMenu, IDM_EDIT_UNDO, MF_BYCOMMAND | (can_undo ? MF_ENABLED : MF_GRAYED));
        EnableMenuItem(hMenu, IDM_EDIT_REDO, MF_BYCOMMAND | (can_redo ? MF_ENABLED : MF_GRAYED));
        EnableMenuItem(hMenu, IDM_EDIT_CUT, MF_BYCOMMAND | ((!is_ro && has_sel) ? MF_ENABLED : MF_GRAYED));
        EnableMenuItem(hMenu, IDM_EDIT_COPY, MF_BYCOMMAND | (has_sel ? MF_ENABLED : MF_GRAYED));
        EnableMenuItem(hMenu, IDM_EDIT_PASTE, MF_BYCOMMAND | (can_paste ? MF_ENABLED : MF_GRAYED));
        EnableMenuItem(hMenu, IDM_EDIT_DELETE, MF_BYCOMMAND | ((!is_ro && has_sel) ? MF_ENABLED : MF_GRAYED));
        EnableMenuItem(hMenu, IDM_EDIT_SELECT_ALL, MF_BYCOMMAND | (has_text ? MF_ENABLED : MF_GRAYED));
        EnableMenuItem(hMenu, IDM_EDIT_RECOLOR, MF_BYCOMMAND | (has_tab ? MF_ENABLED : MF_GRAYED));
        break;
    }

    case WM_APP_BUILD_LOG: {
        char* text = (char*)lParam;
        IDE_AppendLogText(g_ide.hwndBuildLog, text);
        free(text);
        return 0;
    }

    case WM_APP_BUILD_DONE: {
        DWORD exit_code = (DWORD)wParam;
        IDEBuildJob* args = (IDEBuildJob*)lParam;
        bool auto_run = false;
        char run_exe[MAX_PATH] = { 0 };
        if (exit_code == 0 && args) {
            if (args->op == BUILD_OP_C89_EXE) {
                strncpy(g_ide.last_exe_path, args->output_path, MAX_PATH - 1);
                if (args->auto_run_after) {
                    auto_run = true;
                    strncpy(run_exe, args->output_path, MAX_PATH - 1);
                }
            }
            else if (args->op == BUILD_OP_C89_OBJ || args->op == BUILD_OP_X86_OBJ) {
                strncpy(g_ide.last_obj_path, args->output_path, MAX_PATH - 1);
                IDE_InspectCoffFile(args->output_path);
            }
            else if (args->op == BUILD_OP_C89_ASM) {
                FILE* f = fopen(args->output_path, "rb");
                if (f) {
                    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
                    if (sz > 0 && sz < 262144) {
                        char* buf = (char*)malloc((size_t)sz + 1);
                        if (buf) { size_t r = fread(buf, 1, (size_t)sz, f); buf[r] = '\0'; IDE_SetEditTextPreserve(g_ide.hwndAsmCoffView, buf); free(buf); }
                    }
                    fclose(f);
                }
            }
            IDE_RefreshProjectTree();
        }
        free(args);
        if (auto_run && run_exe[0]) {
            IDE_LaunchProgramOutput(run_exe);
        }
        return 0;
    }

    case WM_APP_RUN_LOG: {
        char* text = (char*)lParam;
        IDE_AppendLogText(g_ide.hwndProgramOut, text);
        free(text);
        return 0;
    }

    case WM_APP_RUN_DONE: {
        DWORD exit_code = (DWORD)wParam;
        DWORD elapsed_ms = (DWORD)lParam;
        char footer[192];
        snprintf(footer, sizeof(footer),
            "\r\n----------------------------------------\r\n"
            "[%s] Program exited with code %lu (%lu ms)\r\n",
            exit_code == 0 ? "+" : "-", exit_code, elapsed_ms);
        IDE_AppendLogText(g_ide.hwndProgramOut, footer);
        IDE_RefreshProjectTree();
        return 0;
    }

    case WM_APP_DEBUG_LOG: {
        char* text = (char*)lParam;
        IDE_AppendLogText(g_ide.hwndDbgrLog, text);
        free(text);
        return 0;
    }

    case WM_APP_MEM_LOG: {
        char* text = (char*)lParam;
        IDE_AppendLogText(g_ide.hwndMemHex, text);
        free(text);
        return 0;
    }

    case WM_APP_DEBUG_STATE:
        IDE_RefreshDebuggerPanels();
        return 0;

    case WM_APP_DEBUG_EXITED:
        EnterCriticalSection(&g_ide.dbg_lock);
        g_ide.dbg_snap.active = false;
        g_ide.dbg_snap.paused = false;
        g_ide.dbg_snap.exited = true;
        g_ide.dbg_snap.exit_code = (DWORD)wParam;
        LeaveCriticalSection(&g_ide.dbg_lock);
        IDE_RefreshDebuggerPanels();
        return 0;

    case WM_NOTIFY: {
        NMHDR* nm = (NMHDR*)lParam;
        if (nm->idFrom == IDC_TOOLBAR && nm->code == NM_CUSTOMDRAW) {
            LPNMTBCUSTOMDRAW tbcd = (LPNMTBCUSTOMDRAW)lParam;
            if (tbcd->nmcd.dwDrawStage == CDDS_PREPAINT) {
                FillRect(tbcd->nmcd.hdc, &tbcd->nmcd.rc, g_ide.hBrushPanel ? g_ide.hBrushPanel : g_ide.hBrushBg);
                return CDRF_NOTIFYITEMDRAW;
            }
            if (tbcd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
                tbcd->clrText = g_ide.theme.text_primary;
                tbcd->clrTextHighlight = g_ide.theme.text_primary;
                tbcd->clrBtnFace = g_ide.theme.bg_panel;
                tbcd->clrHighlightHotTrack = g_ide.theme.border;
                tbcd->clrBtnHighlight = g_ide.theme.border;
                tbcd->nStringBkMode = TRANSPARENT;
                return CDRF_DODEFAULT | TBCDRF_USECDCOLORS | TBCDRF_HILITEHOTTRACK;
            }
            return CDRF_DODEFAULT;
        }
        if (nm->idFrom == IDC_TAB_EDITOR && nm->code == TCN_SELCHANGE) {
            IDE_SwitchTab(TabCtrl_GetCurSel(g_ide.hwndTabEditor));
        }
        else if (nm->idFrom == IDC_TAB_BOTTOM && nm->code == TCN_SELCHANGE) {
            int sel = TabCtrl_GetCurSel(g_ide.hwndTabBottom);
            ShowWindow(g_ide.hwndBuildLog, sel == 0 ? SW_SHOW : SW_HIDE);
            ShowWindow(g_ide.hwndAsmCoffView, sel == 1 ? SW_SHOW : SW_HIDE);
            ShowWindow(g_ide.hwndDbgrLog, sel == 2 ? SW_SHOW : SW_HIDE);
            ShowWindow(g_ide.hwndDbgrCmd, sel == 2 ? SW_SHOW : SW_HIDE);
            ShowWindow(g_ide.hwndDbgrRunBtn, sel == 2 ? SW_SHOW : SW_HIDE);
            ShowWindow(g_ide.hwndProgramOut, sel == 3 ? SW_SHOW : SW_HIDE);
        }
        else if (nm->idFrom == IDC_TAB_RIGHT && nm->code == TCN_SELCHANGE) {
            int sel = TabCtrl_GetCurSel(g_ide.hwndTabRight);
            ShowWindow(g_ide.hwndListRegs, sel == 0 ? SW_SHOW : SW_HIDE);
            ShowWindow(g_ide.hwndListStack, sel == 1 ? SW_SHOW : SW_HIDE);
            ShowWindow(g_ide.hwndListLocals, sel == 2 ? SW_SHOW : SW_HIDE);
            ShowWindow(g_ide.hwndMemAddr, sel == 3 ? SW_SHOW : SW_HIDE);
            ShowWindow(g_ide.hwndMemReadBtn, sel == 3 ? SW_SHOW : SW_HIDE);
            ShowWindow(g_ide.hwndMemHex, sel == 3 ? SW_SHOW : SW_HIDE);
        }
        else if (nm->idFrom == IDC_RICHEDIT_CODE && nm->code == EN_SELCHANGE) {
            IDE_UpdateLineColumnStatus();
        }
        else if (nm->idFrom == IDC_TREE_PROJECT && (nm->code == NM_CLICK || nm->code == NM_DBLCLK)) {
            UINT flags = 0;
            HTREEITEM hHit = GetTreeHitItem(g_ide.hwndTree, &flags);
            if (hHit && (flags & (TVHT_ONITEMLABEL | TVHT_ONITEMICON))) {
                TreeView_SelectItem(g_ide.hwndTree, hHit);
                char full[MAX_PATH];
                if (GetTreeItemPath(g_ide.hwndTree, hHit, full, sizeof(full))) {
                    IDE_OpenDocumentFile(full);
                }
            }
        }
        else if (nm->idFrom == IDC_TREE_PROJECT && nm->code == NM_RETURN) {
            HTREEITEM hSel = TreeView_GetSelection(g_ide.hwndTree);
            char full[MAX_PATH];
            if (GetTreeItemPath(g_ide.hwndTree, hSel, full, sizeof(full))) {
                IDE_OpenDocumentFile(full);
            }
        }
        else if (nm->idFrom == IDC_TREE_PROJECT && nm->code == NM_RCLICK) {
            UINT flags = 0;
            HTREEITEM hHit = GetTreeHitItem(g_ide.hwndTree, &flags);
            if (hHit) TreeView_SelectItem(g_ide.hwndTree, hHit);
            char full[MAX_PATH] = { 0 };
            bool is_file = hHit && GetTreeItemPath(g_ide.hwndTree, hHit, full, sizeof(full));

            HMENU hPop = CreatePopupMenu();
            if (hPop) {
                if (is_file) {
                    AppendMenuA(hPop, MF_STRING, 1, "&Open");
                    AppendMenuA(hPop, MF_STRING, 2, "&Delete File");
                    AppendMenuA(hPop, MF_SEPARATOR, 0, NULL);
                }
                AppendMenuA(hPop, MF_STRING, 3, "New &C89 Source");
                AppendMenuA(hPop, MF_STRING, 4, "New x86 &Assembly");
                AppendMenuA(hPop, MF_SEPARATOR, 0, NULL);
                AppendMenuA(hPop, MF_STRING, 5, "&Refresh");

                DWORD pos = GetMessagePos();
                POINT pt = { (int)(short)LOWORD(pos), (int)(short)HIWORD(pos) };
                UINT cmd = TrackPopupMenu(hPop, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
                    pt.x, pt.y, 0, hwnd, NULL);
                DestroyMenu(hPop);

                if (cmd == 1 && is_file) {
                    IDE_OpenDocumentFile(full);
                }
                else if (cmd == 2 && is_file) {
                    char ask[MAX_PATH + 64];
                    snprintf(ask, sizeof(ask), "Delete %s from workspace?", full);
                    if (MessageBoxA(hwnd, ask, "Delete File", MB_YESNO | MB_ICONWARNING) == IDYES) {
                        for (int i = 0; i < g_ide.tab_count; i++) {
                            if (_stricmp(g_ide.tabs[i].path, full) == 0) {
                                g_ide.tabs[i].dirty = false;
                                IDE_CloseTab(i);
                                break;
                            }
                        }
                        DeleteFileA(full);
                        IDE_RefreshProjectTree();
                    }
                }
                else if (cmd == 3) {
                    IDE_NewSampleDocument(DOC_LANG_C89);
                }
                else if (cmd == 4) {
                    IDE_NewSampleDocument(DOC_LANG_ASM);
                }
                else if (cmd == 5) {
                    IDE_RefreshProjectTree();
                }
            }
            return 1;
        }
        return 0;
    }

    case WM_COMMAND: {
        WORD id = LOWORD(wParam);
        WORD code = HIWORD(wParam);

        if (id == IDC_RICHEDIT_CODE && code == EN_CHANGE && !g_ide.updating_editor) {
            if (g_ide.active_tab >= 0 && g_ide.active_tab < g_ide.tab_count) {
                if (!g_ide.tabs[g_ide.active_tab].dirty) {
                    g_ide.tabs[g_ide.active_tab].dirty = true;
                    IDE_UpdateTabLabel(g_ide.active_tab);
                }
            }
            IDE_UpdateLineColumnStatus();
            return 0;
        }
        if (id == IDC_RICHEDIT_CODE && code == EN_VSCROLL) {
            if (g_ide.hwndGutter) {
                InvalidateRect(g_ide.hwndGutter, NULL, FALSE);
                UpdateWindow(g_ide.hwndGutter);
            }
            return 0;
        }
        if (id == IDC_BTN_DBGR_RUN) {
            char cmd[256];
            GetWindowTextA(g_ide.hwndDbgrCmd, cmd, sizeof(cmd));
            if (cmd[0]) {
                IDE_AppendLogText(g_ide.hwndDbgrLog, "[dbgr]> ");
                IDE_AppendLogText(g_ide.hwndDbgrLog, cmd);
                IDE_AppendLogText(g_ide.hwndDbgrLog, "\r\n");
                IDE_DebuggerSendCommand(DBG_CMD_EVAL_CONSOLE, cmd);
                SetWindowTextA(g_ide.hwndDbgrCmd, "");
            }
            return 0;
        }
        if (id == IDC_BTN_MEM_READ) {
            char addr[64];
            GetWindowTextA(g_ide.hwndMemAddr, addr, sizeof(addr));
            IDE_SetEditTextPreserve(g_ide.hwndMemHex, "");
            IDE_DebuggerReadMemoryToHex(addr);
            return 0;
        }

        switch (id) {
        case IDM_FILE_NEW_C:   IDE_NewSampleDocument(DOC_LANG_C89); break;
        case IDM_FILE_NEW_ASM: IDE_NewSampleDocument(DOC_LANG_ASM); break;
        case IDM_FILE_OPEN: {
            OPENFILENAMEA ofn; char fbuf[MAX_PATH] = { 0 };
            memset(&ofn, 0, sizeof(ofn)); ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner = hwnd;
            ofn.lpstrFilter = "C89 & x86 Assembly (*.c;*.h;*.asm)\0*.c;*.h;*.asm\0All Files (*.*)\0*.*\0";
            ofn.lpstrFile = fbuf; ofn.nMaxFile = MAX_PATH;
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
            if (GetOpenFileNameA(&ofn)) IDE_OpenDocumentFile(fbuf);
            break;
        }
        case IDM_FILE_SAVE:        IDE_SaveActiveDocument(false); break;
        case IDM_FILE_SAVEAS:      IDE_SaveActiveDocument(true); break;
        case IDM_FILE_CLOSE:       IDE_CloseTab(g_ide.active_tab); break;
        case IDM_FILE_CLOSE_OTHER: IDE_CloseOtherTabs(g_ide.active_tab); break;
        case IDM_FILE_CLOSE_ALL:   IDE_CloseAllTabs(); break;
        case IDM_FILE_EXIT:        PostMessageA(hwnd, WM_CLOSE, 0, 0); break;

        case IDM_EDIT_UNDO: {
            HWND hEdit = GetActiveEditTarget();
            if (hEdit) SendMessageA(hEdit, EM_UNDO, 0, 0);
            break;
        }
        case IDM_EDIT_REDO: {
            HWND hEdit = GetActiveEditTarget();
            if (hEdit == g_ide.hwndEditor && g_ide.editor_is_richedit) SendMessageA(hEdit, EM_REDO, 0, 0);
            break;
        }
        case IDM_EDIT_CUT: {
            HWND hEdit = GetActiveEditTarget();
            if (hEdit) SendMessageA(hEdit, WM_CUT, 0, 0);
            break;
        }
        case IDM_EDIT_COPY: {
            HWND hEdit = GetActiveEditTarget();
            if (hEdit) SendMessageA(hEdit, WM_COPY, 0, 0);
            break;
        }
        case IDM_EDIT_PASTE: {
            HWND hEdit = GetActiveEditTarget();
            if (hEdit) SendMessageA(hEdit, WM_PASTE, 0, 0);
            break;
        }
        case IDM_EDIT_DELETE: {
            HWND hEdit = GetActiveEditTarget();
            if (hEdit) SendMessageA(hEdit, WM_CLEAR, 0, 0);
            break;
        }
        case IDM_EDIT_SELECT_ALL: {
            HWND hEdit = GetActiveEditTarget();
            if (hEdit) {
                if (hEdit == g_ide.hwndEditor && g_ide.editor_is_richedit) {
                    CHARRANGE cr = { 0, -1 };
                    SendMessageA(hEdit, EM_EXSETSEL, 0, (LPARAM)&cr);
                }
                else {
                    SendMessageA(hEdit, EM_SETSEL, 0, -1);
                }
            }
            break;
        }
        case IDM_EDIT_RECOLOR: IDE_RecolorEditor(); break;

        case IDM_BUILD_COMPILE_ASM:   IDE_RunBuildOperation(BUILD_OP_C89_ASM); break;
        case IDM_BUILD_COMPILE_OBJ:   IDE_RunBuildOperation(BUILD_OP_C89_OBJ); break;
        case IDM_BUILD_LINK_EXE:      IDE_RunBuildOperation(BUILD_OP_C89_EXE); break;
        case IDM_BUILD_RUN_EXE:       IDE_RunActiveExecutable(); break;
        case IDM_BUILD_ASSEMBLE_OBJ:  IDE_RunBuildOperation(BUILD_OP_X86_OBJ); break;
        case IDM_BUILD_INCLUDE_PATHS: IDE_ShowPathsDialog(hwnd); break;
        case IDM_BUILD_CLEAN:         IDE_CleanOutputs(); break;

        case IDM_DEBUG_START_STOP:
            if (g_ide.dbg_snap.active && g_ide.dbg_snap.paused) {
                IDE_DebuggerSendCommand(DBG_CMD_CONTINUE, "");
            }
            else {
                const char* target_exe = g_ide.last_exe_path;
                char derived_exe[MAX_PATH] = { 0 };
                if ((!target_exe || !target_exe[0]) && g_ide.active_tab >= 0 && g_ide.active_tab < g_ide.tab_count) {
                    const char* src = g_ide.tabs[g_ide.active_tab].path;
                    if (src[0]) {
                        strncpy(derived_exe, src, MAX_PATH - 8);
                        derived_exe[MAX_PATH - 8] = '\0';
                        char* dot = strrchr(derived_exe, '.');
                        if (dot) strcpy(dot, ".exe");
                        if (GetFileAttributesA(derived_exe) != INVALID_FILE_ATTRIBUTES) {
                            strncpy(g_ide.last_exe_path, derived_exe, MAX_PATH - 1);
                            target_exe = g_ide.last_exe_path;
                        }
                    }
                }
                IDE_DebuggerLaunchTarget(target_exe);
            }
            break;
        case IDM_DEBUG_RESTART:
            IDE_DebuggerLaunchTarget(g_ide.last_exe_path);
            break;
        case IDM_DEBUG_CONTINUE:  IDE_DebuggerSendCommand(DBG_CMD_CONTINUE, ""); break;
        case IDM_DEBUG_STEP_INTO: IDE_DebuggerSendCommand(DBG_CMD_STEP_INTO, ""); break;
        case IDM_DEBUG_STEP_OVER: IDE_DebuggerSendCommand(DBG_CMD_STEP_OVER, ""); break;
        case IDM_DEBUG_STEP_OUT:  IDE_DebuggerSendCommand(DBG_CMD_STEP_OUT, ""); break;
        case IDM_DEBUG_TOGGLE_BP: {
            int ln = 1;
            if (g_ide.editor_is_richedit) {
                CHARRANGE cr = { 0, 0 };
                SendMessageA(g_ide.hwndEditor, EM_EXGETSEL, 0, (LPARAM)&cr);
                ln = (int)SendMessageA(g_ide.hwndEditor, EM_EXLINEFROMCHAR, 0, cr.cpMin) + 1;
            }
            else {
                DWORD sel_start = 0;
                SendMessageA(g_ide.hwndEditor, EM_GETSEL, (WPARAM)&sel_start, 0);
                ln = (int)SendMessageA(g_ide.hwndEditor, EM_LINEFROMCHAR, (WPARAM)sel_start, 0) + 1;
            }
            IDE_ToggleLineBreakpoint(ln);
            break;
        }
        case IDM_DEBUG_WATCHPOINT: IDE_DebuggerArmWatchpointPrompt(); break;

        case IDM_VIEW_THEME_DARK:  IDE_InitTheme(true); IDE_ApplyThemeToControls(); break;
        case IDM_VIEW_THEME_LIGHT: IDE_InitTheme(false); IDE_ApplyThemeToControls(); break;
        case IDM_HELP_ABOUT:
            MessageBoxA(hwnd,
                "C89 Compiler, x86 COFF Assembler & Win32 DbgHelp Desktop IDE\n\n"
                "Prepared in pure Win32 C for Microsoft Visual Studio 2026 (v145).\n"
                "Integrates c89cc.exe, x86asm.exe, and Win32 WaitForDebugEvent / StackWalk64.",
                "About ToolchainIDE", MB_OK | MB_ICONINFORMATION);
            break;
        }
        return 0;
    }

    case WM_CLOSE:
        if (!IDE_CloseAllTabs()) return 0;
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        IDE_DebuggerShutdown();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wParam, lParam);
}

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nCmdShow) {
    (void)hPrevInstance;
    (void)lpCmdLine;

    memset(&g_ide, 0, sizeof(g_ide));
    g_ide.hInst = hInstance;
    g_ide.active_tab = -1;
    g_ide.tab_close_hover = -1;
    g_ide.tab_close_pressed = -1;
    g_ide.left_pane_w = 220;
    g_ide.right_pane_w = 340;
    g_ide.bottom_pane_h = 230;
    g_ide.gutter_w = 56;

    GetModuleFileNameA(NULL, g_ide.exe_dir, MAX_PATH);
    PathRemoveFileSpecA(g_ide.exe_dir);
    snprintf(g_ide.workspace_dir, MAX_PATH, "%s\\workspace", g_ide.exe_dir);
    CreateDirectoryA(g_ide.workspace_dir, NULL);

    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_WIN95_CLASSES | ICC_TAB_CLASSES | ICC_TREEVIEW_CLASSES | ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES };
    InitCommonControlsEx(&icc);
    g_hRichEditDll = LoadLibraryA("Msftedit.dll");

    IDE_InitTheme(true);
    IDE_LoadPathsConfig();
    IDE_DebuggerInit();
    IDE_RegisterGutterClass(hInstance);

    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = MainWndProc;
    wc.hInstance = hInstance;
    wc.hIcon = LoadIconA(NULL, IDI_APPLICATION);
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = g_ide.hBrushBg ? g_ide.hBrushBg : (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszMenuName = NULL;
    wc.lpszClassName = "C89ToolchainIDEMain";
    if (!RegisterClassA(&wc)) {
        char err_buf[256];
        snprintf(err_buf, sizeof(err_buf), "RegisterClassA failed (Win32 Error %lu).", GetLastError());
        MessageBoxA(NULL, err_buf, "ToolchainIDE Startup Error", MB_OK | MB_ICONERROR);
        return 1;
    }

    HMENU hMainMenu = LoadMenuA(hInstance, MAKEINTRESOURCEA(IDR_MAINMENU));
    HWND hwnd = CreateWindowExA(0, "C89ToolchainIDEMain",
        "C89 Compiler, x86 Assembler & Win32 Debugger IDE (VS 2026)",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, 1380, 860,
        NULL, hMainMenu, hInstance, NULL);
    if (!hwnd) {
        char err_buf[256];
        snprintf(err_buf, sizeof(err_buf), "CreateWindowExA failed (Win32 Error %lu).", GetLastError());
        MessageBoxA(NULL, err_buf, "ToolchainIDE Startup Error", MB_OK | MB_ICONERROR);
        return 1;
    }

    int show_cmd = (nCmdShow == SW_HIDE || nCmdShow == 0) ? SW_SHOWNORMAL : nCmdShow;
    ShowWindow(hwnd, show_cmd);
    SetForegroundWindow(hwnd);
    UpdateWindow(hwnd);

    HACCEL hAccel = LoadAcceleratorsA(hInstance, MAKEINTRESOURCEA(IDR_ACCEL));
    MSG msg;
    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        if (!hAccel || !TranslateAcceleratorA(hwnd, hAccel, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
    }

    if (g_hRichEditDll) FreeLibrary(g_hRichEditDll);
    return (int)msg.wParam;
}