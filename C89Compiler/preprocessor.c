#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>

#define MAX_LINE_LEN 2048
#define MAX_NAME_LEN 64
#define MAX_IF_DEPTH 32
#define MAX_PARAMS 8

#define MAX_INCLUDE_DIRS 32
#define MAX_PATH_LEN 260

#define MAX_PRAGMA_ONCE 128

static char active_file[MAX_PATH_LEN] = "";
static int active_line = 1;
static char last_emitted_file[MAX_PATH_LEN] = "";
static int last_emitted_line = -1;
static char predef_date[32] = "\"Jan  1 1970\"";
static char predef_time[32] = "\"00:00:00\"";

static void init_predefined_datetime(void) {
	static const char* months[] = {
		"Jan", "Feb", "Mar", "Apr", "May", "Jun",
		"Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
	};
	time_t now = time(NULL);
	struct tm* t = localtime(&now);
	if (t) {
		// C89 requires space-padded day ("Dec  7 2026", not "Dec 07 2026")
		snprintf(predef_date, sizeof(predef_date), "\"%s %2d %04d\"",
			months[t->tm_mon], t->tm_mday, t->tm_year + 1900);
		snprintf(predef_time, sizeof(predef_time), "\"%02d:%02d:%02d\"",
			t->tm_hour, t->tm_min, t->tm_sec);
	}
}

static void format_escaped_file_literal(const char* path, char* out, size_t max_len) {
	size_t j = 0;
	if (j < max_len - 1) out[j++] = '"';
	for (size_t i = 0; path[i] != '\0' && j < max_len - 3; i++) {
		if (path[i] == '\\' || path[i] == '"') {
			out[j++] = '\\';
		}
		out[j++] = path[i];
	}
	if (j < max_len - 1) out[j++] = '"';
	out[j] = '\0';
}

static int try_expand_predefined(const char* ident, char* out_buf, size_t max_len) {
	if (strcmp(ident, "__LINE__") == 0) {
		snprintf(out_buf, max_len, "%d", active_line);
		return 1;
	}
	if (strcmp(ident, "__FILE__") == 0) {
		format_escaped_file_literal(active_file, out_buf, max_len);
		return 1;
	}
	if (strcmp(ident, "__DATE__") == 0) {
		snprintf(out_buf, max_len, "%s", predef_date);
		return 1;
	}
	if (strcmp(ident, "__TIME__") == 0) {
		snprintf(out_buf, max_len, "%s", predef_time);
		return 1;
	}
	if (strcmp(ident, "__STDC__") == 0) {
		snprintf(out_buf, max_len, "1");
		return 1;
	}
	return 0;
}

static char include_dirs[MAX_INCLUDE_DIRS][MAX_PATH_LEN];
static int include_dir_count = 0;

static char pragma_once_files[MAX_PRAGMA_ONCE][MAX_PATH_LEN];
static int pragma_once_count = 0;

static void normalize_canonical_path(const char* path, char* out_canon, size_t max_len) {
#ifdef _WIN32
	if (_fullpath(out_canon, path, max_len) != NULL) {
		for (size_t i = 0; out_canon[i] != '\0'; i++) {
			out_canon[i] = (char)tolower((unsigned char)out_canon[i]);
			if (out_canon[i] == '\\') out_canon[i] = '/';
		}
		return;
	}
#endif
	strncpy(out_canon, path, max_len - 1);
	out_canon[max_len - 1] = '\0';
}

static int is_pragma_once_marked(const char* filepath) {
	char canon[MAX_PATH_LEN];
	normalize_canonical_path(filepath, canon, sizeof(canon));
	for (int i = 0; i < pragma_once_count; i++) {
		if (strcmp(pragma_once_files[i], canon) == 0) {
			return 1;
		}
	}
	return 0;
}

static void mark_pragma_once(const char* filepath) {
	if (is_pragma_once_marked(filepath)) return;
	if (pragma_once_count >= MAX_PRAGMA_ONCE) {
		fprintf(stderr, "Preprocessor Error: #pragma once registry limit exceeded.\n");
		exit(1);
	}
	normalize_canonical_path(filepath, pragma_once_files[pragma_once_count], MAX_PATH_LEN);
	pragma_once_count++;
}

void add_include_dir(const char* dir) {
	if (!dir || include_dir_count >= MAX_INCLUDE_DIRS) return;
	strncpy(include_dirs[include_dir_count], dir, MAX_PATH_LEN - 1);
	include_dirs[include_dir_count][MAX_PATH_LEN - 1] = '\0';
	size_t len = strlen(include_dirs[include_dir_count]);
	while (len > 0 && (include_dirs[include_dir_count][len - 1] == '/' ||
		include_dirs[include_dir_count][len - 1] == '\\')) {
		include_dirs[include_dir_count][--len] = '\0';
	}
	include_dir_count++;
}

static void extract_parent_dir(const char* filepath, char* out_dir, size_t max_len) {
	strncpy(out_dir, filepath, max_len - 1);
	out_dir[max_len - 1] = '\0';
	char* last_slash = strrchr(out_dir, '/');
	char* last_bslash = strrchr(out_dir, '\\');
	char* sep = (last_slash > last_bslash) ? last_slash : last_bslash;
	if (sep) {
		*sep = '\0';
	}
	else {
		out_dir[0] = '\0';
	}
}

