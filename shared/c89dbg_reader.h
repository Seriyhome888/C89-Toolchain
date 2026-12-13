#ifndef C89DBG_READER_H
#define C89DBG_READER_H

#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
	uint32_t rva;
	int line;
	char file[260];
} C89DbgLine;

typedef struct {
	int index;
	char name[64];
	uint32_t start_rva;
	uint32_t end_rva;
	int start_line;
	char file[260];
} C89DbgFunc;

typedef struct {
	int func_index;
	char name[64];
	char type_name[32];
	int ebp_offset;
	int size;
} C89DbgLocal;

typedef struct {
	int loaded;
	uint32_t image_base;
	C89DbgFunc* funcs;
	int func_count;
	C89DbgLine* lines;
	int line_count;
	C89DbgLocal* locals;
	int local_count;
} C89DbgInfo;

static void c89dbg_free(C89DbgInfo* info) {
	if (!info) return;
	free(info->funcs);
	free(info->lines);
	free(info->locals);
	memset(info, 0, sizeof(*info));
}

static const char* c89dbg_basename(const char* p) {
	if (!p) return "";
	const char* s1 = strrchr(p, '\\');
	const char* s2 = strrchr(p, '/');
	const char* s = (s1 && s2) ? (s1 > s2 ? s1 : s2) : (s1 ? s1 : s2);
	return s ? (s + 1) : p;
}

static int c89dbg_stricmp(const char* a, const char* b) {
	if (!a || !b) return (a == b) ? 0 : 1;
	while (*a && *b) {
		char ca = (char)tolower((unsigned char)*a);
		char cb = (char)tolower((unsigned char)*b);
		if (ca == '/') ca = '\\';
		if (cb == '/') cb = '\\';
		if (ca != cb) return (int)(unsigned char)ca - (int)(unsigned char)cb;
		a++;
		b++;
	}
	return (int)(unsigned char)tolower((unsigned char)*a) - (int)(unsigned char)tolower((unsigned char)*b);
}

static int c89dbg_same_file(const char* a, const char* b) {
	if (!a || !b || !a[0] || !b[0]) return 0;
	if (c89dbg_stricmp(a, b) == 0) return 1;
	const char* ba = c89dbg_basename(a);
	const char* bb = c89dbg_basename(b);
	return (ba[0] && bb[0] && c89dbg_stricmp(ba, bb) == 0);
}

static int c89dbg_build_sidecar_path(const char* exe_path, char* out_path, size_t max_len) {
	if (!exe_path || !exe_path[0] || !out_path || max_len < 16) return 0;
	strncpy(out_path, exe_path, max_len - 8);
	out_path[max_len - 8] = '\0';
	char* dot = strrchr(out_path, '.');
	const char* sep1 = strrchr(out_path, '\\');
	const char* sep2 = strrchr(out_path, '/');
	const char* sep = (sep1 && sep2) ? (sep1 > sep2 ? sep1 : sep2) : (sep1 ? sep1 : sep2);
	if (dot && (!sep || dot > sep)) {
		strcpy(dot, ".c89dbg");
	}
	else {
		strcat(out_path, ".c89dbg");
	}
	return 1;
}

static int c89dbg_load_for_exe(const char* exe_path, C89DbgInfo* out) {
	if (!out) return 0;
	c89dbg_free(out);
	out->image_base = 0x00400000u;

	char dbg_path[512];
	if (!c89dbg_build_sidecar_path(exe_path, dbg_path, sizeof(dbg_path))) return 0;

	FILE* f = fopen(dbg_path, "r");
	if (!f) return 0;

	int func_cap = 0, line_cap = 0, local_cap = 0;
	char line_buf[1024];
	while (fgets(line_buf, sizeof(line_buf), f)) {
		line_buf[strcspn(line_buf, "\r\n")] = '\0';
		if (!line_buf[0]) continue;

		if (strncmp(line_buf, "C89DBG\t", 7) == 0) {
			unsigned int base = 0;
			int ver = 0;
			if (sscanf(line_buf, "C89DBG\t%d\tIMAGEBASE\t0x%x", &ver, &base) == 2 && base != 0) {
				out->image_base = base;
			}
		}
		else if (strncmp(line_buf, "FUNC\t", 5) == 0) {
			C89DbgFunc fn;
			memset(&fn, 0, sizeof(fn));
			unsigned int srva = 0, erva = 0;
			if (sscanf(line_buf, "FUNC\t%d\t%63[^\t]\t0x%x\t0x%x\t%d\t%259[^\r\n]",
				&fn.index, fn.name, &srva, &erva, &fn.start_line, fn.file) >= 5) {
				fn.start_rva = srva;
				fn.end_rva = erva;
				if (out->func_count >= func_cap) {
					func_cap = func_cap ? func_cap * 2 : 32;
					out->funcs = (C89DbgFunc*)realloc(out->funcs, sizeof(C89DbgFunc) * (size_t)func_cap);
				}
				out->funcs[out->func_count++] = fn;
			}
		}
		else if (strncmp(line_buf, "LINE\t", 5) == 0) {
			C89DbgLine ln;
			memset(&ln, 0, sizeof(ln));
			unsigned int rva = 0;
			if (sscanf(line_buf, "LINE\t0x%x\t%d\t%259[^\r\n]", &rva, &ln.line, ln.file) >= 2) {
				ln.rva = rva;
				if (out->line_count >= line_cap) {
					line_cap = line_cap ? line_cap * 2 : 256;
					out->lines = (C89DbgLine*)realloc(out->lines, sizeof(C89DbgLine) * (size_t)line_cap);
				}
				out->lines[out->line_count++] = ln;
			}
		}
		else if (strncmp(line_buf, "LOCAL\t", 6) == 0) {
			C89DbgLocal lc;
			memset(&lc, 0, sizeof(lc));
			if (sscanf(line_buf, "LOCAL\t%d\t%63[^\t]\t%31[^\t]\t%d\t%d",
				&lc.func_index, lc.name, lc.type_name, &lc.ebp_offset, &lc.size) == 5) {
				if (out->local_count >= local_cap) {
					local_cap = local_cap ? local_cap * 2 : 128;
					out->locals = (C89DbgLocal*)realloc(out->locals, sizeof(C89DbgLocal) * (size_t)local_cap);
				}
				out->locals[out->local_count++] = lc;
			}
		}
	}

	fclose(f);
	out->loaded = 1;
	return 1;
}

