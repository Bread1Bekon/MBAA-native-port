// KERNEL32: files, directories, find, std handles, private profile (ini) writing.
// SAFETY: paths that resolve through a symlink (the archives, dat/, Movie/ point into the real
// Steam install) are only ever opened read-only, and are never created/deleted/truncated.
#define _GNU_SOURCE
#include "hle_k32.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

#define GENERIC_READ  0x80000000u
#define GENERIC_WRITE 0x40000000u
#define FILE_ATTRIBUTE_READONLY  0x01
#define FILE_ATTRIBUTE_DIRECTORY 0x10
#define FILE_ATTRIBUTE_NORMAL    0x80
#define INVALID_FILE_ATTRIBUTES  0xFFFFFFFFu

u32 wstrlen(const u16 *s) { u32 n = 0; while (s[n]) n++; return n; }
void wstr_to_utf8(const u16 *s, char *out, size_t outsz) {
    size_t o = 0;
    for (; *s && o + 4 < outsz; s++) {
        u32 c = *s;
        if (c < 0x80) out[o++] = c;
        else if (c < 0x800) { out[o++] = 0xC0 | c >> 6; out[o++] = 0x80 | (c & 63); }
        else { out[o++] = 0xE0 | c >> 12; out[o++] = 0x80 | ((c >> 6) & 63); out[o++] = 0x80 | (c & 63); }
    }
    out[o] = 0;
}

// 1 if any component of a host path (relative to the game dir) is a symlink.
static int path_protected(const char *host) {
    char buf[1024]; snprintf(buf, sizeof buf, "%s", host);
    for (char *p = buf;; p++) {
        if (*p == '/' || !*p) {
            char c = *p; *p = 0;
            struct stat st;
            if (buf[0] && !lstat(buf, &st) && S_ISLNK(st.st_mode)) return 1;
            if (!c) return 0;
            *p = c;
        }
    }
}
static u32 errno_to_win(int e) {
    switch (e) {
    case ENOENT: return ERROR_FILE_NOT_FOUND;
    case ENOTDIR: return ERROR_PATH_NOT_FOUND;
    case EEXIST: return ERROR_FILE_EXISTS;
    case EACCES: case EPERM: case EROFS: case EISDIR: return ERROR_ACCESS_DENIED;
    default: return 31; /*ERROR_GEN_FAILURE*/
    }
}
static u64 to_filetime(struct timespec ts) { return ((u64)ts.tv_sec + 11644473600ull) * 10000000ull + ts.tv_nsec / 100; }
static u32 st_attrs(const struct stat *st) {
    u32 at = S_ISDIR(st->st_mode) ? FILE_ATTRIBUTE_DIRECTORY : 0;
    if (!(st->st_mode & S_IWUSR)) at |= FILE_ATTRIBUTE_READONLY;
    return at ? at : FILE_ATTRIBUTE_NORMAL;
}

// ---- open -------------------------------------------------------------------------------------
static u32 create_file(const char *win, u32 access, u32 disp) {
    char host[1024];
    int exists = win_path(win, host, sizeof host);
    int prot = path_protected(host);
    int want_write = (access & (GENERIC_WRITE | 0x2 /*FILE_WRITE_DATA*/ | 0x4 /*APPEND*/ | 0x10000000 /*ALL*/)) != 0;
    int fl = 0;
    switch (disp) {
    case 1: fl = O_CREAT | O_EXCL; break;    // CREATE_NEW
    case 2: fl = O_CREAT | O_TRUNC; break;   // CREATE_ALWAYS
    case 3: break;                           // OPEN_EXISTING
    case 4: fl = O_CREAT; break;             // OPEN_ALWAYS
    case 5: fl = O_TRUNC; break;             // TRUNCATE_EXISTING
    default: set_last_error(ERROR_INVALID_PARAMETER); return INVALID_HANDLE;
    }
    if (prot) {
        if (!exists || (fl & (O_TRUNC | O_EXCL))) {
            LOG("CreateFile(%s): refusing to create/truncate inside protected (symlinked) path", win);
            set_last_error(ERROR_ACCESS_DENIED); return INVALID_HANDLE;
        }
        fl = 0; want_write = 0;
    }
    struct stat st;
    int isdir = exists && !stat(host, &st) && S_ISDIR(st.st_mode);
    fl |= isdir ? O_RDONLY | O_DIRECTORY : want_write ? O_RDWR : O_RDONLY;
    if (isdir) fl &= ~(O_CREAT | O_TRUNC | O_EXCL);
    int fd = open(host, fl | O_CLOEXEC, 0644);
    if (fd < 0 && want_write && errno == EACCES && !(fl & (O_CREAT | O_TRUNC))) fd = open(host, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        set_last_error(errno_to_win(errno));
        if (hle_trace || errno != ENOENT) LOG("CreateFile(%s -> %s) failed: %s", win, host, strerror(errno));
        return INVALID_HANDLE;
    }
    kobj *o = calloc(1, sizeof *o); o->type = HT_FILE; o->fd = fd; o->readonly = prot;
    u32 h = h_alloc(o);
    set_last_error(exists && (disp == 2 || disp == 4) ? ERROR_ALREADY_EXISTS : 0);
    if (want_write || hle_trace) LOG("CreateFile(%s, %s%s) -> %x", win, want_write ? "rw" : "r", prot ? ", protected" : "", h);
    return h;
}
HLE(kernel32, CreateFileA, 7) { return create_file(GS(a[0]), a[1], a[4]); }
HLE(kernel32, CreateFileW, 7) { char p[1024]; wstr_to_utf8(G(a[0]), p, sizeof p); return create_file(p, a[1], a[4]); }

