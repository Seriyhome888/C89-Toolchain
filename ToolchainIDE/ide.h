// ide.h — Core State & Subsystem Interfaces for the Native Win32 C89 Toolchain Desktop IDE
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <commctrl.h>
#include <richedit.h>
#include <dbghelp.h>
#include <stdbool.h>
#include <stdint.h>

#define IDE_MAX_TABS         16
#define IDE_MAX_BREAKPOINTS  64
#define IDE_MAX_PENDING_BPS  64
#define IDE_MAX_FRAMES       32
#define IDE_MAX_LOCALS       64

// Custom window messages posted from background build/debug threads to the UI thread
#define WM_APP_BUILD_LOG     (WM_APP + 10)
#define WM_APP_BUILD_DONE    (WM_APP + 11)
#define WM_APP_DEBUG_LOG     (WM_APP + 12)
#define WM_APP_DEBUG_STATE   (WM_APP + 13)
#define WM_APP_DEBUG_EXITED  (WM_APP + 14)
#define WM_APP_RUN_LOG       (WM_APP + 15)
#define WM_APP_RUN_DONE      (WM_APP + 16)
#define WM_APP_MEM_LOG       (WM_APP + 17)

typedef enum {
    DOC_LANG_C89 = 0,
    DOC_LANG_ASM = 1,
    DOC_LANG_HEADER = 2,
    DOC_LANG_OTHER = 3
} IDEDocLanguage;

typedef struct {
    char           path[MAX_PATH];
    char           title[64];
    IDEDocLanguage lang;
    bool           dirty;
    char*          cached_text;
} IDEEditorTab;

typedef struct {
    void*   address;
    DWORD   line_number;
    char    file[MAX_PATH];
    BYTE    original_byte;
    bool    is_set;
    bool    is_temporary;
    bool    is_user_bp;
} IDEBreakpoint;

typedef struct {
    char    file[MAX_PATH];
    int     line;
} IDEPendingBp;

typedef struct {
    char     function_name[128];
    DWORD64  eip;
    DWORD64  ebp;
    DWORD64  return_addr;
    DWORD64  displacement;
} IDEStackFrame;

typedef struct {
    char     name[64];
    char     type_name[64];
    DWORD64  address;
    int32_t  signed_disp;
    DWORD    size;
    char     value_preview[128];
} IDELocalSymbol;

typedef enum {
    DBG_CMD_NONE = 0,
    DBG_CMD_CONTINUE,
    DBG_CMD_STEP_INTO,
    DBG_CMD_STEP_OVER,
    DBG_CMD_STEP_OUT,
    DBG_CMD_EVAL_CONSOLE,
    DBG_CMD_SYNC_BPS,
    DBG_CMD_STOP
} IDEDebugCommandKind;

typedef struct {
    bool     active;
    bool     paused;
    bool     exited;
    DWORD    pid;
    DWORD    tid;
    DWORD    exit_code;
    DWORD64  mod_base;
    DWORD64  eip;
    DWORD64  esp;
    DWORD64  ebp;
    DWORD64  eax;
    DWORD64  ebx;
    DWORD64  ecx;
    DWORD64  edx;
    DWORD    eflags;
    DWORD64  dr0;
    DWORD64  dr6;
    DWORD64  dr7;
    DWORD    current_line;
    char     current_file[MAX_PATH];
    int      frame_count;
    IDEStackFrame frames[IDE_MAX_FRAMES];
    int      local_count;
    IDELocalSymbol locals[IDE_MAX_LOCALS];
    IDEBreakpoint breakpoints[IDE_MAX_BREAKPOINTS];
    int          pending_bp_count;
    IDEPendingBp pending_bps[IDE_MAX_PENDING_BPS];
} IDEDebugSnapshot;

typedef struct {
    COLORREF bg_window;
    COLORREF bg_panel;
    COLORREF bg_editor;
    COLORREF border;
    COLORREF text_primary;
    COLORREF text_muted;
    COLORREF accent;
    COLORREF syntax_kw;
    COLORREF syntax_type;
    COLORREF syntax_str;
    COLORREF syntax_num;
    COLORREF syntax_cmt;
    COLORREF syntax_reg;
    bool     dark_mode;
} IDETheme;

