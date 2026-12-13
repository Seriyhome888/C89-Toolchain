#ifndef PE_LINKER_H
#define PE_LINKER_H

#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <stdio.h>

typedef struct {
	unsigned int virtual_addr;
	int sym_index;
	unsigned short type; // 0x0006 = DIR32, 0x0014 = REL32
} PeObjReloc;

typedef struct {
	char name[64];
	unsigned int value;
	short section_num;     // 0 = UNDEF/EXTERN, 1 = .text, 2 = .data
	unsigned short type;   // 0x20 = function, 0x00 = data/label
	unsigned char storage_class;
	int is_c_symbol;       // 1 = C symbol (leading '_' in COFF), 0 = internal label
} PeObjSym;

typedef struct {
	unsigned int text_offset;
	int line;
	char file[260];
} PeObjLine;

typedef struct {
	char name[64];
	char file[260];
	int start_line;
	unsigned int start_off;
	unsigned int end_off;
} PeObjFuncDebug;

typedef struct {
	int func_index;
	char name[64];
	char type_name[32];
	int ebp_offset;
	int size;
} PeObjLocal;

typedef struct {
	unsigned char* text_data;
	int text_size;

	unsigned char* data_data;
	int data_size;

	PeObjReloc* text_relocs;
	int text_reloc_count;

	PeObjReloc* data_relocs;
	int data_reloc_count;

	PeObjSym* syms;
	int sym_count;

	PeObjLine* lines;
	int line_count;

	PeObjFuncDebug* funcs;
	int func_count;

	PeObjLocal* locals;
	int local_count;
} PeObjModule;

// Registers an external DLL (e.g. "kernel32", "msvcrt", "user32.dll") and optional search paths (-L)
void pe_add_library(const char* lib_name);
void pe_add_lib_dir(const char* dir_path);

// Links an array of compiled PeObjModule objects directly into a standalone Win32 PE32 .exe
int pe_link_modules(PeObjModule* modules, int module_count, const char* output_exe_path);

#endif
