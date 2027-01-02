#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#include <mach/mach_time.h>
#else
#define _XOPEN_SOURCE 700
#include <time.h>
#endif
#include "uses_runner.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define INPUT_MAX_BYTES  (2u << 20)
#define OUTPUT_MAX_BYTES (16u << 20)

static int64_t now_ms(void) {
#ifdef __APPLE__
    mach_timebase_info_data_t scale;
    if (mach_timebase_info(&scale) != KERN_SUCCESS) return -1;
    return (int64_t)((double)mach_absolute_time() * scale.numer / scale.denom / 1000000);
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts)) return -1;
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
}

static int remaining_ms(int64_t deadline) {
    int64_t now = now_ms();
    if (now < 0 || now >= deadline) return 0;
    return deadline - now > INT_MAX ? INT_MAX : (int)(deadline - now);
}

static int read_output(int fd, int64_t deadline, char **out, size_t *len, size_t limit) {
    size_t cap = limit < 4096 ? limit : 4096;
    char *buf = malloc(cap + 1);
    if (!buf) return -1;
    while (remaining_ms(deadline)) {
        /* One spare byte distinguishes exact fit at EOF from overflow. */
        ssize_t count = read(fd, buf + *len, cap + 1 - *len);
        if (count == 0) {
            buf[*len] = '\0';
            *out = buf;
            return 0;
        }
        if (count < 0) {
            if (errno == EINTR) continue;
            if (errno != EAGAIN && errno != EWOULDBLOCK) break;
            struct pollfd p = { fd, POLLIN, 0 };
            if (poll(&p, 1, remaining_ms(deadline)) < 0 && errno != EINTR) break;
            continue;
        }
        *len += (size_t)count;
        if (*len > cap) {
            if (cap == limit) {
                free(buf);
                return EUR_OVERFLOW;
            }
            cap = cap * 2 < limit ? cap * 2 : limit;
            char *grown = realloc(buf, cap + 1);
            if (!grown) break;
            buf = grown;
        }
    }
    free(buf);
    return -1;
}

static int run_gate(int uses, const char *gate, const char *mode, const unsigned char *bytes,
            size_t n, char **out, size_t *len, unsigned timeout_ms, size_t limit) {
    const char *tmpdir = getenv("TMPDIR");
    char path[1024];
    int pfd[2] = {-1, -1}, rc = -1;
    pid_t pid = -1;
    if (out) *out = NULL;
    if (len) *len = 0;
    if (!limit || limit > OUTPUT_MAX_BYTES) return -1;
    if (!out || !len || !gate || gate[0] != '/' || !bytes || n > INPUT_MAX_BYTES ||
        !mode || (strcmp(mode, "script") && strcmp(mode, "module")) || !timeout_ms)
        return -1;
    int64_t start = now_ms();
    if (start < 0) return -1;
    int64_t deadline = start + timeout_ms;
    if (!tmpdir || !*tmpdir) tmpdir = "/tmp";
    int size = snprintf(path, sizeof path, "%s/dd-uses-XXXXXX", tmpdir);
    if (size < 0 || (size_t)size >= sizeof path) return -1;
    int fd = mkstemp(path);
    if (fd < 0) return -1;
    for (size_t off = 0; off < n;) {
        if (!remaining_ms(deadline)) goto done;
        ssize_t w = write(fd, bytes + off, n - off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) goto done;
        off += (size_t)w;
    }
    int err = close(fd);
    fd = -1;
    if (err || pipe(pfd) || fcntl(pfd[0], F_SETFL, O_NONBLOCK) < 0) goto done;
    pid = fork();
    if (pid < 0) goto done;
    if (pid == 0) {
        close(pfd[0]);
        if (dup2(pfd[1], STDOUT_FILENO) < 0) _exit(127);
        if (pfd[1] != STDOUT_FILENO) close(pfd[1]);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull < 0 || dup2(devnull, STDIN_FILENO) < 0 ||
            dup2(devnull, STDERR_FILENO) < 0) _exit(127);
        if (devnull > STDERR_FILENO) close(devnull);
        char *argv[] = {(char *)gate, path, (char *)mode, uses ? "--uses" : NULL, NULL};
        execv(gate, argv);
        _exit(127);
    }
    close(pfd[1]);
    pfd[1] = -1;
    int read_rc = read_output(pfd[0], deadline, out, len, limit);
    if (read_rc) { rc = read_rc; goto done; }

    /* Closing stdout need not coincide with exit. Keep the original deadline. */
    while (remaining_ms(deadline)) {
        int status;
        pid_t result = waitpid(pid, &status, WNOHANG);
        if (result == pid) {
            pid = -1;
            if (WIFEXITED(status) && WEXITSTATUS(status) <= 2)
                rc = WEXITSTATUS(status);
            break;
        }
        if (result < 0) {
            if (errno == EINTR) continue;
            if (errno == ECHILD) pid = -1;
            break;
        }
        if (poll(NULL, 0, 1) < 0 && errno != EINTR) break;
    }

done:
    if (pid > 0) {
        kill(pid, SIGKILL);
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
    }
    if (fd >= 0) close(fd);
    if (pfd[0] >= 0) close(pfd[0]);
    if (pfd[1] >= 0) close(pfd[1]);
    if (unlink(path)) rc = -1;
    if (rc < 0) {
        free(*out);
        *out = NULL;
        *len = 0;
    }
    return rc;
}

int eur_run(const char *gate, const char *mode, const unsigned char *bytes,
              size_t n, char **out, size_t *len, unsigned timeout_ms, size_t limit) {
    return run_gate(1, gate, mode, bytes, n, out, len, timeout_ms, limit);
}

int eur_sites(const char *gate, const char *mode, const unsigned char *bytes,
              size_t n, char **out, size_t *len, unsigned timeout_ms, size_t limit) {
    return run_gate(0, gate, mode, bytes, n, out, len, timeout_ms, limit);
}
