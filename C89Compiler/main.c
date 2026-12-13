#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <io.h>
#include "cc.h"
#include "emit.h"
#include "pe_linker.h"

#define MAX_LINE 256
#define MAX_INPUT_FILES 64

int is_codegen_phase = 0;

extern Token cur_tok;
void optimize_and_emit(FILE* out_file, const char* raw_line);
void flush_peephole(FILE* out_file);

extern int run_preprocessor(const char* input_filename, const char* output_filename);
extern void add_include_dir(const char* dir);

static int ends_with_ext(const char* path, const char* ext4) {
	if (!path) return 0;
	size_t len = strlen(path);
	if (len < 4) return 0;
	const char* ext = path + len - 4;
	for (int i = 0; i < 4; i++) {
		char c1 = ext[i];
		char c2 = ext4[i];
		if (c1 >= 'A' && c1 <= 'Z') c1 += 32;
		if (c2 >= 'A' && c2 <= 'Z') c2 += 32;
		if (c1 != c2) return 0;
	}
	return 1;
}

static void replace_extension(const char* input_file, const char* new_ext, char* out_buf, size_t max_len) {
	strncpy(out_buf, input_file, max_len - 8);
	out_buf[max_len - 8] = '\0';
	char* dot = strrchr(out_buf, '.');
	char* slash = strrchr(out_buf, '/');
	char* bslash = strrchr(out_buf, '\\');
	if (dot && (!slash || dot > slash) && (!bslash || dot > bslash)) {
		strcpy(dot, new_ext);
	}
	else {
		strcat(out_buf, new_ext);
	}
}

static int compile_single_unit_to_obj_buffer(const char* input_file) {
	const char* staging_file = "cc_preprocessed_source.i";

	reset_compiler_state();

	if (!run_preprocessor(input_file, staging_file)) {
		fprintf(stderr, "Fatal Error: Macro preprocessing failed on %s.\n", input_file);
		return 0;
	}

	FILE* f = fopen(staging_file, "rb");
	if (!f) {
		fprintf(stderr, "Error: Could not open preprocessed staging source stream.\n");
		return 0;
	}

	emit_init(EMIT_MODE_OBJ);
	emit_begin_module();

	is_codegen_phase = 0;
	init_lexer(f);
	strncpy(lexer_file, input_file, sizeof(lexer_file) - 1);
	lexer_file[sizeof(lexer_file) - 1] = '\0';
	cur_tok = next_token();

	while (cur_tok.type != TOKEN_EOF) {
		ASTNode* ast = parse_program();

		is_codegen_phase = 1;
		emit_code(ast);
		is_codegen_phase = 0;

		void clear_local_symbols(void);
		clear_local_symbols();
	}

	emit_external_declarations();
	emit_global_variables();
	void flush_global_data_segment(void);
	flush_global_data_segment();

	fclose(f);
	remove(staging_file);
	return 1;
}

