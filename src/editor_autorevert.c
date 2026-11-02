#include "ext.h"
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#if defined(_WIN32)
#include <io.h>
#define ar_stat _stat64
#define ar_fstat _fstat64
#define ar_open(path) _open(path, _O_RDONLY | _O_BINARY | _O_NOINHERIT)
#define ar_read _read
#define ar_close _close
#define ar_regular(mode) (((mode) & _S_IFMT) == _S_IFREG)
#else
#include <unistd.h>
#define ar_stat stat
#define ar_fstat fstat
#define ar_open(path) open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC)
#define ar_read read
#define ar_close close
#define ar_regular(mode) S_ISREG(mode)
#endif

static Str *ar_string(const char *bytes, size_t length) {
    Str *s = calloc(1, sizeof(*s));
    if (!s) abort();
    I8 *data = calloc(length + 1, 1);
    if (!data) abort();
    TIL_OWN_SET(s->c_str, data);
    if (length) memcpy(data, bytes, length);
    s->count = s->cap = (USize)length;
    return s;
}
static char *ar_path(const Str *path, int32_t *error) {
    if (path->count && memchr(TIL_OWN_GET(I8, path->c_str), '\0', path->count)) { *error = EINVAL; return NULL; }
    char *name = calloc((size_t)path->count + 1, 1);
    if (!name) abort();
    if (path->count) memcpy(name, TIL_OWN_GET(I8, path->c_str), path->count);
    return name; // Str views need not be NUL-terminated.
}
static size_t ar_stamp(char *out, size_t cap, const struct ar_stat *s) {
    long mn = 0, cn = 0;
#if defined(__APPLE__)
    mn = s->st_mtimespec.tv_nsec; cn = s->st_ctimespec.tv_nsec;
#elif !defined(_WIN32)
    mn = s->st_mtim.tv_nsec; cn = s->st_ctim.tv_nsec;
#endif
    int n = snprintf(out, cap, "%llu:%llu:%lld:%lld:%ld:%lld:%ld",
        (unsigned long long)s->st_dev, (unsigned long long)s->st_ino,
        (long long)s->st_size, (long long)s->st_mtime, mn,
        (long long)s->st_ctime, cn);
    if (n < 0 || (size_t)n >= cap) abort();
    return (size_t)n;
}
static int ar_matches(const struct ar_stat *s, const Str *expected) {
    char bytes[256];
    size_t n = ar_stamp(bytes, sizeof(bytes), s);
    return ar_regular(s->st_mode) && n == expected->count && memcmp(bytes, TIL_OWN_GET(I8, expected->c_str), n) == 0;
}
Str *editor_revert_stamp(const Str *path, int32_t *error) {
    struct ar_stat s;
    *error = 0;
    char *name = ar_path(path, error);
    if (!name) return ar_string("", 0);
    if (ar_stat(name, &s) != 0) {
        *error = errno == ENOENT ? -1 : errno;
        free(name);
        return ar_string("", 0);
    }
    free(name);
    if (!ar_regular(s.st_mode)) { *error = EINVAL; return ar_string("", 0); }
    char bytes[256];
    size_t n = ar_stamp(bytes, sizeof(bytes), &s);
    return ar_string(bytes, n);
}
// The descriptor must still be the probed regular file, and the path must still
// name that same snapshot after reading. Never block on a substituted POSIX FIFO.
// -1 means missing; -2 means changed during the read; positive values are errno.
Str *editor_revert_read(const Str *path, const Str *expected, int32_t *error) {
    *error = 0;
    char *name = ar_path(path, error);
    if (!name) return ar_string("", 0);
    int fd = ar_open(name);
    if (fd < 0) { *error = errno == ENOENT ? -1 : errno; free(name); return ar_string("", 0); }
    struct ar_stat first, after, named;
    char *bytes = NULL;
    size_t length = 0, done = 0;
    if (ar_fstat(fd, &first) != 0) { *error = errno; goto finish; }
    if (!ar_matches(&first, expected)) { *error = -2; goto finish; }
    if (first.st_size < 0 || first.st_size > 64 * 1024 * 1024) { *error = EFBIG; goto finish; }
    length = (size_t)first.st_size;
    bytes = calloc(length + 1, 1);
    if (!bytes) abort();
    while (done < length) {
        int64_t n = (int64_t)ar_read(fd, bytes + done, length - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { *error = n < 0 ? errno : -2; goto finish; }
        done += (size_t)n;
    }
    if (ar_fstat(fd, &after) != 0 || ar_stat(name, &named) != 0) { *error = errno == ENOENT ? -1 : errno; goto finish; }
    if (!ar_matches(&after, expected) || !ar_matches(&named, expected)) { *error = -2; goto finish; }
finish:
    if (ar_close(fd) != 0 && *error == 0) *error = errno;
    Str *out = ar_string(*error == 0 ? bytes : "", *error == 0 ? length : 0);
    free(bytes);
    free(name);
    return out;
}
