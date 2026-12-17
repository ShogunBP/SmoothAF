#include <stdio.h>
#include <string.h>
#include "../src/smoothaf_diagnostics.h"
#include "../src/smoothaf_stage.h"

static int failures;
#define CHECK(c,m) do { if (!(c)) { printf("FAIL: %s\n", m); failures++; } } while (0)

int main(void)
{
    struct smoothaf_log_buffer log;
    struct smoothaf_log_entry out[SMOOTHAF_DIAG_CAPACITY];
    size_t seen = 0;
    size_t page;
    size_t i, n;
    struct smoothaf_episode_log episodes;
    struct smoothaf_episode_event events[SMOOTHAF_EPISODE_EVENT_CAPACITY];
    struct smoothaf_episode_summary summaries[SMOOTHAF_EPISODE_SUMMARY_CAPACITY];
    struct smoothaf_episode_summary summary;
    struct smoothaf_af_overlay_snapshot overlay;
    memset(&overlay, 0, sizeof(overlay));
    overlay.enabled = 1;
    overlay.commands_used = 3;
    overlay.command_budget = 8;
    overlay.current_block = 0;
    overlay.current_block_is_command = 0;
    overlay.current_block_domain = 1;
    overlay.next_episode_block = 11;
    overlay.last_terminal_reason = 11;
    overlay.last_terminal_reason_domain = 1;
    overlay.valid = 1;
    overlay.sequence = 2;
    overlay.selected_controller = 0;
    overlay.effective_controller = 0;
    overlay.operation_mode = 0;
    overlay.step_valid = 1;
    CHECK(overlay.valid && overlay.commands_used <= overlay.command_budget &&
          overlay.selected_controller == overlay.effective_controller &&
          overlay.next_episode_block == 11,
          "overlay snapshot is compact and read-only");
    {
        volatile struct smoothaf_af_overlay_snapshot published = overlay;
        struct smoothaf_af_overlay_snapshot copied;
        CHECK(smoothaf_af_overlay_snapshot_copy(&published, &copied) &&
              copied.sequence == 2 && copied.valid,
              "coherent overlay snapshot copy");
    }
    smoothaf_log_init(&log);
    smoothaf_episode_log_init(&episodes);
    CHECK(sizeof(struct smoothaf_episode_event) <= 56 &&
          sizeof(struct smoothaf_episode_summary) <= 112 &&
          sizeof(summary.block_reason_domain) == sizeof(int16_t),
          "compact episode records with adaptive snapshot diagnostics");
    CHECK(strcmp(smoothaf_episode_event_name(SMOOTHAF_EPISODE_EVENT_POST_MOVE),
                 "POST_MOVE") == 0 &&
          strcmp(smoothaf_episode_result_name(SMOOTHAF_EPISODE_RESULT_WORSE),
                 "WORSE") == 0 &&
          strcmp(smoothaf_episode_result_name(SMOOTHAF_EPISODE_RESULT_BEST_RECOVERED),
                 "BEST_RECOVERED") == 0 &&
          strcmp(smoothaf_episode_result_name(SMOOTHAF_EPISODE_RESULT_BEST_NOT_RECOVERED),
                 "BEST_NOT_RECOVERED") == 0,
          "episode record names preserve distinct recovery outcomes");
    CHECK(smoothaf_diag_elapsed(UINT32_MAX - 4, 3) == 8,
          "timestamp subtraction wraps safely");
    smoothaf_episode_log_event(&episodes, UINT32_MAX - 2, 7,
                               SMOOTHAF_EPISODE_EVENT_BLUR, 0, 100, 100,
                               1, 1, 2, 0, 0, 0, 0);
    CHECK(smoothaf_episode_events_snapshot(&episodes, events,
                                           SMOOTHAF_EPISODE_EVENT_CAPACITY) == 1 &&
          events[0].episode_id == 7 && events[0].timestamp_ms == UINT32_MAX - 2,
          "episode event snapshot preserves independent timestamps");
    memset(&summary, 0, sizeof(summary));
    summary.episode_id = 7;
    summary.started_ms = UINT32_MAX - 10;
    summary.ended_ms = 5;
    summary.result = SMOOTHAF_EPISODE_RESULT_WORSE;
    summary.block_reason = 20;
    summary.block_reason_domain = 0;
    summary.adaptive_budget_configured = 12;
    summary.adaptive_budget_effective = 12;
    summary.adaptive_commands_remaining = 4;
    summary.adaptive_stage = SMOOTHAF_STAGE_FINE;
    summary.adaptive_selected_step = 1;
    summary.adaptive_sent_step = 1;
    smoothaf_episode_log_summary(&episodes, &summary);
    CHECK(smoothaf_episode_summaries_snapshot(&episodes, summaries,
                                              SMOOTHAF_EPISODE_SUMMARY_CAPACITY) == 1 &&
          summaries[0].episode_id == 7 && summaries[0].result == SMOOTHAF_EPISODE_RESULT_WORSE &&
          summaries[0].block_reason == 20 && summaries[0].block_reason_domain == 0,
          "episode summary is retained after completion with block domain");
    for (i = 0; i < SMOOTHAF_EPISODE_EVENT_CAPACITY + 3; i++)
        smoothaf_episode_log_event(&episodes, (uint32_t)i, 8,
                                   SMOOTHAF_EPISODE_EVENT_GATE, 0, 0, 0,
                                   0, 0, 0, 0, 0, 0, 0);
    CHECK(episodes.event_count == SMOOTHAF_EPISODE_EVENT_CAPACITY &&
          episodes.event_dropped == 4,
          "episode event overflow is counted");
    n = smoothaf_log_snapshot(&log, out, SMOOTHAF_DIAG_CAPACITY);
    CHECK(n == 0 && smoothaf_log_total(&log) == 0, "empty buffer");
    smoothaf_log_write(&log, SMOOTHAF_LOG_MOVE, 1, 2, 3);
    CHECK(log.count == 0, "disabled logging");
    smoothaf_log_set_enabled(&log, 1);
    smoothaf_log_tick(&log, 10);
    smoothaf_log_write_extended(&log, SMOOTHAF_LOG_MEASURE, 1, 2, 3, 4, 5);
    smoothaf_log_tick(&log, 5);
    smoothaf_log_write(&log, SMOOTHAF_LOG_TASK_END, 6, 7, 8);
    CHECK(log.count == 2 && log.entries[0].timestamp_ms == 10 &&
          log.entries[0].value5 == 5, "timestamp and payload");
    n = smoothaf_log_snapshot(&log, out, SMOOTHAF_DIAG_CAPACITY);
    CHECK(n == 2 && out[0].type == SMOOTHAF_LOG_MEASURE &&
          out[1].type == SMOOTHAF_LOG_TASK_END &&
          out[1].timestamp_ms == 15,
          "chronological entries and timestamps");
    for (i = 0; i < SMOOTHAF_DIAG_CAPACITY + 3; i++)
        smoothaf_log_write(&log, SMOOTHAF_LOG_MONITOR, (int)i, 0, 0);
    n = smoothaf_log_snapshot(&log, out, SMOOTHAF_DIAG_CAPACITY);
    CHECK(n == SMOOTHAF_DIAG_CAPACITY, "snapshot limit");
    CHECK(log.dropped == 5, "dropped count");
    CHECK(smoothaf_log_total(&log) == SMOOTHAF_DIAG_CAPACITY + 5,
          "total is monotonic after the ring fills");
    CHECK(out[0].value1 == 3 && out[n - 1].value1 == SMOOTHAF_DIAG_CAPACITY + 2,
          "chronological wrap");

    page = smoothaf_diag_page_after_refresh(0, 0, 9, &seen);
    CHECK(page == 0 && seen == 0, "empty log has no page");
    page = smoothaf_diag_page_after_refresh(5, 5, 0, &seen);
    CHECK(page == 4 && seen == 5, "new records select the newest page");
    seen = 32;
    page = smoothaf_diag_page_after_refresh(SMOOTHAF_DIAG_CAPACITY,
                                            SMOOTHAF_DIAG_CAPACITY + 8,
                                            4, &seen);
    CHECK(page == SMOOTHAF_DIAG_CAPACITY - 1 && seen == SMOOTHAF_DIAG_CAPACITY + 8,
          "full buffer still follows new records");
    page = smoothaf_diag_page_after_refresh(SMOOTHAF_DIAG_CAPACITY,
                                            SMOOTHAF_DIAG_CAPACITY + 8,
                                            10, &seen);
    CHECK(page == 10, "manual page is preserved when no new record arrives");
    page = smoothaf_diag_page_after_refresh(3, SMOOTHAF_DIAG_CAPACITY + 8,
                                            10, &seen);
    CHECK(page == 2, "stale page is clamped");
    CHECK(strcmp(smoothaf_log_type_name(SMOOTHAF_LOG_MEASURE), "MEASURE") == 0 &&
          strcmp(smoothaf_log_type_name(SMOOTHAF_LOG_TASK_END), "TASK-END") == 0,
          "diagnostic record names");

    smoothaf_log_clear(&log);
    CHECK(log.count == 0 && log.dropped == 0 && smoothaf_log_total(&log) == 0,
          "clear history");
    if (failures) return 1;
    puts("SmoothAF diagnostics RAM tests passed");
    return 0;
}
