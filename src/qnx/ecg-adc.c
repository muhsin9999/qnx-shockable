/*
 * ecg-adc - simulated ECG front end, as a QNX resource manager at /dev/ecg0.
 *
 * A real AED digitises the pads with an ADC. Here a hardware-style periodic
 * timer fires every 4 ms (250 Hz) and each tick "acquires" the next sample of
 * a PhysioNet recording, stamps it with the acquisition time, and puts it in
 * a ring. A client that read()s /dev/ecg0 blocks until a sample exists; the
 * driver replies to it straight from the timer tick, so the analyser wakes
 * immediately and runs at its own (higher or lower) priority.
 *
 * Everything runs in one thread: the timer arrives as a pulse on the same
 * channel as client messages, at the priority given with -p. The channel is
 * created with _NTO_CHF_FIXED_PRIORITY, so the thread stays at that priority
 * while it handles a client's read(). Without it, QNX would run the thread at
 * the client's priority: a normal-priority reader would drop the driver to
 * priority 10, where busy threads at the same priority could delay the next
 * tick for every reader, the real-time analyser included.
 *
 *   ecg-adc -r cudb_cu01.raw [-s START_SEC] [-p PRIO] [-l]
 *
 * NOT A MEDICAL DEVICE.
 */
/* Tell the resource-manager headers which OCB type our handlers take. */
struct _iofunc_ocb;
#define RESMGR_OCB_T struct _iofunc_ocb
#define IOFUNC_OCB_T struct _iofunc_ocb

#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/neutrino.h>
#include <time.h>
#include <unistd.h>

#include "ipc.h"

#define FS          250
#define RING        1024              /* 4 s of samples */
#define MAX_READERS 4

static int16_t *sig;
static long     nsig, pos, first;
static int      loop_rec;

static ecg_sample_t ring[RING];
static uint32_t     produced;          /* samples acquired so far */

/* Readers blocked in read(), waiting for the next sample. */
static struct { int rcvid; iofunc_ocb_t *ocb; size_t nbytes; } waiting[MAX_READERS];

/* Timer jitter: how far each tick lands from its ideal time. */
static uint64_t t_start;
static int64_t  max_jitter_ns;

static uint64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

/* Copy every sample this reader has not seen yet and reply. */
static int reply_samples(int rcvid, iofunc_ocb_t *ocb, size_t nbytes)
{
    ecg_sample_t out[64];
    size_t max = nbytes / sizeof out[0];
    if (max > 64) max = 64;
    uint32_t next = (uint32_t)ocb->offset;
    int16_t flags = 0;
    if (produced - next > RING) {          /* reader fell more than 4 s behind */
        next = produced - RING;
        flags = ECG_F_OVERRUN;
    }
    size_t n = 0;
    while (next != produced && n < max) {
        out[n] = ring[next % RING];
        out[n].flags = flags;
        n++;
        next++;
    }
    ocb->offset = next;
    return MsgReply(rcvid, (long)(n * sizeof out[0]), out, n * sizeof out[0]);
}

static int io_read(resmgr_context_t *ctp, io_read_t *msg, iofunc_ocb_t *ocb)
{
    int status = iofunc_read_verify(ctp, msg, ocb, NULL);
    if (status != EOK) return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;
    if (msg->i.nbytes < sizeof(ecg_sample_t)) return EINVAL;

    if ((uint32_t)ocb->offset != produced) {
        reply_samples(ctp->rcvid, ocb, msg->i.nbytes);
        return _RESMGR_NOREPLY;
    }
    if (ocb->ioflag & O_NONBLOCK) return EAGAIN;
    for (int i = 0; i < MAX_READERS; i++) {
        if (waiting[i].rcvid == 0) {
            waiting[i].rcvid = ctp->rcvid;
            waiting[i].ocb = ocb;
            waiting[i].nbytes = msg->i.nbytes;
            return _RESMGR_NOREPLY;            /* reply when a sample arrives */
        }
    }
    return EBUSY;
}

/* A new reader starts at the newest sample, not at the start of the ring. */
static int io_open(resmgr_context_t *ctp, io_open_t *msg, RESMGR_HANDLE_T *handle, void *extra)
{
    int status = iofunc_open_default(ctp, msg, handle, extra);
    if (status == EOK) {
        iofunc_ocb_t *ocb = resmgr_ocb(ctp);
        if (ocb) ocb->offset = produced;
    }
    return status;
}

/* A client that is killed or signalled while blocked must be let go. */
static int io_unblock(resmgr_context_t *ctp, io_pulse_t *msg, iofunc_ocb_t *ocb)
{
    (void)msg; (void)ocb;
    for (int i = 0; i < MAX_READERS; i++)
        if (waiting[i].rcvid == ctp->rcvid) {
            waiting[i].rcvid = 0;
            MsgError(ctp->rcvid, EINTR);
        }
    return _RESMGR_NOREPLY;
}

static int io_close_ocb(resmgr_context_t *ctp, void *reserved, iofunc_ocb_t *ocb)
{
    for (int i = 0; i < MAX_READERS; i++)
        if (waiting[i].rcvid && waiting[i].ocb == ocb) waiting[i].rcvid = 0;
    return iofunc_close_ocb_default(ctp, reserved, ocb);
}

