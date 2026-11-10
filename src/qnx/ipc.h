/*
 * ipc.h - what the Shockable processes share on QNX.
 *
 *   ecg-adc  --(read() on /dev/ecg0, a resource manager)-->  shockable
 *   shockable --(telemetry ring in shared memory)--------->  telemetry
 *
 * The ECG path uses QNX message passing: the analyser blocks in read() and
 * the driver replies the moment a sample is acquired, so the analyser runs
 * at once, at its own priority.
 *
 * The telemetry path is deliberately one-way: the analyser writes into a
 * shared-memory ring and never waits for anyone. If the telemetry process is
 * slow, starved or dead, it only loses display events; the analyser cannot
 * be held up by it.
 *
 * NOT A MEDICAL DEVICE.
 */
#ifndef SHOCKABLE_IPC_H
#define SHOCKABLE_IPC_H

#include <stdint.h>

/* ---- /dev/ecg0 ---------------------------------------------------------- */

#define ECG_DEVICE "/dev/ecg0"

/* One acquired sample, as returned by read() on /dev/ecg0. */
typedef struct {
    uint32_t index;      /* sample number since the driver started          */
    int16_t  uv;         /* lead voltage in microvolts                       */
    int16_t  flags;      /* ECG_F_OVERRUN: the reader fell behind the ring   */
    uint64_t t_acq_ns;   /* CLOCK_MONOTONIC time the sample was acquired     */
    uint64_t t_due_ns;   /* when it should have been acquired (ideal 4 ms grid);
                            t_acq - t_due is the timer's lateness           */
} ecg_sample_t;

#define ECG_F_OVERRUN 0x1

/* ---- telemetry ring ----------------------------------------------------- */

#define TEL_SHM_NAME "/shockable-tel"
#define TEL_SLOTS    2048
#define TEL_EVLEN    16
#define TEL_DATALEN  488

typedef struct {
    volatile uint32_t seq;          /* n + 1 when slot holds event n; 0 while written */
    char event[TEL_EVLEN];
    char data[TEL_DATALEN];
} tel_slot_t;                       /* 508 bytes */

typedef struct {
    volatile uint32_t magic;
    volatile uint32_t head;         /* number of events ever written */
    tel_slot_t slot[TEL_SLOTS];
} tel_ring_t;

#define TEL_MAGIC 0x53484f4bu       /* "SHOK" */

#endif
