/*
 * shock.c - streaming shock-advisory engine. See shock.h.
 *
 * NOT A MEDICAL DEVICE. Research and demonstration code only.
 */
#include "shock.h"
#include "shock_model.h"

#include <math.h>
#include <string.h>

#define PI_F 3.14159265358979f

const char *const shock_feature_names[F_COUNT] = {
    "leak", "tcsc", "kurt", "domf", "vfband", "bpm", "rrcv", "logamp",
    "psr", "slope", "sampen", "beatcorr"
};

/* 2nd-order Butterworth band-pass, 1-30 Hz at 250 Hz, as two biquads
 * (scipy.signal.butter(2, [1, 30], 'bandpass', fs=250, output='sos')). */
static const float SOS[2][6] = {
    { 0.08635926487f, 0.1727185297f, 0.08635926487f, 1.0f, -1.019818799f, 0.3726296118f },
    { 1.0f,          -2.0f,          1.0f,           1.0f, -1.964570512f, 0.9652302465f },
};

#define REFRACTORY   (SHOCK_FS / 5)          /* 200 ms */
#define LEARN        (2 * SHOCK_FS)          /* 2 s learning period */
#define MIN_THR      0.0004f                 /* floor for the QRS threshold */
#define MWI_LEN      38                      /* 150 ms */

void shock_init(shock_engine_t *e)
{
    memset(e, 0, sizeof(*e));
    e->rr_mean = SHOCK_FS;                   /* assume 60 bpm to start */
    e->prev_p = -1.0f;
}

static float bandpass(shock_engine_t *e, float x)
{
    for (int s = 0; s < 2; s++) {
        const float *c = SOS[s];
        float y = c[0] * x + e->z[s][0];
        e->z[s][0] = c[1] * x - c[4] * y + e->z[s][1];
        e->z[s][1] = c[2] * x - c[5] * y;
        x = y;
    }
    return x;
}

/* Start the filter in its steady state for a constant input x, as if the
 * signal had always been at that level. Without this, a freshly started
 * analyser (first boot, or a restart by SLM) shows a ringing transient
 * from the electrode's DC offset for about half a second. */
static void bandpass_prime(shock_engine_t *e, float x)
{
    for (int s = 0; s < 2; s++) {
        const float *c = SOS[s];
        float g = (c[0] + c[1] + c[2]) / (c[3] + c[4] + c[5]);   /* DC gain */
        float y = g * x;
        e->z[s][1] = c[2] * x - c[5] * y;
        e->z[s][0] = y - c[0] * x;
        x = y;
    }
}

static inline float hist_at(const shock_engine_t *e, uint32_t idx)
{
    return e->hist[idx % SHOCK_HIST];
}

/* Locate the R wave: the largest absolute filtered value in [from, to]. */
static uint32_t locate_r(const shock_engine_t *e, uint32_t from, uint32_t to)
{
    uint32_t best = to;
    float bv = -1.0f;
    for (uint32_t i = from; i <= to; i++) {
        float v = fabsf(hist_at(e, i));
        if (v > bv) { bv = v; best = i; }
    }
    return best;
}

