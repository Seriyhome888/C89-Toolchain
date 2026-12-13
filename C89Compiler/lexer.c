#include "cc.h"
#include <ctype.h>

int lexer_line = 1;
char lexer_file[260] = "";

static FILE* src_file = NULL;
static int ch = ' ';

void init_lexer(FILE* src) {
	src_file = src;
	ch = fgetc(src_file);
	lexer_line = 1;
	lexer_file[0] = '\0';
}

static void stamp_token_loc(Token* tok) {
	tok->line = lexer_line;
	strncpy(tok->file, lexer_file, sizeof(tok->file) - 1);
	tok->file[sizeof(tok->file) - 1] = '\0';
}

static int parse_escape_sequence(void) {
	int esc = fgetc(src_file);
	if (esc == EOF) {
		fprintf(stderr, "Lexical Error: Unexpected EOF in escape sequence.\n");
		exit(1);
	}

	switch (esc) {
	case 'a':  ch = fgetc(src_file); return '\a';
	case 'b':  ch = fgetc(src_file); return '\b';
	case 'f':  ch = fgetc(src_file); return '\f';
	case 'n':  ch = fgetc(src_file); return '\n';
	case 'r':  ch = fgetc(src_file); return '\r';
	case 't':  ch = fgetc(src_file); return '\t';
	case 'v':  ch = fgetc(src_file); return '\v';
	case '\\': ch = fgetc(src_file); return '\\';
	case '\'': ch = fgetc(src_file); return '\'';
	case '"':  ch = fgetc(src_file); return '\"';
	case '?':  ch = fgetc(src_file); return '\?';

	case 'x': { // Hexadecimal escape: \xHH...
		int val = 0;
		int digits = 0;
		ch = fgetc(src_file);
		while (isxdigit((unsigned char)ch)) {
			int d = isdigit((unsigned char)ch) ? (ch - '0') : (tolower((unsigned char)ch) - 'a' + 10);
			val = (val * 16) + d;
			digits++;
			ch = fgetc(src_file);
		}
		if (digits == 0) {
			fprintf(stderr, "Lexical Error: \\x used with no following hex digits.\n");
			exit(1);
		}
		return val & 0xFF;
	}

	default:
		// Octal escape: \OOO (up to 3 octal digits: 0-7)
		if (esc >= '0' && esc <= '7') {
			int val = esc - '0';
			int count = 1;
			ch = fgetc(src_file);
			while (count < 3 && ch >= '0' && ch <= '7') {
				val = (val * 8) + (ch - '0');
				count++;
				ch = fgetc(src_file);
			}
			return val & 0xFF;
		}
		// Unknown escape fallback
		ch = fgetc(src_file);
		return esc;
	}
}