static const C89DbgFunc* c89dbg_find_func_by_name(const C89DbgInfo* info, const char* name) {
	if (!info || !info->loaded || !name || !name[0]) return NULL;
	for (int i = 0; i < info->func_count; i++) {
		if (strcmp(info->funcs[i].name, name) == 0) return &info->funcs[i];
	}
	return NULL;
}

static const C89DbgFunc* c89dbg_find_func_by_rva(const C89DbgInfo* info, uint32_t rva) {
	if (!info || !info->loaded) return NULL;
	for (int i = 0; i < info->func_count; i++) {
		if (rva >= info->funcs[i].start_rva && rva < info->funcs[i].end_rva) {
			return &info->funcs[i];
		}
	}
	return NULL;
}

static int c89dbg_find_line_rva(const C89DbgInfo* info, const char* file, int line,
	uint32_t* out_rva, int* out_actual_line) {
	if (!info || !info->loaded || line <= 0) return 0;

	/* Pass 1: exact line match (prefer exact file string, else basename match) */
	for (int pass = 0; pass < 2; pass++) {
		for (int i = 0; i < info->line_count; i++) {
			int match = (file && file[0])
				? (pass == 0 ? (c89dbg_stricmp(info->lines[i].file, file) == 0)
					: c89dbg_same_file(info->lines[i].file, file))
				: (pass == 0);
			if (match && info->lines[i].line == line) {
				if (out_rva) *out_rva = info->lines[i].rva;
				if (out_actual_line) *out_actual_line = info->lines[i].line;
				return 1;
			}
		}
	}

	/* Pass 2: if user placed breakpoint on a declaration/opening brace/blank line, snap forward within 5 lines */
	int best_idx = -1;
	int best_dist = 999999;
	for (int i = 0; i < info->line_count; i++) {
		int match = (!file || !file[0]) ? 1 : c89dbg_same_file(info->lines[i].file, file);
		if (!match) continue;
		int diff = info->lines[i].line - line;
		if (diff > 0 && diff <= 5 && diff < best_dist) {
			best_dist = diff;
			best_idx = i;
		}
	}
	if (best_idx != -1) {
		if (out_rva) *out_rva = info->lines[best_idx].rva;
		if (out_actual_line) *out_actual_line = info->lines[best_idx].line;
		return 1;
	}

	return 0;
}

static int c89dbg_find_addr_line(const C89DbgInfo* info, uint32_t rva,
	const char** out_file, int* out_line) {
	if (!info || !info->loaded) return 0;
	const C89DbgFunc* fn = c89dbg_find_func_by_rva(info, rva);
	int best_idx = -1;
	uint32_t best_rva = 0;
	for (int i = 0; i < info->line_count; i++) {
		uint32_t lr = info->lines[i].rva;
		if (lr > rva) continue;
		if (fn && (lr < fn->start_rva || lr >= fn->end_rva)) continue;
		if (best_idx == -1 || lr >= best_rva) {
			best_rva = lr;
			best_idx = i;
		}
	}
	if (best_idx != -1) {
		if (out_file) *out_file = info->lines[best_idx].file;
		if (out_line) *out_line = info->lines[best_idx].line;
		return 1;
	}
	if (fn) {
		if (out_file) *out_file = fn->file;
		if (out_line) *out_line = fn->start_line;
		return 1;
	}
	return 0;
}

#endif