/* Timer tick: acquire one sample and wake any blocked readers. */
static int on_tick(message_context_t *ctp, int code, unsigned flags, void *handle)
{
    (void)ctp; (void)code; (void)flags; (void)handle;
    uint64_t t = now_ns();
    uint64_t due = t_start + (uint64_t)produced * (1000000000 / FS);
    int64_t jitter = (int64_t)(t - due);
    if (jitter < 0) jitter = -jitter;
    if (produced > FS && jitter > max_jitter_ns) max_jitter_ns = jitter;

    if (pos >= nsig) {
        if (!loop_rec) return 0;
        pos = first;
    }
    ecg_sample_t *s = &ring[produced % RING];
    s->index = produced;
    s->uv = sig[pos++];
    s->flags = 0;
    s->t_acq_ns = t;
    s->t_due_ns = due;
    produced++;

    for (int i = 0; i < MAX_READERS; i++)
        if (waiting[i].rcvid) {
            int r = waiting[i].rcvid;
            waiting[i].rcvid = 0;
            reply_samples(r, waiting[i].ocb, waiting[i].nbytes);
        }

    if (produced % (60 * FS) == 0)
        fprintf(stderr, "ecg-adc: %u samples, worst timer jitter %.1f us\n",
                produced, max_jitter_ns / 1000.0);
    return 0;
}

static void load(const char *path, double start_s)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(1); }
    fseek(f, 0, SEEK_END);
    nsig = ftell(f) / 2;
    fseek(f, 0, SEEK_SET);
    sig = malloc((size_t)nsig * sizeof *sig);
    if (!sig || fread(sig, 2, (size_t)nsig, f) != (size_t)nsig) { fprintf(stderr, "read failed\n"); exit(1); }
    fclose(f);
    /* Start on a 4 s window boundary so the analyser's windows line up
     * with the annotated ones. */
    first = ((long)(start_s * FS) / 1000) * 1000;
    if (first >= nsig) first = 0;
    pos = first;
}

int main(int argc, char **argv)
{
    const char *raw = NULL;
    double start_s = 0;
    int prio = 50, opt;
    while ((opt = getopt(argc, argv, "r:s:p:l")) != -1) {
        switch (opt) {
        case 'r': raw = optarg; break;
        case 's': start_s = atof(optarg); break;
        case 'p': prio = atoi(optarg); break;
        case 'l': loop_rec = 1; break;
        default:
            fprintf(stderr, "usage: ecg-adc -r file.raw [-s start_sec] [-p prio] [-l]\n");
            return 2;
        }
    }
    if (!raw) { fprintf(stderr, "ecg-adc: -r file.raw is required\n"); return 2; }
    load(raw, start_s);

    struct sched_param sp = { .sched_priority = prio };
    if (sched_setscheduler(0, SCHED_FIFO, &sp) == -1) perror("sched_setscheduler");

    int chid = ChannelCreate(_NTO_CHF_DISCONNECT | _NTO_CHF_UNBLOCK | _NTO_CHF_FIXED_PRIORITY);
    if (chid == -1) { perror("ChannelCreate"); return 1; }
    dispatch_t *dpp = dispatch_create_channel(chid, 0);
    if (!dpp) { perror("dispatch_create_channel"); return 1; }

    static resmgr_connect_funcs_t cfuncs;
    static resmgr_io_funcs_t      iofuncs;
    static iofunc_attr_t          attr;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cfuncs, _RESMGR_IO_NFUNCS, &iofuncs);
    cfuncs.open      = io_open;
    iofuncs.read     = io_read;
    iofuncs.unblock  = io_unblock;
    iofuncs.close_ocb = io_close_ocb;
    iofunc_attr_init(&attr, S_IFCHR | 0444, NULL, NULL);

    resmgr_attr_t rattr = { .nparts_max = 1, .msg_max_size = 2048 };
    if (resmgr_attach(dpp, &rattr, ECG_DEVICE, _FTYPE_ANY, 0, &cfuncs, &iofuncs, &attr) == -1) {
        perror("resmgr_attach");
        return 1;
    }

    /* The 250 Hz acquisition timer delivers a pulse to our own channel. */
    int code = pulse_attach(dpp, MSG_FLAG_ALLOC_PULSE, 0, on_tick, NULL);
    int coid = message_connect(dpp, MSG_FLAG_SIDE_CHANNEL);
    if (code == -1 || coid == -1) { perror("pulse_attach/message_connect"); return 1; }
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, coid, prio, code, 0);
    timer_t tid;
    if (timer_create(CLOCK_MONOTONIC, &ev, &tid) == -1) { perror("timer_create"); return 1; }

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    t_start = now_ns() + 100000000ull;                  /* first tick in 100 ms */
    struct itimerspec its = {
        .it_value    = { (time_t)(t_start / 1000000000ull), (long)(t_start % 1000000000ull) },
        .it_interval = { 0, 1000000000L / FS },
    };
    if (timer_settime(tid, TIMER_ABSTIME, &its, NULL) == -1) { perror("timer_settime"); return 1; }

    fprintf(stderr, "ecg-adc: %s from %.0f s, %ld samples, 250 Hz, priority %d, serving %s\n",
            raw, first / (double)FS, nsig - first, prio, ECG_DEVICE);
    for (;;) {
        if (!dispatch_block(ctp)) { if (errno == EINTR) continue; perror("dispatch_block"); return 1; }
        dispatch_handler(ctp);
    }
}
