/*
 * telemetry - serves the monitor to a browser, at low priority.
 *
 * Reads the analyser's display events from the shared-memory ring and
 * streams them over Server-Sent Events (see src/telemetry/sse.c). Nothing
 * here can delay the analyser: the analyser never waits for this process,
 * and if this process falls behind it simply skips events.
 *
 *   telemetry [-P PORT] [-w page.html] [-p PRIO]
 *
 * NOT A MEDICAL DEVICE.
 */
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "ipc.h"
#include "sse.h"

int main(int argc, char **argv)
{
    int port = 8080, prio = 12, opt;
    const char *page = "/data/shockable/index.html";
    while ((opt = getopt(argc, argv, "P:w:p:")) != -1) {
        switch (opt) {
        case 'P': port = atoi(optarg); break;
        case 'w': page = optarg; break;
        case 'p': prio = atoi(optarg); break;
        default:
            fprintf(stderr, "usage: telemetry [-P port] [-w page.html] [-p prio]\n");
            return 2;
        }
    }
    struct sched_param sp = { .sched_priority = prio };
    if (sched_setscheduler(0, SCHED_RR, &sp) == -1) perror("sched_setscheduler");

    int fd = shm_open(TEL_SHM_NAME, O_RDWR | O_CREAT, 0644);
    if (fd == -1 || ftruncate(fd, sizeof(tel_ring_t)) == -1) { perror("shm_open"); return 1; }
    tel_ring_t *tel = mmap(NULL, sizeof(tel_ring_t), PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (tel == MAP_FAILED) { perror("mmap"); return 1; }

    if (sse_start(port, page) != 0) { perror("sse_start"); return 1; }
    fprintf(stderr, "telemetry: monitor on port %d, priority %d\n", port, prio);

    uint32_t tail = __atomic_load_n(&tel->head, __ATOMIC_ACQUIRE);
    uint32_t skipped = 0;
    char event[TEL_EVLEN], data[TEL_DATALEN];
    const struct timespec nap = { 0, 20 * 1000000L };      /* 50 Hz is plenty for a display */
    for (;;) {
        uint32_t head = __atomic_load_n(&tel->head, __ATOMIC_ACQUIRE);
        if (head < tail) tail = head;                        /* analyser restarted the ring */
        if (head - tail > TEL_SLOTS - 64) {                  /* fell behind: drop the oldest */
            skipped += head - tail - TEL_SLOTS / 2;
            tail = head - TEL_SLOTS / 2;
        }
        while (tail != head) {
            const tel_slot_t *s = &tel->slot[tail % TEL_SLOTS];
            if (__atomic_load_n(&s->seq, __ATOMIC_ACQUIRE) != tail + 1) { tail++; skipped++; continue; }
            memcpy(event, s->event, sizeof event);
            memcpy(data, s->data, sizeof data);
            event[TEL_EVLEN - 1] = 0;
            data[TEL_DATALEN - 1] = 0;
            if (__atomic_load_n(&s->seq, __ATOMIC_ACQUIRE) == tail + 1)   /* not overwritten meanwhile */
                sse_publish(event, data);
            tail++;
        }
        nanosleep(&nap, NULL);
    }
}
