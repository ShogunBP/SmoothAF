#include <stdio.h>
#include <string.h>
#include "../src/smoothaf_overlay.h"

static int failures;
#define CHECK(c, m) do { if (!(c)) { printf("FAIL: %s\n", m); failures++; } } while (0)

int main(void)
{
    struct smoothaf_overlay_gate gate = {1, 1, 0, 1, 1, 0, 1, 0, 0};
    CHECK(smoothaf_overlay_gate_safe(&gate), "safe gate permits drawing");
    gate.menu_shown = 1;
    CHECK(!smoothaf_overlay_gate_safe(&gate), "menu hides overlay");
    gate.menu_shown = 0;
    gate.buffer_valid = 0;
    CHECK(!smoothaf_overlay_gate_safe(&gate), "invalid buffer hides overlay");
    gate.buffer_valid = 1;
    gate.preference_enabled = 0;
    CHECK(!smoothaf_overlay_gate_safe(&gate), "preference is independent and default-off");
    CHECK(smoothaf_overlay_update_due(200, 0, 0), "periodic update due");
    CHECK(smoothaf_overlay_update_due(1, 0, 1), "changed state updates immediately");
    CHECK(!smoothaf_overlay_update_due(199, 0, 0), "bounded cadence");
    CHECK(smoothaf_overlay_rect_inside(SMOOTHAF_OVERLAY_X, SMOOTHAF_OVERLAY_Y, SMOOTHAF_OVERLAY_WIDTH, SMOOTHAF_OVERLAY_HEIGHT, 720, 480), "top-right rectangle bounded");
    CHECK(!smoothaf_overlay_rect_inside(600, 8, SMOOTHAF_OVERLAY_WIDTH, SMOOTHAF_OVERLAY_HEIGHT, 720, 480), "overflow rectangle rejected");
    if (failures) return 1;
    puts("SmoothAF overlay logic tests passed");
    return 0;
}
