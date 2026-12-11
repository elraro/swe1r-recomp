#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <wctype.h>

#include "types.h"

int c__close(int fd) { return close(fd); }
long c__filelength(int fd) { struct stat st; if (fstat(fd, &st) != 0) return -1; return (long)st.st_size; }
int c__open(const char* filename, int oflag)
{
    int flags = 0;
    /* MSVC O_RDONLY=0 O_WRONLY=1 O_RDWR=2 O_CREAT=0x0100 O_TRUNC=0x0200 O_BINARY=0x8000 */
    int acc = oflag & 3;
    if (acc == 1) flags |= O_WRONLY;
    else if (acc == 2) flags |= O_RDWR;
    else flags |= O_RDONLY;
    if (oflag & 0x0100) flags |= O_CREAT;
    if (oflag & 0x0200) flags |= O_TRUNC;
    if (oflag & 0x0400) flags |= O_APPEND;
    return open(filename, flags, 0644);
}
int c__sopen(const char* filename, int oflag, int shflag, int pmode)
{ (void)shflag; (void)pmode; return c__open(filename, oflag); }
int c__isctype(int c, int desc) { (void)desc; return isalnum(c) || c == '_'; }
int c_tolower(int c) { return tolower(c); }
void c__fpmath(void) {}
long c__ftol(double f) { return (long)f; }
void c_exit(int status) { exit(status); }
double c_atof(const char* str) { return atof(str); }
long c_atol(const char* str) { return atol(str); }
int c_atoi(const char* str) { return atoi(str); }
void* c_bsearch(const void* key, const void* base, size_t nmemb, size_t size, int (*compar)(const void*, const void*))
{ return (void*)bsearch(key, base, nmemb, size, compar); }
void* c_calloc(size_t num_elements, size_t element_size) { return calloc(num_elements, element_size); }
void c_free(void* ptr) { free(ptr); }
void* c_malloc(size_t size) { return malloc(size); }
void* c_realloc(void* ptr, size_t size) { return realloc(ptr, size); }
void c_qsort(void* base, size_t nmemb, size_t size, int (*compar)(const void*, const void*)) { qsort(base, nmemb, size, compar); }

static unsigned long c_holdrand = 1;
int c_rand(void) { c_holdrand = c_holdrand * 214013UL + 2531011UL; return (int)((c_holdrand >> 16) & 0x7fff); }

void c__amsg_exit(int status, const char* msg)
{
    fprintf(stderr, "_amsg_exit(%d): %s\n", status, msg ? msg : "");
    exit(255);
}

/* Minimal _findfirst/_findnext stubs (not fully compatible, but enough to avoid crash) */
intptr_t c__findfirst(const char* filespec, void* fileinfo) { (void)filespec; (void)fileinfo; return -1; }
int c__findclose(intptr_t handle) { (void)handle; return 0; }
int c__findnext(intptr_t handle, void* fileinfo) { (void)handle; (void)fileinfo; return -1; }

int c__snprintf(char* buffer, size_t count, char* format, ...)
{
    va_list ap; va_start(ap, format); int r = vsnprintf(buffer, count, format, ap); va_end(ap); return r;
}
int c__snwprintf(wchar_t* buffer, size_t count, const wchar_t* format, ...)
{
    /* minimal: format not actually processed for wide strings in our stub */
    (void)format;
    if (buffer && count) buffer[0] = 0;
    return 0;
}
int c__vsnwprintf(wchar_t* buffer, size_t count, const wchar_t* format, va_list arg)
{
    (void)format; (void)arg;
    if (buffer && count) buffer[0] = 0;
    return 0;
}

int c__vsnprintf(char* s, size_t n, const char* format, va_list arg) { return vsnprintf(s, n, format, arg); }

