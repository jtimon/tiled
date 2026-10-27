#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#include <unistd.h>
#else
#include <unistd.h>
#endif

// OS executable identity, never argv[0] or the working directory. The Til
// caller copies this borrowed buffer before another call can replace it.
const char *tiled_executable_directory(void)
{
    static char path[4096];
#ifdef _WIN32
    DWORD n = GetModuleFileNameA(NULL, path, sizeof(path));
    if (n == 0 || n >= sizeof(path)) goto failed;
    for (DWORD i = 0; i < n; ++i) if (path[i] == '\\') path[i] = '/';
#elif defined(__APPLE__)
    char raw[4096];
    uint32_t size = sizeof(raw);
    if (_NSGetExecutablePath(raw, &size) != 0 || realpath(raw, path) == NULL) goto failed;
#else
    ssize_t n = readlink("/proc/self/exe", path, sizeof(path) - 1);
    if (n < 0 || (size_t)n >= sizeof(path) - 1) goto failed;
    path[n] = 0;
#endif
    char *slash = strrchr(path, '/');
    if (!slash) goto failed;
    *slash = 0;
    return path;
failed:
    fputs("Tiled: cannot determine the executable directory\n", stderr);
    abort();
}
