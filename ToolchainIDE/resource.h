// resource.h — Resource & Command Identifiers for Win32 C89 Toolchain Desktop IDE
#pragma once

#define IDR_MAINMENU                101
#define IDR_ACCEL                   102

// File Menu Commands
#define IDM_FILE_NEW_C              40001
#define IDM_FILE_NEW_ASM            40002
#define IDM_FILE_OPEN               40003
#define IDM_FILE_SAVE               40004
#define IDM_FILE_SAVEAS             40005
#define IDM_FILE_CLOSE              40007
#define IDM_FILE_CLOSE_OTHER        40008
#define IDM_FILE_CLOSE_ALL          40009
#define IDM_FILE_EXIT               40006

// Edit Menu Commands
#define IDM_EDIT_UNDO               40101
#define IDM_EDIT_CUT                40102
#define IDM_EDIT_COPY               40103
#define IDM_EDIT_PASTE              40104
#define IDM_EDIT_FIND               40105
#define IDM_EDIT_RECOLOR            40106
#define IDM_EDIT_REDO               40107
#define IDM_EDIT_DELETE             40108
#define IDM_EDIT_SELECT_ALL         40109

// Build & Toolchain Menu Commands
#define IDM_BUILD_COMPILE_ASM       40201
#define IDM_BUILD_COMPILE_OBJ       40202
#define IDM_BUILD_LINK_EXE          40203
#define IDM_BUILD_ASSEMBLE_OBJ      40204
#define IDM_BUILD_CLEAN             40205
#define IDM_BUILD_INCLUDE_PATHS     40206
#define IDM_BUILD_RUN_EXE           40207

// Debugger Menu Commands
#define IDM_DEBUG_START_STOP        40301
#define IDM_DEBUG_CONTINUE          40302
#define IDM_DEBUG_STEP_INTO         40303
#define IDM_DEBUG_STEP_OVER         40304
#define IDM_DEBUG_STEP_OUT          40305
#define IDM_DEBUG_TOGGLE_BP         40306
#define IDM_DEBUG_WATCHPOINT        40307
#define IDM_DEBUG_RESTART           40308

// View & Help Commands
#define IDM_VIEW_THEME_DARK         40401
#define IDM_VIEW_THEME_LIGHT        40402
#define IDM_HELP_ABOUT              40501

// Child Control IDs
#define IDC_TREE_PROJECT            5001
#define IDC_TAB_EDITOR              5002
#define IDC_GUTTER_EDITOR           5003
#define IDC_RICHEDIT_CODE           5004
#define IDC_TAB_BOTTOM              5005
#define IDC_EDIT_BUILD_LOG          5006
#define IDC_EDIT_ASM_COFF           5007
#define IDC_EDIT_DBGR_LOG           5008
#define IDC_EDIT_DBGR_CMD           5009
#define IDC_BTN_DBGR_RUN            5010
#define IDC_TAB_RIGHT               5011
#define IDC_LIST_REGISTERS          5012
#define IDC_LIST_CALLSTACK          5013
#define IDC_LIST_LOCALS             5014
#define IDC_EDIT_MEM_ADDR           5015
#define IDC_BTN_MEM_READ            5016
#define IDC_EDIT_MEM_HEX            5017
#define IDC_STATUSBAR               5018
#define IDC_TOOLBAR                 5019
#define IDC_EDIT_PROGRAM_OUT        5020
