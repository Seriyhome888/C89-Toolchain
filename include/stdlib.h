#ifndef _STDLIB_H
#define _STDLIB_H

#ifndef NULL
#define NULL ((void*)0)
#endif

#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1
#define RAND_MAX 32767

typedef unsigned int size_t;

void* malloc(size_t size);
void* calloc(size_t count, size_t size);
void* realloc(void* ptr, size_t size);
void free(void* ptr);

void exit(int status);
void abort(void);

int atoi(const char* str);
long atol(const char* str);
double atof(const char* str);
long strtol(const char* str, char** endptr, int base);
unsigned long strtoul(const char* str, char** endptr, int base);

int abs(int n);
long labs(long n);
int rand(void);
void srand(unsigned int seed);
int system(const char* command);
char* getenv(const char* name);

#endif
