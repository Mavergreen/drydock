/* Measure absolute waits against a bounded, signalled control on Darwin. */
#include <errno.h>
#include <time.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/time.h>
#include <unistd.h>

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static int ready;
static mach_timebase_info_data_t scale;

static void check(int error)
{
    if (error) {
        fprintf(stderr, "pthread error %d\n", error);
        exit(2);
    }
}

static void *wake(void *unused)
{
    (void)unused;
    check(pthread_mutex_lock(&lock));
    check(pthread_mutex_unlock(&lock));
    usleep(150000);
    check(pthread_mutex_lock(&lock));
    ready = 1;
    check(pthread_cond_signal(&cv));
    check(pthread_mutex_unlock(&lock));
    return NULL;
}

static int measure(const char *label, time_t sec, long ns)
{
    pthread_t tid;
    struct timespec end = {sec, ns};
    int rc = 0, spur = 0;
    check(pthread_mutex_lock(&lock));
    ready = 0;
    check(pthread_create(&tid, NULL, wake, NULL));
    uint64_t start = mach_absolute_time();
    while (!ready) {
        rc = pthread_cond_timedwait(&cv, &lock, &end);
        if (rc || ready) break;
        if (++spur == 100) break;
    }
    double ms = (mach_absolute_time() - start) * (double)scale.numer / scale.denom / 1000000.;
    int seen = ready;
    check(pthread_mutex_unlock(&lock));
    check(pthread_join(tid, NULL));
    printf("%s sec=%lld ns=%ld rc=%d timeout=%d predicate=%d spurious=%d ms=%.3f\n",
        label, (long long)sec, ns, rc, rc == ETIMEDOUT, seen, spur, ms);
    return rc == 0 && seen;
}

int main(void)
{
    struct timeval now;
    setbuf(stdout, NULL);
    alarm(20);
    if (mach_timebase_info(&scale) || gettimeofday(&now, NULL)) return 2;
    printf("time_t=%zu now=%lld\n", sizeof(time_t), (long long)now.tv_sec);
    if (!measure("control", now.tv_sec + 5, 0)) return 1;
    for (int i = 0; i < 3; ++i) {
        /* Compare the two published durations using a fresh whole-second clock.
           https://gist.github.com/stepancheg/198db4623a20aad2ad7cddb8fda4a63c */
        const time_t duration = 1LL << 56;
        measure("reference-control", time(NULL) + duration - (1LL << 24), 0);
        measure("reference", time(NULL) + duration, 0);
    }
    return !measure("final-control", now.tv_sec + 30, 0);
}
