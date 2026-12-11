/* WASI (preview 1) for the wasm32 game: the C library calls the game's stdio, file and clock
 * functions turn into. Only what wasi-libc uses for this game is here.
 *
 * The file system is the host's: one pre-opened directory, "/", is the host root, and the guest
 * starts in the host's working directory (SWR_HOST_CWD, see guest_main.c), so relative and
 * absolute paths mean what they mean to the native port. */
#include "host.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

extern char** environ;

#define WASI_ESUCCESS 0
#define WASI_EACCES 2
#define WASI_EBADF 8
#define WASI_EEXIST 20
#define WASI_EINVAL 28
#define WASI_EIO 29
#define WASI_EISDIR 31
#define WASI_ELOOP 32
#define WASI_EMFILE 33
#define WASI_ENAMETOOLONG 37
#define WASI_ENOENT 44
#define WASI_ENOMEM 48
#define WASI_ENOSPC 51
#define WASI_ENOSYS 52
#define WASI_ENOTDIR 54
#define WASI_ENOTEMPTY 55
#define WASI_EPERM 63
#define WASI_EROFS 69
#define WASI_ESPIPE 70

#define WASI_FILETYPE_UNKNOWN 0
#define WASI_FILETYPE_CHARACTER_DEVICE 2
#define WASI_FILETYPE_DIRECTORY 3
#define WASI_FILETYPE_REGULAR_FILE 4
#define WASI_FILETYPE_SYMBOLIC_LINK 7

#define WASI_O_CREAT 1
#define WASI_O_DIRECTORY 2
#define WASI_O_EXCL 4
#define WASI_O_TRUNC 8
#define WASI_FDFLAG_APPEND 1
#define WASI_RIGHT_FD_READ (1ull << 1)
#define WASI_RIGHT_FD_WRITE (1ull << 6)

#define PREOPEN_FD 3
#define MAX_FDS 256

typedef struct {
    int used;
    int host;   /* host file descriptor */
    DIR* dir;   /* for fd_readdir, opened on first use */
} GuestFd;

static GuestFd s_fds[MAX_FDS];
w2c_swe1r* swrhost_instance;

static char* s_args;      /* argv strings, back to back */
static size_t s_args_size;
static int s_argc;
static char* s_env;       /* environment strings, back to back */
static size_t s_env_size;
static int s_envc;

static jmp_buf s_exit_jmp;
static int s_exit_code;

static uint16_t wasi_errno(int e)
{
    switch (e) {
    case 0: return WASI_ESUCCESS;
    case EACCES: return WASI_EACCES;
    case EBADF: return WASI_EBADF;
    case EEXIST: return WASI_EEXIST;
    case EINVAL: return WASI_EINVAL;
    case EISDIR: return WASI_EISDIR;
    case ELOOP: return WASI_ELOOP;
    case EMFILE: return WASI_EMFILE;
    case ENAMETOOLONG: return WASI_ENAMETOOLONG;
    case ENOENT: return WASI_ENOENT;
    case ENOMEM: return WASI_ENOMEM;
    case ENOSPC: return WASI_ENOSPC;
    case ENOTDIR: return WASI_ENOTDIR;
    case ENOTEMPTY: return WASI_ENOTEMPTY;
    case EPERM: return WASI_EPERM;
    case EROFS: return WASI_EROFS;
    case ESPIPE: return WASI_ESPIPE;
    default: return WASI_EIO;
    }
}

static void put_u32(uint32_t addr, uint32_t v) { memcpy(swrhost_ptr(addr), &v, 4); }
static void put_u64(uint32_t addr, uint64_t v) { memcpy(swrhost_ptr(addr), &v, 8); }

static GuestFd* get_fd(uint32_t fd)
{
    return fd < MAX_FDS && s_fds[fd].used ? &s_fds[fd] : NULL;
}

/* A guest path (not NUL-terminated) as a C string; NULL when too long. */
/* A path relative to dirfd. Paths under the "/" preopen come back absolute, so the
   *at() calls ignore the preopen's host fd: Android's SELinux policy does not let an app
   open "/" itself (the preopen's open fails there), only the paths below it it may use. */
