#include "internal.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

uint64_t fj_time_ns(void)
{
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    uint64_t ticks = (uint64_t)t.QuadPart, hz = (uint64_t)f.QuadPart;
    return (ticks / hz) * 1000000000 + (ticks % hz) * 1000000000 / hz;
}

bool fj_signal_open(fj_app *a)
{
    a->signal = CreateEventW(NULL, FALSE, FALSE, NULL);
    return a->signal || fj_fail("CreateEvent: %lu", GetLastError());
}

void fj_signal_close(fj_app *a) { CloseHandle(a->signal); }

bool fj_wake(fj_app *a) { return SetEvent(a->signal) || fj_fail("SetEvent: %lu", GetLastError()); }

bool fj_signal_wait(fj_app *a, int ms)
{
    DWORD rc = WaitForSingleObject(a->signal, ms < 0 ? INFINITE : (DWORD)ms);
    if (rc == WAIT_OBJECT_0) return fj_emit(a, (fj_event){.type = FJ_WAKE});
    return rc == WAIT_TIMEOUT || fj_fail("WaitForSingleObject: %lu", GetLastError());
}

#else
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/eventfd.h>
#endif

uint64_t fj_time_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000 + (uint64_t)t.tv_nsec;
}

bool fj_signal_open(fj_app *a)
{
#ifdef __linux__
    a->reader = a->writer = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (a->reader < 0) return fj_fail("eventfd: %s", strerror(errno));
#else
    int fd[2];
    if (pipe(fd) < 0) return fj_fail("pipe: %s", strerror(errno));
    for (int i = 0; i < 2; ++i) {
        if (fcntl(fd[i], F_SETFD, FD_CLOEXEC) < 0 || fcntl(fd[i], F_SETFL, O_NONBLOCK) < 0) {
            close(fd[0]);
            close(fd[1]);
            return fj_fail("Cannot set wake pipe flags");
        }
    }
    a->reader = fd[0];
    a->writer = fd[1];
#endif
    return true;
}

void fj_signal_close(fj_app *a)
{
    close(a->reader);
    if (a->writer != a->reader) close(a->writer);
}

bool fj_wake(fj_app *a)
{
    uint64_t one = 1;
    ssize_t rc;
    do rc = write(a->writer, &one, sizeof(one)); while (rc < 0 && errno == EINTR);
    return rc == sizeof(one) || (rc < 0 && errno == EAGAIN) || fj_fail("Wake: %s", strerror(errno));
}

bool fj_signal_wait(fj_app *a, int ms)
{
    struct pollfd fd = {a->reader, POLLIN, 0};
    int rc = poll(&fd, 1, ms);
    if (rc < 0 && errno != EINTR) return fj_fail("poll: %s", strerror(errno));
    if (rc <= 0) return true;
    uint64_t data[128];
    ssize_t n;
    do n = read(a->reader, data, sizeof(data)); while (n < 0 && errno == EINTR);
    if (n > 0) return fj_emit(a, (fj_event){.type = FJ_WAKE});
    return (n < 0 && errno == EAGAIN) || fj_fail("Read wake signal: %s", strerror(errno));
}
#endif
