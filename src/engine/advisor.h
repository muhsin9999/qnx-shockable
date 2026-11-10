/*
 * advisor.h - the AED protocol state machine (portable C99).
 *
 *   ANALYZING --8 s shockable--> CHARGING --charged--> READY --> SHOCK --> CPR
 *       |                           |                                       |
 *       +--8 s not shockable--> NO_SHOCK --> CPR      rhythm changed:       |
 *                                                     ABORT -> ANALYZING    |
 *   ANALYZING <------------------------------- CPR period over -------------+
 *
 * In READY, if a regular QRS train is present (the last 5 onset triggers fall
 * within 3 s with interval variation under 15%, as in many ventricular
 * tachycardias) the shock is SYNCHRONISED: it fires on the next QRS onset, so
 * the energy never lands on the vulnerable T wave. Otherwise (fibrillation,
 * or no clear QRS) the shock is immediate (unsynchronised).
 *
 * Time is counted in samples (250 Hz), so the logic is identical whether it
 * runs on QNX in real time or offline in a test.
 *
 * NOT A MEDICAL DEVICE. The "shock" is a simulated event.
 */
#ifndef ADVISOR_H
#define ADVISOR_H

#include <stdint.h>
#include "shock.h"

typedef enum {
    ADV_ANALYZING = 0,
    ADV_CHARGING,
    ADV_READY,
    ADV_SHOCK,
    ADV_NO_SHOCK,
    ADV_ABORT,
    ADV_CPR,
    ADV_STATE_COUNT
} adv_state_t;

typedef struct {
    uint32_t charge_samples;   /* simulated capacitor charge time        */
    uint32_t confirm_samples;  /* delay before the (simulated) button     */
    uint32_t cpr_samples;      /* CPR period after a shock / no shock     */
    uint32_t sync_timeout;     /* give up waiting for a QRS, fire unsynced */
} adv_config_t;

typedef struct {
    adv_config_t cfg;
    adv_state_t  state;
    uint32_t     entered;      /* sample index when the state was entered */
    int          windows;      /* windows seen in this analysis           */
    uint32_t     onsets[5];    /* recent QRS onset triggers (ring)        */
    int          nonsets;
    int          sync;         /* current READY wants a synchronised shock */
    uint32_t     shocks;       /* shocks delivered so far                 */
} advisor_t;

/* What happened during a step. */
typedef struct {
    int      changed;          /* state changed: see advisor_t.state        */
    int      shocked;          /* a shock fired at this sample              */
    int      synced;           /* ...synchronised to a QRS onset            */
    uint32_t sample;           /* sample index of the event                 */
} adv_event_t;

void adv_default_config(adv_config_t *c);
void adv_init(advisor_t *a, const adv_config_t *c);

/* Call once per sample with the engine's event mask for that sample.
 * win must be the window result when (ev & SHOCK_EV_WINDOW). */
adv_event_t adv_step(advisor_t *a, uint32_t sample, int ev, const shock_window_t *win);

const char *adv_state_name(adv_state_t s);

#endif
