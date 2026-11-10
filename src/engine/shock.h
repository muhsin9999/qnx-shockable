/*
 * shock.h - streaming shock-advisory engine (portable C99, no heap).
 *
 * Feed one ECG sample at a time (microvolts, 250 Hz). The engine:
 *   - band-pass filters the signal (1-30 Hz),
 *   - detects heartbeats (R waves) with a Pan-Tompkins style detector,
 *   - every 4 seconds computes rhythm features and classifies the
 *     window as shockable or non-shockable.
 *
 * NOT A MEDICAL DEVICE. Research and demonstration code only.
 */
#ifndef SHOCK_H
#define SHOCK_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SHOCK_FS          250                 /* samples per second   */
#define SHOCK_WIN         (4 * SHOCK_FS)      /* analysis window       */
#define SHOCK_HIST        (2 * SHOCK_WIN)     /* filtered history ring */
#define SHOCK_MAX_BEATS   64                  /* beats kept per window */

enum shock_feature {
    F_LEAK = 0,     /* VF-filter leakage (Kuo & Dillman)               */
    F_TCSC,         /* threshold crossing sample count, % of samples   */
    F_KURT,         /* kurtosis of the window                          */
    F_DOMF,         /* dominant frequency, Hz                          */
    F_VFBAND,       /* power fraction in 2.5-7.5 Hz                    */
    F_BPM,          /* detected beats per minute                       */
    F_RRCV,         /* RR-interval coefficient of variation            */
    F_LOGAMP,       /* log10 of the window's standard deviation, uV    */
    F_PSR,          /* phase-space reconstruction: fraction of grid filled */
    F_SLOPE,        /* fraction of samples with a steep slope          */
    F_SAMPEN,       /* sample entropy (m = 2, r = 0.2 SD, 125 Hz)      */
    F_BEATCORR,     /* mean correlation between consecutive beats      */
    F_COUNT
};

typedef struct {
    float    x[F_COUNT];
    float    p_window;      /* shock probability for this 4 s window      */
    float    p_decision;    /* mean of this and the previous window (8 s) */
    uint8_t  shockable;     /* 1 = shock advised (p_decision >= threshold) */
    uint32_t start_sample;  /* first sample index of the window     */
} shock_window_t;

typedef struct {
    /* band-pass filter state (two biquads, direct form II transposed) */
    float z[2][2];
    /* filtered history ring */
    float    hist[SHOCK_HIST];
    uint32_t n;                     /* samples seen so far */
    /* QRS detector */
    float    d1, d2;                /* last filtered samples for derivative */
    float    mwi_buf[38];           /* moving-window integrator (150 ms)    */
    float    mwi_sum;
    int      mwi_pos;
    float    spk, npk;              /* signal / noise peak levels           */
    float    m1, m2;                /* previous integrator outputs          */
    int      pend;                  /* a QRS peak is waiting to be confirmed */
    int      above;                 /* integrator above threshold (onset armed) */
    float    pend_val;              /* its integrator height                */
    uint32_t pend_idx;              /* its sample index                     */
    uint32_t last_beat;
    uint32_t rr_mean;               /* running RR estimate, samples         */
    /* beats in the current window */
    uint32_t beats[SHOCK_MAX_BEATS];
    int      nbeats;
    float    prev_p;                /* previous window probability, <0 = none */
} shock_engine_t;

/* Event flags returned by shock_push. */
#define SHOCK_EV_BEAT    0x1        /* a beat was detected; see *beat_sample */
#define SHOCK_EV_WINDOW  0x2        /* a window finished; see *win           */
#define SHOCK_EV_ONSET   0x4        /* a QRS is starting now (fast trigger for
                                       synchronised shocks; no 200 ms wait)   */

void shock_init(shock_engine_t *e);

/*
 * Push one sample (microvolts). Returns a mask of SHOCK_EV_* flags.
 * beat_sample receives the sample index of a newly detected R wave.
 * win receives the analysis of a finished 4-second window.
 */
int shock_push(shock_engine_t *e, int16_t uv, uint32_t *beat_sample,
               shock_window_t *win);

/* Classify a feature vector (used by shock_push; exposed for tests). */
float shock_classify(const float x[F_COUNT]);

extern const char *const shock_feature_names[F_COUNT];

#ifdef __cplusplus
}
#endif
#endif
