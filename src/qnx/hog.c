/*
 * hog - background CPU load, standing in for the other software on a busy
 * device (a display, logging, a network stack...).
 *
 *   hog [-t THREADS] [-p PRIO] [-s SECONDS]
 *
 * Each thread spins (with a little memory traffic) at an ordinary
 * round-robin priority, 10 by default: the same priority a normal program
 * gets. Used to show what happens to the analyser's deadlines when it runs
 * at that same priority, and when it runs above it.
 */
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int seconds;

static void *spin(void *arg)
{
    (void)arg;
    enum { BUF = 256 * 1024 };
    unsigned char *buf = calloc(BUF, 1);
    if (!buf) return NULL;
    unsigned x = 1;
    time_t end = seconds ? time(NULL) + seconds : 0;
    for (unsigned long k = 0;; k++) {
        x = x * 1103515245u + 12345u;
        buf[x % BUF] ^= (unsigned char)x;
        if (end && (k & 0xfffff) == 0 && time(NULL) >= end) break;
    }
    free(buf);
    return NULL;
}

int main(int argc, char **argv)
{
    int threads = 4, prio = 10, opt;
    while ((opt = getopt(argc, argv, "t:p:s:")) != -1) {
        switch (opt) {
        case 't': threads = atoi(optarg); break;
        case 'p': prio = atoi(optarg); break;
        case 's': seconds = atoi(optarg); break;
        default:
            fprintf(stderr, "usage: hog [-t threads] [-p prio] [-s seconds]\n");
            return 2;
        }
    }
    if (threads < 1 || threads > 64) threads = 4;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setinheritsched(&a, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&a, SCHED_RR);
    struct sched_param sp = { .sched_priority = prio };
    pthread_attr_setschedparam(&a, &sp);
    pthread_t t[64];
    for (int i = 0; i < threads; i++)
        if (pthread_create(&t[i], &a, spin, NULL) != 0) { perror("pthread_create"); return 1; }
    fprintf(stderr, "hog: %d busy threads at round-robin priority %d%s\n", threads, prio,
            seconds ? "" : " (until killed)");
    for (int i = 0; i < threads; i++) pthread_join(t[i], NULL);
    return 0;
}