typedef struct {
    HINSTANCE hInst;
    HWND      hwndMain;
    HWND      hwndToolbar;
    HWND      hwndStatus;
    HWND      hwndTree;
    HWND      hwndTabEditor;
    HWND      hwndGutter;
    HWND      hwndEditor;
    HWND      hwndTabBottom;
    HWND      hwndBuildLog;
    HWND      hwndAsmCoffView;
    HWND      hwndDbgrLog;
    HWND      hwndDbgrCmd;
    HWND      hwndDbgrRunBtn;
    HWND      hwndProgramOut;
    HWND      hwndTabRight;
    HWND      hwndListRegs;
    HWND      hwndListStack;
    HWND      hwndListLocals;
    HWND      hwndMemAddr;
    HWND      hwndMemReadBtn;
    HWND      hwndMemHex;

    HFONT     hFontUI;
    HFONT     hFontMono;
    HBRUSH    hBrushBg;
    HBRUSH    hBrushPanel;
    HBRUSH    hBrushEditor;
    IDETheme  theme;

    IDEEditorTab tabs[IDE_MAX_TABS];
    int          tab_count;
    int          active_tab;
    int          tab_close_hover;
    int          tab_close_pressed;

    int          left_pane_w;
    int          right_pane_w;
    int          bottom_pane_h;
    int          gutter_w;
    bool         updating_editor;
    bool         editor_is_richedit;

    char         exe_dir[MAX_PATH];
    char         workspace_dir[MAX_PATH];
    char         last_exe_path[MAX_PATH];
    char         last_obj_path[MAX_PATH];
    char         extra_include_dirs[512];
    char         extra_lib_dirs[512];
    char         extra_libs[256];

    CRITICAL_SECTION dbg_lock;
    IDEDebugSnapshot dbg_snap;
    HANDLE           dbg_thread;
    HANDLE           dbg_cmd_event;
    IDEDebugCommandKind pending_cmd;
    char             pending_console_line[256];
    bool             bp_sync_dirty;
} IDEAppState;

extern IDEAppState g_ide;

// Theme & Layout (ide_main.c)
void IDE_InitTheme(bool dark);
void IDE_ApplyThemeToControls(void);
void IDE_Relayout(void);
void IDE_UpdateStatusBar(void);
void IDE_AppendLogText(HWND hwndEdit, const char* text);
void IDE_SetEditTextPreserve(HWND hwndEdit, const char* text);
void IDE_RefreshProjectTree(void);

// Editor, Syntax Highlighting & Breakpoint Gutter (ide_editor.c)
void IDE_RegisterGutterClass(HINSTANCE hInst);
void IDE_SubclassEditorTabControl(void);
void IDE_SubclassTextContextMenu(HWND hwnd, bool is_output_pane);
void IDE_DrawEditorTabItem(const DRAWITEMSTRUCT* dis);
void IDE_OpenDocumentFile(const char* path);
void IDE_NewSampleDocument(IDEDocLanguage lang);
bool IDE_SaveActiveDocument(bool save_as);
void IDE_SwitchTab(int index);
bool IDE_CloseTab(int index);
bool IDE_CloseOtherTabs(int keep_index);
bool IDE_CloseAllTabs(void);
void IDE_UpdateTabLabel(int index);
void IDE_SyncActiveTabBuffer(void);
void IDE_RecolorEditor(void);
void IDE_UpdateLineColumnStatus(void);
void IDE_ScrollEditorToLine(int line_one_based);
void IDE_ToggleLineBreakpoint(int line_one_based);

// Compiler, Peephole ASM, Assembler & COFF Inspector (ide_toolchain.c)
typedef enum {
    BUILD_OP_C89_ASM = 0,
    BUILD_OP_C89_OBJ = 1,
    BUILD_OP_C89_EXE = 2,
    BUILD_OP_X86_OBJ = 3
} IDEBuildOp;

typedef struct {
    IDEBuildOp op;
    bool       auto_run_after;
    char       source_path[MAX_PATH];
    char       output_path[MAX_PATH];
    char       tool_exe[MAX_PATH];
    char       cmd_line[2048];
} IDEBuildJob;

void IDE_RunBuildOperation(IDEBuildOp op);
void IDE_RunActiveExecutable(void);
void IDE_LaunchProgramOutput(const char* exe_path);
void IDE_InspectCoffFile(const char* obj_path);
void IDE_CleanOutputs(void);
void IDE_LoadPathsConfig(void);
void IDE_SavePathsConfig(void);
void IDE_ShowPathsDialog(HWND hwndParent);

// Native Win32 Debug API + DbgHelp Debugger Engine (ide_debugger.c)
void IDE_DebuggerInit(void);
void IDE_DebuggerShutdown(void);
void IDE_DebuggerLaunchTarget(const char* exe_path);
void IDE_DebuggerSendCommand(IDEDebugCommandKind cmd, const char* console_text);
void IDE_DebuggerArmWatchpointPrompt(void);
void IDE_DebuggerReadMemoryToHex(const char* addr_text);
void IDE_RefreshDebuggerPanels(void);