int main(int argc, char* argv[]) {
	setvbuf(stdout, NULL, _IONBF, 0);
	setvbuf(stderr, NULL, _IONBF, 0);

	const char* input_files[MAX_INPUT_FILES];
	int input_count = 0;
	const char* output_file = NULL;
	int force_obj = 0;
	int force_asm = 0;
	int force_exe = 0;

	for (int i = 1; i < argc; i++) {
		if (strncmp(argv[i], "-I", 2) == 0) {
			if (argv[i][2] != '\0') add_include_dir(argv[i] + 2);
			else if (i + 1 < argc) add_include_dir(argv[++i]);
			else { fprintf(stderr, "Error: Missing directory path after -I.\n"); return 1; }
		}
		else if (strncmp(argv[i], "-L", 2) == 0) {
			if (argv[i][2] != '\0') pe_add_lib_dir(argv[i] + 2);
			else if (i + 1 < argc) pe_add_lib_dir(argv[++i]);
			else { fprintf(stderr, "Error: Missing directory path after -L.\n"); return 1; }
		}
		else if (strncmp(argv[i], "-l", 2) == 0) {
			if (argv[i][2] != '\0') pe_add_library(argv[i] + 2);
			else if (i + 1 < argc) pe_add_library(argv[++i]);
			else { fprintf(stderr, "Error: Missing library name after -l.\n"); return 1; }
		}
		else if (strcmp(argv[i], "-g") == 0) {
			/* Debug symbol map (.c89dbg) is emitted automatically for executables. */
		}
		else if (strcmp(argv[i], "-c") == 0) {
			force_obj = 1;
		}
		else if (strcmp(argv[i], "-S") == 0) {
			force_asm = 1;
		}
		else if (strcmp(argv[i], "-o") == 0) {
			if (i + 1 < argc) output_file = argv[++i];
			else { fprintf(stderr, "Error: Missing filename after -o.\n"); return 1; }
		}
		else if (ends_with_ext(argv[i], ".dll")) {
			pe_add_library(argv[i]);
		}
		else if (input_count < MAX_INPUT_FILES) {
			// Backward compatibility: `c89cc input.c output.asm`
			if (input_count == 1 && !output_file && !force_obj && !force_asm &&
				(ends_with_ext(argv[i], ".asm") || ends_with_ext(argv[i], ".obj") || ends_with_ext(argv[i], ".exe"))) {
				output_file = argv[i];
			}
			else {
				input_files[input_count++] = argv[i];
			}
		}
		else {
			fprintf(stderr, "Error: Too many input files.\n");
			return 1;
		}
	}

	if (input_count == 0) {
		fprintf(stderr, "Usage: c89cc [-g] [-I<dir>] [-L<dir>] [-l<lib>] [-c|-S] [-o <out>] <source1.c> [source2.c ...]\n");
		return 1;
	}

	// Determine output mode: OBJ, ASM, or standalone EXE
	if (!force_obj && !force_asm) {
		if (ends_with_ext(output_file, ".obj")) force_obj = 1;
		else if (ends_with_ext(output_file, ".asm")) force_asm = 1;
		else force_exe = 1;
	}

	// --- MODE 1: STANDALONE WIN32 PE (.EXE) COMPILATION & LINKING ---
	if (force_exe) {
		char default_exe_path[260];
		if (!output_file) {
			replace_extension(input_files[0], ".exe", default_exe_path, sizeof(default_exe_path));
			output_file = default_exe_path;
		}

		PeObjModule* modules = (PeObjModule*)calloc((size_t)input_count, sizeof(PeObjModule));
		if (!modules) { fprintf(stderr, "Error: Out of memory.\n"); return 1; }

		for (int i = 0; i < input_count; i++) {
			if (!compile_single_unit_to_obj_buffer(input_files[i])) {
				free(modules);
				return 1;
			}
			emit_capture_obj_module(&modules[i]);
		}

		if (!pe_link_modules(modules, input_count, output_file)) {
			fprintf(stderr, "Fatal Error: Direct PE linking failed.\n");
			free(modules);
			return 1;
		}
		free(modules);
		return 0;
	}

	// --- MODE 2: DIRECT COFF (.OBJ) EMISSION ---
	if (force_obj) {
		char default_obj_path[260];
		if (!output_file) {
			replace_extension(input_files[0], ".obj", default_obj_path, sizeof(default_obj_path));
			output_file = default_obj_path;
		}
		if (!compile_single_unit_to_obj_buffer(input_files[0])) {
			return 1;
		}
		emit_set_obj_output(output_file);
		emit_end_module();
		return 0;
	}

	// --- MODE 3: MASM ASSEMBLY (.ASM) + PEEPHOLE OPTIMIZER ---
	const char* input_file = input_files[0];
	const char* staging_file = "cc_preprocessed_source.i";

	if (!run_preprocessor(input_file, staging_file)) {
		fprintf(stderr, "Fatal Error: Macro preprocessing phase failed.\n");
		return 1;
	}

	FILE* f = fopen(staging_file, "rb");
	if (!f) {
		fprintf(stderr, "Error: Could not open preprocessed staging source stream.\n");
		return 1;
	}

	FILE* final_output = stdout;
	if (output_file != NULL) {
		final_output = fopen(output_file, "w");
		if (!final_output) {
			fprintf(stderr, "Error: Could not create output assembly file %s\n", output_file);
			fclose(f);
			remove(staging_file);
			return 1;
		}
	}

	int orig_stdout_fd = _dup(_fileno(stdout));

	if (freopen("cc_compiler_temp.asm", "w+", stdout) == NULL) {
		fprintf(stderr, "Compiler internal file streaming failure.\n");
		fclose(f);
		remove(staging_file);
		if (final_output != stdout) fclose(final_output);
		return 1;
	}

	emit_init(EMIT_MODE_ASM);
	emit_begin_module();

	is_codegen_phase = 0;
	init_lexer(f);
	strncpy(lexer_file, input_file, sizeof(lexer_file) - 1);
	lexer_file[sizeof(lexer_file) - 1] = '\0';
	cur_tok = next_token();

	while (cur_tok.type != TOKEN_EOF) {
		ASTNode* ast = parse_program();

		is_codegen_phase = 1;
		emit_code(ast);
		is_codegen_phase = 0;

		void clear_local_symbols(void);
		clear_local_symbols();
	}

	emit_external_declarations();
	emit_global_variables();
	void flush_global_data_segment(void);
	flush_global_data_segment();

	emit_end_module();
	fflush(stdout);

	_dup2(orig_stdout_fd, _fileno(stdout));
	_close(orig_stdout_fd);
	freopen("CONOUT$", "w", stdout);

	fclose(f);
	remove(staging_file);

	FILE* raw_asm = fopen("cc_compiler_temp.asm", "r");
	if (!raw_asm) {
		fprintf(stderr, "Error: Could not open unoptimized assembly stream file.\n");
		if (final_output != stdout) fclose(final_output);
		return 1;
	}

	char line_buffer[MAX_LINE];
	void peephole_scan_labels(const char* raw_line);
	while (fgets(line_buffer, sizeof(line_buffer), raw_asm)) {
		peephole_scan_labels(line_buffer);
	}

	rewind(raw_asm);
	while (fgets(line_buffer, sizeof(line_buffer), raw_asm)) {
		line_buffer[strcspn(line_buffer, "\r\n")] = '\0';
		optimize_and_emit(final_output, line_buffer);
	}
	flush_peephole(final_output);

	fclose(raw_asm);
	if (final_output != stdout) fclose(final_output);
	remove("cc_compiler_temp.asm");

	return 0;
}