/* Returns 1 and sets *beat when a beat is confirmed at this sample. */
static int qrs_step(shock_engine_t *e, float y, uint32_t idx, uint32_t *beat)
{
    float d = y - e->d2;
    e->d2 = e->d1;
    e->d1 = y;
    float sq = d * d;
    e->mwi_sum += sq - e->mwi_buf[e->mwi_pos];
    e->mwi_buf[e->mwi_pos] = sq;
    e->mwi_pos = (e->mwi_pos + 1) % MWI_LEN;
    float m = e->mwi_sum / MWI_LEN;
    if (m < 0.0f) m = 0.0f;

    if (idx < LEARN) {                       /* learn the signal level */
        if (m > e->spk) e->spk = m;
        e->npk = 0.125f * e->spk;
        if (idx == LEARN - 1) e->spk *= 0.5f;
        return 0;
    }

    /* If no beat for a long time, lower the signal estimate (search back). */
    uint32_t gap = idx - e->last_beat;
    uint32_t decay = e->rr_mean + e->rr_mean / 2;
    if (decay < SHOCK_FS) decay = SHOCK_FS;
    if (gap > 0 && gap % decay == 0) e->spk *= 0.5f;

    float thr = e->npk + 0.25f * (e->spk - e->npk);
    if (thr < MIN_THR) thr = MIN_THR;

    int found = 0;
    /* A pending peak is confirmed once no larger peak followed within the
     * refractory period (adds 200 ms of latency, like most AED detectors). */
    if (e->pend && idx - e->pend_idx >= REFRACTORY) {
        e->pend = 0;
        uint32_t p = e->pend_idx;
        uint32_t from = p > MWI_LEN + 10 ? p - MWI_LEN - 10 : 0;
        uint32_t r = locate_r(e, from, p);
        if (e->last_beat == 0 || r - e->last_beat > REFRACTORY) {
            if (e->last_beat != 0) {
                uint32_t rr = r - e->last_beat;
                if (rr < 4 * SHOCK_FS)
                    e->rr_mean = (7 * e->rr_mean + rr) / 8;
            }
            e->spk = 0.125f * e->pend_val + 0.875f * e->spk;
            e->last_beat = r;
            *beat = r;
            found = 1;
        }
    }

    /* Fast onset trigger: the integrator rises through the threshold outside
     * the refractory period. Used to synchronise a shock to the QRS. */
    if (!e->above && m > thr) {
        e->above = 1;
        if (e->last_beat == 0 || idx - e->last_beat > REFRACTORY)
            found |= 2;
    } else if (e->above && m < 0.5f * thr) {
        e->above = 0;
    }

    /* Local maximum of the integrator at idx - 1? */
    if (e->m1 > e->m2 && e->m1 >= m) {
        float pk = e->m1;
        uint32_t pi = idx - 1;
        if (pk > thr) {
            if (!e->pend) {
                e->pend = 1; e->pend_val = pk; e->pend_idx = pi;
            } else if (pk > e->pend_val) {
                e->pend_val = pk; e->pend_idx = pi;   /* keep the larger one */
            }
        } else {
            e->npk = 0.125f * pk + 0.875f * e->npk;
        }
    }
    e->m2 = e->m1;
    e->m1 = m;
    return found;
}

