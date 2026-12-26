#ifndef SMOOTHAF_OVERLAY_H
#define SMOOTHAF_OVERLAY_H

#include <stdint.h>

/* Fixed geometry for the 720x480 Legacy bitmap coordinate space.  The panel
 * stays away from the left-side Magic Lantern zoom area and never relies on
 * the larger 960x540 backing store for coordinates. */
#define SMOOTHAF_OVERLAY_X       536
#define SMOOTHAF_OVERLAY_Y       8
#define SMOOTHAF_OVERLAY_WIDTH   176
#define SMOOTHAF_OVERLAY_HEIGHT  176
#define SMOOTHAF_OVERLAY_LINES   12
#define SMOOTHAF_OVERLAY_PERIOD_MS 200u

struct smoothaf_overlay_gate
{
    int preference_enabled;
    int liveview;
    int liveview_paused;
    int display_idle;
    int global_draw;
    int menu_shown;
    int buffer_valid;
    int shutdown;
    int deinitializing;
};

static inline int smoothaf_overlay_gate_safe(
    const struct smoothaf_overlay_gate *gate)
{
    if (!gate) return 0;
    return gate->preference_enabled && gate->liveview &&
           !gate->liveview_paused && gate->display_idle && gate->global_draw &&
           !gate->menu_shown && gate->buffer_valid && !gate->shutdown &&
           !gate->deinitializing;
}

static inline int smoothaf_overlay_update_due(uint32_t now, uint32_t last,
                                               int changed)
{
    return changed || (uint32_t)(now - last) >= SMOOTHAF_OVERLAY_PERIOD_MS;
}

static inline int smoothaf_overlay_rect_inside(int x, int y, int width, int height,
                                               int screen_width, int screen_height)
{
    return x >= 0 && y >= 0 && width > 0 && height > 0 &&
           x <= screen_width - width && y <= screen_height - height;
}

#endif