static const char* guest_path(uint32_t dirfd, uint32_t addr, uint32_t len, char* buf, size_t size)
{
    const char* src = (const char*)swrhost_ptr(addr);
    size_t at = 0;
    if (dirfd == PREOPEN_FD) {
        while (len && *src == '/') { src++; len--; }
        buf[at++] = '/';
    }
    if (at + len >= size) return NULL;
    memcpy(buf + at, src, len);
    buf[at + len] = 0;
    return buf;
}

static void pack_strings(char** list, int count, const char* extra, char** out, size_t* out_size, int* out_count)
{
    size_t size = extra ? strlen(extra) + 1 : 0;
    for (int i = 0; i < count; i++) size += strlen(list[i]) + 1;
    char* p = *out = (char*)malloc(size ? size : 1);
    for (int i = 0; i < count; i++) {
        size_t n = strlen(list[i]) + 1;
        memcpy(p, list[i], n);
        p += n;
    }
    if (extra) memcpy(p, extra, strlen(extra) + 1);
    *out_size = size;
    *out_count = count + (extra ? 1 : 0);
}

void swrhost_wasi_init(int argc, char** argv)
{
    char cwd[1024];
    char cwd_var[1100];
    int envc = 0;
    memset(s_fds, 0, sizeof(s_fds));
    for (int i = 0; i < 3; i++) {
        s_fds[i].used = 1;
        s_fds[i].host = i;
    }
    s_fds[PREOPEN_FD].used = 1;
#ifdef O_PATH
    s_fds[PREOPEN_FD].host = open("/", O_PATH | O_DIRECTORY | O_CLOEXEC);
#else
    s_fds[PREOPEN_FD].host = open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
#endif

    pack_strings(argv, argc, NULL, &s_args, &s_args_size, &s_argc);
    while (environ && environ[envc]) envc++;
    if (!getcwd(cwd, sizeof(cwd))) strcpy(cwd, "/");
    snprintf(cwd_var, sizeof(cwd_var), "SWR_HOST_CWD=%s", cwd);
    pack_strings(environ, envc, cwd_var, &s_env, &s_env_size, &s_envc);
}

int swrhost_run(void (*entry)(w2c_swe1r*))
{
    if (setjmp(s_exit_jmp) == 0) {
        entry(swrhost_instance);
        return 0;
    }
    return s_exit_code;
}

/* ---- args / environment ---- */
static uint32_t strings_get(const char* strings, size_t size, int count, uint32_t list, uint32_t buf)
{
    const char* p = strings;
    memcpy(swrhost_ptr(buf), strings, size);
    for (int i = 0; i < count; i++) {
        put_u32(list + 4 * i, buf + (uint32_t)(p - strings));
        p += strlen(p) + 1;
    }
    return WASI_ESUCCESS;
}

u32 w2c_wasi__snapshot__preview1_args_sizes_get(struct w2c_wasi__snapshot__preview1* w, u32 argc, u32 size)
{
    (void)w;
    put_u32(argc, (uint32_t)s_argc);
    put_u32(size, (uint32_t)s_args_size);
    return WASI_ESUCCESS;
}

u32 w2c_wasi__snapshot__preview1_args_get(struct w2c_wasi__snapshot__preview1* w, u32 argv, u32 buf)
{
    (void)w;
    return strings_get(s_args, s_args_size, s_argc, argv, buf);
}

u32 w2c_wasi__snapshot__preview1_environ_sizes_get(struct w2c_wasi__snapshot__preview1* w, u32 count, u32 size)
{
    (void)w;
    put_u32(count, (uint32_t)s_envc);
    put_u32(size, (uint32_t)s_env_size);
    return WASI_ESUCCESS;
}

u32 w2c_wasi__snapshot__preview1_environ_get(struct w2c_wasi__snapshot__preview1* w, u32 env, u32 buf)
{
    (void)w;
    return strings_get(s_env, s_env_size, s_envc, env, buf);
}

