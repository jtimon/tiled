#include "ext.h"
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <windows.h>
#include <io.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#if defined(__linux__)
#include <sys/sysmacros.h>
#endif
#endif

typedef struct WorkspaceLock {
    int state;
#if defined(_WIN32)
    HANDLE file;
#else
    int fd;
#endif
} WorkspaceLock;

static Str *workspace_string(const char *bytes, size_t length) {
    Str *s = calloc(1, sizeof(*s));
    if (!s) abort();
    I8 *data = calloc(length + 1, 1);
    if (!data) abort();
    TIL_OWN_SET(s->c_str, data);
    if (length) memcpy(data, bytes, length);
    s->count = s->cap = (USize)length;
    return s;
}

static char *workspace_path(const Str *path, int32_t *error) {
    if (path->count && memchr(TIL_OWN_GET(I8, path->c_str), '\0', path->count)) { *error = EINVAL; return NULL; }
    char *name = calloc((size_t)path->count + 1, 1);
    if (!name) abort();
    if (path->count) memcpy(name, TIL_OWN_GET(I8, path->c_str), path->count);
    return name;
}
static int workspace_add_name(char **bytes, size_t *length, size_t *capacity, const char *name) {
    size_t n = strlen(name) + 1;
    if (n > 16 * 1024 * 1024 - *length) return EFBIG;
    if (*length + n > *capacity) {
        size_t cap = *capacity ? *capacity : 4096;
        while (cap < *length + n) cap *= 2;
        char *next = realloc(*bytes, cap);
        if (!next) abort();
        *bytes = next; *capacity = cap;
    }
    memcpy(*bytes + *length, name, n); *length += n;
    return 0;
}
// NUL-delimited entry names; no creation or fatal directory-open errors.
Str *workspace_directory(const Str *path, int32_t *error) {
    *error = 0;
    char *name = workspace_path(path, error);
    if (!name) return workspace_string("", 0);
    char *bytes = NULL;
    size_t length = 0, capacity = 0, entries = 0;
#if defined(_WIN32)
    size_t n = strlen(name);
    char *pattern = malloc(n + 3);
    if (!pattern) abort();
    memcpy(pattern, name, n); memcpy(pattern + n, "/*", 3);
    WIN32_FIND_DATAA entry;
    HANDLE search = FindFirstFileA(pattern, &entry);
    free(pattern);
    if (search == INVALID_HANDLE_VALUE) {
        DWORD code = GetLastError();
        *error = code == ERROR_PATH_NOT_FOUND ? -1 : (code == ERROR_FILE_NOT_FOUND ? 0 : EIO);
    } else {
        do {
            if (strcmp(entry.cFileName, ".") == 0 || strcmp(entry.cFileName, "..") == 0) continue;
            if (++entries > 50000) { *error = EFBIG; break; }
            *error = workspace_add_name(&bytes, &length, &capacity, entry.cFileName);
            if (*error) break;
        } while (FindNextFileA(search, &entry));
        if (!*error && GetLastError() != ERROR_NO_MORE_FILES) *error = EIO;
        FindClose(search);
    }
#else
    DIR *directory = opendir(name);
    if (!directory) *error = errno == ENOENT ? -1 : errno;
    else {
        while (1) {
            errno = 0;
            struct dirent *entry = readdir(directory);
            if (!entry) { if (errno) *error = errno; break; }
            if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
            if (++entries > 50000) { *error = EFBIG; break; }
            *error = workspace_add_name(&bytes, &length, &capacity, entry->d_name);
            if (*error) break;
        }
        if (closedir(directory) != 0 && !*error) *error = errno;
    }
#endif
    free(name);
    Str *out = workspace_string(*error ? "" : bytes, *error ? 0 : length);
    free(bytes);
    return out;
}
// Observe Linux flock ownership through /proc rather than acquiring a probe
// lock that could make another frontend unnecessarily choose a fallback name.
// 1 = observed in use, 0 = not observed in use, negative = status unavailable.
int32_t workspace_lock_status(const Str *path) {
#if defined(__linux__)
    int32_t error = 0;
    char *name = workspace_path(path, &error);
    if (!name) return -error;
    struct stat s;
    int rc = stat(name, &s);
    int code = errno;
    free(name);
    if (rc != 0) return code == ENOENT ? 0 : -code;
    if (!S_ISREG(s.st_mode)) return -EINVAL;
    FILE *locks = fopen("/proc/locks", "r");
    if (!locks) return -errno;
    char line[1024];
    int32_t result = 0;
    while (fgets(line, sizeof(line), locks)) {
        unsigned long long id, dev_major, dev_minor, inode;
        long pid;
        char kind[16], policy[16], access[16], device[96];
        if (sscanf(line, "%llu: %15s %15s %15s %ld %95s", &id, kind, policy, access, &pid, device) != 6) continue;
        if (strcmp(kind, "FLOCK") || strcmp(policy, "ADVISORY")) continue;
        if (sscanf(device, "%llx:%llx:%llu", &dev_major, &dev_minor, &inode) != 3) continue;
        if (dev_major == (unsigned long long)major(s.st_dev) && dev_minor == (unsigned long long)minor(s.st_dev) && inode == (unsigned long long)s.st_ino) { result = 1; break; }
    }
    if (ferror(locks)) result = -EIO;
    fclose(locks);
    return result;
#else
    (void)path;
    return -ENOSYS;
#endif
}

