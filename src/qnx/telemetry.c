/*
 * telemetry - serves the monitor to a browser, at low priority.
 *
 * Reads display events from one or more analysers' shared-memory rings and
 * streams them over Server-Sent Events (see src/telemetry/sse.c). Nothing
 * here can delay an analyser: analysers never wait for this process, and if
 * this process falls behind it simply skips events.
 *
 *   telemetry [-P PORT] [-w page.html] [-p PRIO] [-R shm:lane]... [-H hog]
 *
 *   -R shm:lane  read this ring and prefix its events with "lane:" (repeatable).
 *                Without -R the default ring is read with no prefix.
 *   -H path      the load generator started by GET /api/load?on=1
 *
 * API (used by the experiment page):
 *   GET /api/load?on=1   start 4 busy threads at priority 10
 *   GET /api/load?on=0   stop them
 *   GET /api/status      {"load":true|false}
 *
 * NOT A MEDICAL DEVICE.
 */
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "ipc.h"
#include "sse.h"

#define MAX_RINGS 4

extern char **environ;

typedef struct {
    tel_ring_t *r;
    char lane[16];
    uint32_t tail;
} source_t;

static source_t src[MAX_RINGS];
static int nsrc;
static const char *hog_path = "/data/shockable/hog";
static volatile pid_t hog_pid;

static int open_ring(const char *name, const char *lane)
{
    if (nsrc == MAX_RINGS) return -1;
    int fd = shm_open(name, O_RDWR | O_CREAT, 0644);
    if (fd == -1 || ftruncate(fd, sizeof(tel_ring_t)) == -1) { perror(name); return -1; }
    tel_ring_t *r = mmap(NULL, sizeof(tel_ring_t), PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (r == MAP_FAILED) { perror("mmap"); return -1; }
    src[nsrc].r = r;
    snprintf(src[nsrc].lane, sizeof src[nsrc].lane, "%s", lane ? lane : "");
    src[nsrc].tail = __atomic_load_n(&r->head, __ATOMIC_ACQUIRE);
    nsrc++;
    return 0;
}

static int load_running(void)
{
    if (hog_pid > 0 && waitpid(hog_pid, NULL, WNOHANG) == hog_pid) hog_pid = 0;
    return hog_pid > 0;
}

static void set_load(int on)
{
    if (on && !load_running()) {
        char *argv[] = { (char *)hog_path, "-t", "4", NULL };
        pid_t pid;
        if (posix_spawn(&pid, hog_path, NULL, NULL, argv, environ) == 0) hog_pid = pid;
        else perror("posix_spawn hog");
    } else if (!on && load_running()) {
        kill(hog_pid, SIGTERM);
        waitpid(hog_pid, NULL, 0);
        hog_pid = 0;
    }
}

static int api(const char *target, char *out, size_t n)
{
    if (!strncmp(target, "/api/load", 9)) {
        const char *q = strstr(target, "on=");
        if (q) set_load(q[3] == '1');
    } else if (strcmp(target, "/api/status") != 0) {
        return 404;
    }
    snprintf(out, n, "{\"load\":%s}", load_running() ? "true" : "false");
    char ev[32];
    snprintf(ev, sizeof ev, "{\"load\":%s}", load_running() ? "true" : "false");
    sse_publish("load", ev);
    return 200;
}

static void drain(source_t *s)
{
    char event[TEL_EVLEN + 16], data[TEL_DATALEN];
    uint32_t head = __atomic_load_n(&s->r->head, __ATOMIC_ACQUIRE);
    if (head < s->tail) s->tail = head;                       /* analyser restarted the ring */
    if (head - s->tail > TEL_SLOTS - 64) s->tail = head - TEL_SLOTS / 2;   /* fell behind */
    while (s->tail != head) {
        const tel_slot_t *sl = &s->r->slot[s->tail % TEL_SLOTS];
        if (__atomic_load_n(&sl->seq, __ATOMIC_ACQUIRE) != s->tail + 1) { s->tail++; continue; }
        char name[TEL_EVLEN];
        memcpy(name, sl->event, sizeof name);
        memcpy(data, sl->data, sizeof data);
        name[TEL_EVLEN - 1] = 0;
        data[TEL_DATALEN - 1] = 0;
        if (__atomic_load_n(&sl->seq, __ATOMIC_ACQUIRE) == s->tail + 1) {   /* not overwritten */
            if (s->lane[0]) snprintf(event, sizeof event, "%s:%s", s->lane, name);
            else snprintf(event, sizeof event, "%s", name);
            sse_publish(event, data);
        }
        s->tail++;
    }
}

static void on_term(int sig)
{
    (void)sig;
    if (hog_pid > 0) kill(hog_pid, SIGTERM);
    _exit(0);
}

int main(int argc, char **argv)
{
    int port = 8080, prio = 12, opt;
    const char *page = "/data/shockable/index.html";
    while ((opt = getopt(argc, argv, "P:w:p:R:H:")) != -1) {
        switch (opt) {
        case 'P': port = atoi(optarg); break;
        case 'w': page = optarg; break;
        case 'p': prio = atoi(optarg); break;
        case 'H': hog_path = optarg; break;
        case 'R': {
            char name[64];
            snprintf(name, sizeof name, "%s", optarg);
            char *colon = strchr(name, ':');
            if (colon) *colon = 0;
            open_ring(name, colon ? colon + 1 : NULL);
            break;
        }
        default:
            fprintf(stderr, "usage: telemetry [-P port] [-w page.html] [-p prio] [-R shm:lane]... [-H hog]\n");
            return 2;
        }
    }
    struct sched_param sp = { .sched_priority = prio };
    if (sched_setscheduler(0, SCHED_RR, &sp) == -1) perror("sched_setscheduler");
    signal(SIGTERM, on_term);
    signal(SIGINT, on_term);

    if (nsrc == 0 && open_ring(TEL_SHM_NAME, NULL) != 0) return 1;
    sse_set_api(api);
    if (sse_start(port, page) != 0) { perror("sse_start"); return 1; }
    fprintf(stderr, "telemetry: monitor on port %d, priority %d, %d source(s)\n", port, prio, nsrc);

    const struct timespec nap = { 0, 20 * 1000000L };      /* 50 Hz is plenty for a display */
    for (;;) {
        for (int i = 0; i < nsrc; i++) drain(&src[i]);
        nanosleep(&nap, NULL);
    }
}
