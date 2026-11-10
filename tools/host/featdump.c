/* featdump - run the engine over a raw recording and print one CSV row per
 * 4-second window: start_sample, features..., p_shock, shockable.
 * Usage: featdump <file.raw> [beats.csv] [onsets.csv]
 * The raw file holds int16 little-endian samples in microvolts at 250 Hz. */
#include <stdio.h>
#include <stdlib.h>
#include "shock.h"

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: %s file.raw [beats.csv]\n", argv[0]); return 2; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 1; }
    FILE *bf = argc > 2 ? fopen(argv[2], "w") : NULL;
    FILE *of = argc > 3 ? fopen(argv[3], "w") : NULL;
    static shock_engine_t e;
    shock_init(&e);
    printf("start_sample");
    for (int i = 0; i < F_COUNT; i++) printf(",%s", shock_feature_names[i]);
    printf(",p_window,p_decision,shockable\n");
    int16_t s;
    shock_window_t w;
    uint32_t beat;
    while (fread(&s, sizeof s, 1, f) == 1) {
        int ev = shock_push(&e, s, &beat, &w);
        if ((ev & SHOCK_EV_BEAT) && bf) fprintf(bf, "%u\n", beat);
        if ((ev & SHOCK_EV_ONSET) && of) fprintf(of, "%u\n", e.n - 1);
        if (ev & SHOCK_EV_WINDOW) {
            printf("%u", w.start_sample);
            for (int i = 0; i < F_COUNT; i++) printf(",%.9g", w.x[i]);
            printf(",%.9g,%.9g,%d\n", w.p_window, w.p_decision, w.shockable);
        }
    }
    fclose(f);
    if (bf) fclose(bf);
    if (of) fclose(of);
    return 0;
}
