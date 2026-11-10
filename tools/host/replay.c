/*
 * replay - Linux stand-in for the QNX system, used to develop the monitor.
 *
 * Plays a prepared PhysioNet recording at its real rate (250 Hz) with
 * absolute-time pacing, runs the shock engine and the AED state machine on
 * every sample, measures how late each sample was processed, and streams
 * everything to the browser monitor over Server-Sent Events.
 *
 * On QNX the same work is split across separate processes (see src/qnx/).
 * This tool does not demonstrate real-time guarantees: Linux is not QNX.
 *
 * Usage:
 *   replay <file.raw> [--start SEC] [--labels labels.csv] [--port 8080]
 *          [--page viewer/index.html] [--loop]
 */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "advisor.h"
#include "shock.h"
#include "sse.h"

#define MAX_WIN 16384

static char truth[MAX_WIN][16];        /* annotated rhythm per 4 s window */

static void load_truth(const char *labels, const char *raw)
{
    /* raw is ".../<db>_<record>.raw" */
    const char *base = strrchr(raw, '/');
    base = base ? base + 1 : raw;
    char db[16] = {0}, rec[32] = {0};
    if (sscanf(base, "%15[^_]_%31[^.]", db, rec) != 2) return;
    FILE *f = fopen(labels, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        char d[16], r[32], lab[4], rh[16];
        int w;
        unsigned st;
        if (sscanf(line, "%15[^,],%31[^,],%d,%u,%3[^,],%15s", d, r, &w, &st, lab, rh) == 6 &&
            strcmp(d, db) == 0 && strcmp(r, rec) == 0 && w >= 0 && w < MAX_WIN)
            snprintf(truth[w], sizeof truth[w], "%s", rh);
    }
    fclose(f);
}

static int64_t ns_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec;
}