// ---- read / write / seek ----------------------------------------------------------------------
typedef struct { u32 Internal, InternalHigh, Offset, OffsetHigh, hEvent; } OVERLAPPED32;
static void complete_overlapped(u32 gov, u32 n) {
    OVERLAPPED32 *ov = G(gov);
    ov->Internal = 0; ov->InternalHigh = n;
    if (ov->hEvent) {
        kobj *e = h_get(ov->hEvent, HT_EVENT);
        if (e) { pthread_mutex_lock(&k32_mtx); e->signaled = 1; k32_signal_changed(); pthread_mutex_unlock(&k32_mtx); }
    }
}
HLE(kernel32, ReadFile, 5) {
    kobj *o = h_get(a[0], HT_FILE); if (!o) { set_last_error(ERROR_INVALID_HANDLE); return 0; }
    ssize_t n;
    if (a[4]) { OVERLAPPED32 *ov = G(a[4]); n = pread(o->fd, G(a[1]), a[2], (off_t)((u64)ov->OffsetHigh << 32 | ov->Offset)); }
    else n = read(o->fd, G(a[1]), a[2]);
    if (n < 0) { set_last_error(errno_to_win(errno)); if (a[3]) GU32(a[3]) = 0; return 0; }
    if (a[3]) GU32(a[3]) = n;
    if (a[4]) complete_overlapped(a[4], n);
    return 1;
}
HLE(kernel32, WriteFile, 5) {
    kobj *o = h_get(a[0], HT_FILE); if (!o) { set_last_error(ERROR_INVALID_HANDLE); return 0; }
    ssize_t n;
    if (o->is_char) n = o->fd == 0 ? -1 : write(2, G(a[1]), a[2]);   // stdout+stderr -> host stderr
    else if (o->readonly) { errno = EACCES; n = -1; }
    else if (a[4]) { OVERLAPPED32 *ov = G(a[4]); n = pwrite(o->fd, G(a[1]), a[2], (off_t)((u64)ov->OffsetHigh << 32 | ov->Offset)); }
    else n = write(o->fd, G(a[1]), a[2]);
    if (n < 0) { set_last_error(errno_to_win(errno)); if (a[3]) GU32(a[3]) = 0; return 0; }
    if (a[3]) GU32(a[3]) = n;
    if (a[4]) complete_overlapped(a[4], n);
    return 1;
}
HLE(kernel32, GetOverlappedResult, 4) {   // all I/O completes synchronously
    OVERLAPPED32 *ov = G(a[1]);
    if (a[2]) GU32(a[2]) = ov->InternalHigh;
    return 1;
}
HLE(kernel32, SetFilePointer, 4) {
    kobj *o = h_get(a[0], HT_FILE); if (!o) { set_last_error(ERROR_INVALID_HANDLE); return 0xFFFFFFFF; }
    i64 off = a[2] ? (i64)((u64)GU32(a[2]) << 32 | a[1]) : (i64)(i32)a[1];
    off_t r = lseek(o->fd, off, a[3] == 0 ? SEEK_SET : a[3] == 1 ? SEEK_CUR : SEEK_END);
    if (r < 0) { set_last_error(131 /*ERROR_NEGATIVE_SEEK*/); return 0xFFFFFFFF; }
    if (a[2]) GU32(a[2]) = (u64)r >> 32;
    set_last_error(0);
    return (u32)r;
}
HLE(kernel32, SetFilePointerEx, 5) {
    kobj *o = h_get(a[0], HT_FILE); if (!o) { set_last_error(ERROR_INVALID_HANDLE); return 0; }
    off_t r = lseek(o->fd, (i64)((u64)a[2] << 32 | a[1]), a[4] == 0 ? SEEK_SET : a[4] == 1 ? SEEK_CUR : SEEK_END);
    if (r < 0) { set_last_error(131); return 0; }
    if (a[3]) *(u64 *)G(a[3]) = r;
    return 1;
}
HLE(kernel32, GetFileSize, 2) {
    kobj *o = h_get(a[0], HT_FILE); struct stat st;
    if (!o || fstat(o->fd, &st)) { set_last_error(ERROR_INVALID_HANDLE); return 0xFFFFFFFF; }
    if (a[1]) GU32(a[1]) = (u64)st.st_size >> 32;
    return (u32)st.st_size;
}
HLE(kernel32, SetEndOfFile, 1) {
    kobj *o = h_get(a[0], HT_FILE); if (!o) { set_last_error(ERROR_INVALID_HANDLE); return 0; }
    if (o->readonly) { set_last_error(ERROR_ACCESS_DENIED); return 0; }
    off_t pos = lseek(o->fd, 0, SEEK_CUR);
    if (ftruncate(o->fd, pos)) { set_last_error(errno_to_win(errno)); return 0; }
    return 1;
}
HLE(kernel32, FlushFileBuffers, 1) { kobj *o = h_get(a[0], HT_FILE); if (o && !o->is_char) fsync(o->fd); return o != NULL; }
HLE(kernel32, GetFileTime, 4) {
    kobj *o = h_get(a[0], HT_FILE); struct stat st;
    if (!o || fstat(o->fd, &st)) { set_last_error(ERROR_INVALID_HANDLE); return 0; }
    if (a[1]) *(u64 *)G(a[1]) = to_filetime(st.st_mtim);   // no birth time; use mtime
    if (a[2]) *(u64 *)G(a[2]) = to_filetime(st.st_atim);
    if (a[3]) *(u64 *)G(a[3]) = to_filetime(st.st_mtim);
    return 1;
}
HLE(kernel32, GetFileType, 1) {
    kobj *o = h_get(a[0], HT_FILE); if (!o) { set_last_error(ERROR_INVALID_HANDLE); return 0; }
    return o->is_char ? 2 /*FILE_TYPE_CHAR*/ : 1 /*FILE_TYPE_DISK*/;
}
HLE(kernel32, GetStdHandle, 1) {
    switch (a[0]) { case (u32)-10: return STD_IN_H; case (u32)-11: return STD_OUT_H; case (u32)-12: return STD_ERR_H; }
    set_last_error(ERROR_INVALID_HANDLE); return INVALID_HANDLE;
}
HLE(kernel32, SetStdHandle, 2) { return 1; }

