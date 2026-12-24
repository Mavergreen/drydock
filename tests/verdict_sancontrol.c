/* verdict_asan_test.sh's positive control: a stand-in for drydock-verdict whose forked child, its stderr quieted as
 * the verdict's children's is, does a misaligned 8-byte load. Built plain, the child exits 0, the report says so,
 * and it exits 0. Built under UBSan with -fno-sanitize-recover, the child dies of the load, the report says it did,
 * and it exits 1, as drydock-verdict does on an examined finding. Takes drydock-verdict's arguments and reads only
 * --report FILE. */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static uint64_t load(const unsigned char *p) { return *(const uint64_t *)p; }

int main(int argc, char **argv) {
    const char *report = NULL;
    for (int i = 1; i + 1 < argc; i++)
        if (!strcmp(argv[i], "--report")) report = argv[i + 1];
    pid_t pid = fork();
    if (pid < 0) return 4;
    if (pid == 0) {
        int fd = open("/dev/null", O_WRONLY);
        if (fd < 0 || dup2(fd, 2) < 0) _exit(4);
        static unsigned char b[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
        volatile uint64_t v = load(b + 1);
        _exit(v == 0);
    }
    int st;
    if (waitpid(pid, &st, 0) != pid) return 4;
    int clean = WIFEXITED(st) && WEXITSTATUS(st) == 0;
    if (report) {
        FILE *f = fopen(report, "w");
        if (!f || fprintf(f, "{\"child\":\"%s\"}", clean ? "exited 0" : "died") < 0 || fclose(f)) return 4;
    }
    return clean ? 0 : 1;
}