static FILE* open_include_file(const char* header_name, int is_angle_bracket, const char* current_dir, char* resolved_path, size_t resolved_max) {
	char candidate[MAX_PATH_LEN];
	FILE* fp = NULL;

	// 1. For #include "file.h", search the including file's directory first
	if (!is_angle_bracket) {
		if (current_dir && current_dir[0] != '\0') {
			snprintf(candidate, sizeof(candidate), "%s/%s", current_dir, header_name);
		}
		else {
			snprintf(candidate, sizeof(candidate), "%s", header_name);
		}
		fp = fopen(candidate, "r");
		if (fp) {
			strncpy(resolved_path, candidate, resolved_max - 1);
			resolved_path[resolved_max - 1] = '\0';
			return fp;
		}
	}

	// 2. Search registered -I / system include directories
	for (int i = 0; i < include_dir_count; i++) {
		snprintf(candidate, sizeof(candidate), "%s/%s", include_dirs[i], header_name);
		fp = fopen(candidate, "r");
		if (fp) {
			strncpy(resolved_path, candidate, resolved_max - 1);
			resolved_path[resolved_max - 1] = '\0';
			return fp;
		}
	}

	// 3. Fallback: try default "include/" folder and current working directory
	snprintf(candidate, sizeof(candidate), "include/%s", header_name);
	fp = fopen(candidate, "r");
	if (fp) {
		strncpy(resolved_path, candidate, resolved_max - 1);
		resolved_path[resolved_max - 1] = '\0';
		return fp;
	}

	fp = fopen(header_name, "r");
	if (fp) {
		strncpy(resolved_path, header_name, resolved_max - 1);
		resolved_path[resolved_max - 1] = '\0';
		return fp;
	}

	return NULL;
}

typedef struct MacroNode {
	char name[MAX_NAME_LEN];
	char replacement[MAX_LINE_LEN];
	int is_function_like;
	char param_names[MAX_PARAMS][MAX_NAME_LEN];
	int param_count;
	struct MacroNode* next;
} MacroNode;

static MacroNode* macro_head = NULL;

// Tracks nested #if / #ifdef / #ifndef / #elif / #else / #endif blocks
typedef struct {
	int parent_active;  // 1 if all enclosing #if blocks were active
	int condition_met;  // 1 if the current branch is active
	int branch_taken;   // 1 if any branch in this #if..#endif chain has already been taken
	int else_seen;      // 1 if #else has already been encountered at this level
} IfFrame;

static IfFrame if_stack[MAX_IF_DEPTH];
static int if_stack_top = 0;

static int should_emit_code(void) {
	if (if_stack_top == 0) return 1;
	return if_stack[if_stack_top - 1].condition_met;
}

void undefine_macro(const char* name) {
	MacroNode* curr = macro_head;
	MacroNode* prev = NULL;

	while (curr != NULL) {
		if (strcmp(curr->name, name) == 0) {
			if (prev == NULL) macro_head = curr->next;
			else prev->next = curr->next;
			free(curr);
			return;
		}
		prev = curr;
		curr = curr->next;
	}
}

void add_macro(const char* name, const char* replacement, int is_func, char params[MAX_PARAMS][MAX_NAME_LEN], int param_cnt) {
	undefine_macro(name);

	MacroNode* node = (MacroNode*)calloc(1, sizeof(MacroNode));
	if (!node) {
		fprintf(stderr, "Preprocessor Error: Out of memory.\n");
		exit(1);
	}
	strncpy(node->name, name, MAX_NAME_LEN - 1);
	strncpy(node->replacement, replacement, MAX_LINE_LEN - 1);
	node->is_function_like = is_func;
	node->param_count = param_cnt;

	for (int i = 0; i < param_cnt; i++) {
		strcpy(node->param_names[i], params[i]);
	}

	node->next = macro_head;
	macro_head = node;
}

MacroNode* lookup_macro(const char* name) {
	MacroNode* curr = macro_head;
	while (curr) {
		if (strcmp(curr->name, name) == 0) return curr;
		curr = curr->next;
	}
	return NULL;
}

void free_preprocessor_table(void) {
	MacroNode* curr = macro_head;
	while (curr) {
		MacroNode* next = curr->next;
		free(curr);
		curr = next;
	}
	macro_head = NULL;
}

static int read_logical_line(FILE* src, char* out_buf, int max_len, int* out_start_line) {
	int total = 0;
	char phys[MAX_LINE_LEN];

	if (!fgets(phys, sizeof(phys), src)) {
		return 0; // EOF
	}

	active_line++;
	if (out_start_line) *out_start_line = active_line;

	while (1) {
		size_t len = strlen(phys);
		while (len > 0 && (phys[len - 1] == '\n' || phys[len - 1] == '\r')) {
			phys[--len] = '\0';
		}

		// Check if the physical line ends with a backslash '\'
		int has_splice = 0;
		if (len > 0 && phys[len - 1] == '\\') {
			phys[--len] = '\0';
			has_splice = 1;
		}

		if (total + (int)len >= max_len - 1) {
			len = (size_t)(max_len - 1 - total);
		}
		memcpy(out_buf + total, phys, len);
		total += (int)len;
		out_buf[total] = '\0';

		if (!has_splice) break;
		if (!fgets(phys, sizeof(phys), src)) break;
		active_line++;
	}

	return 1;
}

static int find_param_index(const char* tok, char params[MAX_PARAMS][MAX_NAME_LEN], int count) {
	for (int p = 0; p < count; p++) {
		if (strcmp(params[p], tok) == 0) {
			return p;
		}
	}
	return -1;
}