// ---- console (no console: the CRT falls back to WriteFile) ------------------------------------
HLE(kernel32, GetConsoleCP, 0) { return 1252; }
HLE(kernel32, GetConsoleMode, 2) { set_last_error(ERROR_INVALID_HANDLE); return 0; }
HLE(kernel32, WriteConsoleW, 5) {
    char buf[4096]; u32 n = a[2] < 1023 ? a[2] : 1023; u16 tmp[1024];
    memcpy(tmp, G(a[1]), n * 2); tmp[n] = 0; wstr_to_utf8(tmp, buf, sizeof buf);
    fputs(buf, stderr);
    if (a[3]) GU32(a[3]) = a[2];
    return 1;
}
HLE(kernel32, ReadConsoleW, 5) { if (a[3]) GU32(a[3]) = 0; return 0; }

// ---- attributes / directories -----------------------------------------------------------------
HLE(kernel32, GetFileAttributesA, 1) {
    char host[1024]; struct stat st;
    if (!win_path(GS(a[0]), host, sizeof host) || stat(host, &st)) { set_last_error(ERROR_FILE_NOT_FOUND); return INVALID_FILE_ATTRIBUTES; }
    return st_attrs(&st);
}
HLE(kernel32, CreateDirectoryA, 2) {
    char host[1024];
    if (win_path(GS(a[0]), host, sizeof host)) { set_last_error(ERROR_ALREADY_EXISTS); return 0; }
    if (path_protected(host)) { set_last_error(ERROR_ACCESS_DENIED); return 0; }
    if (mkdir(host, 0755)) { set_last_error(errno_to_win(errno)); return 0; }
    LOG("CreateDirectory(%s)", host);
    return 1;
}
static u32 delete_file(const char *win) {
    char host[1024];
    if (!win_path(win, host, sizeof host)) { set_last_error(ERROR_FILE_NOT_FOUND); return 0; }
    if (path_protected(host)) { LOG("DeleteFile(%s): refused (protected)", win); set_last_error(ERROR_ACCESS_DENIED); return 0; }
    if (unlink(host)) { set_last_error(errno_to_win(errno)); return 0; }
    LOG("DeleteFile(%s)", host);
    return 1;
}
HLE(kernel32, DeleteFileA, 1) { return delete_file(GS(a[0])); }
HLE(kernel32, DeleteFileW, 1) { char p[1024]; wstr_to_utf8(G(a[0]), p, sizeof p); return delete_file(p); }
HLE(kernel32, GetDiskFreeSpaceA, 5) {
    struct statvfs sv; u64 fr = 1ull << 34, tot = 1ull << 35;
    if (!statvfs(".", &sv)) { fr = (u64)sv.f_bavail * sv.f_frsize; tot = (u64)sv.f_blocks * sv.f_frsize; }
    // 32-bit cluster counts: report 4 KiB clusters, clamp to 0xFFFFFFFF
    if (a[1]) GU32(a[1]) = 8;
    if (a[2]) GU32(a[2]) = 512;
    if (a[3]) GU32(a[3]) = fr / 4096 > 0xFFFFFFFFull ? 0xFFFFFFFF : (u32)(fr / 4096);
    if (a[4]) GU32(a[4]) = tot / 4096 > 0xFFFFFFFFull ? 0xFFFFFFFF : (u32)(tot / 4096);
    return 1;
}
HLE(kernel32, AreFileApisANSI, 0) { return 1; }
HLE(kernel32, UnmapViewOfFile, 1) { return 1; }   // nothing is ever mapped (no MapViewOfFile import)

