#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "types.h"
#include "globals.h"

size_t c_wcslen(const wchar_t* s); /* port_crt.c: 16-bit wchar_t */

/* ---- time / debug ---- */
DWORD timeGetTime(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (DWORD)(ts.tv_sec * 1000u + ts.tv_nsec / 1000000u);
}

DWORD GetTickCount(void) { return timeGetTime(); }

void OutputDebugStringA(LPCSTR s)
{
    if (s) fprintf(stderr, "[debug] %s", s);
}

void DebugBreak(void) { /* no-op on port */ }

/* ---- misc Win32 ---- */
int MessageBoxA(HWND hWnd, LPCSTR lpText, LPCSTR lpCaption, UINT uType)
{
    (void)hWnd; (void)uType;
    fprintf(stderr, "[MessageBox] %s: %s\n", lpCaption ? lpCaption : "", lpText ? lpText : "");
    return IDOK;
}

BOOL GetComputerNameA(LPSTR lpBuffer, LPDWORD nSize)
{
    const char* name = "linux";
    if (!lpBuffer || !nSize) return 0;
    size_t len = strlen(name);
    if (*nSize <= len) return 0;
    memcpy(lpBuffer, name, len + 1);
    *nSize = (DWORD)len;
    return 1;
}

#include <pthread.h>

#define PORT_MAGIC_EVENT  0x45564E54u /* EVNT */
#define PORT_MAGIC_THREAD 0x54485244u /* THRD */

typedef struct PortEvent {
    uint32_t magic;
    pthread_mutex_t m;
    pthread_cond_t c;
    int manual;
    int signaled;
} PortEvent;

typedef struct PortThread {
    uint32_t magic;
    pthread_t t;
    int started;
} PortThread;

BOOL CloseHandle(HANDLE hObject) {
    if (!hObject) return 1;
    /* best-effort: we don't know type; leak small objects is acceptable for port */
    return 1;
}

BOOL SetEvent(HANDLE hEvent) {
    PortEvent* e = (PortEvent*)hEvent;
    if (!e || e->magic != PORT_MAGIC_EVENT) return 0;
    pthread_mutex_lock(&e->m);
    e->signaled = 1;
    pthread_cond_broadcast(&e->c);
    pthread_mutex_unlock(&e->m);
    return 1;
}

BOOL ResetEvent(HANDLE hEvent) {
    PortEvent* e = (PortEvent*)hEvent;
    if (!e || e->magic != PORT_MAGIC_EVENT) return 0;
    pthread_mutex_lock(&e->m);
    e->signaled = 0;
    pthread_mutex_unlock(&e->m);
    return 1;
}

DWORD WaitForSingleObject(HANDLE hHandle, DWORD dwMilliseconds)
{
    PortEvent* e = (PortEvent*)hHandle;
    if (!e) return WAIT_FAILED;
    if (e->magic != PORT_MAGIC_EVENT) return WAIT_OBJECT_0; /* unknown handle type (thread/file/etc) */
    pthread_mutex_lock(&e->m);
    if (dwMilliseconds == 0) {
        int ok = e->signaled;
        if (ok && !e->manual) e->signaled = 0;
        pthread_mutex_unlock(&e->m);
        return ok ? WAIT_OBJECT_0 : WAIT_TIMEOUT;
    }
    if (dwMilliseconds == INFINITE) {
        while (!e->signaled) pthread_cond_wait(&e->c, &e->m);
    } else {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += dwMilliseconds / 1000;
        ts.tv_nsec += (long)(dwMilliseconds % 1000) * 1000000L;
        if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
        while (!e->signaled) {
            int rc = pthread_cond_timedwait(&e->c, &e->m, &ts);
            if (rc != 0) break;
        }
    }
    int ok = e->signaled;
    if (ok && !e->manual) e->signaled = 0;
    pthread_mutex_unlock(&e->m);
    return ok ? WAIT_OBJECT_0 : WAIT_TIMEOUT;
}

