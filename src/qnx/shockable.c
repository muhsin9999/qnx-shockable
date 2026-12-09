/*
 * shockable - the analyser: shock-advisory engine + AED state machine on QNX.
 *
 * Blocks in read() on /dev/ecg0 (the ecg-adc resource manager). Every sample
 * goes through the engine and the advisor, and its latency is measured from
 * the moment the driver acquired it. The deadline is the sample period
 * (4 ms): a sample must be fully processed before the next one arrives.
 *
 * Every QRS onset trigger (the moment a synchronised shock would fire) is
 * also timed: a synchronised shock must land within 60 ms of the R wave
 * (IEC 60601-2-4), so a trigger that is acted on more than 60 ms after its
 * sample was acquired would put the shock outside that window, towards the
 * T wave, where a shock can itself start ventricular fibrillation.
 *
 * Display events go to the telemetry process through a shared-memory ring
 * that the analyser never waits on.
 *
 *   shockable [-p PRIO | -n] [-s START_SEC] [-t labels.csv -r db_record] [-L text] [-T shm]
 *
 *   -p PRIO   run SCHED_FIFO at PRIO (default 40)
 *   -n        "naive": ordinary SCHED_OTHER priority 10, like a normal app
 *   -s SEC    same start offset given to ecg-adc (for global sample numbers)
 *   -t, -r    annotation file and record name, to show the true rhythm
 *   -L text   load description shown on the monitor
 *   -T shm    telemetry ring name (default /shockable-tel); one per analyser
 *
 * NOT A MEDICAL DEVICE.
 */
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "advisor.h"
#include "ipc.h"
#include "shock.h"

#define MAX_WIN  16384
#define HBINS    1000                  /* latency histogram, 10 us bins */
#define SYNC_WINDOW_NS 60000000ull     /* IEC 60601-2-4: shock within 60 ms of the R wave */

static char truth[MAX_WIN][16];
static tel_ring_t *tel;
static volatile sig_atomic_t stop;

static void on_signal(int s) { (void)s; stop = 1; }

static uint64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

/* Single writer: mark the slot invalid, fill it, then publish it. */
static void publish(const char *event, const char *data)
{
    if (!tel) return;
    uint32_t n = tel->head;
    tel_slot_t *s = &tel->slot[n % TEL_SLOTS];
    __atomic_store_n(&s->seq, 0, __ATOMIC_RELEASE);
    snprintf(s->event, sizeof s->event, "%s", event);
    snprintf(s->data, sizeof s->data, "%s", data);
    __atomic_store_n(&s->seq, n + 1, __ATOMIC_RELEASE);
    __atomic_store_n(&tel->head, n + 1, __ATOMIC_RELEASE);
}