int c_fclose(FILE* stream) { return fclose(stream); }
int c_feof(FILE* stream) { return feof(stream); }
char* c_fgets(char* str, int n, FILE* stream) { return fgets(str, n, stream); }
static const char* port_norm_path(const char* path, char* buf, size_t bufsize)
{
    if (!path) return path;
    size_t n = strlen(path);
    if (n >= bufsize) return path; /* too long, use as-is */
    /* skip leading .\ or ./ */
    const char* p = path;
    if (p[0] == '.' && (p[1] == '\\' || p[1] == '/')) p += 2;
    size_t j = 0;
    for (size_t i = 0; p[i] && j + 1 < bufsize; i++) {
        char c = p[i];
        if (c == '\\') c = '/';
        buf[j++] = c;
    }
    buf[j] = 0;
    return buf;
}
FILE* c_fopen(const char* filename, const char* mode) {
    char buf[1024];
    return fopen(port_norm_path(filename, buf, sizeof(buf)), mode);
}
/* Text-mode fgetws on Windows: reads a line of the file's 8-bit characters, widened. */
wchar_t* c_fgetws(wchar_t* ws, int num, FILE* stream)
{
    int i = 0, c = EOF;
    if (!ws || num <= 0) return NULL;
    while (i < num - 1 && (c = fgetc(stream)) != EOF) {
        if (c == '\r') continue;
        ws[i++] = (wchar_t)(unsigned char)c;
        if (c == '\n') break;
    }
    if (i == 0 && c == EOF) return NULL;
    ws[i] = 0;
    return ws;
}
size_t c_fread(void* ptr, size_t size, size_t nmemb, FILE* stream) { return fread(ptr, size, nmemb, stream); }
int c_fseek(FILE* stream, long int offset, int origin) { return fseek(stream, offset, origin); }
long c_ftell(FILE* stream) { return ftell(stream); }
size_t c_fwrite(const void* ptr, size_t size, size_t nmemb, FILE* stream) { return fwrite(ptr, size, nmemb, stream); }
int c_fflush(FILE* stream) { return fflush(stream); }
int c_fprintf(FILE* stream, const char* format, ...) { va_list ap; va_start(ap, format); int r = vfprintf(stream, format, ap); va_end(ap); return r; }
int c_sprintf(char* str, const char* format, ...) { va_list ap; va_start(ap, format); int r = vsprintf(str, format, ap); va_end(ap); return r; }
int c_vfprintf(FILE* stream, const char* format, va_list arg) { return vfprintf(stream, format, arg); }
int c_vsprintf(char* s, const char* format, va_list arg) { return vsprintf(s, format, arg); }
int c_sscanf(const char* s, const char* format, ...) { /* minimal: use vsscanf */ va_list ap; va_start(ap, format); int r = vsscanf(s, format, ap); va_end(ap); return r; }
int c_printf(const char* format, ...) { va_list ap; va_start(ap, format); int r = vprintf(format, ap); va_end(ap); return r; }

void* c_memcpy(void* dest, const void* src, size_t n) { return memcpy(dest, src, n); }
void* c_memmove(void* dest, const void* src, size_t n) { return memmove(dest, src, n); }
void* c_memset(void* s, int c, size_t n) { return memset(s, c, n); }
int c_memcmp(const void* s1, const void* s2, size_t n) { return memcmp(s1, s2, n); }
char* c_strcpy(char* dest, const char* src) { return strcpy(dest, src); }
char* c_strncpy(char* dest, const char* src, size_t n) { return strncpy(dest, src, n); }
char* c_strcat(char* dest, const char* src) { return strcat(dest, src); }
char* c_strncat(char* dest, const char* src, size_t n) { return strncat(dest, src, n); }
size_t c_strlen(const char* s) { return strlen(s); }
int c_strcmp(const char* s1, const char* s2) { return strcmp(s1, s2); }
int c_strncmp(const char* s1, const char* s2, size_t n) { return strncmp(s1, s2, n); }
int c__stricmp(const char* s1, const char* s2) { return strcasecmp(s1, s2); }
int c__strnicmp(const char* s1, const char* s2, size_t n) { return strncasecmp(s1, s2, n); }
char* c_strchr(const char* s, int c) { return (char*)strchr(s, c); }
char* c_strrchr(const char* s, int c) { return (char*)strrchr(s, c); }
char* c_strstr(const char* haystack, const char* needle) { return (char*)strstr(haystack, needle); }
char* c_strtok(char* str, const char* delim) { return strtok(str, delim); }
char* c__strdup(const char* s) { return strdup(s); }
unsigned long c_strtoul(const char* nptr, char** endptr, int base) { return strtoul(nptr, endptr, base); }

/* The game's wchar_t is 16 bits (-fshort-wchar, as on Windows); the C library's wide functions
 * work on its own 32-bit wchar_t, so these loop over the game's strings themselves. */
size_t c_wcslen(const wchar_t* s) { size_t n = 0; while (s[n]) n++; return n; }
wchar_t* c_wcscpy(wchar_t* dest, const wchar_t* src)
{
    wchar_t* d = dest;
    while ((*d++ = *src++) != 0) {}
    return dest;
}
wchar_t* c_wcsncpy(wchar_t* dest, const wchar_t* src, size_t n)
{
    size_t i = 0;
    for (; i < n && src[i]; i++) dest[i] = src[i];
    for (; i < n; i++) dest[i] = 0;
    return dest;
}
int c__wcsicmp(const wchar_t* s1, const wchar_t* s2)
{
    while (*s1 && *s2) {
        wint_t a = towlower(*s1++); wint_t b = towlower(*s2++);
        if (a != b) return (int)a - (int)b;
    }
    return (int)towlower(*s1) - (int)towlower(*s2);
}
wchar_t* c__wcsdup(const wchar_t* s)
{
    size_t n = (c_wcslen(s) + 1) * sizeof(wchar_t);
    wchar_t* r = (wchar_t*)malloc(n);
    if (r) memcpy(r, s, n);
    return r;
}

time_t c__timet_from_ft(const void* ft)
{
    /* FILETIME is 100-ns since 1601-01-01 */
    const uint32_t* p = (const uint32_t*)ft;
    uint64_t t = ((uint64_t)p[1] << 32) | p[0];
    if (t < 116444736000000000ULL) return 0;
    return (time_t)((t - 116444736000000000ULL) / 10000000ULL);
}

void c__lock(int locknum) { (void)locknum; }
void c__unlock(int locknum) { (void)locknum; }
void c__except_handler3(void) {}
void* c__except_list = NULL;