int main(int argc, char **argv)
{
    const char *raw = NULL, *labels = "data/prepared/labels.csv", *page = "viewer/index.html";
    double start_s = 0;
    int port = 8080, loop = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--start") && i + 1 < argc) start_s = atof(argv[++i]);
        else if (!strcmp(argv[i], "--labels") && i + 1 < argc) labels = argv[++i];
        else if (!strcmp(argv[i], "--port") && i + 1 < argc) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--page") && i + 1 < argc) page = argv[++i];
        else if (!strcmp(argv[i], "--loop")) loop = 1;
        else raw = argv[i];
    }
    if (!raw) {
        fprintf(stderr, "usage: %s file.raw [--start SEC] [--labels F] [--port N] [--page F] [--loop]\n", argv[0]);
        return 2;
    }
    FILE *f = fopen(raw, "rb");
    if (!f) { perror(raw); return 1; }
    fseek(f, 0, SEEK_END);
    long nsamp = ftell(f) / 2;
    int16_t *sig = malloc((size_t)nsamp * sizeof *sig);
    fseek(f, 0, SEEK_SET);
    if (!sig || fread(sig, 2, (size_t)nsamp, f) != (size_t)nsamp) { fprintf(stderr, "read failed\n"); return 1; }
    fclose(f);
    load_truth(labels, raw);
    char recname[64];
    {
        const char *b = strrchr(raw, '/');
        snprintf(recname, sizeof recname, "%s", b ? b + 1 : raw);
        char *dot = strrchr(recname, '.');
        if (dot) *dot = 0;
    }

    if (sse_start(port, page) != 0) { perror("sse_start"); return 1; }
    fprintf(stderr, "monitor: http://localhost:%d/\n", port);

    /* Start on a window boundary so window indices match the labels. */
    long first = ((long)(start_s * SHOCK_FS) / SHOCK_WIN) * SHOCK_WIN;
    if (first >= nsamp) first = 0;

    for (;;) {
        static shock_engine_t eng;
        advisor_t adv;
        adv_config_t cfg;
        shock_init(&eng);
        adv_default_config(&cfg);
        adv_init(&adv, &cfg);

        const int64_t period = 1000000000LL / SHOCK_FS;      /* 4 ms */
        int64_t t0 = ns_now() + 200000000LL;
        int64_t max_late = 0, sum_late = 0, sec_max = 0;
        uint32_t missed = 0, nproc = 0;
        int16_t chunk[10];
        int nchunk = 0;
        char beats[256] = "", msg[1024];
        int nb = 0;

        for (long k = first; k < nsamp; k++) {
            uint32_t i = (uint32_t)(k - first);        /* engine sample index */
            int64_t due = t0 + (int64_t)i * period;
            struct timespec ts = { (time_t)(due / 1000000000LL), (long)(due % 1000000000LL) };
            while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR) {}

            uint32_t beat;
            shock_window_t w;
            int ev = shock_push(&eng, sig[k], &beat, &w);
            adv_event_t ae = adv_step(&adv, i, ev, &w);

            /* Deadline: every sample must be fully processed before the next
             * one arrives (4 ms). */
            int64_t late = ns_now() - due;
            if (late > max_late) max_late = late;
            if (late > sec_max) sec_max = late;
            sum_late += late;
            if (late > period) missed++;
            nproc++;

            {   /* display the band-passed signal the analyser sees, in uV */
                float fv = eng.hist[i % SHOCK_HIST] * 1000.0f;
                chunk[nchunk++] = (int16_t)(fv > 32767 ? 32767 : fv < -32768 ? -32768 : fv);
            }
            if ((ev & SHOCK_EV_BEAT) && nb < 20)
                nb += snprintf(beats + strlen(beats), sizeof beats - strlen(beats),
                               "%s%ld", nb ? "," : "", (long)beat + first) > 0;
            if (nchunk == 10) {
                int n = snprintf(msg, sizeof msg, "{\"n\":%ld,\"s\":[", k - 9);
                for (int c = 0; c < 10; c++)
                    n += snprintf(msg + n, sizeof msg - n, "%s%d", c ? "," : "", chunk[c]);
                snprintf(msg + n, sizeof msg - n, "],\"b\":[%s]}", beats);
                sse_publish("ecg", msg);
                nchunk = 0;
                nb = 0;
                beats[0] = 0;
            }
            if (ev & SHOCK_EV_WINDOW) {
                long gw = (long)(w.start_sample + first) / SHOCK_WIN;
                snprintf(msg, sizeof msg,
                         "{\"start\":%ld,\"p\":%.3f,\"pd\":%.3f,\"shock\":%d,\"bpm\":%.0f,"
                         "\"truth\":\"%s\"}",
                         (long)w.start_sample + first, w.p_window, w.p_decision, w.shockable,
                         w.x[F_BPM], gw < MAX_WIN ? truth[gw] : "");
                sse_publish("win", msg);
            }
            if (ae.changed) {
                snprintf(msg, sizeof msg,
                         "{\"state\":\"%s\",\"n\":%ld,\"shocked\":%d,\"synced\":%d,\"shocks\":%u}",
                         adv_state_name(adv.state), (long)i + first, ae.shocked, ae.synced, adv.shocks);
                sse_publish("state", msg);
            }
            if (i % SHOCK_FS == SHOCK_FS - 1) {
                snprintf(msg, sizeof msg,
                         "{\"n\":%ld,\"deadline_us\":%lld,\"max_late_us\":%.1f,\"mean_late_us\":%.1f,\"sec_max_us\":%.1f,"
                         "\"missed\":%u,\"processed\":%u,\"platform\":\"linux-replay\",\"rec\":\"%s\"}",
                         k, (long long)(period / 1000), max_late / 1000.0,
                         (double)sum_late / nproc / 1000.0, sec_max / 1000.0, missed, nproc, recname);
                sse_publish("stats", msg);
                sec_max = 0;
            }
        }
        if (!loop) break;
    }
    free(sig);
    return 0;
}