static int stringify_argument(const char* raw_arg, char* out, int max_out, int out_idx) {
	int start = 0;
	int end = (int)strlen(raw_arg);
	while (start < end && isspace((unsigned char)raw_arg[start])) start++;
	while (end > start && isspace((unsigned char)raw_arg[end - 1])) end--;

	if (out_idx < max_out) out[out_idx++] = '"';

	int in_str = 0;
	char quote_char = 0;
	int pending_space = 0;

	for (int i = start; i < end; i++) {
		char c = raw_arg[i];

		if (!in_str) {
			if (isspace((unsigned char)c)) {
				pending_space = 1;
				continue;
			}
			if (pending_space) {
				if (out_idx < max_out) out[out_idx++] = ' ';
				pending_space = 0;
			}
			if (c == '"' || c == '\'') {
				in_str = 1;
				quote_char = c;
				if (c == '"' && out_idx < max_out) out[out_idx++] = '\\';
				if (out_idx < max_out) out[out_idx++] = c;
			}
			else {
				if (out_idx < max_out) out[out_idx++] = c;
			}
		}
		else {
			if (c == '\\' && i + 1 < end) {
				if (out_idx < max_out) out[out_idx++] = '\\';
				if (out_idx < max_out) out[out_idx++] = '\\';
				i++;
				char next_c = raw_arg[i];
				if (next_c == '"' || next_c == '\\') {
					if (out_idx < max_out) out[out_idx++] = '\\';
				}
				if (out_idx < max_out) out[out_idx++] = next_c;
				continue;
			}
			if (c == quote_char) {
				in_str = 0;
				if (c == '"' && out_idx < max_out) out[out_idx++] = '\\';
				if (out_idx < max_out) out[out_idx++] = c;
			}
			else {
				if (out_idx < max_out) out[out_idx++] = c;
			}
		}
	}

	if (out_idx < max_out) out[out_idx++] = '"';
	return out_idx;
}

void expand_line(const char* input_line, char* output_line);

void replace_parameters(const char* rep_body, char params[MAX_PARAMS][MAX_NAME_LEN], char args[MAX_PARAMS][MAX_LINE_LEN], int count, char* output) {
	int i = 0, out_idx = 0;
	int len = (int)strlen(rep_body);
	int max_out = MAX_LINE_LEN * 2 - 1;

	while (i < len) {
		if (rep_body[i] == '"' || rep_body[i] == '\'') {
			char quote = rep_body[i];
			if (out_idx < max_out) output[out_idx++] = rep_body[i++];
			while (i < len && rep_body[i] != quote) {
				if (rep_body[i] == '\\' && i + 1 < len) {
					if (out_idx < max_out) output[out_idx++] = rep_body[i++];
				}
				if (out_idx < max_out) output[out_idx++] = rep_body[i++];
			}
			if (i < len && out_idx < max_out) output[out_idx++] = rep_body[i++];
			continue;
		}

		if (rep_body[i] == '#' && i + 1 < len && rep_body[i + 1] == '#') {
			while (out_idx > 0 && isspace((unsigned char)output[out_idx - 1])) {
				out_idx--;
			}
			i += 2;
			while (i < len && isspace((unsigned char)rep_body[i])) {
				i++;
			}

			if (i < len && (isalpha((unsigned char)rep_body[i]) || rep_body[i] == '_')) {
				char rhs_tok[MAX_NAME_LEN] = { 0 };
				int t_len = 0;
				while (i < len && (isalnum((unsigned char)rep_body[i]) || rep_body[i] == '_')) {
					if (t_len < MAX_NAME_LEN - 1) rhs_tok[t_len++] = rep_body[i];
					i++;
				}
				rhs_tok[t_len] = '\0';

				int p_idx = find_param_index(rhs_tok, params, count);
				if (p_idx != -1) {
					int arg_len = (int)strlen(args[p_idx]);
					for (int a = 0; a < arg_len; a++) {
						if (out_idx < max_out) output[out_idx++] = args[p_idx][a];
					}
				}
				else {
					for (int t = 0; t < t_len; t++) {
						if (out_idx < max_out) output[out_idx++] = rhs_tok[t];
					}
				}
			}
			continue;
		}

		if (rep_body[i] == '#') {
			int save_i = i;
			i++;
			while (i < len && isspace((unsigned char)rep_body[i])) {
				i++;
			}
			if (i < len && (isalpha((unsigned char)rep_body[i]) || rep_body[i] == '_')) {
				char p_tok[MAX_NAME_LEN] = { 0 };
				int t_len = 0;
				while (i < len && (isalnum((unsigned char)rep_body[i]) || rep_body[i] == '_')) {
					if (t_len < MAX_NAME_LEN - 1) p_tok[t_len++] = rep_body[i];
					i++;
				}
				p_tok[t_len] = '\0';

				int p_idx = find_param_index(p_tok, params, count);
				if (p_idx != -1) {
					out_idx = stringify_argument(args[p_idx], output, max_out, out_idx);
					continue;
				}
			}
			i = save_i;
			if (out_idx < max_out) output[out_idx++] = rep_body[i++];
			continue;
		}

		if (isalpha((unsigned char)rep_body[i]) || rep_body[i] == '_') {
			char tok[MAX_NAME_LEN] = { 0 };
			int t_len = 0;
			while (i < len && (isalnum((unsigned char)rep_body[i]) || rep_body[i] == '_')) {
				if (t_len < MAX_NAME_LEN - 1) tok[t_len++] = rep_body[i];
				i++;
			}
			tok[t_len] = '\0';

			int matched_param_idx = find_param_index(tok, params, count);
			if (matched_param_idx != -1) {
				int look = i;
				while (look < len && isspace((unsigned char)rep_body[look])) look++;
				int is_pasted = (look + 1 < len && rep_body[look] == '#' && rep_body[look + 1] == '#');

				if (is_pasted) {
					int arg_len = (int)strlen(args[matched_param_idx]);
					for (int a = 0; a < arg_len; a++) {
						if (out_idx < max_out) output[out_idx++] = args[matched_param_idx][a];
					}
				}
				else {
					char expanded_arg[MAX_LINE_LEN * 2] = { 0 };
					expand_line(args[matched_param_idx], expanded_arg);
					int arg_len = (int)strlen(expanded_arg);
					for (int a = 0; a < arg_len; a++) {
						if (out_idx < max_out) output[out_idx++] = expanded_arg[a];
					}
				}
			}
			else {
				for (int t = 0; t < t_len; t++) {
					if (out_idx < max_out) output[out_idx++] = tok[t];
				}
			}
		}
		else {
			if (out_idx < max_out) output[out_idx++] = rep_body[i];
			i++;
		}
	}
	output[out_idx] = '\0';
}