// ---- FindFirstFile / FindNextFile -------------------------------------------------------------
struct find_state { char dir[1024], pat[260]; DIR *d; };
typedef struct {
    u32 dwFileAttributes; u64 ftCreationTime, ftLastAccessTime, ftLastWriteTime;
    u32 nFileSizeHigh, nFileSizeLow, dwReserved0, dwReserved1;
    char cFileName[260]; char cAlternateFileName[14]; u16 pad;
} __attribute__((packed)) WIN32_FIND_DATAA32;   // 320 bytes
_Static_assert(sizeof(WIN32_FIND_DATAA32) == 320, "WIN32_FIND_DATAA size");

static int find_next(struct find_state *f, u32 gfd) {
    struct dirent *de;
    while ((de = readdir(f->d))) {
        if (fnmatch(f->pat, de->d_name, FNM_CASEFOLD)) {
            // Windows "*.*" also matches names without a dot
            if (!(strcmp(f->pat, "*.*") == 0)) continue;
        }
        char full[1400]; struct stat st;
        snprintf(full, sizeof full, "%s/%s", f->dir, de->d_name);
        if (stat(full, &st)) continue;
        WIN32_FIND_DATAA32 *w = G(gfd); memset(w, 0, sizeof *w);
        w->dwFileAttributes = st_attrs(&st);
        w->ftCreationTime = w->ftLastWriteTime = to_filetime(st.st_mtim);
        w->ftLastAccessTime = to_filetime(st.st_atim);
        w->nFileSizeHigh = (u64)st.st_size >> 32; w->nFileSizeLow = (u32)st.st_size;
        snprintf(w->cFileName, 260, "%.259s", de->d_name);
        return 1;
    }
    return 0;
}
HLE(kernel32, FindFirstFileA, 2) {
    const char *win = GS(a[0]);
    char tmp[1024]; snprintf(tmp, sizeof tmp, "%s", win);
    char *sep = strrchr(tmp, '\\'), *sep2 = strrchr(tmp, '/'); if (sep2 > sep) sep = sep2;
    struct find_state *f = calloc(1, sizeof *f);
    if (sep) { snprintf(f->pat, sizeof f->pat, "%.259s", sep + 1); *sep = 0; win_path(tmp[0] ? tmp : "\\", f->dir, sizeof f->dir); }
    else { snprintf(f->pat, sizeof f->pat, "%.259s", tmp); strcpy(f->dir, "."); }
    if (!(f->d = opendir(f->dir))) { free(f); set_last_error(ERROR_PATH_NOT_FOUND); return INVALID_HANDLE; }
    if (!find_next(f, a[1])) { closedir(f->d); free(f); set_last_error(ERROR_FILE_NOT_FOUND); return INVALID_HANDLE; }
    kobj *o = calloc(1, sizeof *o); o->type = HT_FIND; o->find = f;
    return h_alloc(o);
}
HLE(kernel32, FindNextFileA, 2) {
    kobj *o = h_get(a[0], HT_FIND); if (!o) { set_last_error(ERROR_INVALID_HANDLE); return 0; }
    if (!find_next(o->find, a[1])) { set_last_error(ERROR_NO_MORE_FILES); return 0; }
    return 1;
}
HLE(kernel32, FindClose, 1) {
    kobj *o = h_get(a[0], HT_FIND); if (!o) { set_last_error(ERROR_INVALID_HANDLE); return 0; }
    closedir(o->find->d); h_close(a[0]); return 1;
}

