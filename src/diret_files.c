#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/syscall.h>
#ifndef RENAME_NOREPLACE
#define RENAME_NOREPLACE 1U
#endif
#endif

#define DIRET_COPY_LIMIT (64 * 1024 * 1024)

int32_t diret_source(const char *path, int32_t copying, int64_t *bytes, int32_t *directory) {
    struct stat st;
    if (lstat(path, &st) != 0) return errno;
    *directory = S_ISDIR(st.st_mode) != 0;
    if (!S_ISREG(st.st_mode) && (copying || !*directory)) return EINVAL;
    if (copying && (st.st_size < 0 || st.st_size > DIRET_COPY_LIMIT)) return EFBIG;
    *bytes = st.st_size;
    return 0;
}

int32_t diret_absent(const char *path) {
    struct stat st;
    if (lstat(path, &st) == 0) return EEXIST;
    return errno == ENOENT ? 0 : errno;
}

int32_t diret_rename_new(const char *source, const char *target, int32_t directory) {
    int64_t bytes;
    int32_t actual;
    int32_t error = diret_source(source, 0, &bytes, &actual);
    if (error) return error;
    if (actual != directory) return EBUSY;
#if defined(__linux__) && defined(SYS_renameat2)
    // Unlike rename(), the kernel rejects an existing target atomically.
    return syscall(SYS_renameat2, AT_FDCWD, source, AT_FDCWD, target, RENAME_NOREPLACE) == 0 ? 0 : errno;
#elif defined(__APPLE__) && defined(RENAME_EXCL)
    return renamex_np(source, target, RENAME_EXCL) == 0 ? 0 : errno;
#else
    (void)target;
    return ENOSYS;
#endif
}

int32_t diret_copy_new(const char *source, const char *target, int64_t expected_size) {
    int in = open(source, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (in < 0) return errno;
    int error = 0, out = -1;
    char *temporary = NULL;
    struct stat st;
    if (fstat(in, &st) != 0) { error = errno; goto done; }
    if (!S_ISREG(st.st_mode)) { error = EINVAL; goto done; }
    if (st.st_size < 0 || st.st_size > DIRET_COPY_LIMIT) { error = EFBIG; goto done; }
    if (st.st_size != expected_size) { error = EBUSY; goto done; }
    const char *slash = strrchr(target, '/');
    const char suffix[] = ".tiled-copy-XXXXXX";
    if (!slash) { error = EINVAL; goto done; }
    size_t prefix = (size_t)(slash - target) + 1;
    temporary = malloc(prefix + sizeof(suffix));
    if (!temporary) { error = ENOMEM; goto done; }
    memcpy(temporary, target, prefix);
    memcpy(temporary + prefix, suffix, sizeof(suffix));
    out = mkstemp(temporary);
    if (out < 0) { error = errno; goto done; }
    char chunk[65536];
    int64_t total = 0;
    for (;;) {
        ssize_t got = read(in, chunk, sizeof(chunk));
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) { error = errno; break; }
        if (got == 0) break;
        total += got;
        if (total > st.st_size) { error = EBUSY; break; }
        for (ssize_t at = 0; at < got;) {
            ssize_t written = write(out, chunk + at, (size_t)(got - at));
            if (written < 0 && errno == EINTR) continue;
            if (written <= 0) { error = written < 0 ? errno : EIO; break; }
            at += written;
        }
        if (error) break;
    }
    if (!error && total != st.st_size) error = EBUSY;
    if (!error && fchmod(out, st.st_mode & 0777) != 0) error = errno;
    if (close(out) != 0 && !error) error = errno;
    // Publish only a complete copy. link() does not replace any existing entry.
    if (!error && link(temporary, target) != 0) error = errno;
    unlink(temporary);
done:
    free(temporary);
    close(in);
    return error;
}
#else
// The current directory model uses POSIX-style canonical paths. Fail before
// making changes on targets without the checked native operations.
int32_t diret_source(const char *path, int32_t copying, int64_t *bytes, int32_t *directory) {
    (void)path; (void)copying; (void)bytes; (void)directory;
    return ENOSYS;
}
int32_t diret_absent(const char *path) { (void)path; return ENOSYS; }
int32_t diret_rename_new(const char *source, const char *target, int32_t directory) {
    (void)source; (void)target; (void)directory;
    return ENOSYS;
}
int32_t diret_copy_new(const char *source, const char *target, int64_t expected_size) {
    (void)source; (void)target; (void)expected_size;
    return ENOSYS;
}
#endif

const char *diret_file_error(int32_t error) { return strerror(error); }

#ifdef _WIN32
#include <direct.h>
#endif
int32_t diret_mkdir_new(const char *path) {
#ifdef _WIN32
    return _mkdir(path) == 0 ? 0 : errno;
#else
    return mkdir(path, 0777) == 0 ? 0 : errno;
#endif
}