void expand_line(const char* input_line, char* output_line) {
	int i = 0, out_idx = 0;
	int line_len = (int)strlen(input_line);

	while (i < line_len) {
		if (input_line[i] == '"' || input_line[i] == '\'') {
			char quote = input_line[i];
			output_line[out_idx++] = input_line[i++];
			while (i < line_len && input_line[i] != quote) {
				if (input_line[i] == '\\' && i + 1 < line_len) output_line[out_idx++] = input_line[i++];
				output_line[out_idx++] = input_line[i++];
			}
			if (i < line_len) output_line[out_idx++] = input_line[i++];
			continue;
		}

		if (input_line[i] == '/' && i + 1 < line_len && input_line[i + 1] == '/') {
			while (i < line_len) output_line[out_idx++] = input_line[i++];
			break;
		}

		if (isalpha((unsigned char)input_line[i]) || input_line[i] == '_') {
			char token_buf[MAX_NAME_LEN] = { 0 };
			int tok_len = 0;

			while (i < line_len && (isalnum((unsigned char)input_line[i]) || input_line[i] == '_')) {
				if (tok_len < MAX_NAME_LEN - 1) token_buf[tok_len++] = input_line[i];
				i++;
			}
			token_buf[tok_len] = '\0';

			char predef_val[MAX_PATH_LEN * 2];
			if (try_expand_predefined(token_buf, predef_val, sizeof(predef_val))) {
				int plen = (int)strlen(predef_val);
				for (int p = 0; p < plen; p++) output_line[out_idx++] = predef_val[p];
				continue;
			}

			MacroNode* macro = lookup_macro(token_buf);
			if (macro) {
				if (macro->is_function_like) {
					int save_i = i;
					while (i < line_len && isspace((unsigned char)input_line[i])) i++;

					if (i < line_len && input_line[i] == '(') {
						i++;
						char extracted_args[MAX_PARAMS][MAX_LINE_LEN] = { 0 };
						int arg_cnt = 0;

						while (i < line_len && input_line[i] != ')' && arg_cnt < MAX_PARAMS) {
							while (i < line_len && isspace((unsigned char)input_line[i])) i++;

							int a_idx = 0;
							int brace_depth = 0;
							while (i < line_len && (brace_depth > 0 || (input_line[i] != ',' && input_line[i] != ')'))) {
								if (input_line[i] == '"' || input_line[i] == '\'') {
									char quote = input_line[i];
									if (a_idx < MAX_LINE_LEN - 1) extracted_args[arg_cnt][a_idx++] = input_line[i];
									i++;
									while (i < line_len && input_line[i] != quote) {
										if (input_line[i] == '\\' && i + 1 < line_len) {
											if (a_idx < MAX_LINE_LEN - 1) extracted_args[arg_cnt][a_idx++] = input_line[i];
											i++;
										}
										if (a_idx < MAX_LINE_LEN - 1) extracted_args[arg_cnt][a_idx++] = input_line[i];
										i++;
									}
									if (i < line_len) {
										if (a_idx < MAX_LINE_LEN - 1) extracted_args[arg_cnt][a_idx++] = input_line[i];
										i++;
									}
									continue;
								}
								if (input_line[i] == '(') brace_depth++;
								if (input_line[i] == ')') brace_depth--;

								if (a_idx < MAX_LINE_LEN - 1) {
									extracted_args[arg_cnt][a_idx++] = input_line[i];
								}
								i++;
							}
							extracted_args[arg_cnt][a_idx] = '\0';

							while (a_idx > 0 && isspace((unsigned char)extracted_args[arg_cnt][a_idx - 1])) {
								extracted_args[arg_cnt][--a_idx] = '\0';
							}

							if (a_idx > 0 || input_line[i] == ',') arg_cnt++;
							if (input_line[i] == ',') i++;
						}
						if (input_line[i] == ')') i++;

						char parameterized_text[MAX_LINE_LEN * 2] = { 0 };
						replace_parameters(macro->replacement, macro->param_names, extracted_args, macro->param_count, parameterized_text);

						char recursively_expanded[MAX_LINE_LEN * 2] = { 0 };
						expand_line(parameterized_text, recursively_expanded);

						int final_len = (int)strlen(recursively_expanded);
						for (int r = 0; r < final_len; r++) output_line[out_idx++] = recursively_expanded[r];
					}
					else {
						i = save_i;
						for (int t = 0; t < tok_len; t++) output_line[out_idx++] = token_buf[t];
					}
				}
				else {
					char pasted_replacement[MAX_LINE_LEN * 2] = { 0 };
					replace_parameters(macro->replacement, NULL, NULL, 0, pasted_replacement);
					char expanded_replacement[MAX_LINE_LEN * 2] = { 0 };
					expand_line(pasted_replacement, expanded_replacement);
					int rep_len = (int)strlen(expanded_replacement);
					for (int r = 0; r < rep_len; r++) output_line[out_idx++] = expanded_replacement[r];
				}
			}
			else {
				for (int t = 0; t < tok_len; t++) output_line[out_idx++] = token_buf[t];
			}
		}
		else {
			output_line[out_idx++] = input_line[i++];
		}
	}
	output_line[out_idx] = '\0';
}