Token next_token(void) {
	Token tok;
	memset(&tok, 0, sizeof(tok));

	while (1) {
		while (isspace((unsigned char)ch)) {
			if (ch == '\n') lexer_line++;
			ch = fgetc(src_file);
		}

		if (ch == EOF) {
			tok.type = TOKEN_EOF;
			stamp_token_loc(&tok);
			return tok;
		}

		// Handle preprocessor #line synchronization directives
		if (ch == '#') {
			char dir_buf[512];
			int dlen = 0;
			while (ch != '\n' && ch != EOF) {
				if (dlen < (int)sizeof(dir_buf) - 1) dir_buf[dlen++] = (char)ch;
				ch = fgetc(src_file);
			}
			dir_buf[dlen] = '\0';

			const char* p = dir_buf + 1;
			while (*p == ' ' || *p == '\t') p++;
			if (strncmp(p, "line", 4) == 0 && (p[4] == ' ' || p[4] == '\t')) p += 4;
			int parsed_line = 0;
			if (sscanf(p, "%d", &parsed_line) == 1 && parsed_line > 0) {
				lexer_line = parsed_line;
				const char* q = strchr(p, '"');
				if (q) {
					q++;
					int fi = 0;
					while (*q && *q != '"' && fi < (int)sizeof(lexer_file) - 1) {
						if (*q == '\\' && q[1] != '\0') q++;
						lexer_file[fi++] = *q++;
					}
					lexer_file[fi] = '\0';
				}
				if (ch == '\n') {
					ch = fgetc(src_file);
				}
			}
			continue;
		}

		if (ch == '/') {
			int next_ch = fgetc(src_file);

			if (next_ch == '*') { // Block Comment /* */
				int closed = 0;
				ch = fgetc(src_file);
				while (ch != EOF) {
					if (ch == '\n') lexer_line++;
					if (ch == '*') {
						ch = fgetc(src_file);
						if (ch == '/') { closed = 1; ch = fgetc(src_file); break; }
					}
					else {
						ch = fgetc(src_file);
					}
				}
				if (!closed) {
					fprintf(stderr, "Lexical Error: Unexpected EOF inside block comment.\n");
					exit(1);
				}
				continue;
			}

			else if (next_ch == '/') { // Line Comment //
				while (ch != '\n' && ch != EOF) ch = fgetc(src_file);
				continue;
			}
			else {
				ungetc(next_ch, src_file);
				ch = fgetc(src_file);
				stamp_token_loc(&tok);
				if (ch == '=') { tok.type = TOKEN_DIV_ASSIGN; ch = fgetc(src_file); }
				else { tok.type = TOKEN_SLASH; }
				return tok;
			}
		}
		break;
	}

	stamp_token_loc(&tok);

	if (ch == '"') { // String Literals (with C89 adjacent literal concatenation)
		int len = 0;
		while (1) {
			ch = fgetc(src_file);
			while (ch != '"' && ch != EOF) {
				if (ch == '\\') {
					int decoded = parse_escape_sequence();
					if (len < 511) tok.lexeme[len++] = (char)decoded;
					continue;
				}
				if (len < 511) tok.lexeme[len++] = (char)ch;
				ch = fgetc(src_file);
			}
			if (ch != '"') {
				fprintf(stderr, "Lexical Error: Unterminated string literal.\n");
				exit(1);
			}
			ch = fgetc(src_file);

			long snap_pos = ftell(src_file);
			int snap_ch = ch;
			int snap_line = lexer_line;
			int found_next_str = 0;
			while (1) {
				while (isspace((unsigned char)ch)) {
					if (ch == '\n') lexer_line++;
					ch = fgetc(src_file);
				}
				if (ch == '/') {
					int nch = fgetc(src_file);
					if (nch == '*') {
						int closed = 0;
						ch = fgetc(src_file);
						while (ch != EOF) {
							if (ch == '\n') lexer_line++;
							if (ch == '*') {
								ch = fgetc(src_file);
								if (ch == '/') { closed = 1; ch = fgetc(src_file); break; }
							}
							else {
								ch = fgetc(src_file);
							}
						}
						if (!closed) {
							fprintf(stderr, "Lexical Error: Unexpected EOF inside block comment.\n");
							exit(1);
						}
						continue;
					}
					else if (nch == '/') {
						while (ch != '\n' && ch != EOF) ch = fgetc(src_file);
						continue;
					}
					break;
				}
				if (ch == '"') found_next_str = 1;
				break;
			}
			if (!found_next_str) {
				fseek(src_file, snap_pos, SEEK_SET);
				ch = snap_ch;
				lexer_line = snap_line;
				break;
			}
		}
		tok.lexeme[len] = '\0';
		tok.int_val = len; // Preserve exact byte length including embedded '\0'
		tok.type = TOKEN_STRING;
		return tok;
	}

	if (isalpha((unsigned char)ch) || ch == '_') { // Identifiers / Keywords
		int len = 0;
		while (isalnum((unsigned char)ch) || ch == '_') {
			if (len < 63) tok.lexeme[len++] = (char)ch;
			ch = fgetc(src_file);
		}
		tok.lexeme[len] = '\0';

		if (strcmp(tok.lexeme, "if") == 0) tok.type = TOKEN_IF;
		else if (strcmp(tok.lexeme, "else") == 0) tok.type = TOKEN_ELSE;
		else if (strcmp(tok.lexeme, "while") == 0) tok.type = TOKEN_WHILE;
		else if (strcmp(tok.lexeme, "do") == 0) tok.type = TOKEN_DO;
		else if (strcmp(tok.lexeme, "for") == 0) tok.type = TOKEN_FOR;
		else if (strcmp(tok.lexeme, "break") == 0) tok.type = TOKEN_BREAK;
		else if (strcmp(tok.lexeme, "continue") == 0) tok.type = TOKEN_CONTINUE;
		else if (strcmp(tok.lexeme, "struct") == 0) tok.type = TOKEN_STRUCT;
		else if (strcmp(tok.lexeme, "union") == 0) tok.type = TOKEN_UNION;
		else if (strcmp(tok.lexeme, "return") == 0) tok.type = TOKEN_RETURN;
		else if (strcmp(tok.lexeme, "void") == 0) tok.type = TOKEN_VOID;
		else if (strcmp(tok.lexeme, "char") == 0) tok.type = TOKEN_CHAR;
		else if (strcmp(tok.lexeme, "switch") == 0) tok.type = TOKEN_SWITCH;   
		else if (strcmp(tok.lexeme, "case") == 0) tok.type = TOKEN_CASE;       
		else if (strcmp(tok.lexeme, "default") == 0) tok.type = TOKEN_DEFAULT; 
		else if (strcmp(tok.lexeme, "typedef") == 0) tok.type = TOKEN_TYPEDEF;
		else if (strcmp(tok.lexeme, "sizeof") == 0) tok.type = TOKEN_SIZEOF;
		else if (strcmp(tok.lexeme, "static") == 0) tok.type = TOKEN_STATIC;
		else if (strcmp(tok.lexeme, "extern") == 0) tok.type = TOKEN_EXTERN;
		else if (strcmp(tok.lexeme, "auto") == 0) tok.type = TOKEN_AUTO;
		else if (strcmp(tok.lexeme, "register") == 0) tok.type = TOKEN_REGISTER;
		else if (strcmp(tok.lexeme, "enum") == 0) tok.type = TOKEN_ENUM;
		else if (strcmp(tok.lexeme, "int") == 0) tok.type = TOKEN_INT;
		else if (strcmp(tok.lexeme, "short") == 0) tok.type = TOKEN_SHORT;
		else if (strcmp(tok.lexeme, "long") == 0) tok.type = TOKEN_LONG;
		else if (strcmp(tok.lexeme, "signed") == 0) tok.type = TOKEN_SIGNED;
		else if (strcmp(tok.lexeme, "unsigned") == 0) tok.type = TOKEN_UNSIGNED;
		else if (strcmp(tok.lexeme, "float") == 0) tok.type = TOKEN_FLOAT;
		else if (strcmp(tok.lexeme, "double") == 0) tok.type = TOKEN_DOUBLE;
		else if (strcmp(tok.lexeme, "const") == 0) tok.type = TOKEN_CONST;
		else if (strcmp(tok.lexeme, "volatile") == 0) tok.type = TOKEN_VOLATILE;
		else if (strcmp(tok.lexeme, "__stdcall") == 0 || strcmp(tok.lexeme, "_stdcall") == 0) tok.type = TOKEN_STDCALL;
		else if (strcmp(tok.lexeme, "goto") == 0) tok.type = TOKEN_GOTO;
		else tok.type = TOKEN_IDENT;
		return tok;
	}

	if (isdigit((unsigned char)ch)) {
		int i = 0;

		if (ch == '0') {
			tok.lexeme[i++] = (char)ch;
			ch = fgetc(src_file);

			if (ch == 'x' || ch == 'X') {
				tok.lexeme[i++] = (char)ch;
				ch = fgetc(src_file);

				if (!isxdigit((unsigned char)ch)) {
					fprintf(stderr, "Lexical Error: Invalid hexadecimal literal (no digits after 0x).\n");
					exit(1);
				}

				unsigned int uval = 0;
				while (isxdigit((unsigned char)ch)) {
					int d = isdigit((unsigned char)ch)
						? (ch - '0')
						: (tolower((unsigned char)ch) - 'a' + 10);
					uval = (uval * 16u) + (unsigned int)d;
					if (i < 500) tok.lexeme[i++] = (char)ch;
					ch = fgetc(src_file);
				}

				int has_u = 0, has_l = 0;
				while (ch == 'u' || ch == 'U' || ch == 'l' || ch == 'L') {
					if ((ch == 'u' || ch == 'U') && !has_u) has_u = 1;
					else if ((ch == 'l' || ch == 'L') && !has_l) has_l = 1;
					else {
						fprintf(stderr, "Lexical Error: Invalid integer suffix on hex literal.\n");
						exit(1);
					}
					if (i < 500) tok.lexeme[i++] = (char)ch;
					ch = fgetc(src_file);
				}

				tok.lexeme[i] = '\0';
				tok.type = TOKEN_INT_LIT;
				tok.int_val = (int)uval;
				tok.is_unsigned = (has_u || uval > 0x7FFFFFFFu) ? 1 : 0;
				return tok;
			}
		}

		while (isdigit((unsigned char)ch)) {
			if (i < 500) tok.lexeme[i++] = (char)ch;
			ch = fgetc(src_file);
		}

		int is_float = 0;

		if (ch == '.') {
			is_float = 1;
			if (i < 500) tok.lexeme[i++] = (char)ch;
			ch = fgetc(src_file);
			while (isdigit((unsigned char)ch)) {
				if (i < 500) tok.lexeme[i++] = (char)ch;
				ch = fgetc(src_file);
			}
		}

		if (ch == 'e' || ch == 'E') {
			is_float = 1;
			if (i < 500) tok.lexeme[i++] = (char)ch;
			ch = fgetc(src_file);
			if (ch == '+' || ch == '-') {
				if (i < 500) tok.lexeme[i++] = (char)ch;
				ch = fgetc(src_file);
			}
			if (!isdigit((unsigned char)ch)) {
				fprintf(stderr, "Lexical Error: Exponent has no digits.\n");
				exit(1);
			}
			while (isdigit((unsigned char)ch)) {
				if (i < 500) tok.lexeme[i++] = (char)ch;
				ch = fgetc(src_file);
			}
		}

		if (is_float) {
			tok.lexeme[i] = '\0';
			tok.float_val = atof(tok.lexeme);
			tok.type = TOKEN_DOUBLE_LIT;

			if (ch == 'f' || ch == 'F' || ch == 'l' || ch == 'L') {
				if (ch == 'f' || ch == 'F') tok.type = TOKEN_FLOAT_LIT;
				if (i < 500) tok.lexeme[i++] = (char)ch;
				tok.lexeme[i] = '\0';
				ch = fgetc(src_file);
			}
			return tok;
		}

		tok.lexeme[i] = '\0';
		unsigned int uval = 0;

		if (tok.lexeme[0] == '0' && i > 1) {
			for (int k = 1; k < i; k++) {
				if (tok.lexeme[k] < '0' || tok.lexeme[k] > '7') {
					fprintf(stderr, "Lexical Error: Invalid digit '%c' in octal constant '%s'.\n",
						tok.lexeme[k], tok.lexeme);
					exit(1);
				}
				uval = (uval * 8u) + (unsigned int)(tok.lexeme[k] - '0');
			}
		}
		else {
			for (int k = 0; k < i; k++) {
				uval = (uval * 10u) + (unsigned int)(tok.lexeme[k] - '0');
			}
		}

		int has_u = 0, has_l = 0;
		while (ch == 'u' || ch == 'U' || ch == 'l' || ch == 'L') {
			if ((ch == 'u' || ch == 'U') && !has_u) has_u = 1;
			else if ((ch == 'l' || ch == 'L') && !has_l) has_l = 1;
			else {
				fprintf(stderr, "Lexical Error: Invalid integer suffix on constant.\n");
				exit(1);
			}
			if (i < 500) tok.lexeme[i++] = (char)ch;
			ch = fgetc(src_file);
		}
		tok.lexeme[i] = '\0';

		tok.type = TOKEN_INT_LIT;
		tok.int_val = (int)uval;
		tok.is_unsigned = (has_u || uval > 0x7FFFFFFFu) ? 1 : 0;
		return tok;
	}

	switch (ch) {
	case '\'': {
		ch = fgetc(src_file);
		if (ch == '\'' || ch == '\n' || ch == EOF) {
			fprintf(stderr, "Lexical Error: Empty or invalid character literal.\n");
			exit(1);
		}

		int char_val = 0;
		if (ch == '\\') {
			char_val = parse_escape_sequence();
		}
		else {
			char_val = (unsigned char)ch;
			ch = fgetc(src_file);
		}

		if (ch != '\'') {
			fprintf(stderr, "Lexical Error: Multi-character or unterminated character constant.\n");
			exit(1);
		}
		ch = fgetc(src_file);

		tok.type = TOKEN_INT_LIT;
		tok.int_val = char_val;
		snprintf(tok.lexeme, sizeof(tok.lexeme), "%d", char_val);
		return tok;
	}

	case '+':
		ch = fgetc(src_file);
		if (ch == '+') { tok.type = TOKEN_INC; ch = fgetc(src_file); }
		else if (ch == '=') { tok.type = TOKEN_ADD_ASSIGN; ch = fgetc(src_file); }
		else { tok.type = TOKEN_PLUS; }
		break;

	case '*':
		ch = fgetc(src_file);
		if (ch == '=') { tok.type = TOKEN_MUL_ASSIGN; ch = fgetc(src_file); }
		else { tok.type = TOKEN_STAR; }
		break;

	case '%':
		ch = fgetc(src_file);
		if (ch == '=') { tok.type = TOKEN_MOD_ASSIGN; ch = fgetc(src_file); }
		else { tok.type = TOKEN_PERCENT; }
		break;

	case '!':
		ch = fgetc(src_file);
		if (ch == '=') { tok.type = TOKEN_NOT_EQUAL; ch = fgetc(src_file); }
		else { tok.type = TOKEN_NOT; }
		break;

	case '&':
		ch = fgetc(src_file);
		if (ch == '&') { tok.type = TOKEN_LOGAND; ch = fgetc(src_file); }
		else if (ch == '=') { tok.type = TOKEN_AND_ASSIGN; ch = fgetc(src_file); }
		else { tok.type = TOKEN_AMP; }
		break;

	case '|':
		ch = fgetc(src_file);
		if (ch == '|') { tok.type = TOKEN_LOGOR; ch = fgetc(src_file); }
		else if (ch == '=') { tok.type = TOKEN_OR_ASSIGN; ch = fgetc(src_file); }
		else { tok.type = TOKEN_BITOR; }
		break;

	case '^':
		ch = fgetc(src_file);
		if (ch == '=') { tok.type = TOKEN_XOR_ASSIGN; ch = fgetc(src_file); }
		else { tok.type = TOKEN_BITXOR; }
		break;

	case '~':
		tok.type = TOKEN_BITNOT;
		ch = fgetc(src_file);
		break;

	case '?':
		tok.type = TOKEN_QUESTION;
		ch = fgetc(src_file);
		break;

	case ':': tok.type = TOKEN_COLON; ch = fgetc(src_file); break;
	case ';': tok.type = TOKEN_SEMI; ch = fgetc(src_file); break;
	case ',': tok.type = TOKEN_COMMA; ch = fgetc(src_file); break;

	case '.':
	{
		int next1 = fgetc(src_file);
		if (isdigit((unsigned char)next1)) {
			int i = 0;
			tok.lexeme[i++] = '.';
			ch = next1;
			while (isdigit((unsigned char)ch)) {
				if (i < 500) tok.lexeme[i++] = (char)ch;
				ch = fgetc(src_file);
			}
			if (ch == 'e' || ch == 'E') {
				if (i < 500) tok.lexeme[i++] = (char)ch;
				ch = fgetc(src_file);
				if (ch == '+' || ch == '-') {
					if (i < 500) tok.lexeme[i++] = (char)ch;
					ch = fgetc(src_file);
				}
				if (!isdigit((unsigned char)ch)) {
					fprintf(stderr, "Lexical Error: Exponent has no digits.\n");
					exit(1);
				}
				while (isdigit((unsigned char)ch)) {
					if (i < 500) tok.lexeme[i++] = (char)ch;
					ch = fgetc(src_file);
				}
			}
			tok.lexeme[i] = '\0';
			tok.float_val = atof(tok.lexeme);
			tok.type = TOKEN_DOUBLE_LIT;
			if (ch == 'f' || ch == 'F' || ch == 'l' || ch == 'L') {
				if (ch == 'f' || ch == 'F') tok.type = TOKEN_FLOAT_LIT;
				if (i < 500) tok.lexeme[i++] = (char)ch;
				tok.lexeme[i] = '\0';
				ch = fgetc(src_file);
			}
			return tok;
		}
		if (next1 == '.') {
			int next2 = fgetc(src_file);
			if (next2 == '.') {
				tok.type = TOKEN_ELLIPSIS;
				strcpy(tok.lexeme, "...");
				ch = fgetc(src_file);
				return tok;
			}
			ungetc(next2, src_file);
		}
		ungetc(next1, src_file);
		tok.type = TOKEN_PERIOD;
		ch = fgetc(src_file);
		break;
	}

	case '(': tok.type = TOKEN_LPAREN; ch = fgetc(src_file); break;
	case ')': tok.type = TOKEN_RPAREN; ch = fgetc(src_file); break;
	case '{': tok.type = TOKEN_LBRACE; ch = fgetc(src_file); break;
	case '}': tok.type = TOKEN_RBRACE; ch = fgetc(src_file); break;
	case '[': tok.type = TOKEN_LBRACKET; ch = fgetc(src_file); break;
	case ']': tok.type = TOKEN_RBRACKET; ch = fgetc(src_file); break;

	case '<':
		ch = fgetc(src_file);
		if (ch == '<') {
			ch = fgetc(src_file);
			if (ch == '=') { tok.type = TOKEN_LSHIFT_ASSIGN; ch = fgetc(src_file); }
			else { tok.type = TOKEN_LSHIFT; }
		}
		else if (ch == '=') { tok.type = TOKEN_LESS_EQUAL; ch = fgetc(src_file); }
		else { tok.type = TOKEN_LESS; }
		break;

	case '>':
		ch = fgetc(src_file);
		if (ch == '>') {
			ch = fgetc(src_file);
			if (ch == '=') { tok.type = TOKEN_RSHIFT_ASSIGN; ch = fgetc(src_file); }
			else { tok.type = TOKEN_RSHIFT; }
		}
		else if (ch == '=') { tok.type = TOKEN_GREATER_EQUAL; ch = fgetc(src_file); }
		else { tok.type = TOKEN_GREATER; }
		break;

	case '-':
		ch = fgetc(src_file);
		if (ch == '-') { tok.type = TOKEN_DEC; ch = fgetc(src_file); }
		else if (ch == '>') { tok.type = TOKEN_ARROW; ch = fgetc(src_file); }
		else if (ch == '=') { tok.type = TOKEN_SUB_ASSIGN; ch = fgetc(src_file); }
		else tok.type = TOKEN_MINUS;
		break;

	case '=':
		ch = fgetc(src_file);
		if (ch == '=') { tok.type = TOKEN_EQUAL; ch = fgetc(src_file); }
		else tok.type = TOKEN_ASSIGN;
		break;
	default:
		fprintf(stderr, "Lexical Error (%s:%d): Unknown character: %c\n", lexer_file, lexer_line, ch);
		exit(1);
	}
	return tok;
}

// --- PRECISE LEXER STREAM LOOKAHEAD ENGINE ---
Token peek_next_token(void) {
	long original_file_pos = ftell(src_file);
	int original_ch = ch;
	int original_line = lexer_line;
	char original_file[260];
	strcpy(original_file, lexer_file);

	Token peeked_token = next_token();

	fseek(src_file, original_file_pos, SEEK_SET);
	ch = original_ch;
	lexer_line = original_line;
	strcpy(lexer_file, original_file);

	return peeked_token;
}