HANDLE CreateEventA(LPSECURITY_ATTRIBUTES lpEventAttributes, BOOL bManualReset, BOOL bInitialState, LPCSTR lpName)
{
    (void)lpEventAttributes; (void)lpName;
    PortEvent* e = (PortEvent*)calloc(1, sizeof(PortEvent));
    if (!e) return NULL;
    e->magic = PORT_MAGIC_EVENT;
    pthread_mutex_init(&e->m, NULL);
    pthread_cond_init(&e->c, NULL);
    e->manual = bManualReset ? 1 : 0;
    e->signaled = bInitialState ? 1 : 0;
    return (HANDLE)e;
}

static void* port_thread_start(void* arg) {
    struct { LPTHREAD_START_ROUTINE fn; void* param; } *p = arg;
    LPTHREAD_START_ROUTINE fn = p->fn;
    void* param = p->param;
    free(p);
    if (fn) fn(param);
    return NULL;
}

#ifdef __wasm__
#include "Swr/swrSound.h"
/* wasm32 has one thread. The game starts one of its own, swrSound_ThreadRoutine: it waits for
 * the music stream's play event and refills the stream. Port_RunWaitingThreads does one round of
 * that loop when the event is set; port_a3d.c calls it after mixing. */
static int s_soundThread = 0;

void Port_RunWaitingThreads(void)
{
    if (!s_soundThread || WaitForSingleObject(ia3dSourceEventHandle2, 0) != WAIT_OBJECT_0)
        return;
    EnterCriticalSection((LPCRITICAL_SECTION)&swrSound_criticalSection);
    swrSound_UpdateStreaming();
    LeaveCriticalSection((LPCRITICAL_SECTION)&swrSound_criticalSection);
}

HANDLE CreateThread(LPSECURITY_ATTRIBUTES lpThreadAttributes, SIZE_T dwStackSize, LPTHREAD_START_ROUTINE lpStartAddress, LPVOID lpParameter, DWORD dwCreationFlags, LPDWORD lpThreadId)
{
    (void)lpThreadAttributes; (void)dwStackSize; (void)dwCreationFlags; (void)lpParameter;
    if (lpThreadId) *lpThreadId = 1;
    if (lpStartAddress == (LPTHREAD_START_ROUTINE)swrSound_ThreadRoutine)
        s_soundThread = 1;
    else
        fprintf(stderr, "[port] CreateThread: no threads in the wasm build; thread %p not started\n", (void*)lpStartAddress);
    PortThread* t = (PortThread*)calloc(1, sizeof(PortThread));
    if (t) t->magic = PORT_MAGIC_THREAD;
    return (HANDLE)t;
}
#else
HANDLE CreateThread(LPSECURITY_ATTRIBUTES lpThreadAttributes, SIZE_T dwStackSize, LPTHREAD_START_ROUTINE lpStartAddress, LPVOID lpParameter, DWORD dwCreationFlags, LPDWORD lpThreadId)
{
    (void)lpThreadAttributes; (void)dwStackSize; (void)dwCreationFlags;
    if (lpThreadId) *lpThreadId = 1;
    PortThread* t = (PortThread*)calloc(1, sizeof(PortThread));
    if (!t) return NULL;
    t->magic = PORT_MAGIC_THREAD;
    struct { LPTHREAD_START_ROUTINE fn; void* param; } *p = malloc(sizeof(*p));
    p->fn = lpStartAddress; p->param = lpParameter;
    if (pthread_create(&t->t, NULL, port_thread_start, p) == 0) {
        t->started = 1;
        pthread_detach(t->t);
    } else {
        free(p); free(t); return NULL;
    }
    return (HANDLE)t;
}
#endif

#ifdef __wasm__
void ExitThread(DWORD dwExitCode) { (void)dwExitCode; }
#else
void ExitThread(DWORD dwExitCode) { (void)dwExitCode; pthread_exit(NULL); }
#endif
DWORD ResumeThread(HANDLE hThread) { (void)hThread; return 1; }
DWORD SuspendThread(HANDLE hThread) { (void)hThread; return 1; }
BOOL TerminateThread(HANDLE hThread, DWORD dwExitCode) { (void)hThread; (void)dwExitCode; return 1; }