static void strip_comments_in_expr(char* line) {
	int in_str = 0, in_chr = 0;
	for (int i = 0; line[i] != '\0'; i++) {
		if (!in_chr && line[i] == '"' && (i == 0 || line[i - 1] != '\\')) in_str = !in_str;
		else if (!in_str && line[i] == '\'' && (i == 0 || line[i - 1] != '\\')) in_chr = !in_chr;
		else if (!in_str && !in_chr) {
			if (line[i] == '/' && line[i + 1] == '/') {
				line[i] = '\0';
				break;
			}
			if (line[i] == '/' && line[i + 1] == '*') {
				int j = i + 2;
				while (line[j] != '\0' && !(line[j] == '*' && line[j + 1] == '/')) j++;
				if (line[j] == '\0') {
					line[i] = '\0';
					break;
				}
				memset(line + i, ' ', (size_t)(j + 2 - i));
				i = j + 1;
			}
		}
	}
}

static void resolve_defined_operators(const char* src, char* dst, int max_len) {
	int i = 0, out = 0;
	int len = (int)strlen(src);

	while (i < len && out < max_len - 2) {
		if (src[i] == '\'' || src[i] == '"') {
			char q = src[i];
			dst[out++] = src[i++];
			while (i < len && src[i] != q && out < max_len - 2) {
				if (src[i] == '\\' && i + 1 < len) dst[out++] = src[i++];
				dst[out++] = src[i++];
			}
			if (i < len && out < max_len - 2) dst[out++] = src[i++];
			continue;
		}

		if (isalpha((unsigned char)src[i]) || src[i] == '_') {
			int start = i;
			char ident[MAX_NAME_LEN] = { 0 };
			int ilen = 0;
			while (i < len && (isalnum((unsigned char)src[i]) || src[i] == '_')) {
				if (ilen < MAX_NAME_LEN - 1) ident[ilen++] = src[i];
				i++;
			}
			ident[ilen] = '\0';

			if (strcmp(ident, "defined") == 0) {
				while (i < len && isspace((unsigned char)src[i])) i++;
				int has_paren = 0;
				if (i < len && src[i] == '(') {
					has_paren = 1;
					i++;
					while (i < len && isspace((unsigned char)src[i])) i++;
				}

				char target[MAX_NAME_LEN] = { 0 };
				int tlen = 0;
				if (i < len && (isalpha((unsigned char)src[i]) || src[i] == '_')) {
					while (i < len && (isalnum((unsigned char)src[i]) || src[i] == '_')) {
						if (tlen < MAX_NAME_LEN - 1) target[tlen++] = src[i];
						i++;
					}
				}
				else {
					fprintf(stderr, "Preprocessor Error: Invalid identifier after 'defined'.\n");
					exit(1);
				}
				target[tlen] = '\0';

				if (has_paren) {
					while (i < len && isspace((unsigned char)src[i])) i++;
					if (i >= len || src[i] != ')') {
						fprintf(stderr, "Preprocessor Error: Missing ')' after defined(%s).\n", target);
						exit(1);
					}
					i++;
				}

				int is_def = (lookup_macro(target) != NULL) ||
					(strcmp(target, "__STDC__") == 0) ||
					(strcmp(target, "__LINE__") == 0) ||
					(strcmp(target, "__FILE__") == 0) ||
					(strcmp(target, "__DATE__") == 0) ||
					(strcmp(target, "__TIME__") == 0);
				dst[out++] = is_def ? '1' : '0';
				dst[out++] = ' ';
			}
			else {
				int copy_len = i - start;
				if (out + copy_len >= max_len - 1) copy_len = max_len - 1 - out;
				memcpy(dst + out, src + start, (size_t)copy_len);
				out += copy_len;
			}
		}
		else {
			dst[out++] = src[i++];
		}
	}
	dst[out] = '\0';
}

typedef struct {
	const char* p;
} ExprParser;

static void skip_ws(ExprParser* ep) {
	while (*ep->p && isspace((unsigned char)*ep->p)) ep->p++;
}

static long parse_if_ternary(ExprParser* ep);

static long parse_if_primary(ExprParser* ep) {
	skip_ws(ep);

	if (*ep->p == '(') {
		ep->p++;
		long val = parse_if_ternary(ep);
		skip_ws(ep);
		if (*ep->p != ')') {
			fprintf(stderr, "Preprocessor Error: Missing ')' in #if expression.\n");
			exit(1);
		}
		ep->p++;
		return val;
	}

	if (*ep->p == '\'') {
		ep->p++;
		long val = 0;
		if (*ep->p == '\\') {
			ep->p++;
			switch (*ep->p) {
			case 'n': val = '\n'; ep->p++; break;
			case 'r': val = '\r'; ep->p++; break;
			case 't': val = '\t'; ep->p++; break;
			case '0': val = '\0'; ep->p++; break;
			case '\\': val = '\\'; ep->p++; break;
			case '\'': val = '\''; ep->p++; break;
			case 'x': {
				ep->p++;
				while (isxdigit((unsigned char)*ep->p)) {
					int d = isdigit((unsigned char)*ep->p) ? (*ep->p - '0') : (tolower((unsigned char)*ep->p) - 'a' + 10);
					val = val * 16 + d;
					ep->p++;
				}
				break;
			}
			default: val = (unsigned char)*ep->p++; break;
			}
		}
		else if (*ep->p && *ep->p != '\'') {
			val = (unsigned char)*ep->p++;
		}
		if (*ep->p == '\'') ep->p++;
		return val;
	}

	if (isdigit((unsigned char)*ep->p)) {
		char* endp = NULL;
		unsigned long uval = strtoul(ep->p, &endp, 0);
		ep->p = endp;
		while (*ep->p == 'u' || *ep->p == 'U' || *ep->p == 'l' || *ep->p == 'L') {
			ep->p++;
		}
		return (long)uval;
	}

	if (isalpha((unsigned char)*ep->p) || *ep->p == '_') {
		while (isalnum((unsigned char)*ep->p) || *ep->p == '_') ep->p++;
		return 0;
	}

	fprintf(stderr, "Preprocessor Error: Unexpected token '%s' in #if expression.\n", ep->p);
	exit(1);
}

