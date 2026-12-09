/* Verifies tray icon animation frames, badges, cache consistency and draw cost. */
#include "../tray/icon.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static int diff_bytes(const unsigned char *a, const unsigned char *b, size_t n) {
    int d = 0;
    for (size_t i = 0; i < n; i++)
        if (a[i] != b[i]) d++;
    return d;
}

int main(void) {
    int count = icon_count();
    assert(count == 4);
    const int expected[4] = {16, 22, 32, 48};
    const char badges[] = {'C', 'R', 'V', 'G', 'D', '!'};

    for (int i = 0; i < count; i++) {
        int s = icon_size(i);
        assert(s == expected[i]);
        size_t bytes = (size_t)s * s * 4;

        unsigned char base0[48 * 48 * 4];
        memcpy(base0, icon_frame(i, 0, 0, 0.0), bytes);
        /* Level 0 ignores badge and pulse */
        assert(memcmp(base0, icon_frame(i, 0, 'R', 1.0), bytes) == 0);

        for (int lv = 1; lv <= 3; lv++) {
            unsigned char still[48 * 48 * 4], pulsed[48 * 48 * 4];
            memcpy(still, icon_frame(i, lv, 0, 0.0), bytes);
            assert(diff_bytes(base0, still, bytes) > 0);
            memcpy(pulsed, icon_frame(i, lv, 0, 1.0), bytes);
            assert(diff_bytes(still, pulsed, bytes) > 0);

            /* Repeated request for the same frame must return identical cached pixels */
            assert(memcmp(pulsed, icon_frame(i, lv, 0, 1.0), bytes) == 0);

            /* Badges appear at >= 22 px and differ between parts */
            unsigned char prev_b[48 * 48 * 4];
            for (size_t b = 0; b < sizeof badges; b++) {
                const unsigned char *cur = icon_frame(i, lv, badges[b], 0.5);
                unsigned char copy[48 * 48 * 4];
                memcpy(copy, cur, bytes);
                if (s >= 22) {
                    assert(diff_bytes(still, copy, bytes) > 0);
                    if (b > 0) assert(diff_bytes(prev_b, copy, bytes) > 0);
                } else {
                    assert(diff_bytes(icon_frame(i, lv, 0, 0.5), copy, bytes) == 0);
                }
                memcpy(prev_b, copy, bytes);
            }
        }
    }

    /* Quick cost check for rendering all 4 sizes of a pulsed badged frame */
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int r = 0; r < 200; r++) {
        double p = (r % 6) / 5.0;
        for (int i = 0; i < count; i++)
            (void)icon_frame(i, 3, 'D', p);
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double us = ((t1.tv_sec - t0.tv_sec) * 1e6 + (t1.tv_nsec - t0.tv_nsec) / 1e3) / 200.0;
    printf("Tray icon frames, badges and cache passed (%.1f us for all 4 sizes)\n", us);
    return 0;
}
