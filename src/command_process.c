#include <stdint.h>
#ifdef _WIN32
#include <windows.h>
int32_t command_process_stop(int64_t child) {
    HANDLE process = (HANDLE)(intptr_t)child;
    if (TerminateProcess(process, 1)) return 0;
    DWORD status;
    if (GetExitCodeProcess(process, &status) && status != STILL_ACTIVE) return 0;
    return (int32_t)GetLastError();
}
#else
#include <signal.h>
#include <errno.h>
int32_t command_process_stop(int64_t child) {
    if (kill((pid_t)child, SIGKILL) == 0 || errno == ESRCH) return 0;
    return errno;
}
#endif