static long parse_if_unary(ExprParser* ep) {
	skip_ws(ep);
	if (*ep->p == '!') { ep->p++; return !parse_if_unary(ep); }
	if (*ep->p == '~') { ep->p++; return ~parse_if_unary(ep); }
	if (*ep->p == '+') { ep->p++; return +parse_if_unary(ep); }
	if (*ep->p == '-') { ep->p++; return -parse_if_unary(ep); }
	return parse_if_primary(ep);
}

static long parse_if_mul(ExprParser* ep) {
	long left = parse_if_unary(ep);
	while (1) {
		skip_ws(ep);
		if (*ep->p == '*') { ep->p++; left *= parse_if_unary(ep); }
		else if (*ep->p == '/') {
			ep->p++;
			long right = parse_if_unary(ep);
			if (right == 0) { fprintf(stderr, "Preprocessor Error: Division by zero in #if.\n"); exit(1); }
			left /= right;
		}
		else if (*ep->p == '%') {
			ep->p++;
			long right = parse_if_unary(ep);
			if (right == 0) { fprintf(stderr, "Preprocessor Error: Modulo by zero in #if.\n"); exit(1); }
			left %= right;
		}
		else break;
	}
	return left;
}

static long parse_if_add(ExprParser* ep) {
	long left = parse_if_mul(ep);
	while (1) {
		skip_ws(ep);
		if (*ep->p == '+') { ep->p++; left += parse_if_mul(ep); }
		else if (*ep->p == '-') { ep->p++; left -= parse_if_mul(ep); }
		else break;
	}
	return left;
}

static long parse_if_shift(ExprParser* ep) {
	long left = parse_if_add(ep);
	while (1) {
		skip_ws(ep);
		if (ep->p[0] == '<' && ep->p[1] == '<') { ep->p += 2; left <<= parse_if_add(ep); }
		else if (ep->p[0] == '>' && ep->p[1] == '>') { ep->p += 2; left >>= parse_if_add(ep); }
		else break;
	}
	return left;
}

static long parse_if_rel(ExprParser* ep) {
	long left = parse_if_shift(ep);
	while (1) {
		skip_ws(ep);
		if (ep->p[0] == '<' && ep->p[1] == '=') { ep->p += 2; left = (left <= parse_if_shift(ep)); }
		else if (ep->p[0] == '>' && ep->p[1] == '=') { ep->p += 2; left = (left >= parse_if_shift(ep)); }
		else if (ep->p[0] == '<' && ep->p[1] != '<') { ep->p += 1; left = (left < parse_if_shift(ep)); }
		else if (ep->p[0] == '>' && ep->p[1] != '>') { ep->p += 1; left = (left > parse_if_shift(ep)); }
		else break;
	}
	return left;
}

static long parse_if_eq(ExprParser* ep) {
	long left = parse_if_rel(ep);
	while (1) {
		skip_ws(ep);
		if (ep->p[0] == '=' && ep->p[1] == '=') { ep->p += 2; left = (left == parse_if_rel(ep)); }
		else if (ep->p[0] == '!' && ep->p[1] == '=') { ep->p += 2; left = (left != parse_if_rel(ep)); }
		else break;
	}
	return left;
}

static long parse_if_bitand(ExprParser* ep) {
	long left = parse_if_eq(ep);
	while (1) {
		skip_ws(ep);
		if (ep->p[0] == '&' && ep->p[1] != '&') { ep->p += 1; left &= parse_if_eq(ep); }
		else break;
	}
	return left;
}

static long parse_if_bitxor(ExprParser* ep) {
	long left = parse_if_bitand(ep);
	while (1) {
		skip_ws(ep);
		if (*ep->p == '^') { ep->p += 1; left ^= parse_if_bitand(ep); }
		else break;
	}
	return left;
}

static long parse_if_bitor(ExprParser* ep) {
	long left = parse_if_bitxor(ep);
	while (1) {
		skip_ws(ep);
		if (ep->p[0] == '|' && ep->p[1] != '|') { ep->p += 1; left |= parse_if_bitxor(ep); }
		else break;
	}
	return left;
}

static long parse_if_logand(ExprParser* ep) {
	long left = parse_if_bitor(ep);
	while (1) {
		skip_ws(ep);
		if (ep->p[0] == '&' && ep->p[1] == '&') {
			ep->p += 2;
			long right = parse_if_bitor(ep);
			left = (left != 0 && right != 0);
		}
		else break;
	}
	return left;
}

static long parse_if_logor(ExprParser* ep) {
	long left = parse_if_logand(ep);
	while (1) {
		skip_ws(ep);
		if (ep->p[0] == '|' && ep->p[1] == '|') {
			ep->p += 2;
			long right = parse_if_logand(ep);
			left = (left != 0 || right != 0);
		}
		else break;
	}
	return left;
}

static long parse_if_ternary(ExprParser* ep) {
	long cond = parse_if_logor(ep);
	skip_ws(ep);
	if (*ep->p == '?') {
		ep->p++;
		long t_val = parse_if_ternary(ep);
		skip_ws(ep);
		if (*ep->p != ':') {
			fprintf(stderr, "Preprocessor Error: Expected ':' in #if ternary expression.\n");
			exit(1);
		}
		ep->p++;
		long f_val = parse_if_ternary(ep);
		return cond ? t_val : f_val;
	}
	return cond;
}