static void open_telemetry(const char *name)
{
    int fd = shm_open(name, O_RDWR | O_CREAT, 0644);
    if (fd == -1 || ftruncate(fd, sizeof(tel_ring_t)) == -1) { perror("shm_open"); return; }
    tel = mmap(NULL, sizeof(tel_ring_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (tel == MAP_FAILED) { tel = NULL; perror("mmap"); return; }
    tel->magic = TEL_MAGIC;
}

static void load_truth(const char *labels, const char *rec)
{
    char db[16] = {0}, r0[32] = {0};
    if (!labels || !rec || sscanf(rec, "%15[^_]_%31s", db, r0) != 2) return;
    FILE *f = fopen(labels, "r");
    if (!f) { perror(labels); return; }
    char line[256];
    while (fgets(line, sizeof line, f)) {
        char d[16], r[32], lab[4], rh[16];
        int w;
        unsigned st;
        if (sscanf(line, "%15[^,],%31[^,],%d,%u,%3[^,],%15s", d, r, &w, &st, lab, rh) == 6 &&
            !strcmp(d, db) && !strcmp(r, r0) && w >= 0 && w < MAX_WIN)
            snprintf(truth[w], sizeof truth[w], "%s", rh);
    }
    fclose(f);
}

int main(int argc, char **argv)
{
    int prio = 40, naive = 0, opt;
    double start_s = 0;
    const char *labels = NULL, *rec = NULL, *load_txt = NULL, *tel_name = TEL_SHM_NAME;
    while ((opt = getopt(argc, argv, "p:ns:t:r:L:T:")) != -1) {
        switch (opt) {
        case 'p': prio = atoi(optarg); break;
        case 'n': naive = 1; break;
        case 's': start_s = atof(optarg); break;
        case 't': labels = optarg; break;
        case 'r': rec = optarg; break;
        case 'L': load_txt = optarg; break;
        case 'T': tel_name = optarg; break;
        default:
            fprintf(stderr, "usage: shockable [-p prio | -n] [-s sec] [-t labels.csv -r db_rec] [-L text] [-T shm]\n");
            return 2;
        }
    }
    load_truth(labels, rec);
    long first = ((long)(start_s * SHOCK_FS) / SHOCK_WIN) * SHOCK_WIN;

    struct sched_param sp = { .sched_priority = naive ? 10 : prio };
    if (sched_setscheduler(0, naive ? SCHED_OTHER : SCHED_FIFO, &sp) == -1) perror("sched_setscheduler");
    char mode[96];
    if (naive) snprintf(mode, sizeof mode, "analyser at normal priority 10");
    else       snprintf(mode, sizeof mode, "analyser FIFO priority %d", prio);

    /* Real-time process: keep every page in RAM so no sample waits for a page fault. */
    if (!naive && mlockall(MCL_CURRENT | MCL_FUTURE) == -1) perror("mlockall");

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    open_telemetry(tel_name);

    int fd = open(ECG_DEVICE, O_RDONLY);
    if (fd == -1) { perror(ECG_DEVICE); return 1; }
    fprintf(stderr, "shockable: %s, reading %s\n", mode, ECG_DEVICE);

    static shock_engine_t eng;
    advisor_t adv;
    adv_config_t cfg;
    shock_init(&eng);
    adv_default_config(&cfg);
    adv_init(&adv, &cfg);

    const uint64_t period = 1000000000ull / SHOCK_FS;
    static uint32_t hist[HBINS + 1];
    uint64_t max_late = 0, sum_late = 0, max_tick = 0, sec_max = 0;
    uint32_t missed = 0, nproc = 0, overruns = 0;
    uint32_t trig = 0, trig_out = 0;   /* QRS onset triggers; those acted on > 60 ms late */
    uint64_t trig_max = 0, trig_sum = 0;
    int16_t chunk[10];
    int nchunk = 0, nb = 0;
    char beats[256] = "", msg[TEL_DATALEN];
    uint32_t base = 0;
    long off = first;              /* engine sample 0 = this sample of the record */
    int have_base = 0;

    ecg_sample_t buf[64];
    while (!stop) {
        ssize_t got = read(fd, buf, sizeof buf);
        if (got < 0) { if (errno == EINTR) continue; perror("read"); break; }
        int n = (int)(got / (ssize_t)sizeof buf[0]);
        for (int j = 0; j < n; j++) {
            const ecg_sample_t *s = &buf[j];
            if (!have_base) {
                base = s->index; have_base = 1; off = first + (long)base;
                /* Announce this start, so a restart (e.g. by SLM) is visible. */
                snprintf(msg, sizeof msg, "{\"n\":%ld,\"pid\":%d}", off, (int)getpid());
                publish("boot", msg);
            }
            uint32_t i = s->index - base;                /* engine sample index */
            if (s->flags & ECG_F_OVERRUN) overruns++;
            if (i >= SHOCK_FS && s->t_acq_ns > s->t_due_ns && s->t_acq_ns - s->t_due_ns > max_tick)
                max_tick = s->t_acq_ns - s->t_due_ns;          /* timer lateness, after 1 s warm-up */

            uint32_t beat;
            shock_window_t w;
            int ev = shock_push(&eng, s->uv, &beat, &w);
            adv_event_t ae = adv_step(&adv, i, ev, &w);

            uint64_t late = now_ns() - s->t_acq_ns;      /* acquisition -> decision done */
            if (late > max_late) max_late = late;
            if (late > sec_max) sec_max = late;
            sum_late += late;
            if (late > period) missed++;
            if (ev & SHOCK_EV_ONSET) {                   /* where a synchronised shock would fire */
                trig++;
                trig_sum += late;
                if (late > trig_max) trig_max = late;
                if (late > SYNC_WINDOW_NS) trig_out++;
            }
            uint64_t bin = late / 10000;
            hist[bin > HBINS ? HBINS : bin]++;
            nproc++;

            long g = (long)i + off;                      /* sample number in the record */
            float fv = eng.hist[i % SHOCK_HIST] * 1000.0f;
            chunk[nchunk++] = (int16_t)(fv > 32767 ? 32767 : fv < -32768 ? -32768 : fv);
            if ((ev & SHOCK_EV_BEAT) && nb < 20)
                nb += snprintf(beats + strlen(beats), sizeof beats - strlen(beats),
                               "%s%ld", nb ? "," : "", (long)beat + off) > 0;
            if (nchunk == 10) {
                int k = snprintf(msg, sizeof msg, "{\"n\":%ld,\"s\":[", g - 9);
                for (int c = 0; c < 10; c++)
                    k += snprintf(msg + k, sizeof msg - k, "%s%d", c ? "," : "", chunk[c]);
                snprintf(msg + k, sizeof msg - k, "],\"b\":[%s]}", beats);
                publish("ecg", msg);
                nchunk = 0;
                nb = 0;
                beats[0] = 0;
            }
            if (ev & SHOCK_EV_WINDOW) {
                long gw = ((long)w.start_sample + off + SHOCK_WIN / 2) / SHOCK_WIN;   /* label at the window's centre */
                snprintf(msg, sizeof msg,
                         "{\"start\":%ld,\"p\":%.3f,\"pd\":%.3f,\"shock\":%d,\"bpm\":%.0f,\"truth\":\"%s\"}",
                         (long)w.start_sample + off, w.p_window, w.p_decision, w.shockable,
                         w.x[F_BPM], gw >= 0 && gw < MAX_WIN ? truth[gw] : "");
                publish("win", msg);
            }
            if (ae.changed) {
                snprintf(msg, sizeof msg,
                         "{\"state\":\"%s\",\"n\":%ld,\"shocked\":%d,\"synced\":%d,\"shocks\":%u}",
                         adv_state_name(adv.state), g, ae.shocked, ae.synced, adv.shocks);
                publish("state", msg);
                if (ae.shocked)
                    fprintf(stderr, "shockable: SHOCK (%s) at sample %ld\n",
                            ae.synced ? "synchronised" : "unsynchronised", g);
            }
            if (i % SHOCK_FS == SHOCK_FS - 1) {
                uint32_t acc = 0, p99 = 0;
                for (int b = 0; b <= HBINS; b++) {
                    acc += hist[b];
                    if (acc >= nproc - nproc / 100) { p99 = (uint32_t)b * 10 + 10; break; }
                }
                snprintf(msg, sizeof msg,
                         "{\"n\":%ld,\"deadline_us\":%llu,\"max_late_us\":%.1f,\"mean_late_us\":%.1f,"
                         "\"p99_us\":%u,\"sec_max_us\":%.1f,\"missed\":%u,\"overruns\":%u,\"processed\":%u,\"tick_late_us\":%.1f,"
                         "\"trig\":%u,\"trig_out\":%u,\"trig_max_us\":%.1f,"
                         "\"platform\":\"qnx\",\"rec\":\"%s\",\"prio\":%d,\"fifo\":%d,\"load\":\"%s%s%s\"}",
                         g, (unsigned long long)(period / 1000), max_late / 1000.0,
                         (double)sum_late / nproc / 1000.0, p99, sec_max / 1000.0, missed, overruns, nproc, max_tick / 1000.0,
                         trig, trig_out, trig_max / 1000.0,
                         rec ? rec : "", naive ? 10 : prio, !naive, mode, load_txt ? " · " : "", load_txt ? load_txt : "");
                publish("stats", msg);
                sec_max = 0;
                if (i % (60 * SHOCK_FS) == SHOCK_FS - 1)
                    fprintf(stderr, "shockable: %u samples, worst %.1f us, mean %.1f us, p99 <= %u us, missed %u, timer late <= %.1f us; "
                            "sync triggers %u, acted on > 60 ms late %u, worst %.1f ms\n",
                            nproc, max_late / 1000.0, (double)sum_late / nproc / 1000.0, p99, missed, max_tick / 1000.0,
                            trig, trig_out, trig_max / 1e6);
            }
        }
    }
    fprintf(stderr, "shockable: stopped after %u samples; worst %.1f us, mean %.1f us, missed %u, overruns %u, "
            "timer late <= %.1f us, shocks %u\n",
            nproc, max_late / 1000.0, nproc ? (double)sum_late / nproc / 1000.0 : 0.0, missed, overruns,
            max_tick / 1000.0, adv.shocks);
    fprintf(stderr, "shockable: sync triggers %u; acted on more than 60 ms after acquisition %u (%.1f%%); "
            "mean %.2f ms, worst %.1f ms\n",
            trig, trig_out, trig ? 100.0 * trig_out / trig : 0.0,
            trig ? (double)trig_sum / trig / 1e6 : 0.0, trig_max / 1e6);
    close(fd);
    return 0;
}
