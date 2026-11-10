/* Unit tests for the AED protocol state machine (host build: make check). */
#include <stdio.h>
#include <string.h>
#include "advisor.h"

static int fails = 0;
#define CHECK(c, msg) do { if (!(c)) { printf("FAIL %s (line %d)\n", msg, __LINE__); fails++; } } while (0)

/* Drive the advisor: windows every 1000 samples with the given decision,
 * optional regular onsets every `rr` samples. Returns the first shock event. */
static adv_event_t run(advisor_t *a, int shockable, uint32_t rr, uint32_t until,
                       uint32_t *t, int abort_at_window)
{
    adv_event_t first = {0, 0, 0, 0};
    int wins = 0;
    for (; *t < until; (*t)++) {
        int ev = 0;
        shock_window_t w;
        memset(&w, 0, sizeof w);
        if (*t % SHOCK_WIN == SHOCK_WIN - 1) {
            ev |= SHOCK_EV_WINDOW;
            wins++;
            w.shockable = (abort_at_window && wins >= abort_at_window) ? 0 : (uint8_t)shockable;
        }
        if (rr && *t % rr == 0) ev |= SHOCK_EV_ONSET;
        adv_event_t e = adv_step(a, *t, ev, &w);
        if (e.shocked && !first.shocked) first = e;
    }
    return first;
}

int main(void)
{
    adv_config_t c;
    adv_default_config(&c);
    advisor_t a;
    uint32_t t;

    /* 1. Fibrillation (no regular QRS): unsynchronised shock after 8 s + charge + confirm. */
    adv_init(&a, &c); t = 0;
    adv_event_t e = run(&a, 1, 0, 20 * SHOCK_FS, &t, 0);
    CHECK(e.shocked, "VF: shock delivered");
    CHECK(!e.synced, "VF: shock is unsynchronised");
    CHECK(e.sample == 2 * SHOCK_WIN - 1 + c.charge_samples + c.confirm_samples, "VF: shock timing");

    /* 2. Regular QRS train every 0.36 s (~167 bpm VT): shock lands on an onset. */
    adv_init(&a, &c); t = 0;
    e = run(&a, 1, 90, 20 * SHOCK_FS, &t, 0);
    CHECK(e.shocked && e.synced, "VT: synchronised shock");
    CHECK(e.sample % 90 == 0, "VT: shock fired exactly at a QRS onset");

    /* 3. Not shockable: NO_SHOCK then CPR, never a shock. */
    adv_init(&a, &c); t = 0;
    e = run(&a, 0, 250, 12 * SHOCK_FS, &t, 0);
    CHECK(!e.shocked, "NSR: no shock");
    CHECK(a.state == ADV_CPR, "NSR: CPR after no-shock decision");

    /* 4. Rhythm changes during charging: shock cancelled. */
    adv_init(&a, &c); t = 0;
    e = run(&a, 1, 0, 2 * SHOCK_WIN + 10, &t, 0);          /* now CHARGING */
    CHECK(a.state == ADV_CHARGING, "abort: charging after shockable decision");
    e = run(&a, 1, 0, 2 * SHOCK_WIN + 1100, &t, 1);         /* next window not shockable */
    CHECK(!e.shocked, "abort: no shock");
    CHECK(a.state == ADV_ANALYZING, "abort: back to analysing");

    /* 5. CPR period returns to analysis. */
    adv_init(&a, &c); t = 0;
    run(&a, 0, 0, 2 * SHOCK_WIN + 5, &t, 0);
    CHECK(a.state == ADV_CPR, "cpr: entered");
    run(&a, 0, 0, t + c.cpr_samples + 2, &t, 0);
    CHECK(a.state == ADV_ANALYZING, "cpr: back to analysing");

    printf(fails ? "%d test(s) failed\n" : "all advisor tests passed\n", fails);
    return fails != 0;
}
