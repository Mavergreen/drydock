#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#include <mach/mach_time.h>
#else
#define _XOPEN_SOURCE 700
#endif
#include "electron/uses_runner.h"

#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CHECK(e) do { if (!(e)) { fprintf(stderr, "line %d: %s\n", __LINE__, #e); return 1; } } while (0)
#define MIB (1024 * 1024)

static int fake_gate(int argc, char **argv) {
    if (argc == 3 && !strcmp(argv[2], "module")) {
        FILE *file = fopen(argv[1], "rb");
        if (!file || fgetc(file) != 'L' || fgetc(file) != EOF) return 99;
        fclose(file);
        puts("sites");
        return 0;
    }
    if (argc != 4 || strcmp(argv[3], "--uses")) return 99;
    FILE *input = fopen(argv[1], "rb");
    if (!input) return 99;
    int op = fgetc(input);
    if (op == 'I') {
        if (fseek(input, 0, SEEK_END) || ftell(input) < 2 * MIB) return 99;
    }
    fclose(input);
    if (strcmp(argv[2], op == '2' ? "module" : "script")) return 99;
    if (op == 'S' || op == 'E') {
        if (op == 'E') close(STDOUT_FILENO);
        else if (write(STDOUT_FILENO, "!", 1) != 1) return 99;
        sleep(10);
        return 0;
    }
    if (op == 'T') {
        struct timespec delay = {0, 10000000};
        for (int i = 0; i < 200; i++) {
            if (write(STDOUT_FILENO, "!", 1) != 1) return 99;
            nanosleep(&delay, NULL);
        }
        return 0;
    }
    if (op == 'B') {
        static char block[4101];
        return fwrite(block, 1, sizeof block, stdout) == sizeof block ? 0 : 99;
    }
    if (op == 'K') raise(SIGKILL);
    if (op == 'M' || op == 'X') {
        static char chunk[16384];
        for (int i = 0; i < 1024; i++)
            if (fwrite(chunk, 1, sizeof chunk, stdout) != sizeof chunk) return 99;
        if (op == 'X') putchar('!');
        return 0;
    }
    printf("%s", argv[1]);
    return op == 'I' ? 0 : op - '0';
}

static int fails(const char *gate, const char *mode, const unsigned char *bytes,
                 size_t size, unsigned ms) {
    char *out = (char *)"sentinel";
    size_t len = 1;
    return eur_run(gate, mode, bytes, size, &out, &len, ms, 16 * MIB) == -1 && !out && !len;
}

static double elapsed_ms(void) {
#ifdef __APPLE__
    mach_timebase_info_data_t scale;
    if (mach_timebase_info(&scale) != KERN_SUCCESS) abort();
    return (double)mach_absolute_time() * scale.numer / scale.denom / 1000000;
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts)) abort();
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1000000.0;
#endif
}

int main(int argc, char **argv) {
    if (argc != 1) return fake_gate(argc, argv);
    char gate[PATH_MAX], tmp[] = "/tmp/dd-runner-test-XXXXXX";
    CHECK(realpath(argv[0], gate));
    CHECK(mkdtemp(tmp) && !setenv("TMPDIR", tmp, 1));
    char *out;
    size_t len;
    CHECK(!eur_sites(gate, "module", (const unsigned char *)"L", 1, &out, &len, 5000, 6));
    CHECK(len == 6 && !strcmp(out, "sites\n"));
    free(out);
    CHECK(eur_sites(gate, "module", (const unsigned char *)"L", 1, &out, &len, 5000, 5)
          == EUR_OVERFLOW);
    CHECK(!out && !len);
    for (int i = 0; i < 3; i++) {
        unsigned char op = '0' + i;
        CHECK(eur_run(gate, i == 2 ? "module" : "script", &op, 1, &out, &len, 5000, 16 * MIB) == i);
        CHECK(out && strlen(out) == len && !strncmp(out, tmp, strlen(tmp)));
        CHECK(access(out, F_OK) == -1 && errno == ENOENT);
        free(out);
    }
    static unsigned char input[2 * MIB + 1] = "I";
    CHECK(!eur_run(gate, "script", input, sizeof input - 1, &out, &len, 5000, 16 * MIB));
    free(out);
    CHECK(fails(gate, "script", input, sizeof input, 5000));
    CHECK(!eur_run(gate, "script", (const unsigned char *)"M", 1, &out, &len, 5000, 16 * MIB));
    CHECK(out && len == 16 * MIB && !out[len]);
    free(out);
    CHECK(!eur_run(gate, "script", (const unsigned char *)"B", 1, &out, &len, 5000, 4101));
    CHECK(len == 4101 && !out[len]);
    free(out);
    CHECK(eur_run(gate, "script", (const unsigned char *)"B", 1, &out, &len, 5000, 4100) == EUR_OVERFLOW);
    CHECK(!out && !len);
    CHECK(eur_run(gate, "script", (const unsigned char *)"X", 1, &out, &len, 5000, 16 * MIB) == EUR_OVERFLOW);
    CHECK(!out && !len);
    for (const char *p = "K3"; *p; p++)
        CHECK(fails(gate, "script", (const unsigned char *)p, 1, 5000));
    CHECK(fails("/no-such-gate", "script", input, 1, 5000));
    unsigned timeout = 250;
    CHECK(!eur_run(gate, "script", (const unsigned char *)"0", 1, &out, &len, timeout, 16 * MIB));
    free(out);
    alarm(6);
    for (const char *p = "SET"; *p; p++) {
        double start = elapsed_ms();
        CHECK(fails(gate, "script", (const unsigned char *)p, 1, timeout));
        double elapsed = elapsed_ms() - start;
        CHECK(elapsed >= timeout - 2 && elapsed < 1500);
    }
    alarm(0);
    CHECK(waitpid(-1, NULL, WNOHANG) == -1 && errno == ECHILD);
    CHECK(!rmdir(tmp));
    return 0;
}