/* Power of DFT bin k of w[0..n-1] (Goertzel). */
static float goertzel(const float *w, int n, int k)
{
    float coeff = 2.0f * cosf(2.0f * PI_F * (float)k / (float)n);
    float s1 = 0.0f, s2 = 0.0f;
    for (int i = 0; i < n; i++) {
        float s0 = w[i] + coeff * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    return s1 * s1 + s2 * s2 - coeff * s1 * s2;
}

static void features(shock_engine_t *e, uint32_t start, float *x)
{
    float w[SHOCK_WIN];
    float mean = 0.0f;
    for (int i = 0; i < SHOCK_WIN; i++) {
        w[i] = hist_at(e, start + (uint32_t)i);
        mean += w[i];
    }
    mean /= SHOCK_WIN;
    float m2 = 0.0f, m4 = 0.0f, sabs = 0.0f, sdiff = 0.0f, amax = 0.0f;
    for (int i = 0; i < SHOCK_WIN; i++) {
        w[i] -= mean;
        float v = w[i], v2 = v * v;
        m2 += v2;
        m4 += v2 * v2;
        sabs += fabsf(v);
        if (fabsf(v) > amax) amax = fabsf(v);
        if (i) sdiff += fabsf(v - w[i - 1]);
    }
    m2 /= SHOCK_WIN;
    m4 /= SHOCK_WIN;
    x[F_KURT] = m2 > 1e-12f ? m4 / (m2 * m2) : 0.0f;
    x[F_LOGAMP] = log10f(sqrtf(m2) * 1000.0f + 1.0f);   /* uV */

    /* VF-filter leakage */
    int N = sdiff > 1e-9f ? (int)(PI_F * sabs / sdiff + 0.5f) : 1;
    if (N < 1) N = 1;
    if (N > SHOCK_WIN / 2) N = SHOCK_WIN / 2;
    float num = 0.0f, den = 0.0f;
    for (int i = N; i < SHOCK_WIN; i++) {
        num += fabsf(w[i] + w[i - N]);
        den += fabsf(w[i]) + fabsf(w[i - N]);
    }
    x[F_LEAK] = den > 1e-9f ? num / den : 1.0f;

    /* Threshold crossing sample count, with 0.25 s cosine tapers. */
    int taper = SHOCK_FS / 4, cnt = 0;
    for (int i = 0; i < SHOCK_WIN; i++) {
        float g = 1.0f;
        if (i < taper) g = 0.5f * (1.0f - cosf(PI_F * i / taper));
        else if (i >= SHOCK_WIN - taper) g = 0.5f * (1.0f - cosf(PI_F * (SHOCK_WIN - 1 - i) / taper));
        if (amax > 1e-9f && fabsf(w[i] * g) / amax > 0.2f) cnt++;
    }
    x[F_TCSC] = 100.0f * cnt / SHOCK_WIN;

    /* Phase-space reconstruction (Amann 2007): plot w(t) against w(t+0.5 s)
     * on a 40x40 grid and count the cells visited. Organised rhythms trace a
     * thin loop; fibrillation fills the plane. */
    {
        float lo = w[0], hi = w[0];
        for (int i = 1; i < SHOCK_WIN; i++) {
            if (w[i] < lo) lo = w[i];
            if (w[i] > hi) hi = w[i];
        }
        uint8_t grid[40 * 40];
        memset(grid, 0, sizeof grid);
        int tau = SHOCK_FS / 2, visited = 0;
        float span = hi - lo > 1e-9f ? hi - lo : 1.0f;
        for (int i = 0; i + tau < SHOCK_WIN; i++) {
            int a = (int)((w[i] - lo) / span * 39.999f);
            int b = (int)((w[i + tau] - lo) / span * 39.999f);
            if (!grid[a * 40 + b]) { grid[a * 40 + b] = 1; visited++; }
        }
        x[F_PSR] = visited / 1600.0f;
    }

    /* Steep-slope fraction: QRS complexes are the only steep part of an
     * organised ECG; in fibrillation steep slopes are everywhere. */
    {
        float dmax = 0.0f;
        for (int i = 1; i < SHOCK_WIN; i++) {
            float d = fabsf(w[i] - w[i - 1]);
            if (d > dmax) dmax = d;
        }
        int steep = 0;
        for (int i = 1; i < SHOCK_WIN; i++)
            if (fabsf(w[i] - w[i - 1]) > 0.25f * dmax) steep++;
        x[F_SLOPE] = dmax > 1e-9f ? (float)steep / (SHOCK_WIN - 1) : 0.0f;
    }

    /* Sample entropy, m = 2, r = 0.2 * SD, on the signal decimated to 125 Hz. */
    {
        enum { M = SHOCK_WIN / 2 };
        float v[M];
        for (int i = 0; i < M; i++) v[i] = w[2 * i];
        float r = 0.2f * sqrtf(m2);
        long A = 0, B = 0;
        for (int i = 0; i + 2 < M; i++) {
            for (int j = i + 1; j + 2 < M; j++) {
                if (fabsf(v[i] - v[j]) <= r && fabsf(v[i + 1] - v[j + 1]) <= r) {
                    B++;
                    if (fabsf(v[i + 2] - v[j + 2]) <= r) A++;
                }
            }
        }
        x[F_SAMPEN] = (A > 0 && B > 0) ? -logf((float)A / (float)B) : 3.0f;
    }

    /* Spectrum: Hann window, 0.25 Hz bins from 0.5 to 30 Hz. */
    for (int i = 0; i < SHOCK_WIN; i++)
        w[i] *= 0.5f * (1.0f - cosf(2.0f * PI_F * i / (SHOCK_WIN - 1)));
    float ptot = 0.0f, pvf = 0.0f, pbest = -1.0f;
    int kbest = 2;
    for (int k = 2; k <= 120; k++) {
        float p = goertzel(w, SHOCK_WIN, k);
        ptot += p;
        if (k >= 10 && k <= 30) pvf += p;
        if (k <= 60 && p > pbest) { pbest = p; kbest = k; }
    }
    x[F_DOMF] = kbest * ((float)SHOCK_FS / SHOCK_WIN);
    x[F_VFBAND] = ptot > 0.0f ? pvf / ptot : 0.0f;

    /* Beats inside this window. */
    uint32_t end = start + SHOCK_WIN;
    uint32_t inwin[SHOCK_MAX_BEATS];
    int nb = 0, keep = 0;
    for (int i = 0; i < e->nbeats; i++) {
        uint32_t b = e->beats[i];
        if (b >= start && b < end && nb < SHOCK_MAX_BEATS) inwin[nb++] = b;
        if (b >= end) e->beats[keep++] = b;   /* belongs to the next window */
    }
    e->nbeats = keep;
    x[F_BPM] = nb * (60.0f / 4.0f);
    if (nb >= 3) {
        float rm = 0.0f, rs = 0.0f;
        for (int i = 1; i < nb; i++) rm += (float)(inwin[i] - inwin[i - 1]);
        rm /= (nb - 1);
        for (int i = 1; i < nb; i++) {
            float dv = (float)(inwin[i] - inwin[i - 1]) - rm;
            rs += dv * dv;
        }
        x[F_RRCV] = sqrtf(rs / (nb - 1)) / rm;
    } else {
        x[F_RRCV] = 0.0f;
    }

    /* Beat-to-beat similarity: correlate +/-100 ms around consecutive R waves. */
    {
        const int H = SHOCK_FS / 10;
        float csum = 0.0f;
        int cn = 0;
        for (int i = 1; i < nb; i++) {
            uint32_t a = inwin[i - 1], b = inwin[i];
            if (a < (uint32_t)H || e->n - b <= (uint32_t)H) continue;
            if (e->n - a + H >= SHOCK_HIST) continue;
            float ma = 0, mb = 0;
            for (int k = -H; k <= H; k++) { ma += hist_at(e, a + k); mb += hist_at(e, b + k); }
            ma /= (2 * H + 1); mb /= (2 * H + 1);
            float sab = 0, saa = 0, sbb = 0;
            for (int k = -H; k <= H; k++) {
                float da = hist_at(e, a + k) - ma, db = hist_at(e, b + k) - mb;
                sab += da * db; saa += da * da; sbb += db * db;
            }
            if (saa > 1e-12f && sbb > 1e-12f) { csum += sab / sqrtf(saa * sbb); cn++; }
        }
        x[F_BEATCORR] = cn ? csum / cn : 0.0f;
    }
}

float shock_classify(const float x[F_COUNT])
{
    /* Gradient-boosted trees: walk each tree to a leaf and sum the leaves. */
    float z = 0.0f;
    for (int t = 0; t < SHOCK_NTREES; t++) {
        int n = SHOCK_ROOT[t];
        while (SHOCK_FEAT[n] >= 0)
            n = ((double)x[SHOCK_FEAT[n]] <= SHOCK_THR[n]) ? SHOCK_LEFT[n] : SHOCK_RIGHT[n];
        z += SHOCK_VAL[n];
    }
    z = SHOCK_INIT + SHOCK_LR * z;
    return 1.0f / (1.0f + expf(-z));
}

int shock_push(shock_engine_t *e, int16_t uv, uint32_t *beat_sample,
               shock_window_t *win)
{
    int ev = 0;
    uint32_t idx = e->n;
    if (e->n == 0) bandpass_prime(e, (float)uv * 0.001f);
    float y = bandpass(e, (float)uv * 0.001f);   /* uV -> mV */
    e->hist[idx % SHOCK_HIST] = y;

    uint32_t b;
    int q = qrs_step(e, y, idx, &b);
    if (q & 2) ev |= SHOCK_EV_ONSET;
    if (q & 1) {
        if (e->nbeats < SHOCK_MAX_BEATS) e->beats[e->nbeats++] = b;
        if (beat_sample) *beat_sample = b;
        ev |= SHOCK_EV_BEAT;
    }

    e->n = idx + 1;
    if (e->n % SHOCK_WIN == 0 && win) {
        uint32_t start = e->n - SHOCK_WIN;
        features(e, start, win->x);
        win->start_sample = start;
        win->p_window = shock_classify(win->x);
        win->p_decision = e->prev_p < 0.0f ? win->p_window
                                           : 0.5f * (win->p_window + e->prev_p);
        e->prev_p = win->p_window;
        win->shockable = win->p_decision >= SHOCK_THRESHOLD;
        ev |= SHOCK_EV_WINDOW;
    }
    return ev;
}