void Sleep(DWORD dwMilliseconds)
{
    struct timespec ts;
    ts.tv_sec = dwMilliseconds / 1000;
    ts.tv_nsec = (long)(dwMilliseconds % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

UINT WinExec(LPCSTR lpCmdLine, UINT uCmdShow)
{
    (void)lpCmdLine; (void)uCmdShow; return 0;
}

/* ---- critical sections ---- */
void InitializeCriticalSection(LPCRITICAL_SECTION lpCriticalSection) {
    if (!lpCriticalSection) return;
    memset(lpCriticalSection, 0, sizeof(*lpCriticalSection));
    pthread_mutex_init((pthread_mutex_t*)lpCriticalSection, NULL);
}
void DeleteCriticalSection(LPCRITICAL_SECTION lpCriticalSection) {
    if (!lpCriticalSection) return;
    pthread_mutex_destroy((pthread_mutex_t*)lpCriticalSection);
}
void EnterCriticalSection(LPCRITICAL_SECTION lpCriticalSection) {
    if (!lpCriticalSection) return;
    pthread_mutex_lock((pthread_mutex_t*)lpCriticalSection);
}
void LeaveCriticalSection(LPCRITICAL_SECTION lpCriticalSection) {
    if (!lpCriticalSection) return;
    pthread_mutex_unlock((pthread_mutex_t*)lpCriticalSection);
}

/* ---- memory stubs ---- */
HGLOBAL GlobalAlloc(UINT uFlags, SIZE_T dwBytes) { (void)uFlags; return (HGLOBAL)calloc(1, dwBytes ? dwBytes : 1); }
HGLOBAL GlobalFree(HGLOBAL hMem) { free(hMem); return NULL; }
LPVOID GlobalLock(HGLOBAL hMem) { return hMem; }
BOOL GlobalUnlock(HGLOBAL hMem) { (void)hMem; return 1; }
BOOL IsBadReadPtr(const void* lp, UINT_PTR ucb) { (void)lp; (void)ucb; return 0; }
BOOL IsBadWritePtr(void* lp, UINT_PTR ucb) { (void)lp; (void)ucb; return 0; }

/* ---- file helpers ---- */
DWORD GetFileAttributesA(LPCSTR lpFileName)
{
    struct stat st;
    if (!lpFileName || stat(lpFileName, &st) != 0) return INVALID_FILE_ATTRIBUTES;
    if (S_ISDIR(st.st_mode)) return FILE_ATTRIBUTE_DIRECTORY;
    return FILE_ATTRIBUTE_NORMAL;
}

BOOL CreateDirectoryA(LPCSTR lpPathName, LPSECURITY_ATTRIBUTES lpSecurityAttributes)
{
    (void)lpSecurityAttributes;
    if (!lpPathName) return 0;
    return mkdir(lpPathName, 0755) == 0;
}

BOOL DeleteFileA(LPCSTR lpFileName)
{
    if (!lpFileName) return 0;
    return unlink(lpFileName) == 0;
}

HANDLE FindFirstFileA(LPCSTR lpFileName, LPWIN32_FIND_DATAA lpFindFileData)
{
    (void)lpFileName;
    if (lpFindFileData) memset(lpFindFileData, 0, sizeof(*lpFindFileData));
    return INVALID_HANDLE_VALUE; /* TODO: implement directory enumeration */
}

BOOL FindNextFileA(HANDLE hFindFile, LPWIN32_FIND_DATAA lpFindFileData)
{
    (void)hFindFile; (void)lpFindFileData; return 0;
}

BOOL FindClose(HANDLE hFindFile) { (void)hFindFile; return 1; }

DWORD GetModuleFileNameA(HMODULE hModule, LPSTR lpFilename, DWORD nSize)
{
    (void)hModule;
    if (!lpFilename || nSize == 0) return 0;
    const char* name = "SWEP1RCR.EXE";
    strncpy(lpFilename, name, nSize - 1);
    lpFilename[nSize - 1] = 0;
    return (DWORD)strlen(lpFilename);
}

HMODULE GetModuleHandleA(LPCSTR lpModuleName) { (void)lpModuleName; return (HMODULE)(uintptr_t)0x400000; }

FARPROC GetProcAddress(HMODULE hModule, LPCSTR lpProcName)
{
    (void)hModule; (void)lpProcName; return NULL;
}

HINSTANCE ShellExecuteA(HWND hwnd, LPCSTR lpOperation, LPCSTR lpFile, LPCSTR lpParameters, LPCSTR lpDirectory, INT nShowCmd)
{
    (void)hwnd; (void)lpOperation; (void)lpFile; (void)lpParameters; (void)lpDirectory; (void)nShowCmd;
    return (HINSTANCE)0;
}

int MulDiv(int nNumber, int nNumerator, int nDenominator)
{
    if (nDenominator == 0) return 0;
    return (int)(((long long)nNumber * nNumerator) / nDenominator);
}

/* MSVCRT compat names sometimes referenced directly */
int _snprintf(char* buffer, size_t count, const char* format, ...)
{
    va_list ap;
    va_start(ap, format);
    int r = vsnprintf(buffer, count, format, ap);
    va_end(ap);
    return r;
}
int _vsnprintf(char* s, size_t n, const char* format, va_list arg)
{
    return vsnprintf(s, n, format, arg);
}

int strcmpi(const char* a, const char* b) { return strcasecmp(a?a:"", b?b:""); }
int _strcmpi(const char* a, const char* b) { return strcasecmp(a?a:"", b?b:""); }
int stricmp(const char* a, const char* b) { return strcasecmp(a?a:"", b?b:""); }
char* strupr(char* s) { if(s){ for(char*p=s;*p;p++) if(*p>='a'&&*p<='z') *p-=32; } return s; }
char* _strupr(char* s) { return strupr(s); }

HMODULE LoadLibraryA(LPCSTR lpLibFileName) { (void)lpLibFileName; return (HMODULE)0; }
BOOL FreeLibrary(HMODULE hLibModule) { (void)hLibModule; return 1; }

int StringFromGUID2(const GUID* rguid, wchar_t* lpsz, int cchMax)
{
    if (!lpsz || cchMax < 39) return 0;
    const unsigned char* b = rguid ? (const unsigned char*)rguid : (const unsigned char*)"\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0";
    /* minimal */
    const char* hex="0123456789ABCDEF";
    char tmp[40];
    sprintf(tmp,"{%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
        rguid?rguid->Data1:0, rguid?rguid->Data2:0, rguid?rguid->Data3:0,
        b[8],b[9],b[10],b[11],b[12],b[13],b[14],b[15]);
    for(int i=0;i<39 && i<cchMax-1;i++) lpsz[i]=(unsigned char)tmp[i];
    lpsz[38]=0;
    return 39;
}
int WideCharToMultiByte(UINT CodePage, DWORD dwFlags, const wchar_t* lpWideCharStr, int cchWideChar, char* lpMultiByteStr, int cbMultiByte, const char* lpDefaultChar, BOOL* lpUsedDefaultChar)
{
    (void)CodePage; (void)dwFlags; (void)lpDefaultChar; (void)lpUsedDefaultChar;
    if (!lpWideCharStr) return 0;
    int n = (cchWideChar < 0) ? ((int)c_wcslen(lpWideCharStr)+1) : cchWideChar;
    if (!lpMultiByteStr || cbMultiByte == 0) return n;
    int out=0; for(int i=0;i<n && out<cbMultiByte;i++){ lpMultiByteStr[out++] = (char)(lpWideCharStr[i] & 0xFF); }
    return out;
}
int MultiByteToWideChar(UINT CodePage, DWORD dwFlags, const char* lpMultiByteStr, int cbMultiByte, wchar_t* lpWideCharStr, int cchWideChar)
{
    (void)CodePage; (void)dwFlags;
    if (!lpMultiByteStr) return 0;
    int n = (cbMultiByte < 0) ? ((int)strlen(lpMultiByteStr)+1) : cbMultiByte;
    if (!lpWideCharStr || cchWideChar == 0) return n;
    int out=0; for(int i=0;i<n && out<cchWideChar;i++){ lpWideCharStr[out++] = (unsigned char)lpMultiByteStr[i]; }
    return out;
}
BOOL GetVolumeInformationA(LPCSTR lpRootPathName, LPSTR lpVolumeNameBuffer, DWORD nVolumeNameSize, LPDWORD lpVolumeSerialNumber, LPDWORD lpMaximumComponentLength, LPDWORD lpFileSystemFlags, LPSTR lpFileSystemNameBuffer, DWORD nFileSystemNameSize)
{
    (void)lpRootPathName;
    if(lpVolumeNameBuffer && nVolumeNameSize) lpVolumeNameBuffer[0]=0;
    if(lpVolumeSerialNumber) *lpVolumeSerialNumber=0;
    if(lpMaximumComponentLength) *lpMaximumComponentLength=255;
    if(lpFileSystemFlags) *lpFileSystemFlags=0;
    if(lpFileSystemNameBuffer && nFileSystemNameSize) strncpy(lpFileSystemNameBuffer,"ext4",nFileSystemNameSize-1);
    return 1;
}
UINT GetDriveTypeA(LPCSTR lpRootPathName) { (void)lpRootPathName; return 3 /* DRIVE_FIXED */; }
DWORD GetLogicalDrives(void) { return 1; }
BOOL GetDiskFreeSpaceA(LPCSTR lpRootPathName, LPDWORD lpSectorsPerCluster, LPDWORD lpBytesPerSector, LPDWORD lpNumberOfFreeClusters, LPDWORD lpTotalNumberOfClusters)
{ (void)lpRootPathName; if(lpSectorsPerCluster)*lpSectorsPerCluster=8; if(lpBytesPerSector)*lpBytesPerSector=512; if(lpNumberOfFreeClusters)*lpNumberOfFreeClusters=1024; if(lpTotalNumberOfClusters)*lpTotalNumberOfClusters=2048; return 1; }
BOOL GetDiskFreeSpaceExA(LPCSTR lpDirectoryName, PULARGE_INTEGER lpFreeBytesAvailableToCaller, PULARGE_INTEGER lpTotalNumberOfBytes, PULARGE_INTEGER lpTotalNumberOfFreeBytes)
{ (void)lpDirectoryName; if(lpFreeBytesAvailableToCaller){lpFreeBytesAvailableToCaller->QuadPart=1024ULL*1024*1024;} if(lpTotalNumberOfBytes){lpTotalNumberOfBytes->QuadPart=2ULL*1024*1024*1024;} if(lpTotalNumberOfFreeBytes){lpTotalNumberOfFreeBytes->QuadPart=1024ULL*1024*1024;} return 1; }

BOOL SetConsoleTextAttribute(HANDLE hConsoleOutput, WORD wAttributes) { (void)hConsoleOutput; (void)wAttributes; return 1; }
BOOL WriteConsoleA(HANDLE hConsoleOutput, const void* lpBuffer, DWORD nNumberOfCharsToWrite, LPDWORD lpNumberOfCharsWritten, LPVOID lpReserved)
{ (void)hConsoleOutput; (void)lpReserved; if(lpBuffer) fwrite(lpBuffer,1,nNumberOfCharsToWrite,stdout); if(lpNumberOfCharsWritten) *lpNumberOfCharsWritten=nNumberOfCharsToWrite; return 1; }

BOOL QueryPerformanceFrequency(LARGE_INTEGER* lpFrequency){ if(lpFrequency){ lpFrequency->QuadPart=1000000000LL; } return 1; }
BOOL QueryPerformanceCounter(LARGE_INTEGER* lpPerformanceCount){ struct timespec ts; clock_gettime(CLOCK_MONOTONIC,&ts); if(lpPerformanceCount){ lpPerformanceCount->QuadPart=(long long)ts.tv_sec*1000000000LL+ts.tv_nsec; } return 1; }



char* strlwr(char* s){ if(s){ for(char*p=s;*p;p++) if(*p>='A'&&*p<='Z') *p+=32; } return s; }
char* _strlwr(char* s){ return strlwr(s); }

BOOL RemoveDirectoryA(LPCSTR lpPathName){ return lpPathName && rmdir(lpPathName)==0; }

#include <dirent.h>
#include <sys/stat.h>
#include "compat/io.h"
/* _find* implementation for profile/config listing */
typedef struct PortFindHandle {
    DIR* dir;
    char dirpath[1024];
    char pattern[260];
    int used;
} PortFindHandle;

static PortFindHandle s_findHandles[32];

static void norm_slashes(char* s) { for (; *s; s++) if (*s == '\\') *s = '/'; }

static int ci_match_char(char a, char b) {
    if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
    if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
    return a == b;
}

static int ci_wildmatch(const char* pat, const char* str) {
    while (*pat) {
        if (*pat == '*') {
            pat++;
            if (!*pat) return 1;
            while (*str) { if (ci_wildmatch(pat, str)) return 1; str++; }
            return ci_wildmatch(pat, str);
        } else if (*pat == '?') {
            if (!*str) return 0;
            pat++; str++;
        } else {
            if (!*str || !ci_match_char(*pat, *str)) return 0;
            pat++; str++;
        }
    }
    return *str == '\0';
}

static int port_find_fill(intptr_t handle, void* fileinfo) {
    struct _finddata_t* out = (struct _finddata_t*)fileinfo;
    if (handle < 0 || handle >= 32 || !s_findHandles[handle].used) return -1;
    PortFindHandle* h = &s_findHandles[handle];
    struct dirent* de;
    while ((de = readdir(h->dir)) != NULL) {
        if (!ci_wildmatch(h->pattern, de->d_name)) continue;
        memset(out, 0, sizeof(*out));
        strncpy(out->name, de->d_name, sizeof(out->name) - 1);
        char full[1280];
        snprintf(full, sizeof(full), "%s/%s", h->dirpath, de->d_name);
        struct stat st;
        if (stat(full, &st) == 0) {
            out->size = (uint32_t)st.st_size;
            out->time_write = (int32_t)st.st_mtime;
            out->attrib = S_ISDIR(st.st_mode) ? 0x10 : 0;
        } else {
            out->attrib = (de->d_type == DT_DIR) ? 0x10 : 0;
        }
        return 0;
    }
    return -1;
}

intptr_t _findfirst(const char* filespec, void* fileinfo){
    if (!filespec || !fileinfo) return -1;
    char tmp[1024];
    strncpy(tmp, filespec, sizeof(tmp)-1); tmp[sizeof(tmp)-1] = 0;
    norm_slashes(tmp);

    char* slash = strrchr(tmp, '/');
    char dirpath[1024];
    char pattern[260];
    if (slash) {
        *slash = 0;
        strncpy(dirpath, tmp[0] ? tmp : "/", sizeof(dirpath)-1);
        dirpath[sizeof(dirpath)-1]=0;
        strncpy(pattern, slash+1, sizeof(pattern)-1);
    } else {
        strcpy(dirpath, ".");
        strncpy(pattern, tmp, sizeof(pattern)-1);
    }
    pattern[sizeof(pattern)-1]=0;

    DIR* d = opendir(dirpath);
    if (!d) {
        /* try stripping leading ./ */
        if (strncmp(dirpath, "./", 2) == 0) {
            d = opendir(dirpath + 2);
            if (d) memmove(dirpath, dirpath+2, strlen(dirpath+2)+1);
        }
    }
    if (!d) return -1;

    int slot = -1;
    for (int i=0;i<32;i++) if (!s_findHandles[i].used) { slot=i; break; }
    if (slot < 0) { closedir(d); return -1; }
    s_findHandles[slot].used = 1;
    s_findHandles[slot].dir = d;
    strncpy(s_findHandles[slot].dirpath, dirpath, sizeof(s_findHandles[slot].dirpath)-1);
    s_findHandles[slot].dirpath[sizeof(s_findHandles[slot].dirpath)-1]=0;
    strncpy(s_findHandles[slot].pattern, pattern, sizeof(s_findHandles[slot].pattern)-1);
    s_findHandles[slot].pattern[sizeof(s_findHandles[slot].pattern)-1]=0;

    if (port_find_fill(slot, fileinfo) != 0) {
        closedir(d);
        s_findHandles[slot].used = 0;
        s_findHandles[slot].dir = NULL;
        return -1;
    }
    return (intptr_t)slot;
}

int _findnext(intptr_t handle, void* fileinfo){ return port_find_fill(handle, fileinfo); }

int _findclose(intptr_t handle){
    if (handle < 0 || handle >= 32 || !s_findHandles[handle].used) return -1;
    if (s_findHandles[handle].dir) closedir(s_findHandles[handle].dir);
    s_findHandles[handle].dir = NULL;
    s_findHandles[handle].used = 0;
    return 0;
}