// ---- WritePrivateProfileStringA (the game reads its ini itself, but writes through this) ---
HLE(kernel32, WritePrivateProfileStringA, 4) {
    const char *sec = GS(a[0]), *key = a[1] ? GS(a[1]) : NULL, *val = a[2] ? GS(a[2]) : NULL;
    char host[1024];
    win_path(GS(a[3]), host, sizeof host);
    if (path_protected(host)) { set_last_error(ERROR_ACCESS_DENIED); return 0; }
    // read whole file into lines
    char *txt = NULL; size_t len = 0;
    FILE *f = fopen(host, "rb");
    if (f) { fseek(f, 0, SEEK_END); len = ftell(f); fseek(f, 0, SEEK_SET); txt = malloc(len + 1); len = fread(txt, 1, len, f); txt[len] = 0; fclose(f); }
    else { txt = calloc(1, 1); }
    size_t cap = len + strlen(sec) + (key ? strlen(key) : 0) + (val ? strlen(val) : 0) + 64;
    char *out = malloc(cap + len); size_t o = 0;
    int in_sec = 0, sec_seen = 0, done = 0;
    char *p = txt;
    while (*p) {
        char *eol = strchr(p, '\n'); size_t ll = eol ? (size_t)(eol - p + 1) : strlen(p);
        char line[1024]; snprintf(line, sizeof line, "%.*s", (int)ll, p);
        char *s = line; while (*s == ' ' || *s == '\t') s++;
        int skip = 0;
        if (*s == '[') {
            if (in_sec && !done && key && val) { o += sprintf(out + o, "%s=%s\r\n", key, val); done = 1; }
            char *e = strchr(s, ']');
            in_sec = e && (size_t)(e - s - 1) == strlen(sec) && !strncasecmp(s + 1, sec, e - s - 1);
            if (in_sec) sec_seen = 1;
            if (in_sec && !key) skip = 1;             // delete whole section
        } else if (in_sec) {
            if (!key) skip = 1;
            else {
                char *eq = strchr(s, '=');
                if (eq) {
                    char *ke = eq; while (ke > s && (ke[-1] == ' ' || ke[-1] == '\t')) ke--;
                    if ((size_t)(ke - s) == strlen(key) && !strncasecmp(s, key, ke - s)) {
                        skip = 1;
                        if (val && !done) { o += sprintf(out + o, "%s=%s\r\n", key, val); done = 1; }
                    }
                }
            }
        }
        if (!skip) { memcpy(out + o, p, ll); o += ll; if (!eol || (ll >= 1 && p[ll - 1] != '\n')) { out[o++] = '\r'; out[o++] = '\n'; } }
        p += ll;
    }
    if (key && val && !done) {   // section missing, or it is the last one and lacked the key
        if (!sec_seen) o += sprintf(out + o, "[%s]\r\n", sec);
        o += sprintf(out + o, "%s=%s\r\n", key, val);
    }
    f = fopen(host, "wb");
    if (f) { fwrite(out, 1, o, f); fclose(f); }
    free(txt); free(out);
    return f != NULL;
}