void *workspace_lock_new(void) {
    WorkspaceLock *s = calloc(1, sizeof(*s));
    if (!s) abort();
#if defined(_WIN32)
    s->file = INVALID_HANDLE_VALUE;
#else
    s->fd = -1;
#endif
    return s;
}
static void workspace_unlock(WorkspaceLock *s) {
#if defined(_WIN32)
    if (s->file != INVALID_HANDLE_VALUE) CloseHandle(s->file);
    s->file = INVALID_HANDLE_VALUE;
#else
    if (s->fd >= 0) close(s->fd);
    s->fd = -1;
#endif
    s->state = 0;
}
int32_t workspace_lock_open(void *handle, const Str *path) {
    WorkspaceLock *s = handle;
    workspace_unlock(s);
#if defined(_WIN32)
    s->file = CreateFileA((const char *)TIL_OWN_GET(I8, path->c_str), GENERIC_READ | GENERIC_WRITE, 0, NULL,
                         OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (s->file == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        return error == ERROR_SHARING_VIOLATION ? 0 : -(int32_t)error;
    }
#else
    s->fd = open((const char *)TIL_OWN_GET(I8, path->c_str), O_CREAT | O_RDWR, 0600);
    if (s->fd < 0) return -errno;
    if (fcntl(s->fd, F_SETFD, FD_CLOEXEC) != 0) {
        int error = errno;
        workspace_unlock(s);
        return -error;
    }
    if (flock(s->fd, LOCK_EX | LOCK_NB) != 0) {
        int busy = errno == EAGAIN || errno == EWOULDBLOCK;
        int error = errno;
        workspace_unlock(s);
        return busy ? 0 : -error;
    }
#endif
    s->state = 1;
    return 1;
}
void workspace_lock_free(void *handle) {
    WorkspaceLock *s = handle;
    workspace_unlock(s);
    free(s);
}

// Errors are returned to the host, never fatal to an editing session. -1 means
// absent; other errors retain errno-style codes. Bound input before allocation.
Str *workspace_read(const Str *path, int32_t *error) {
    *error = 0;
    FILE *f = fopen((const char *)TIL_OWN_GET(I8, path->c_str), "rb");
    if (!f) { *error = errno == ENOENT ? -1 : errno; return workspace_string("", 0); }
    if (fseek(f, 0, SEEK_END) != 0) { *error = EIO; fclose(f); return workspace_string("", 0); }
    long length = ftell(f);
    if (length < 0 || length > 64 * 1024 * 1024) {
        *error = EFBIG; fclose(f); return workspace_string("", 0);
    }
    rewind(f);
    Str *out = workspace_string("", 0);
    free(TIL_OWN_GET(I8, out->c_str));
    I8 *data = calloc((size_t)length + 1, 1);
    if (!data) abort();
    TIL_OWN_SET(out->c_str, data);
    out->count = out->cap = (USize)length;
    if (fread(data, 1, (size_t)length, f) != (size_t)length) *error = EIO;
    if (fclose(f) != 0) *error = EIO;
    return out;
}
int64_t workspace_hash(const Str *text) {
    uint64_t h = UINT64_C(14695981039346656037);
    for (USize i = 0; i < text->count; ++i) h = (h ^ (unsigned char)TIL_OWN_GET(I8, text->c_str)[i]) * UINT64_C(1099511628211);
    return (int64_t)(h & INT64_MAX);
}

static int workspace_rename(const char *from, const char *to) {
#if defined(_WIN32)
    if (MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return 0;
    return GetLastError() == ERROR_FILE_NOT_FOUND ? ENOENT : EIO;
#else
    return rename(from, to) == 0 ? 0 : errno;
#endif
}
int32_t workspace_write(void *handle, const Str *path, const Str *bytes, Bool rotate) {
    WorkspaceLock *s = handle;
    if (s->state != 1) return EPERM;
    const char *filename = (const char *)TIL_OWN_GET(I8, path->c_str);
    size_t n = strlen(filename);
    char *temporary = malloc(n + 16), *previous = malloc(n + 16);
    if (!temporary || !previous) abort();
    snprintf(temporary, n + 16, "%s.tmp", filename);
    snprintf(previous, n + 16, "%s.previous", filename);
    int error = 0;
#if defined(_WIN32)
    FILE *f = fopen(temporary, "wb");
#else
    int fd = open(temporary, O_CREAT | O_TRUNC | O_WRONLY, 0600);
    FILE *f = fd < 0 ? NULL : fdopen(fd, "wb");
    if (!f && fd >= 0) close(fd);
#endif
    if (!f) error = errno ? errno : EIO;
    if (f) {
        if (fwrite(TIL_OWN_GET(I8, bytes->c_str), 1, bytes->count, f) != bytes->count || fflush(f) != 0) error = EIO;
#if defined(_WIN32)
        if (!error && _commit(_fileno(f)) != 0) error = EIO;
#else
        if (!error && fsync(fileno(f)) != 0) error = errno;
#endif
        if (fclose(f) != 0 && !error) error = EIO;
    }
    if (!error && rotate) {
        error = workspace_rename(filename, previous);
        if (error == ENOENT) error = 0; // Previous generation still protects a failed publish.
    }
    if (!error) error = workspace_rename(temporary, filename);
#if !defined(_WIN32)
    if (!error) {
        char *parent = malloc(n + 1);
        if (!parent) abort();
        memcpy(parent, filename, n + 1);
        char *slash = strrchr(parent, '/');
        if (slash) *slash = 0;
        int dir = open(slash ? parent : ".", O_RDONLY);
        if (dir < 0 || fsync(dir) != 0) error = errno;
        if (dir >= 0) close(dir);
        free(parent);
    }
#endif
    if (error) remove(temporary);
    free(temporary); free(previous);
    return error;
}
