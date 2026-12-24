/* platform: fork, dup2 and waitpid under -std=c99 on glibc */
#define _XOPEN_SOURCE 700
#include "child.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

int vd_child_run(int (*fn)(int, char **), int argc, char **argv, const char *out_path) {
    int fd = open(out_path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return -1;
    fflush(NULL);   /* nothing the parent has buffered is written twice */
    pid_t pid = fork();
    if (pid < 0) { close(fd); return -1; }
    if (pid == 0) {
        if (dup2(fd, 1) < 0 || dup2(fd, 2) < 0) _exit(127);
        close(fd);
        int rc = fn(argc, argv);
        fflush(NULL);
        _exit(rc & 0xff);
    }
    close(fd);
    int st;
    while (waitpid(pid, &st, 0) < 0)
        if (errno != EINTR) return -1;
    return st;
}
