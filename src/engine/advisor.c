/*
 * advisor.c - AED protocol state machine. See advisor.h.
 * NOT A MEDICAL DEVICE.
 */
#include "advisor.h"

#include <math.h>
#include <string.h>

static const char *const NAMES[ADV_STATE_COUNT] = {
    "ANALYZING", "CHARGING", "READY", "SHOCK", "NO_SHOCK", "ABORT", "CPR"
};

const char *adv_state_name(adv_state_t s)
{
    return (s >= 0 && s < ADV_STATE_COUNT) ? NAMES[s] : "?";
}

void adv_default_config(adv_config_t *c)
{
    c->charge_samples  = 5 * SHOCK_FS;    /* 5 s: covers at least one more
                                             window, so a rhythm change can
                                             still cancel the shock */
    c->confirm_samples = 1 * SHOCK_FS;    /* 1 s */
    c->cpr_samples     = 10 * SHOCK_FS;   /* 10 s (real devices: 2 minutes) */
    c->sync_timeout    = 1 * SHOCK_FS;    /* 1 s */
}

void adv_init(advisor_t *a, const adv_config_t *c)
{
    memset(a, 0, sizeof *a);
    a->cfg = *c;
    a->state = ADV_ANALYZING;
}

/* Regular QRS train: the last 5 onsets lie within 3 s and their intervals
 * vary by less than 15%. */
static int regular_qrs(const advisor_t *a, uint32_t now)
{
    if (a->nonsets < 5) return 0;
    uint32_t t[5];
    for (int i = 0; i < 5; i++) t[i] = a->onsets[(a->nonsets + i) % 5];   /* oldest first */
    if (now - t[0] > 3 * SHOCK_FS) return 0;
    float d[4], m = 0.0f, v = 0.0f;
    for (int i = 0; i < 4; i++) { d[i] = (float)(t[i + 1] - t[i]); m += d[i]; }
    m /= 4.0f;
    for (int i = 0; i < 4; i++) v += (d[i] - m) * (d[i] - m);
    return m > 0.0f && sqrtf(v / 4.0f) / m < 0.15f;
}

static void enter(advisor_t *a, adv_state_t s, uint32_t sample, adv_event_t *out)
{
    a->state = s;
    a->entered = sample;
    if (s == ADV_ANALYZING) a->windows = 0;
    out->changed = 1;
    out->sample = sample;
}

adv_event_t adv_step(advisor_t *a, uint32_t sample, int ev, const shock_window_t *win)
{
    adv_event_t out = {0, 0, 0, sample};
    uint32_t in_state = sample - a->entered;

    if ((ev & SHOCK_EV_WINDOW) && win)
        a->windows++;
    if (ev & SHOCK_EV_ONSET) {
        a->onsets[a->nonsets % 5] = sample;
        a->nonsets++;
    }

    switch (a->state) {
    case ADV_ANALYZING:
        /* A decision needs 8 s of ECG: two windows since analysis began. */
        if ((ev & SHOCK_EV_WINDOW) && a->windows >= 2)
            enter(a, win->shockable ? ADV_CHARGING : ADV_NO_SHOCK, sample, &out);
        break;
    case ADV_CHARGING:
        /* Keep analysing while charging; cancel if the rhythm changes. */
        if ((ev & SHOCK_EV_WINDOW) && !win->shockable)
            enter(a, ADV_ABORT, sample, &out);
        else if (in_state >= a->cfg.charge_samples)
            enter(a, ADV_READY, sample, &out);
        break;
    case ADV_READY:
        if (in_state < a->cfg.confirm_samples)
            break;                                   /* simulated button press */
        if (in_state == a->cfg.confirm_samples)
            a->sync = regular_qrs(a, sample);
        if (!a->sync || (ev & SHOCK_EV_ONSET) ||
            in_state >= a->cfg.confirm_samples + a->cfg.sync_timeout) {
            out.shocked = 1;
            out.synced = a->sync && (ev & SHOCK_EV_ONSET) ? 1 : 0;
            a->shocks++;
            enter(a, ADV_SHOCK, sample, &out);
        }
        break;
    case ADV_SHOCK:
    case ADV_NO_SHOCK:
        enter(a, ADV_CPR, sample, &out);
        break;
    case ADV_ABORT:
        enter(a, ADV_ANALYZING, sample, &out);
        break;
    case ADV_CPR:
        if (in_state >= a->cfg.cpr_samples)
            enter(a, ADV_ANALYZING, sample, &out);
        break;
    default:
        enter(a, ADV_ANALYZING, sample, &out);
        break;
    }
    return out;
}
