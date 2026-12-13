#ifndef _STDIO_H
#define _STDIO_H

#ifndef NULL
#define NULL ((void*)0)
#endif

#define EOF (-1)
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2

typedef void FILE;
typedef unsigned int size_t;

extern void* __acrt_iob_func(int index);
#define stdin  (__acrt_iob_func(0))
#define stdout (__acrt_iob_func(1))
#define stderr (__acrt_iob_func(2))

int printf(const char* fmt, ...);
int fprintf(FILE* stream, const char* fmt, ...);
int sprintf(char* buf, const char* fmt, ...);
int snprintf(char* buf, size_t max_len, const char* fmt, ...);
int scanf(const char* fmt, ...);
int sscanf(const char* src, const char* fmt, ...);
int fscanf(FILE* stream, const char* fmt, ...);

int putchar(int ch);
int puts(const char* s);
int getchar(void);

FILE* fopen(const char* path, const char* mode);
int fclose(FILE* stream);
int fflush(FILE* stream);
size_t fread(void* ptr, size_t size, size_t count, FILE* stream);
size_t fwrite(const void* ptr, size_t size, size_t count, FILE* stream);
int fgetc(FILE* stream);
int fputc(int ch, FILE* stream);
char* fgets(char* buf, int n, FILE* stream);
int fputs(const char* s, FILE* stream);
int fseek(FILE* stream, long offset, int origin);
long ftell(FILE* stream);
int feof(FILE* stream);
void rewind(FILE* stream);
int remove(const char* path);
int rename(const char* old_name, const char* new_name);
void perror(const char* msg);

#endif