static int evaluate_if_expression(const char* raw_expr) {
	char clean_expr[MAX_LINE_LEN] = { 0 };
	strncpy(clean_expr, raw_expr, MAX_LINE_LEN - 1);
	strip_comments_in_expr(clean_expr);

	char def_resolved[MAX_LINE_LEN * 2] = { 0 };
	resolve_defined_operators(clean_expr, def_resolved, sizeof(def_resolved));

	char expanded[MAX_LINE_LEN * 2] = { 0 };
	expand_line(def_resolved, expanded);
	strip_comments_in_expr(expanded);

	ExprParser ep = { expanded };
	long result = parse_if_ternary(&ep);
	skip_ws(&ep);
	if (*ep.p != '\0') {
		fprintf(stderr, "Preprocessor Error: Trailing tokens '%s' in #if expression.\n", ep.p);
		exit(1);
	}
	return (result != 0);
}

void process_file_stream(FILE* src, FILE* out, const char* current_dir, const char* current_filepath)
{
	char line_buffer[MAX_LINE_LEN];
	int start_line = 1;

	while (read_logical_line(src, line_buffer, sizeof(line_buffer), &start_line)) {
		char* walk = line_buffer;
		while (*walk && isspace((unsigned char)*walk)) walk++;

		if (*walk == '#') {
			walk++;
			while (*walk && isspace((unsigned char)*walk)) walk++;

			char directive[16] = { 0 };
			int chars_read = 0;
			if (sscanf(walk, "%15s%n", directive, &chars_read) != 1) {
				continue;
			}
			walk += chars_read;

			// 1. #include "..." and #include <...>
			if (strcmp(directive, "include") == 0) {
				if (!should_emit_code()) continue;

				while (*walk && isspace((unsigned char)*walk)) walk++;

				int is_angle = 0;
				char end_delim = '\0';
				if (*walk == '"') {
					is_angle = 0;
					end_delim = '"';
					walk++;
				}
				else if (*walk == '<') {
					is_angle = 1;
					end_delim = '>';
					walk++;
				}
				else {
					fprintf(stderr, "Preprocessor Error: Invalid #include syntax.\n");
					exit(1);
				}

				char* end_pos = strchr(walk, end_delim);
				if (!end_pos) {
					fprintf(stderr, "Preprocessor Error: Unterminated #include delimiter '%c'.\n", end_delim);
					exit(1);
				}

				char header_filename[MAX_PATH_LEN] = { 0 };
				size_t name_len = (size_t)(end_pos - walk);
				if (name_len == 0 || name_len >= MAX_PATH_LEN) {
					fprintf(stderr, "Preprocessor Error: Invalid header name in #include.\n");
					exit(1);
				}
				strncpy(header_filename, walk, name_len);
				header_filename[name_len] = '\0';

				char resolved_path[MAX_PATH_LEN] = { 0 };
				FILE* inc_file = open_include_file(header_filename, is_angle, current_dir, resolved_path, sizeof(resolved_path));
				if (!inc_file) {
					fprintf(stderr, "Preprocessor Error: Cannot open include header %c%s%c\n",
						is_angle ? '<' : '"', header_filename, end_delim);
					exit(1);
				}

				if (is_pragma_once_marked(resolved_path)) {
					fclose(inc_file);
					continue;
				}

				char next_dir[MAX_PATH_LEN] = { 0 };
				extract_parent_dir(resolved_path, next_dir, sizeof(next_dir));

				char prev_file[MAX_PATH_LEN];
				int prev_line = active_line;
				strcpy(prev_file, active_file);

				strncpy(active_file, resolved_path, MAX_PATH_LEN - 1);
				active_file[MAX_PATH_LEN - 1] = '\0';
				active_line = 0;

				process_file_stream(inc_file, out, next_dir, resolved_path);

				strcpy(active_file, prev_file);
				active_line = prev_line;

				fclose(inc_file);
				continue;
			}

			// 2. #if
			if (strcmp(directive, "if") == 0) {
				if (if_stack_top >= MAX_IF_DEPTH) {
					fprintf(stderr, "Preprocessor Error: Conditional nesting overflow.\n");
					exit(1);
				}
				int parent_ok = should_emit_code();
				int cond = parent_ok ? evaluate_if_expression(walk) : 0;
				if_stack[if_stack_top].parent_active = parent_ok;
				if_stack[if_stack_top].condition_met = cond;
				if_stack[if_stack_top].branch_taken = cond;
				if_stack[if_stack_top].else_seen = 0;
				if_stack_top++;
				continue;
			}

			// 3. #ifdef
			if (strcmp(directive, "ifdef") == 0) {
				if (if_stack_top >= MAX_IF_DEPTH) exit(1);
				char target_macro[MAX_NAME_LEN] = { 0 };
				sscanf(walk, "%63s", target_macro);
				int parent_ok = should_emit_code();
				int cond = parent_ok ? (lookup_macro(target_macro) != NULL) : 0;
				if_stack[if_stack_top].parent_active = parent_ok;
				if_stack[if_stack_top].condition_met = cond;
				if_stack[if_stack_top].branch_taken = cond;
				if_stack[if_stack_top].else_seen = 0;
				if_stack_top++;
				continue;
			}

			// 4. #ifndef
			if (strcmp(directive, "ifndef") == 0) {
				if (if_stack_top >= MAX_IF_DEPTH) exit(1);
				char target_macro[MAX_NAME_LEN] = { 0 };
				sscanf(walk, "%63s", target_macro);
				int parent_ok = should_emit_code();
				int cond = parent_ok ? (lookup_macro(target_macro) == NULL) : 0;
				if_stack[if_stack_top].parent_active = parent_ok;
				if_stack[if_stack_top].condition_met = cond;
				if_stack[if_stack_top].branch_taken = cond;
				if_stack[if_stack_top].else_seen = 0;
				if_stack_top++;
				continue;
			}

			// 5. #elif
			if (strcmp(directive, "elif") == 0) {
				if (if_stack_top == 0 || if_stack[if_stack_top - 1].else_seen) {
					fprintf(stderr, "Preprocessor Error: Misplaced #elif.\n");
					exit(1);
				}
				IfFrame* top = &if_stack[if_stack_top - 1];
				if (top->parent_active && !top->branch_taken) {
					int cond = evaluate_if_expression(walk);
					top->condition_met = cond;
					if (cond) top->branch_taken = 1;
				}
				else {
					top->condition_met = 0;
				}
				continue;
			}

			// 6. #else
			if (strcmp(directive, "else") == 0) {
				if (if_stack_top == 0 || if_stack[if_stack_top - 1].else_seen) {
					fprintf(stderr, "Preprocessor Error: Misplaced or duplicate #else.\n");
					exit(1);
				}
				IfFrame* top = &if_stack[if_stack_top - 1];
				top->else_seen = 1;
				top->condition_met = (top->parent_active && !top->branch_taken);
				top->branch_taken = 1;
				continue;
			}

			// 7. #endif
			if (strcmp(directive, "endif") == 0) {
				if (if_stack_top == 0) {
					fprintf(stderr, "Preprocessor Error: Unmatched #endif in %s at line %d.\n",
						active_file, active_line);
					exit(1);
				}
				if_stack_top--;
				continue;
			}

			// 8. #undef
			if (strcmp(directive, "undef") == 0) {
				if (!should_emit_code()) continue;
				char macro_to_drop[MAX_NAME_LEN] = { 0 };
				sscanf(walk, "%63s", macro_to_drop);
				undefine_macro(macro_to_drop);
				continue;
			}

			// 9. #define
			if (strcmp(directive, "define") == 0) {
				if (!should_emit_code()) continue;

				while (*walk && isspace((unsigned char)*walk)) walk++;

				char m_name[MAX_NAME_LEN] = { 0 };
				int n_read = 0;
				sscanf(walk, "%63[^ (]%n", m_name, &n_read);
				walk += n_read;

				int is_func = 0;
				char params[MAX_PARAMS][MAX_NAME_LEN] = { 0 };
				int param_cnt = 0;

				if (*walk == '(') {
					is_func = 1;
					walk++;
					while (*walk && *walk != ')') {
						while (*walk && (isspace((unsigned char)*walk) || *walk == ',')) walk++;
						if (*walk && *walk != ')') {
							char p_name[MAX_NAME_LEN] = { 0 };
							sscanf(walk, "%63[A-Za-z0-9_]%n", p_name, &n_read);
							walk += n_read;
							if (strlen(p_name) > 0 && param_cnt < MAX_PARAMS) {
								strcpy(params[param_cnt++], p_name);
							}
						}
					}
					if (*walk == ')') walk++;
				}

				char m_val[MAX_LINE_LEN] = { 0 };
				while (*walk && isspace((unsigned char)*walk)) walk++;
				strncpy(m_val, walk, MAX_LINE_LEN - 1);

				add_macro(m_name, m_val, is_func, params, param_cnt);
				continue;
			}

			// 10. #pragma once
			if (strcmp(directive, "pragma") == 0) {
				if (!should_emit_code()) continue;

				char pragma_arg[MAX_NAME_LEN] = { 0 };
				if (sscanf(walk, "%63s", pragma_arg) == 1 && strcmp(pragma_arg, "once") == 0) {
					if (current_filepath && current_filepath[0] != '\0') {
						mark_pragma_once(current_filepath);
					}
				}
				continue;
			}

			continue;
		}

		if (should_emit_code()) {
			if (strcmp(active_file, last_emitted_file) != 0 || start_line != last_emitted_line + 1) {
				char escaped_file[MAX_PATH_LEN * 2];
				format_escaped_file_literal(active_file, escaped_file, sizeof(escaped_file));
				fprintf(out, "#line %d %s\n", start_line, escaped_file);
				strncpy(last_emitted_file, active_file, MAX_PATH_LEN - 1);
				last_emitted_file[MAX_PATH_LEN - 1] = '\0';
			}
			char processed_line[MAX_LINE_LEN * 2] = { 0 };
			expand_line(line_buffer, processed_line);
			fprintf(out, "%s\n", processed_line);
			last_emitted_line = active_line;
		}
	}
}