/* ---- clocks / process ---- */
u32 w2c_wasi__snapshot__preview1_clock_time_get(struct w2c_wasi__snapshot__preview1* w, u32 id, u64 precision, u32 out)
{
    static const clockid_t ids[] = {CLOCK_REALTIME, CLOCK_MONOTONIC, CLOCK_PROCESS_CPUTIME_ID, CLOCK_THREAD_CPUTIME_ID};
    struct timespec ts;
    (void)w;
    (void)precision;
    if (id >= 4) return WASI_EINVAL;
    if (clock_gettime(ids[id], &ts) != 0) return wasi_errno(errno);
    put_u64(out, (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec);
    return WASI_ESUCCESS;
}

void w2c_wasi__snapshot__preview1_proc_exit(struct w2c_wasi__snapshot__preview1* w, u32 code)
{
    (void)w;
    fflush(stdout);
    fflush(stderr);
    s_exit_code = (int)code;
    longjmp(s_exit_jmp, 1);
}

/* ---- descriptors ---- */
static uint8_t filetype_of(mode_t m)
{
    if (S_ISDIR(m)) return WASI_FILETYPE_DIRECTORY;
    if (S_ISREG(m)) return WASI_FILETYPE_REGULAR_FILE;
    if (S_ISCHR(m)) return WASI_FILETYPE_CHARACTER_DEVICE;
    if (S_ISLNK(m)) return WASI_FILETYPE_SYMBOLIC_LINK;
    return WASI_FILETYPE_UNKNOWN;
}

static void put_filestat(uint32_t out, const struct stat* st)
{
    uint8_t* p = (uint8_t*)swrhost_ptr(out);
    memset(p, 0, 64);
    put_u64(out + 0, (uint64_t)st->st_dev);
    put_u64(out + 8, (uint64_t)st->st_ino);
    p[16] = filetype_of(st->st_mode);
    put_u64(out + 24, (uint64_t)st->st_nlink);
    put_u64(out + 32, (uint64_t)st->st_size);
    put_u64(out + 40, (uint64_t)st->st_atime * 1000000000ull);
    put_u64(out + 48, (uint64_t)st->st_mtime * 1000000000ull);
    put_u64(out + 56, (uint64_t)st->st_ctime * 1000000000ull);
}

u32 w2c_wasi__snapshot__preview1_fd_close(struct w2c_wasi__snapshot__preview1* w, u32 fd)
{
    GuestFd* f = get_fd(fd);
    (void)w;
    if (!f || fd == PREOPEN_FD) return WASI_EBADF;
    if (f->dir) closedir(f->dir);
    if (fd > 2) close(f->host);
    memset(f, 0, sizeof(*f));
    return WASI_ESUCCESS;
}

u32 w2c_wasi__snapshot__preview1_fd_fdstat_get(struct w2c_wasi__snapshot__preview1* w, u32 fd, u32 out)
{
    GuestFd* f = get_fd(fd);
    struct stat st;
    uint8_t* p;
    (void)w;
    if (!f) return WASI_EBADF;
    /* wasi-libc asks this of the preopen before every open; the preopen is "/" whether or
       not the host could open it (see guest_path) */
    if (fd == PREOPEN_FD) st.st_mode = S_IFDIR;
    else if (fstat(f->host, &st) != 0) return wasi_errno(errno);
    p = (uint8_t*)swrhost_ptr(out);
    memset(p, 0, 24);
    p[0] = filetype_of(st.st_mode);
    put_u64(out + 8, ~0ull);
    put_u64(out + 16, ~0ull);
    return WASI_ESUCCESS;
}

u32 w2c_wasi__snapshot__preview1_fd_fdstat_set_flags(struct w2c_wasi__snapshot__preview1* w, u32 fd, u32 flags)
{
    (void)w;
    (void)flags;
    return get_fd(fd) ? WASI_ESUCCESS : WASI_EBADF;
}

u32 w2c_wasi__snapshot__preview1_fd_filestat_get(struct w2c_wasi__snapshot__preview1* w, u32 fd, u32 out)
{
    GuestFd* f = get_fd(fd);
    struct stat st;
    (void)w;
    if (!f) return WASI_EBADF;
    if (fstat(f->host, &st) != 0) return wasi_errno(errno);
    put_filestat(out, &st);
    return WASI_ESUCCESS;
}

u32 w2c_wasi__snapshot__preview1_fd_prestat_get(struct w2c_wasi__snapshot__preview1* w, u32 fd, u32 out)
{
    (void)w;
    if (fd != PREOPEN_FD) return WASI_EBADF;
    put_u32(out, 0);     /* directory */
    put_u32(out + 4, 1); /* name length: "/" */
    return WASI_ESUCCESS;
}

u32 w2c_wasi__snapshot__preview1_fd_prestat_dir_name(struct w2c_wasi__snapshot__preview1* w, u32 fd, u32 path, u32 len)
{
    (void)w;
    if (fd != PREOPEN_FD) return WASI_EBADF;
    if (len < 1) return WASI_EINVAL;
    *(char*)swrhost_ptr(path) = '/';
    return WASI_ESUCCESS;
}

static u32 do_rw(u32 fd, u32 iovs, u32 count, u32 out, int write_)
{
    GuestFd* f = get_fd(fd);
    struct iovec v[16];
    ssize_t n;
    if (!f) return WASI_EBADF;
    if (count > 16) count = 16;
    for (u32 i = 0; i < count; i++) {
        uint32_t base, len;
        memcpy(&base, swrhost_ptr(iovs + 8 * i), 4);
        memcpy(&len, swrhost_ptr(iovs + 8 * i + 4), 4);
        v[i].iov_base = swrhost_instance->w2c_memory.data + base;
        v[i].iov_len = len;
    }
    n = write_ ? writev(f->host, v, (int)count) : readv(f->host, v, (int)count);
    if (n < 0) return wasi_errno(errno);
    put_u32(out, (uint32_t)n);
    return WASI_ESUCCESS;
}

u32 w2c_wasi__snapshot__preview1_fd_read(struct w2c_wasi__snapshot__preview1* w, u32 fd, u32 iovs, u32 count, u32 out)
{
    (void)w;
    return do_rw(fd, iovs, count, out, 0);
}

u32 w2c_wasi__snapshot__preview1_fd_write(struct w2c_wasi__snapshot__preview1* w, u32 fd, u32 iovs, u32 count, u32 out)
{
    (void)w;
    return do_rw(fd, iovs, count, out, 1);
}

u32 w2c_wasi__snapshot__preview1_fd_seek(struct w2c_wasi__snapshot__preview1* w, u32 fd, u64 offset, u32 whence, u32 out)
{
    GuestFd* f = get_fd(fd);
    off_t r;
    (void)w;
    if (!f) return WASI_EBADF;
    if (whence > 2) return WASI_EINVAL;
    r = lseek(f->host, (off_t)(int64_t)offset, whence == 0 ? SEEK_SET : whence == 1 ? SEEK_CUR : SEEK_END);
    if (r < 0) return wasi_errno(errno);
    put_u64(out, (uint64_t)r);
    return WASI_ESUCCESS;
}

/* Entries from `cookie` on, as WASI dirents (24-byte header, then the name); a buffer filled to
 * the end tells the guest to ask again from the last cookie. */
u32 w2c_wasi__snapshot__preview1_fd_readdir(struct w2c_wasi__snapshot__preview1* w, u32 fd, u32 buf, u32 len, u64 cookie, u32 used_out)
{
    GuestFd* f = get_fd(fd);
    struct dirent* e;
    uint64_t index = 0;
    uint32_t used = 0;
    (void)w;
    if (!f) return WASI_EBADF;
    if (!f->dir) {
        int dupfd = dup(f->host);
        if (dupfd < 0 || !(f->dir = fdopendir(dupfd))) {
            if (dupfd >= 0) close(dupfd);
            return wasi_errno(errno);
        }
    }
    rewinddir(f->dir);
    while ((e = readdir(f->dir)) != NULL && used < len) {
        uint8_t head[24];
        uint32_t namelen = (uint32_t)strlen(e->d_name);
        uint64_t next = index + 1;
        uint64_t ino = (uint64_t)e->d_ino;
        uint32_t n;
        if (index++ < cookie) continue;
        memset(head, 0, sizeof(head));
        memcpy(head, &next, 8);
        memcpy(head + 8, &ino, 8);
        memcpy(head + 16, &namelen, 4);
        head[20] = e->d_type == DT_DIR ? WASI_FILETYPE_DIRECTORY
                 : e->d_type == DT_REG ? WASI_FILETYPE_REGULAR_FILE
                 : e->d_type == DT_LNK ? WASI_FILETYPE_SYMBOLIC_LINK
                                       : WASI_FILETYPE_UNKNOWN;
        n = len - used < 24 ? len - used : 24;
        memcpy((uint8_t*)swrhost_ptr(buf) + used, head, n);
        used += n;
        n = len - used < namelen ? len - used : namelen;
        memcpy((uint8_t*)swrhost_ptr(buf) + used, e->d_name, n);
        used += n;
    }
    put_u32(used_out, used);
    return WASI_ESUCCESS;
}

/* ---- paths ---- */
u32 w2c_wasi__snapshot__preview1_path_open(struct w2c_wasi__snapshot__preview1* w, u32 dirfd, u32 dirflags,
                                           u32 path, u32 path_len, u32 oflags, u64 rights, u64 rights_inh,
                                           u32 fdflags, u32 fd_out)
{
    GuestFd* d = get_fd(dirfd);
    char buf[1024];
    const char* p = guest_path(dirfd, path, path_len, buf, sizeof(buf));
    int flags = O_CLOEXEC;
    int host;
    (void)w;
    (void)dirflags;
    (void)rights_inh;
    if (!d) return WASI_EBADF;
    if (!p) return WASI_ENAMETOOLONG;
    if ((rights & WASI_RIGHT_FD_READ) && (rights & WASI_RIGHT_FD_WRITE)) flags |= O_RDWR;
    else if (rights & WASI_RIGHT_FD_WRITE) flags |= O_WRONLY;
    else flags |= O_RDONLY;
    if (oflags & WASI_O_CREAT) flags |= O_CREAT;
    if (oflags & WASI_O_DIRECTORY) flags |= O_DIRECTORY;
    if (oflags & WASI_O_EXCL) flags |= O_EXCL;
    if (oflags & WASI_O_TRUNC) flags |= O_TRUNC;
    if (fdflags & WASI_FDFLAG_APPEND) flags |= O_APPEND;
    if (!*p) p = ".";
    host = openat(d->host, p, flags, 0644);
    if (host < 0 && errno == EISDIR && (flags & O_ACCMODE) == O_RDONLY)
        host = openat(d->host, p, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (host < 0) return wasi_errno(errno);
    for (u32 i = PREOPEN_FD + 1; i < MAX_FDS; i++) {
        if (!s_fds[i].used) {
            s_fds[i].used = 1;
            s_fds[i].host = host;
            s_fds[i].dir = NULL;
            put_u32(fd_out, i);
            return WASI_ESUCCESS;
        }
    }
    close(host);
    return WASI_EMFILE;
}

u32 w2c_wasi__snapshot__preview1_path_filestat_get(struct w2c_wasi__snapshot__preview1* w, u32 dirfd, u32 flags,
                                                   u32 path, u32 path_len, u32 out)
{
    GuestFd* d = get_fd(dirfd);
    char buf[1024];
    const char* p = guest_path(dirfd, path, path_len, buf, sizeof(buf));
    struct stat st;
    (void)w;
    if (!d) return WASI_EBADF;
    if (!p) return WASI_ENAMETOOLONG;
    if (fstatat(d->host, *p ? p : ".", &st, (flags & 1) ? 0 : AT_SYMLINK_NOFOLLOW) != 0) return wasi_errno(errno);
    put_filestat(out, &st);
    return WASI_ESUCCESS;
}

u32 w2c_wasi__snapshot__preview1_path_create_directory(struct w2c_wasi__snapshot__preview1* w, u32 dirfd, u32 path, u32 path_len)
{
    GuestFd* d = get_fd(dirfd);
    char buf[1024];
    const char* p = guest_path(dirfd, path, path_len, buf, sizeof(buf));
    (void)w;
    if (!d) return WASI_EBADF;
    if (!p) return WASI_ENAMETOOLONG;
    return mkdirat(d->host, p, 0755) == 0 ? WASI_ESUCCESS : wasi_errno(errno);
}

static u32 unlink_path(u32 dirfd, u32 path, u32 path_len, int flags)
{
    GuestFd* d = get_fd(dirfd);
    char buf[1024];
    const char* p = guest_path(dirfd, path, path_len, buf, sizeof(buf));
    if (!d) return WASI_EBADF;
    if (!p) return WASI_ENAMETOOLONG;
    return unlinkat(d->host, p, flags) == 0 ? WASI_ESUCCESS : wasi_errno(errno);
}

u32 w2c_wasi__snapshot__preview1_path_unlink_file(struct w2c_wasi__snapshot__preview1* w, u32 dirfd, u32 path, u32 path_len)
{
    (void)w;
    return unlink_path(dirfd, path, path_len, 0);
}

u32 w2c_wasi__snapshot__preview1_path_remove_directory(struct w2c_wasi__snapshot__preview1* w, u32 dirfd, u32 path, u32 path_len)
{
    (void)w;
    return unlink_path(dirfd, path, path_len, AT_REMOVEDIR);
}
