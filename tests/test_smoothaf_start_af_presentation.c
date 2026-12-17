#include <stdio.h>
#include <string.h>
#include "../src/smoothaf_start_af_presentation.h"

static int failures;
#define CHECK(c, m) do { if (!(c)) { printf("FAIL: %s\n", m); failures++; } } while (0)

static struct smoothaf_start_af_presentation_snapshot base(void)
{
    struct smoothaf_start_af_presentation_snapshot snapshot = {0};
    snapshot.enabled = 1;
    snapshot.af_mode = 2;
    snapshot.monitor_enabled = 1;
    return snapshot;
}

static void expect(struct smoothaf_start_af_presentation_snapshot snapshot,
                   const char *expected, const char *message)
{
    CHECK(strcmp(smoothaf_start_af_presentation(&snapshot), expected) == 0, message);
}

int main(void)
{
    struct smoothaf_start_af_presentation_snapshot snapshot = base();
    snapshot.enabled = 0; expect(snapshot, "INACTIVE", "disabled is inactive");
    snapshot = base(); snapshot.monitor_enabled = 0;
    expect(snapshot, "WAIT MONITOR", "unmonitored idle waits for monitor");
    snapshot = base(); expect(snapshot, "READY", "enabled monitored idle is ready");
    snapshot.next_episode_block = SMOOTHAF_START_AF_NEXT_BLOCK_ACQUIRE_EXHAUSTED;
    expect(snapshot, "ACQUIRE EXHAUSTED", "bounded acquisition exhaustion is visible");
    snapshot.next_episode_block = SMOOTHAF_START_AF_NEXT_BLOCK_SAFETY_PAUSED;
    expect(snapshot, "SAFETY PAUSED", "safety pause is visible");
    snapshot.next_episode_block = SMOOTHAF_START_AF_NEXT_BLOCK_NONE;
    snapshot.armed = 1; snapshot.episode_state = SMOOTHAF_START_AF_EPISODE_PROBING;
    expect(snapshot, "PROBING", "probing episode is shown");
    snapshot.physical_state = SMOOTHAF_START_AF_PHYSICAL_MOVING;
    expect(snapshot, "MOVING", "physical movement has precedence");
    snapshot.enabled = 0;
    expect(snapshot, "MOVING", "in-flight physical movement remains visible after STOP");
    snapshot.enabled = 1;
    snapshot.physical_state = SMOOTHAF_START_AF_PHYSICAL_COMPLETE;
    snapshot.episode_state = SMOOTHAF_START_AF_EPISODE_SETTLING;
    expect(snapshot, "SETTLING", "settling is shown after movement");
    snapshot.awaiting_result = 1; expect(snapshot, "SETTLING", "awaiting result is settling");
    snapshot.awaiting_result = 0; snapshot.episode_state = SMOOTHAF_START_AF_EPISODE_WAITING;
    snapshot.adaptive_enabled = 1;
    snapshot.adaptive_lifecycle = SMOOTHAF_START_AF_ADAPTIVE_CONVERGED;
    expect(snapshot, "HOLD", "converged passive controller is hold");
    snapshot.adaptive_lifecycle = SMOOTHAF_START_AF_ADAPTIVE_SEARCHING;
    expect(snapshot, "SEARCHING", "searching adaptive controller is searching");
    snapshot.adaptive_enabled = 0;
    snapshot.classic_hold_lifecycle = SMOOTHAF_START_AF_CLASSIC_CONVERGED;
    snapshot.armed = 1; snapshot.episode_state = SMOOTHAF_START_AF_EPISODE_WAITING;
    expect(snapshot, "HOLD", "Classic converged passive controller is hold");
    snapshot.classic_hold_lifecycle = SMOOTHAF_START_AF_CLASSIC_SEARCHING;
    expect(snapshot, "SEARCHING", "Classic searching controller is searching");
    snapshot.classic_hold_lifecycle = SMOOTHAF_START_AF_CLASSIC_REACQUIRE;
    expect(snapshot, "PROBING", "Classic reacquire controller is probing");
    snapshot.classic_hold_lifecycle = SMOOTHAF_START_AF_CLASSIC_SEARCHING;
    snapshot.current_block = 1;
    expect(snapshot, "BLOCKED", "current block is shown, not historical result");
    snapshot.pending = 1; expect(snapshot, "RESTART PENDING", "pending restart has precedence");
    if (failures) return 1;
    puts("SmoothAF Start AF presentation tests passed");
    return 0;
}