int run_preprocessor(const char* input_filename, const char* output_filename) {
	FILE* src = fopen(input_filename, "r");
	if (!src) {
		fprintf(stderr, "Preprocessor Error: Could not open source file %s\n", input_filename);
		return 0;
	}
	FILE* out = fopen(output_filename, "w");
	if (!out) {
		fprintf(stderr, "Preprocessor Error: Could not generate preprocessed staging file %s\n", output_filename);
		fclose(src);
		return 0;
	}

	char root_dir[MAX_PATH_LEN] = { 0 };
	extract_parent_dir(input_filename, root_dir, sizeof(root_dir));

	if_stack_top = 0;
	pragma_once_count = 0;
	last_emitted_file[0] = '\0';
	last_emitted_line = -1;

	strncpy(active_file, input_filename, MAX_PATH_LEN - 1);
	active_file[MAX_PATH_LEN - 1] = '\0';
	active_line = 0;
	init_predefined_datetime();

	process_file_stream(src, out, root_dir, input_filename);

	if (if_stack_top > 0) {
		fprintf(stderr, "Preprocessor Error: Unclosed conditional compilation block. Missing #endif.\n");
		fclose(src);
		fclose(out);
		return 0;
	}

	fclose(src);
	fclose(out);
	free_preprocessor_table();
	return 1;
}
