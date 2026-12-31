/*
 * SmoothAF 0.8-pre-refactor - bounded single-shot contrast focus for Magic Lantern.
 *
 * The algorithm and camera guards remain allocation-free and task-bounded. Runtime
 * diagnostics are one fixed RAM telemetry record; no history, file export, or
 * filesystem probing is performed.
 */

#include <stdint.h>
#include <module.h>
#include <dryos.h>
#include <config.h>
#include <menu.h>
#include <lens.h>
#include <focus.h>
#include <vram.h>
#include <propvalues.h>
#include <bmp.h>
#include <zebra.h>
#include <gui-common.h>
#include <tasks.h>

#include "smoothaf_core.h"
#include "smoothaf_monitor.h"
#include "smoothaf_episode.h"
#include "smoothaf_algorithm.h"
#include "smoothaf_direction.h"
#include "smoothaf_recovery.h"
#include "smoothaf_diagnostics.h"
#include "smoothaf_build_id.h"
#include "smoothaf_logger.h"
#include "smoothaf_logger_fio.h"
#include "smoothaf_menu_toggle.h"
#include "smoothaf_presets.h"
#include "smoothaf_task_lifecycle.h"
#include "smoothaf_af_lifecycle.h"
#include "smoothaf_d1.h"
#include "smoothaf_observability.h"
#include "smoothaf_stage.h"
#include "smoothaf_measurement.h"
#include "smoothaf_scene.h"
#include "smoothaf_measure_task.h"
#include "smoothaf_authorization.h"
#include "smoothaf_start_af_presentation.h"
#include "smoothaf_controller.h"
#include "smoothaf_overlay.h"

#define SMOOTHAF_HC_LEGACY       0
#define SMOOTHAF_HC_ADAPTIVE     1
#define SMOOTHAF_AF_NORMAL       2
#define SMOOTHAF_TEST_DIRECTION_AUTO 0
#define SMOOTHAF_TEST_DIRECTION_A    1
#define SMOOTHAF_TEST_DIRECTION_B    2

#define SMOOTHAF_COOLDOWN_MS     80
#define SMOOTHAF_TIMEOUT_MS      5000
#define SMOOTHAF_TASK_PRIORITY   0x1c
#define SMOOTHAF_TASK_STACK      0x1000
#define SMOOTHAF_DEINIT_WAIT_MS  3000

/* Persistent COMMAND origin vocabulary.  These labels describe which
 * already-selected controller path requested the movement; they do not feed
 * back into command selection or movement authorization. */
#define SMOOTHAF_PERSIST_COMMAND_ORIGIN_FOCUS_TEST 1
#define SMOOTHAF_PERSIST_COMMAND_ORIGIN_AUTO_PROBE 2
#define SMOOTHAF_PERSIST_COMMAND_ORIGIN_HC         3
#define SMOOTHAF_PERSIST_COMMAND_ORIGIN_RECOVERY   4
#define SMOOTHAF_PERSIST_COMMAND_ORIGIN_OTHER      5

/* AUTO probe decision reason vocabulary, persisted after the existing probe
 * transition has completed. */
#define SMOOTHAF_PERSIST_AUTO_REASON_FIRST_IMPROVED     1
#define SMOOTHAF_PERSIST_AUTO_REASON_OPPOSITE_IMPROVED 2
#define SMOOTHAF_PERSIST_AUTO_REASON_UNCERTAIN         3
#define SMOOTHAF_PERSIST_AUTO_REASON_LIGHTING          4
#define SMOOTHAF_PERSIST_AUTO_REASON_DEADBAND          5

#define SMOOTHAF_TASK_MEASURE    1
#define SMOOTHAF_TASK_STEP       2
#define SMOOTHAF_TASK_SEARCH     3
#define SMOOTHAF_TASK_MONITOR    4
#define SMOOTHAF_TASK_FIO        5
#define SMOOTHAF_TASK_SCAN 7
#define SMOOTHAF_TASK_D1          6

#define SMOOTHAF_D1_CADENCE_MIN_MS 100
#define SMOOTHAF_D1_CADENCE_MAX_MS 120
#define SMOOTHAF_D1_LOG_ID_MAX 65535u
#define SMOOTHAF_D1_CONTEXT_SCENE "SMTH001 reference scene"
#define SMOOTHAF_D1_CONTEXT_EXTERNAL "see D1-01 sheet"

#define SMOOTHAF_FIO_TASK_PRIORITY 0x1d
#define SMOOTHAF_FIO_TASK_STACK    0x1000
#define SMOOTHAF_FIO_DRAIN_PASSES   8

#define SMOOTHAF_STATUS_IDLE          0
#define SMOOTHAF_STATUS_MEASURING     1
#define SMOOTHAF_STATUS_MOVING        2
#define SMOOTHAF_STATUS_LOCKED        3
#define SMOOTHAF_STATUS_SEARCH_LIMIT  4
#define SMOOTHAF_STATUS_NO_CONFIDENCE 5
#define SMOOTHAF_STATUS_CANCELLED     6
#define SMOOTHAF_STATUS_TIMEOUT       7
#define SMOOTHAF_STATUS_LENS_ERROR    8
#define SMOOTHAF_STATUS_ERROR         9

#define SMOOTHAF_MOVEMENT_IDLE        0
#define SMOOTHAF_MOVEMENT_MOVING      1
#define SMOOTHAF_MOVEMENT_COMPLETE    2
#define SMOOTHAF_MOVEMENT_FAILED      3

#define SMOOTHAF_BLOCK_NONE           0
#define SMOOTHAF_BLOCK_DISABLED       1
#define SMOOTHAF_BLOCK_CANCELLED      2
#define SMOOTHAF_BLOCK_NO_LV          3
#define SMOOTHAF_BLOCK_MOVIE         4
#define SMOOTHAF_BLOCK_RECORDING      5
#define SMOOTHAF_BLOCK_MANUAL_FOCUS   6
#define SMOOTHAF_BLOCK_CONTINUOUS_AF  7
#define SMOOTHAF_BLOCK_FOLLOW_FOCUS   8
#define SMOOTHAF_BLOCK_RACK_FOCUS     9
#define SMOOTHAF_BLOCK_FOCUS_STACK   10
#define SMOOTHAF_BLOCK_PARAMS        11
#define SMOOTHAF_BLOCK_SEMAPHORE     12
#define SMOOTHAF_BLOCK_TASK_CREATE   13
#define SMOOTHAF_BLOCK_FRAME         14
#define SMOOTHAF_BLOCK_BUSY          15
#define SMOOTHAF_BLOCK_TIMEOUT       16
#define SMOOTHAF_BLOCK_SETTLING       17
#define SMOOTHAF_BLOCK_NO_MONITOR     18
#define SMOOTHAF_BLOCK_OWNERSHIP      19
#define SMOOTHAF_BLOCK_MEASUREMENT    20
#define SMOOTHAF_BLOCK_LENS           21
#define SMOOTHAF_BLOCK_ENDING         22
#define SMOOTHAF_BLOCK_LIMIT          23
#define SMOOTHAF_BLOCK_ERROR          24

/* Legacy keys are retained for saved-configuration compatibility. */
static CONFIG_INT("smoothaf.metric", smoothaf_metric, SMOOTHAF_METRIC_SAD);
static CONFIG_INT("smoothaf.test_metric", smoothaf_test_metric, SMOOTHAF_METRIC_SAD);
static CONFIG_INT("smoothaf.vlog_metric", smoothaf_vlog_metric, SMOOTHAF_METRIC_SAD);
static CONFIG_INT("smoothaf.step", smoothaf_step, 3);
static CONFIG_INT("smoothaf.test_step", smoothaf_test_step, 3);
static CONFIG_INT("smoothaf.vlog_step", smoothaf_vlog_step, 3);
/* Persisted key retained for compatibility.  Its value is now a bounded
 * logical Extreme Move / Travel request, never a physical stepsize. */
static CONFIG_INT("smoothaf.extreme_step", smoothaf_extreme_step,
                  SMOOTHAF_STAGE_EXTREME_TRAVEL_DEFAULT);
static CONFIG_INT("smoothaf.medium_step", smoothaf_medium_step,
                  SMOOTHAF_STAGE_MEDIUM_CANDIDATE);
static CONFIG_INT("smoothaf.fine_step", smoothaf_fine_step,
                  SMOOTHAF_STAGE_FINE_CANDIDATE);
static CONFIG_INT("smoothaf.adaptive_stages", smoothaf_adaptive_stages, 0);
/* Adaptive acquisition is separately bounded so the historical Vlog limit is
 * untouched when Adaptive Stages is OFF.  The persisted value is the command
 * count itself, with a safe default for missing or invalid saved values. */
static CONFIG_INT("smoothaf.adaptive_budget", smoothaf_adaptive_budget,
                  SMOOTHAF_STAGE_BUDGET_DEFAULT);
/* Diagnostic Direction is reserved for explicit diagnostic movement.  Vlog AF
 * has its own persisted initial direction so changing the diagnostic control
 * cannot bias an already armed or newly automatic episode. */
static CONFIG_INT("smoothaf.dir", smoothaf_direction_choice, 0);
static CONFIG_INT("smoothaf.af_dir", smoothaf_af_direction_choice, 0);
/* -1 distinguishes an untouched pre-migration key from an explicitly saved
 * AUTO value, so legacy AF Direction cannot overwrite the latter. */
static CONFIG_INT("smoothaf.vlog_direction", smoothaf_vlog_direction, -1);
static CONFIG_INT("smoothaf.test_direction", smoothaf_test_direction,
                  SMOOTHAF_TEST_DIRECTION_AUTO);
static CONFIG_INT("smoothaf.hc_mode", smoothaf_hc_mode, SMOOTHAF_HC_LEGACY);
static CONFIG_INT("smoothaf.af_mode", smoothaf_af_mode, -1);
static CONFIG_INT("smoothaf.vlog_algorithm", smoothaf_vlog_algorithm,
                  SMOOTHAF_ALGORITHM_CURRENT_VLOG);
static CONFIG_INT("smoothaf.vlog_algorithm_pending", smoothaf_vlog_algorithm_pending,
                  SMOOTHAF_ALGORITHM_CURRENT_VLOG);
static CONFIG_INT("smoothaf.monitor_interval", smoothaf_monitor_interval,
                 SMOOTHAF_MONITOR_INTERVAL_DEFAULT);
static CONFIG_INT("smoothaf.post_move_settle", smoothaf_post_move_settle,
                  SMOOTHAF_POST_MOVE_SETTLE_DEFAULT);
static CONFIG_INT("smoothaf.ep_cooldown", smoothaf_ep_cooldown,
                  SMOOTHAF_EP_COOLDOWN_1000);
static CONFIG_INT("smoothaf.vlog_episode_limit", smoothaf_vlog_episode_limit,
                 SMOOTHAF_VLOG_AF_DEFAULT_EPISODE_LIMIT);
static CONFIG_INT("smoothaf.vlog_af_mode", smoothaf_vlog_af_mode,
                  SMOOTHAF_VLOG_AF_OFF);
/* New operation policy.  This is deliberately not an alias for
 * smoothaf.vlog_af_mode: AF Mode remains the persisted execution permission. */
static CONFIG_INT("smoothaf.operation_mode", smoothaf_operation_mode,
                   SMOOTHAF_OPERATION_AUTO);
static CONFIG_INT("smoothaf.scan_mode", smoothaf_scan_mode, 1);
static CONFIG_INT("smoothaf.focus_map", smoothaf_focus_map, 0);
static CONFIG_INT("smoothaf.bg_use", smoothaf_bg_use, 1);
static struct saf_scene smoothaf_scene;
static struct saf_view smoothaf_view;
static volatile int smoothaf_scan_active;
static volatile int smoothaf_scan_progress, smoothaf_scan_total, smoothaf_scan_seconds;
static volatile int smoothaf_scan_status;
static volatile int smoothaf_bg_hold;
static int smoothaf_scene_changed;
static int smoothaf_scene_active;
static int smoothaf_scene_lost;
static CONFIG_INT("smoothaf.edge_assist", smoothaf_edge_assist, 0);
static CONFIG_INT("smoothaf.spike_filter", smoothaf_spike_filter, 1);
static CONFIG_INT("smoothaf.smart_peak", smoothaf_smart_peak, 5);
static CONFIG_INT("smoothaf.smart_loss", smoothaf_smart_loss, 15);
static CONFIG_INT("smoothaf.smart_far", smoothaf_smart_far, 1);
static CONFIG_INT("smoothaf.smart_far_budget", smoothaf_smart_far_budget, 16);
static CONFIG_INT("smoothaf.smart_far_flat", smoothaf_smart_far_flat, 2);
static CONFIG_INT("smoothaf.smart_max", smoothaf_smart_max, 3);
static CONFIG_INT("smoothaf.classic_peak", smoothaf_classic_peak, 5);
static CONFIG_INT("smoothaf.classic_loss", smoothaf_classic_loss, 15);
static CONFIG_INT("smoothaf.classic_min", smoothaf_classic_min, 2);
static CONFIG_INT("smoothaf.far_focus_recovery", smoothaf_far_focus_recovery, 0);
static CONFIG_INT("smoothaf.far_budget", smoothaf_far_budget, 8);
static CONFIG_INT("smoothaf.far_flat", smoothaf_far_flat, 2);
static CONFIG_INT("smoothaf.d1_cadence_ms", smoothaf_d1_cadence_ms, 100);

/* RAM capture defaults on. Respect a saved OFF preference. */
static CONFIG_INT("smoothaf.logger_enabled", smoothaf_logger_enabled, 1);
/* Requested preference is applied by the monitor at a complete episode boundary. */
static volatile int smoothaf_logger_effective = 1;
/* A previous run must never authorize card writes on the next boot. */
static int smoothaf_logger_fio_enabled;
static CONFIG_INT("smoothaf.movie_active_exp", smoothaf_movie_active_experimental, 0);
static CONFIG_INT("smoothaf.debug_logging", smoothaf_debug_logging, 0);
static CONFIG_INT("smoothaf.fio_preference", smoothaf_fio_preference, 0);
static CONFIG_INT("smoothaf.menu_mode", smoothaf_menu_mode, 0);
static CONFIG_INT("smoothaf.scenario", smoothaf_scenario, 0);
static CONFIG_INT("smoothaf.profile", smoothaf_profile, 0);
static CONFIG_INT("smoothaf.lighting", smoothaf_lighting, 0);
static CONFIG_INT("smoothaf.profile_initialized", smoothaf_profile_initialized, 0);
static const char *const smoothaf_scenario_names[] = {"Vlog", "Subject", "Movement", "Static"};
static const char *const smoothaf_profile_names[] = {"Stable", "Balanced", "Fast", "Cinematic"};
static const char *const smoothaf_lighting_names[] = {"Normal", "Low Light"};
enum smoothaf_save_state {
    SMOOTHAF_SAVE_IDLE, SMOOTHAF_SAVE_SAVING, SMOOTHAF_SAVE_SAVED, SMOOTHAF_SAVE_ERROR,
    SMOOTHAF_SAVE_BUSY, SMOOTHAF_SAVE_EMPTY, SMOOTHAF_SAVE_TASK_FAILED
};
static volatile int smoothaf_save_status;
static CONFIG_INT("smoothaf.logger_max_file_kb", smoothaf_logger_max_file_kb, 256);
static CONFIG_INT("smoothaf.logger_max_files", smoothaf_logger_max_files, SMOOTHAF_LOG_FIO_MAX_FILES);
/* Presentation preference only.  It never arms, cancels, authorizes, or
 * changes an episode; unsafe display conditions still suppress drawing. */
static CONFIG_INT("smoothaf.overlay_enabled", smoothaf_overlay_enabled, 0);

/* Deliberately volatile and default-off: authorization never arms an episode. */
static volatile int smoothaf_enabled;
static volatile int smoothaf_status = SMOOTHAF_STATUS_IDLE;
static volatile int smoothaf_cancel;
static volatile int smoothaf_task_running;
static volatile int smoothaf_task_stop_requested;
static volatile int smoothaf_task_exited = 1;
static struct smoothaf_authorization smoothaf_authorization;
static volatile int smoothaf_last_score;
static volatile int smoothaf_last_sad;
static volatile int smoothaf_last_laplacian;
static volatile int smoothaf_last_measure_valid;
static volatile int smoothaf_last_best;
static volatile int smoothaf_last_mean;
static volatile int smoothaf_last_time;
static volatile int smoothaf_last_focus_pos;
static volatile int smoothaf_last_algorithm_focus_pos;
static volatile int smoothaf_last_error;
static volatile int smoothaf_last_block = SMOOTHAF_BLOCK_NONE;
static volatile int smoothaf_last_commands;
static volatile int smoothaf_last_reversals;
static volatile int smoothaf_last_lens_called;
static volatile int smoothaf_last_lens_return;
static volatile int smoothaf_last_measure_code;
static volatile int smoothaf_last_mode = SMOOTHAF_HC_LEGACY;
static volatile int smoothaf_last_phase;
static volatile int smoothaf_last_algorithm_valid;
static volatile int smoothaf_last_algorithm_status;
static volatile int smoothaf_test_session;
static volatile int smoothaf_vlog_algorithm_active = SMOOTHAF_ALGORITHM_CURRENT_VLOG;
static volatile int smoothaf_adaptive_stages_active;
static volatile int smoothaf_adaptive_stages_pending;
static volatile int smoothaf_adaptive_stages_pending_flag;
static volatile int smoothaf_vlog_algorithm_pending_flag;
static volatile int smoothaf_vlog_algorithm_episode;

/* Presentation-only controller vocabulary.  The selected value is deliberately
 * not a CONFIG_INT: persistence remains the historical algorithm plus flag. */
static int smoothaf_controller_selection;
static int smoothaf_controller_root_selection;
static volatile int smoothaf_test_auto_result;
static volatile int smoothaf_test_auto_commands;
static volatile int smoothaf_test_auto_reversals;
static volatile int smoothaf_test_auto_first_score;
static volatile int smoothaf_test_auto_opposite_score;
static volatile int smoothaf_test_auto_first_delta;
static volatile int smoothaf_test_auto_opposite_delta;
static volatile int smoothaf_physical_movement_state = SMOOTHAF_MOVEMENT_IDLE;
static volatile int smoothaf_af_move_attempts;
static volatile int smoothaf_af_lens_calls;
static volatile int smoothaf_af_move_successes;
static volatile int smoothaf_af_commands_episode;
static volatile int smoothaf_af_initial_score;
static volatile int smoothaf_af_post_move_score;
static volatile int smoothaf_af_best_score;
static volatile int smoothaf_af_score_delta;
static volatile int smoothaf_af_best_position;
static volatile int smoothaf_af_current_position;
static volatile int smoothaf_af_last_direction = 1;
static volatile int smoothaf_af_command_block;
static volatile int smoothaf_af_episode_state_before_error;
static volatile int smoothaf_af_episode_reason;
static volatile int smoothaf_af_post_move_valid;
static volatile int smoothaf_af_last_result_valid;
static volatile int smoothaf_af_confidence;
static volatile int smoothaf_af_decision_relation;
static volatile int smoothaf_af_episode_complete;
static volatile int smoothaf_af_episode_block_reason;
static volatile int smoothaf_af_episode_technical_block_reason;
static volatile int smoothaf_af_terminal_command_budget;
static volatile int smoothaf_af_terminal_command_budget_valid;
static volatile int smoothaf_af_current_block;
static volatile int smoothaf_af_current_block_domain;
static volatile int smoothaf_af_last_terminal_result = SMOOTHAF_VLOG_AF_RESULT_NONE;
static volatile int smoothaf_af_last_terminal_reason = SMOOTHAF_VLOG_AF_RESULT_NONE;
static volatile int smoothaf_af_last_terminal_reason_is_block;
static volatile int smoothaf_af_last_terminal_reason_domain;
static volatile struct smoothaf_af_overlay_snapshot smoothaf_af_overlay_snapshot;
static volatile int smoothaf_af_overlay_writer_lock;
static volatile int smoothaf_overlay_inflight;
static volatile int smoothaf_overlay_visible;
static volatile int smoothaf_overlay_deinitializing;
static uint32_t smoothaf_overlay_last_snapshot_ms;
static uint32_t smoothaf_overlay_last_draw_ms;
static uint32_t smoothaf_overlay_last_sequence;
static int smoothaf_overlay_last_safe;
static int smoothaf_overlay_last_preference;
static volatile int smoothaf_af_episode_cancel_reason;
static volatile int smoothaf_af_episode_lens_return;
static volatile int smoothaf_af_episode_summary_pending;
static volatile int smoothaf_persist_episode_started;
/* ARM prepares controller state but only BLUR/ACQUIRE is executable.  The
 * terminal marker is per generation and prevents duplicate CANCELLED records
 * without changing the controller's existing stop/cancel transitions. */
static volatile int smoothaf_af_episode_executable;
static volatile int smoothaf_af_cancel_published;
static volatile uint32_t smoothaf_af_no_episode_cancellations;
static volatile uint32_t smoothaf_af_no_episode_cancellations_persisted;
static volatile int smoothaf_af_no_episode_cancel_reason;
static volatile uint32_t smoothaf_af_episode_id;
static volatile int smoothaf_measure_requested;
static volatile int smoothaf_d1_active;
static volatile uint32_t smoothaf_d1_series_id;
#if SMOOTHAF_OBSERVABILITY_ENABLED
static uint8_t smoothaf_observability_identity_namespace;
static uint32_t smoothaf_observability_identity_generation;
static uint16_t smoothaf_observability_wire_episode_id;
static uint16_t smoothaf_observability_next_wire_episode_id;
static uint32_t smoothaf_observability_generation_counter;
#endif
static volatile int smoothaf_d1_reject_reason;
static volatile uint32_t smoothaf_d1_next_due_ms;
static volatile uint32_t smoothaf_d1_last_timestamp_ms;
static volatile int smoothaf_d1_last_score;
static volatile int smoothaf_d1_last_mean;
static volatile int smoothaf_d1_last_valid;
static struct smoothaf_d1_gate smoothaf_d1_gate;
static struct smoothaf_d1_series smoothaf_d1_series;
static volatile int smoothaf_persist_session_active;
static volatile int smoothaf_fio_task_running;
static volatile int smoothaf_fio_task_exited = 1;
static volatile int smoothaf_fio_task_created;
static volatile int smoothaf_fio_shutdown_requested;
static volatile uint32_t smoothaf_fio_seen_errors;
static volatile uint32_t smoothaf_fio_seen_partials;
static volatile uint32_t smoothaf_fio_shutdown_passes;
static volatile uint32_t smoothaf_persist_session_episodes;
static uint32_t smoothaf_session_started_ms;
static uint32_t smoothaf_session_finished_ms;
static struct smoothaf_telemetry smoothaf_telemetry;
static struct smoothaf_log_buffer smoothaf_log;
static struct smoothaf_episode_log smoothaf_episode_log;

/* Persistent Logger (Phase 3A) */
static struct smoothaf_persist_log_buffer smoothaf_persist_log;
static struct smoothaf_log_fio_backend smoothaf_persist_fio;
static struct smoothaf_persist_log_batch smoothaf_persist_batch;
#if SMOOTHAF_OBSERVABILITY_ENABLED
static struct smoothaf_observability_controller smoothaf_observability;
#endif
/* Live FIO permission is intentionally volatile across boots. */

#if SMOOTHAF_OBSERVABILITY_ENABLED
static bool smoothaf_observability_publish(
    void *context, const struct smoothaf_observability_event *event)
{
    int32_t payload[SMOOTHAF_OBS_PAYLOAD_SLOTS];
    (void)context;
    if (!smoothaf_persist_logger_is_enabled(&smoothaf_persist_log) ||
        !smoothaf_observability_event_payload(event, payload))
        return false;
    return smoothaf_persist_log_obs_snapshot_v1(
        &smoothaf_persist_log, event->timestamp_ms, event->episode_id, payload);
}

static void smoothaf_observability_flush_pending_best_effort(void)
{
    /* This is a producer-side, bounded operation.  The logger helper uses a
     * try-lock and the ring can only accept/drop; no FIO service or wait is
     * introduced at lifecycle boundaries. */
    (void)smoothaf_observability_flush_pending(
        &smoothaf_observability, smoothaf_observability_publish, 0);
}

static void smoothaf_observability_end_context_best_effort(void)
{
    smoothaf_observability_flush_pending_best_effort();
    smoothaf_observability_identity_namespace = SMOOTHAF_OBS_IDENTITY_NONE;
    smoothaf_observability_identity_generation = 0u;
    smoothaf_observability_wire_episode_id = 0u;
    smoothaf_observability_controller_set_identity(
        &smoothaf_observability, SMOOTHAF_OBS_IDENTITY_NONE, 0u);
}

static uint16_t smoothaf_observability_next_wire_id(void)
{
    uint16_t value = smoothaf_observability_next_wire_episode_id;
    if (value == 0u || value == UINT16_MAX) value = 1u;
    smoothaf_observability_next_wire_episode_id =
        value == (uint16_t)(UINT16_MAX - 1u) ? 1u : (uint16_t)(value + 1u);
    return value;
}

static void smoothaf_observability_begin_context(
    uint8_t identity_namespace, uint32_t identity_generation,
    uint16_t wire_episode_id)
{
    smoothaf_observability_flush_pending_best_effort();
    smoothaf_observability_identity_namespace = identity_namespace;
    smoothaf_observability_identity_generation = identity_generation;
    smoothaf_observability_wire_episode_id = wire_episode_id
        ? wire_episode_id : smoothaf_observability_next_wire_id();
    smoothaf_observability_controller_set_identity(
        &smoothaf_observability, identity_namespace, identity_generation);
}

static void smoothaf_observability_snapshot_from_vram(
    struct smoothaf_observability_snapshot *snapshot,
    const struct vram_info *vram, uint32_t timestamp_ms)
{
    smoothaf_observability_snapshot_init(snapshot);
    snapshot->timestamp_ms = timestamp_ms;
    snapshot->available_mask = SMOOTHAF_OBS_CORE_FIELDS;
    snapshot->yuv_buffer_address = (uint32_t)(uintptr_t)vram->vram;
    snapshot->width = vram->width;
    snapshot->pitch = vram->pitch;
    snapshot->height = vram->height;
    snapshot->liveview = lv ? 1u : 0u;
    snapshot->movie_mode = is_movie_mode() ? 1u : 0u;
    snapshot->recording_class = (uint8_t)smoothaf_movie_recording_class(
        RECORDING_H264, RECORDING_CUSTOM, RECORDING_RAW);
}
#endif

static void smoothaf_persist_logger_record_fio_errors(void)
{
    uint32_t errors = smoothaf_log_fio_get_write_errors(&smoothaf_persist_fio);
    uint32_t partials = smoothaf_log_fio_get_partial_writes(&smoothaf_persist_fio);
    if (!smoothaf_persist_logger_is_enabled(&smoothaf_persist_log) ||
        !smoothaf_log_fio_get_last_error(&smoothaf_persist_fio)) {
        smoothaf_fio_seen_errors = errors;
        smoothaf_fio_seen_partials = partials;
        return;
    }
    if (errors != smoothaf_fio_seen_errors || partials != smoothaf_fio_seen_partials) {
        smoothaf_persist_log_write_error(
            &smoothaf_persist_log, (uint32_t)get_ms_clock(),
            (uint16_t)smoothaf_af_episode_id,
            smoothaf_persist_log_get_dropped(&smoothaf_persist_log),
            smoothaf_log_fio_get_last_error(&smoothaf_persist_fio));
        smoothaf_fio_seen_errors = errors;
        smoothaf_fio_seen_partials = partials;
    }
}

static void smoothaf_persist_logger_sync_config(void);

static void smoothaf_persist_logger_sync_config(void)
{
    bool logger_enabled = smoothaf_logger_effective ? true : false;
    bool fio_enabled = (smoothaf_logger_fio_enabled && logger_enabled) ? true : false;

    if (smoothaf_persist_logger_is_enabled(&smoothaf_persist_log) != logger_enabled)
        smoothaf_persist_logger_set_enabled(&smoothaf_persist_log, logger_enabled);

    if (smoothaf_save_status != SMOOTHAF_SAVE_SAVING)
        smoothaf_log_fio_request_enabled(&smoothaf_persist_fio, fio_enabled);
    smoothaf_log_fio_request_limits(&smoothaf_persist_fio,
                                    smoothaf_logger_max_file_kb > 0
                                        ? (uint32_t)smoothaf_logger_max_file_kb * 1024
                                        : 0,
                                    smoothaf_logger_max_files > 0 &&
                                    smoothaf_logger_max_files <= SMOOTHAF_LOG_FIO_MAX_FILES
                                        ? (uint32_t)smoothaf_logger_max_files : 0);
}
static struct smoothaf_episode_summary smoothaf_episode_summary_snapshot[SMOOTHAF_EPISODE_SUMMARY_CAPACITY];
static struct smoothaf_log_entry smoothaf_diag_snapshot[SMOOTHAF_DIAG_CAPACITY];
static size_t smoothaf_diag_count;
static size_t smoothaf_diag_page;
static size_t smoothaf_diag_seen_total;
static size_t smoothaf_episode_summary_count;
static size_t smoothaf_episode_summary_page;
static size_t smoothaf_episode_summary_seen_count;
static struct smoothaf_monitor smoothaf_monitor;
static struct smoothaf_vlog_af smoothaf_vlog_af;
static volatile int smoothaf_af_episode_result = SMOOTHAF_VLOG_AF_RESULT_NONE;
static volatile int smoothaf_monitor_task_requested;
static volatile int smoothaf_monitor_deinit;
static struct smoothaf_movie_recording_state smoothaf_movie_recording;
/* 1=REC owns monitor, 2=REC owns AF only */
static volatile int smoothaf_movie_automatic_session;
static volatile int smoothaf_rec_disarm_pending;
static volatile int smoothaf_movie_start_pending;
/* Start AF is an edge-triggered request.  A request received while the
 * monitor owns an episode is retained until its terminal boundary. */
static volatile int smoothaf_start_af_pending;
static volatile int smoothaf_tracking_preset_pending;

static volatile uint8_t smoothaf_movie_attempt_origin =
    SMOOTHAF_MOVIE_REJECT_SOURCE_REC_EDGE;

#define SMOOTHAF_MOVIE_REJECT_ORIGIN_SLOTS 8
struct smoothaf_movie_reject_dedup
{
    uint32_t signature;
    uint32_t last_publish_ms;
    uint32_t suppressed;
    int seen;
};
static struct smoothaf_movie_reject_dedup smoothaf_movie_reject_dedup[
    SMOOTHAF_MOVIE_REJECT_ORIGIN_SLOTS];
static struct semaphore *smoothaf_sem;
static int smoothaf_search_direction = -1;

static void smoothaf_persist_log_adaptive_state(uint32_t now, uint8_t reason);
static void smoothaf_overlay_poll(void);
static const char *smoothaf_overlay_controller_name(int state);

static void smoothaf_af_overlay_publish(int current_block)
{
    volatile struct smoothaf_af_overlay_snapshot *snapshot = &smoothaf_af_overlay_snapshot;
    uint32_t old_irq;
    int selected = smoothaf_controller_selection;
    int effective = smoothaf_adaptive_stages_active
                  ? SMOOTHAF_CONTROLLER_ADAPTIVE
                  : (smoothaf_vlog_algorithm_active == SMOOTHAF_ALGORITHM_CURRENT_VLOG
                     ? SMOOTHAF_CONTROLLER_CLASSIC_VLOG
                     : (smoothaf_vlog_algorithm_active == SMOOTHAF_ALGORITHM_LEGACY_HC
                        ? SMOOTHAF_CONTROLLER_LEGACY_HC
                        : (smoothaf_vlog_algorithm_active == SMOOTHAF_ALGORITHM_ADAPTIVE_HC
                           ? SMOOTHAF_CONTROLLER_ADAPTIVE_HC
                           : SMOOTHAF_CONTROLLER_NORMAL_AF)));
    uint32_t sequence;
    old_irq = cli();
    if (smoothaf_af_overlay_writer_lock)
    {
        sei(old_irq);
        return;
    }
    smoothaf_af_overlay_writer_lock = 1;
    sequence = snapshot->sequence;
    snapshot->sequence = sequence + 1u;
    sei(old_irq);
    snapshot->enabled = smoothaf_enabled ? 1 : 0;
    snapshot->controller = smoothaf_vlog_af.algorithm;
    snapshot->selected_controller = selected;
    snapshot->effective_controller = effective;
    snapshot->controller_pending = smoothaf_vlog_algorithm_pending_flag ||
                                   smoothaf_adaptive_stages_pending_flag;
    snapshot->af_mode = smoothaf_vlog_af.mode;
    snapshot->operation_mode = smoothaf_operation_mode_normalize(smoothaf_operation_mode);
    snapshot->monitoring = smoothaf_monitor.enabled ? 1 : 0;
    snapshot->start_pending = smoothaf_start_af_pending;
    snapshot->armed = smoothaf_vlog_af.armed;
    snapshot->awaiting_result = smoothaf_vlog_af.awaiting_result;
    snapshot->automatic_rearm_armed = smoothaf_vlog_af.automatic_rearm_armed;
    snapshot->next_episode_block = smoothaf_vlog_af_next_episode_block_reason_for(
        &smoothaf_vlog_af, smoothaf_monitor.state,
        smoothaf_monitor.reference_state, smoothaf_monitor.reference_epoch,
        smoothaf_vlog_af_mode, smoothaf_enabled, (uint32_t)get_ms_clock());
    snapshot->physical_state = smoothaf_physical_movement_state;
    snapshot->adaptive_enabled = smoothaf_vlog_af.adaptive_enabled;
    snapshot->adaptive_lifecycle = smoothaf_vlog_af.adaptive_lifecycle;
    snapshot->classic_hold_lifecycle = smoothaf_vlog_af.classic_hold_lifecycle;
    snapshot->episode_state = smoothaf_vlog_af.state;
    snapshot->adaptive_stage = smoothaf_vlog_af.adaptive_stage;
    snapshot->last_step = smoothaf_vlog_af.command_step;
    snapshot->step_valid = smoothaf_vlog_af.command_started ||
                           smoothaf_vlog_af.awaiting_result;
    snapshot->commands_used = smoothaf_af_commands_episode;
    snapshot->command_budget = (int16_t)(smoothaf_af_terminal_command_budget_valid
        ? (int)smoothaf_af_terminal_command_budget
        : (int)smoothaf_vlog_af_episode_command_limit(&smoothaf_vlog_af));
    snapshot->algorithm_commands = smoothaf_vlog_af_algorithm_commands_used(&smoothaf_vlog_af);
    snapshot->algorithm_budget = (int16_t)smoothaf_vlog_af_algorithm_command_limit(&smoothaf_vlog_af);
    snapshot->auto_probe_commands = smoothaf_vlog_af.auto_probe_commands;
    snapshot->recovery_commands = smoothaf_vlog_af.recovery_reserved_commands
                                ? smoothaf_vlog_af.recovery.commands : 0;
    snapshot->terminal_result = smoothaf_af_last_terminal_result;
    snapshot->current_block = current_block;
    snapshot->current_block_is_command = smoothaf_af_current_block_domain &&
                                         current_block != SMOOTHAF_VLOG_AF_BLOCK_NONE;
    snapshot->current_block_domain = smoothaf_af_current_block_domain;
    snapshot->last_terminal_reason = smoothaf_af_last_terminal_reason;
    snapshot->last_terminal_reason_is_block = smoothaf_af_last_terminal_reason_is_block;
    snapshot->last_terminal_reason_domain = smoothaf_af_last_terminal_reason_domain;
    snapshot->episode_id = smoothaf_af_episode_id;
    snapshot->score = smoothaf_monitor.score;
    snapshot->reference = smoothaf_monitor.reference;
    snapshot->valid = 1;
    snapshot->sequence = sequence + 2u;
    old_irq = cli();
    smoothaf_af_overlay_writer_lock = 0;
    sei(old_irq);
}

static void smoothaf_af_publish_current_block(int reason)
{
    smoothaf_af_current_block = reason;
    smoothaf_af_current_block_domain = 1;
    smoothaf_af_command_block = reason;
    smoothaf_af_overlay_publish(reason);
}

static void smoothaf_af_publish_technical_block(int reason)
{
    smoothaf_af_current_block = reason;
    smoothaf_af_current_block_domain = 0;
    smoothaf_af_episode_technical_block_reason = reason;
    smoothaf_af_command_block = SMOOTHAF_VLOG_AF_BLOCK_NONE;
    smoothaf_af_overlay_publish(reason);
}

static void smoothaf_af_publish_terminal_reason(int result)
{
    smoothaf_af_last_terminal_reason = result;
    smoothaf_af_overlay_publish(smoothaf_af_current_block);
}

static void smoothaf_af_publish_direct_block(int reason, int command_domain)
{
    if (command_domain)
        smoothaf_af_publish_current_block(reason);
    else
        smoothaf_af_publish_technical_block(reason);
    smoothaf_af_last_terminal_result = SMOOTHAF_VLOG_AF_RESULT_BLOCKED;
    smoothaf_af_last_terminal_reason = reason;
    smoothaf_af_last_terminal_reason_is_block = 1;
    smoothaf_af_last_terminal_reason_domain = command_domain ? 1 : 0;
    smoothaf_af_overlay_publish(smoothaf_af_current_block);
}

/* Latched, read-only runtime evidence.  These fields are deliberately not
 * protected by smoothaf_sem: startup and the first failed acquisition are the
 * cases this page must remain readable for.  Handles are recorded as integers;
 * no diagnostic path dereferences a returned DryOS object. */
#define SMOOTHAF_RUNTIME_STAGE_NONE        0
#define SMOOTHAF_RUNTIME_STAGE_INIT        1
#define SMOOTHAF_RUNTIME_STAGE_SEM_CREATE  2
#define SMOOTHAF_RUNTIME_STAGE_READY       3
#define SMOOTHAF_RUNTIME_STAGE_SEM_TAKE    4
#define SMOOTHAF_RUNTIME_STAGE_SEM_GIVE    5
#define SMOOTHAF_RUNTIME_STAGE_FIO_TASK    6
#define SMOOTHAF_RUNTIME_STAGE_TASK_CREATE 7
#define SMOOTHAF_RUNTIME_STAGE_TASK_RUNNING 8
#define SMOOTHAF_RUNTIME_RESULT_NO_HANDLE  (-3)
#define SMOOTHAF_RUNTIME_RESULT_UNSET      (-2)
#define SMOOTHAF_RUNTIME_RESULT_NOT_CALLED (-1)
#define SMOOTHAF_RUNTIME_ERROR_NONE        0
#define SMOOTHAF_RUNTIME_ERROR_SEM_CREATE  1
#define SMOOTHAF_RUNTIME_ERROR_SEM_TAKE    2
#define SMOOTHAF_RUNTIME_ERROR_SEM_GIVE    3
#define SMOOTHAF_RUNTIME_ERROR_TASK_CREATE 4
#define SMOOTHAF_RUNTIME_ERROR_FIO_TASK    5
#define SMOOTHAF_RUNTIME_ERROR_READY      6
#define SMOOTHAF_RUNTIME_ERROR_INIT_DUPLICATE 7

#define SMOOTHAF_INIT_STAGE_NONE          0
#define SMOOTHAF_INIT_STAGE_STARTED       1
#define SMOOTHAF_INIT_STAGE_SEM_CREATE    2
#define SMOOTHAF_INIT_STAGE_READY         3
#define SMOOTHAF_INIT_STAGE_FINISHED      4
#define SMOOTHAF_INIT_LIFECYCLE_NONE      0
#define SMOOTHAF_INIT_LIFECYCLE_RUNNING   1
#define SMOOTHAF_INIT_LIFECYCLE_SUCCESS   2
#define SMOOTHAF_INIT_LIFECYCLE_FAILURE   3

static volatile int smoothaf_runtime_stage;
static volatile int smoothaf_runtime_init_stage;
static volatile uint32_t smoothaf_runtime_init_started;
static volatile uint32_t smoothaf_runtime_init_finished;
static volatile uint32_t smoothaf_runtime_init_failed;
static volatile uint32_t smoothaf_runtime_init_duplicates;
static volatile int smoothaf_runtime_init_first_error;
static volatile int smoothaf_runtime_init_lifecycle;
static volatile uintptr_t smoothaf_runtime_sem_storage_address;
static volatile uintptr_t smoothaf_runtime_sem_created_value;
static volatile uintptr_t smoothaf_runtime_sem_copied_value;
static volatile uintptr_t smoothaf_runtime_sem_post_create_value;
static volatile uintptr_t smoothaf_runtime_sem_end_init_value;
static volatile uintptr_t smoothaf_runtime_sem_first_no_handle_value;
static volatile int smoothaf_runtime_sem_first_no_handle_valid;
static volatile int smoothaf_runtime_sem_create_result;
static volatile uintptr_t smoothaf_runtime_sem_handle;
static volatile int smoothaf_runtime_first_take_result = SMOOTHAF_RUNTIME_RESULT_UNSET;
static volatile uint32_t smoothaf_runtime_first_take_duration;
static volatile int smoothaf_runtime_last_take_result = SMOOTHAF_RUNTIME_RESULT_UNSET;
static volatile uint32_t smoothaf_runtime_last_take_duration;
static volatile int smoothaf_runtime_first_give_result = SMOOTHAF_RUNTIME_RESULT_UNSET;
static volatile int smoothaf_runtime_last_give_result = SMOOTHAF_RUNTIME_RESULT_UNSET;
static volatile uint32_t smoothaf_runtime_first_give_duration;
static volatile uint32_t smoothaf_runtime_last_give_duration;
static volatile uint32_t smoothaf_runtime_take_count;
static volatile uint32_t smoothaf_runtime_take_failures;
static volatile uint32_t smoothaf_runtime_give_count;
static volatile uint32_t smoothaf_runtime_give_failures;
static volatile uintptr_t smoothaf_runtime_last_take_caller;
static volatile uintptr_t smoothaf_runtime_last_give_caller;
static volatile uintptr_t smoothaf_runtime_owner;
static volatile uintptr_t smoothaf_runtime_last_owner;
static volatile uint32_t smoothaf_runtime_hold_start_ms;
static volatile uint32_t smoothaf_runtime_last_hold_duration;
static volatile int smoothaf_runtime_lock_held;
static volatile int smoothaf_runtime_first_task_create_result = SMOOTHAF_RUNTIME_RESULT_UNSET;
static volatile int smoothaf_runtime_last_task_create_result = SMOOTHAF_RUNTIME_RESULT_UNSET;
static volatile uint32_t smoothaf_runtime_task_create_count;
static volatile uint32_t smoothaf_runtime_task_create_failures;
static volatile uintptr_t smoothaf_runtime_task_handle;
static volatile int smoothaf_runtime_first_fio_task_create_result = SMOOTHAF_RUNTIME_RESULT_UNSET;
static volatile int smoothaf_runtime_last_fio_task_create_result = SMOOTHAF_RUNTIME_RESULT_UNSET;
static volatile uint32_t smoothaf_runtime_fio_task_create_count;
static volatile uint32_t smoothaf_runtime_fio_task_create_failures;
static volatile uintptr_t smoothaf_runtime_fio_task_handle;
static volatile int smoothaf_runtime_first_error;
static volatile int smoothaf_runtime_first_error_result;
static volatile int smoothaf_runtime_first_error_stage;
static volatile int smoothaf_runtime_last_error;
static volatile int smoothaf_runtime_last_error_result;
static volatile int smoothaf_runtime_last_error_stage;
static volatile int smoothaf_runtime_fio_failed;
static volatile int smoothaf_fio_task_starting;

static void smoothaf_runtime_note_error(int error, int result, int stage)
{
    if (!error) return;
    if (!smoothaf_runtime_first_error)
    {
        smoothaf_runtime_first_error = error;
        smoothaf_runtime_first_error_result = result;
        smoothaf_runtime_first_error_stage = stage;
    }
    smoothaf_runtime_last_error = error;
    smoothaf_runtime_last_error_result = result;
    smoothaf_runtime_last_error_stage = stage;
}

static void smoothaf_runtime_increment(volatile uint32_t *value)
{
    if (*value != 0xffffffffu) (*value)++;
}


static unsigned int smoothaf_init(void);

static void smoothaf_runtime_init_failure(int error, int result,
                                           int init_stage, int runtime_stage)
{
    smoothaf_runtime_init_stage = init_stage;
    smoothaf_runtime_init_lifecycle = SMOOTHAF_INIT_LIFECYCLE_FAILURE;
    smoothaf_runtime_sem_end_init_value = (uintptr_t)smoothaf_sem;
    smoothaf_runtime_increment(&smoothaf_runtime_init_failed);
    if (!smoothaf_runtime_init_first_error)
        smoothaf_runtime_init_first_error = error;
    smoothaf_runtime_note_error(error, result, runtime_stage);
}

static void smoothaf_runtime_init_duplicate_failure(void)
{
    smoothaf_runtime_init_stage = SMOOTHAF_INIT_STAGE_STARTED;
    smoothaf_runtime_stage = SMOOTHAF_RUNTIME_STAGE_INIT;
    smoothaf_runtime_init_lifecycle = SMOOTHAF_INIT_LIFECYCLE_FAILURE;
    smoothaf_runtime_increment(&smoothaf_runtime_init_failed);
    if (!smoothaf_runtime_init_first_error)
        smoothaf_runtime_init_first_error = SMOOTHAF_RUNTIME_ERROR_INIT_DUPLICATE;
    smoothaf_runtime_note_error(SMOOTHAF_RUNTIME_ERROR_INIT_DUPLICATE, 0,
                                SMOOTHAF_RUNTIME_STAGE_INIT);
}

static void smoothaf_runtime_init_reset_attempt_fields(void)
{
    smoothaf_runtime_init_stage = SMOOTHAF_INIT_STAGE_STARTED;
    smoothaf_runtime_init_lifecycle = SMOOTHAF_INIT_LIFECYCLE_RUNNING;
    smoothaf_runtime_sem_storage_address = (uintptr_t)&smoothaf_sem;
    smoothaf_runtime_sem_created_value = 0;
    smoothaf_runtime_sem_copied_value = 0;
    smoothaf_runtime_sem_post_create_value = 0;
    smoothaf_runtime_sem_end_init_value = 0;
    smoothaf_runtime_sem_first_no_handle_value = 0;
    smoothaf_runtime_sem_first_no_handle_valid = 0;
}

#define SMOOTHAF_MEASURE_OK       0
#define SMOOTHAF_MEASURE_LOW      1
#define SMOOTHAF_MEASURE_ERROR    2
#define SMOOTHAF_MEASURE_WAITING  3

static int smoothaf_is_task_running(void);
static void smoothaf_episode_cancel_observe_and_publish(uint32_t ended_ms,
                                                        int publish_pending,
                                                        int cancel_reason);
static void smoothaf_persist_no_episode_cancellations(uint32_t now,
                                                     uint8_t origin);
static int smoothaf_start_fio_task(void);
static void smoothaf_measure_task(void);
#if SMOOTHAF_OBSERVABILITY_ENABLED
static void smoothaf_observability_prepare_manual_context(void);
static void smoothaf_observability_prepare_monitor_context(void);
#endif
static void smoothaf_d1_task(void);
static void smoothaf_cancel_pending_measure(void);
static int smoothaf_start_task(int task_id, int requires_enable);
static uint32_t smoothaf_d1_owner_for_task(int task_id);
static int smoothaf_d1_start_task_owner(int task_id);
static void smoothaf_d1_end_task_owner(int task_id);
static int smoothaf_d1_start_monitor_owner(void);
static int smoothaf_d1_runtime_block_reason(void);
static int smoothaf_d1_gate_reason(void);
static uint32_t smoothaf_d1_cadence_value(void);
static int smoothaf_d1_publish_start(const void *value, void *context);
static int smoothaf_d1_publish_context(const void *value, void *context);
static int smoothaf_d1_publish_context_aux(const void *value, void *context);
static int smoothaf_d1_publish_sample(const void *value, void *context);
static int smoothaf_d1_publish_end(const void *value, void *context);
static void smoothaf_d1_sync_stop_state(void);
static void smoothaf_enable_select(void *priv, int delta);
static MENU_SELECT_FUNC(smoothaf_stop_select);
static const char *smoothaf_movement_state_name(void);
static void smoothaf_vlog_af_start_episode_now(void);
static void smoothaf_start_af_consume_pending(void);
static void smoothaf_tracking_preset_apply(void);
static int smoothaf_preset_matches(void);
static int smoothaf_apply_pending_configuration(void);
static void smoothaf_vlog_algorithm_apply_at_episode_boundary(void);
static const char *smoothaf_vlog_af_mode_name(void);
static int smoothaf_vlog_direction_auto_selected(void);

static const char *smoothaf_status_name_for(int status)
{
    switch (status)
    {
        case SMOOTHAF_STATUS_MEASURING: return "Measuring";
        case SMOOTHAF_STATUS_MOVING: return "Moving";
        case SMOOTHAF_STATUS_LOCKED: return "Focus Locked";
        case SMOOTHAF_STATUS_SEARCH_LIMIT: return "Search Limit";
        case SMOOTHAF_STATUS_NO_CONFIDENCE: return "No Confidence";
        case SMOOTHAF_STATUS_CANCELLED: return "Cancelled";
        case SMOOTHAF_STATUS_TIMEOUT: return "Timeout";
        case SMOOTHAF_STATUS_LENS_ERROR: return "Lens Error";
        case SMOOTHAF_STATUS_ERROR: return "Error";
        default: return "Idle";
    }
}

static const char *smoothaf_status_name(void)
{
    return smoothaf_status_name_for(smoothaf_status);
}

static const char *smoothaf_block_name(int reason)
{
    switch (reason)
    {
        case SMOOTHAF_BLOCK_DISABLED: return "Disabled";
        case SMOOTHAF_BLOCK_CANCELLED: return "Stopped";
        case SMOOTHAF_BLOCK_NO_LV: return "No LiveView";
        case SMOOTHAF_BLOCK_MOVIE: return "Movie mode";
        case SMOOTHAF_BLOCK_RECORDING: return "Recording";
        case SMOOTHAF_BLOCK_MANUAL_FOCUS: return "Manual focus";
        case SMOOTHAF_BLOCK_CONTINUOUS_AF: return "Continuous AF";
        case SMOOTHAF_BLOCK_FOLLOW_FOCUS: return "Follow Focus";
        case SMOOTHAF_BLOCK_RACK_FOCUS: return "Rack Focus";
        case SMOOTHAF_BLOCK_FOCUS_STACK: return "Focus Stacking";
        case SMOOTHAF_BLOCK_PARAMS: return "Invalid parameters";
        case SMOOTHAF_BLOCK_SEMAPHORE: return "Semaphore unavailable";
        case SMOOTHAF_BLOCK_TASK_CREATE: return "Task creation failed";
        case SMOOTHAF_BLOCK_FRAME: return "Invalid frame";
        case SMOOTHAF_BLOCK_BUSY: return "Task busy";
        case SMOOTHAF_BLOCK_TIMEOUT: return "Timeout";
        case SMOOTHAF_BLOCK_SETTLING: return "Post-move settling";
        case SMOOTHAF_BLOCK_NO_MONITOR: return "Monitor inactive";
        case SMOOTHAF_BLOCK_OWNERSHIP: return "Ownership busy";
        case SMOOTHAF_BLOCK_MEASUREMENT: return "Measurement blocked";
        case SMOOTHAF_BLOCK_LENS: return "Lens unavailable";
        case SMOOTHAF_BLOCK_ENDING: return "Shutdown pending";
        case SMOOTHAF_BLOCK_LIMIT: return "Command limit";
        case SMOOTHAF_BLOCK_ERROR: return "Runtime error";
        default: return "None";
    }
}

static void smoothaf_telemetry_update(int score, int duration, int direction,
                                      int step, int state, int error, int reason)
{
    smoothaf_telemetry.score = score;
    smoothaf_telemetry.duration_ms = (uint32_t)duration;
    smoothaf_telemetry.direction = direction;
    smoothaf_telemetry.step = step;
    smoothaf_telemetry.state = state;
    smoothaf_telemetry.error = error;
    smoothaf_telemetry.reason = reason;
}

static int smoothaf_lock(void)
{
    smoothaf_runtime_last_take_caller = (uintptr_t)current_task;
    /* The D1 adapter calls this same instrumented semaphore wrapper. */
    /* Explicit no-handle guard is part of the runtime safety contract. */
    if (!smoothaf_sem)
    {
        if (!smoothaf_runtime_sem_first_no_handle_valid)
        {
            smoothaf_runtime_sem_first_no_handle_value = (uintptr_t)smoothaf_sem;
            smoothaf_runtime_sem_first_no_handle_valid = 1;
        }
        /* A missing handle is still a failed lock attempt from the
         * operational path; keep it visible instead of silently returning. */
        smoothaf_runtime_stage = SMOOTHAF_RUNTIME_STAGE_SEM_TAKE;
        smoothaf_runtime_increment(&smoothaf_runtime_take_count);
        smoothaf_runtime_increment(&smoothaf_runtime_take_failures);
        smoothaf_runtime_last_take_result = SMOOTHAF_RUNTIME_RESULT_NO_HANDLE;
        smoothaf_runtime_last_take_duration = 0;
        if (smoothaf_runtime_first_take_result == SMOOTHAF_RUNTIME_RESULT_NOT_CALLED)
        {
            smoothaf_runtime_first_take_result = SMOOTHAF_RUNTIME_RESULT_NO_HANDLE;
            smoothaf_runtime_first_take_duration = 0;
        }
        smoothaf_runtime_note_error(SMOOTHAF_RUNTIME_ERROR_SEM_TAKE,
                                    SMOOTHAF_RUNTIME_RESULT_NO_HANDLE,
                                    SMOOTHAF_RUNTIME_STAGE_SEM_TAKE);
        return 0;
    }

    uint32_t started;
    uint32_t ended;
    int result;
    started = (uint32_t)get_ms_clock();
    smoothaf_runtime_increment(&smoothaf_runtime_take_count);
    result = take_semaphore(smoothaf_sem, 50);
    ended = (uint32_t)get_ms_clock();
    smoothaf_runtime_stage = SMOOTHAF_RUNTIME_STAGE_SEM_TAKE;
    smoothaf_runtime_last_take_result = result;
    smoothaf_runtime_last_take_duration = ended - started;
    if (smoothaf_runtime_first_take_result == SMOOTHAF_RUNTIME_RESULT_NOT_CALLED)
    {
        smoothaf_runtime_first_take_result = result;
        smoothaf_runtime_first_take_duration = ended - started;
    }
    if (result != 0)
    {
        smoothaf_runtime_increment(&smoothaf_runtime_take_failures);
        smoothaf_runtime_note_error(SMOOTHAF_RUNTIME_ERROR_SEM_TAKE, result,
                                    SMOOTHAF_RUNTIME_STAGE_SEM_TAKE);
        return 0;
    }
    smoothaf_runtime_stage = SMOOTHAF_RUNTIME_STAGE_READY;
    smoothaf_runtime_lock_held = 1;
    smoothaf_runtime_owner = (uintptr_t)current_task;
    smoothaf_runtime_last_owner = (uintptr_t)current_task;
    smoothaf_runtime_hold_start_ms = ended;
    return 1;
}

static void smoothaf_unlock(void)
{
    uint32_t started;
    uint32_t ended;
    int result;
    if (!smoothaf_sem) return;
    smoothaf_runtime_last_give_caller = (uintptr_t)current_task;
    started = (uint32_t)get_ms_clock();
    smoothaf_runtime_increment(&smoothaf_runtime_give_count);
    result = give_semaphore(smoothaf_sem);
    ended = (uint32_t)get_ms_clock();
    smoothaf_runtime_stage = SMOOTHAF_RUNTIME_STAGE_SEM_GIVE;
    smoothaf_runtime_last_give_result = result;
    smoothaf_runtime_last_give_duration = ended - started;
    if (smoothaf_runtime_first_give_result == SMOOTHAF_RUNTIME_RESULT_NOT_CALLED)
    {
        smoothaf_runtime_first_give_result = result;
        smoothaf_runtime_first_give_duration = ended - started;
    }
    if (result != 0)
    {
        smoothaf_runtime_increment(&smoothaf_runtime_give_failures);
        smoothaf_runtime_note_error(SMOOTHAF_RUNTIME_ERROR_SEM_GIVE, result,
                                    SMOOTHAF_RUNTIME_STAGE_SEM_GIVE);
        return;
    }
    if (smoothaf_runtime_lock_held)
        smoothaf_runtime_last_hold_duration = ended - smoothaf_runtime_hold_start_ms;
    smoothaf_runtime_lock_held = 0;
    smoothaf_runtime_owner = 0;
}

static int smoothaf_d1_lock_adapter(void *context)
{
    (void)context;
    return smoothaf_lock();
}

static void smoothaf_d1_unlock_adapter(void *context)
{
    (void)context;
    smoothaf_unlock();
}

static void smoothaf_d1_sync_stop_state(void)
{
    if (smoothaf_task_stop_requested)
        smoothaf_d1_gate_signal_stop_urgent(&smoothaf_d1_gate);
    else
        smoothaf_d1_gate_clear_stop(&smoothaf_d1_gate);
}

static int smoothaf_d1_start_monitor_owner(void)
{
    int reason = SMOOTHAF_D1_REJECT_NONE;
    smoothaf_d1_sync_stop_state();
    if (smoothaf_d1_gate_start_monitor(&smoothaf_d1_gate, 0, &reason))
    {
        if (smoothaf_task_stop_requested)
        {
            smoothaf_d1_gate_end(&smoothaf_d1_gate, SMOOTHAF_D1_OWNER_MONITOR);
            smoothaf_d1_reject_reason = SMOOTHAF_D1_REJECT_STOP;
            return 0;
        }
        return 1;
    }
    smoothaf_d1_reject_reason = reason;
    smoothaf_last_block = SMOOTHAF_BLOCK_BUSY;
    smoothaf_last_error = 1;
    return 0;
}

static void smoothaf_log_event_extended(smoothaf_log_type_t type,
                                        int32_t v1, int32_t v2, int32_t v3,
                                        int32_t v4, int32_t v5)
{
    if (!smoothaf_sem) return;
    if (!smoothaf_lock()) return;
    smoothaf_log.tick = (uint32_t)get_ms_clock();
    smoothaf_log_write_extended(&smoothaf_log, type, v1, v2, v3, v4, v5);
    smoothaf_unlock();
}

static void smoothaf_log_event(smoothaf_log_type_t type,
                               int32_t v1, int32_t v2, int32_t v3)
{
    smoothaf_log_event_extended(type, v1, v2, v3, 0, 0);
}

static void smoothaf_episode_event(smoothaf_episode_event_type_t type,
                                   int result, int score, int best_score,
                                   int confidence, int direction, int step,
                                   int position, uint32_t started_ms,
                                   uint32_t ended_ms)
{
    struct smoothaf_episode_event *event;
    if (!smoothaf_af_episode_id && type != SMOOTHAF_EPISODE_EVENT_ARM) return;
    if (smoothaf_lock())
    {
        smoothaf_episode_log_event(&smoothaf_episode_log, (uint32_t)get_ms_clock(),
                               smoothaf_af_episode_id, type, result, score,
                               best_score, confidence, direction, step, position,
                               smoothaf_vlog_af.best_position,
                               smoothaf_af_episode_lens_return,
                               smoothaf_diag_elapsed(started_ms, ended_ms));
        event = &smoothaf_episode_log.events[
            (smoothaf_episode_log.event_head + SMOOTHAF_EPISODE_EVENT_CAPACITY - 1) %
            SMOOTHAF_EPISODE_EVENT_CAPACITY];
        event->relation = smoothaf_af_decision_relation;
        smoothaf_unlock();
    }
}

static int smoothaf_episode_result_map(int result)
{
    switch (result)
    {
        case SMOOTHAF_VLOG_AF_RESULT_IMPROVED:
            return SMOOTHAF_EPISODE_RESULT_IMPROVED;
        case SMOOTHAF_VLOG_AF_RESULT_WORSE:
            return SMOOTHAF_EPISODE_RESULT_WORSE;
        case SMOOTHAF_VLOG_AF_RESULT_UNCERTAIN:
            return SMOOTHAF_EPISODE_RESULT_UNCERTAIN;
        case SMOOTHAF_VLOG_AF_RESULT_CONVERGED:
            return SMOOTHAF_EPISODE_RESULT_CONVERGED;
        case SMOOTHAF_VLOG_AF_RESULT_TIMEOUT:
            return SMOOTHAF_EPISODE_RESULT_TIMEOUT;
        case SMOOTHAF_VLOG_AF_RESULT_BLOCKED:
            return SMOOTHAF_EPISODE_RESULT_BLOCKED;
        case SMOOTHAF_VLOG_AF_RESULT_FAILED:
            return SMOOTHAF_EPISODE_RESULT_LENS_FAILED;
        case SMOOTHAF_VLOG_AF_RESULT_CANCELLED:
            return SMOOTHAF_EPISODE_RESULT_CANCELLED;
        case SMOOTHAF_VLOG_AF_RESULT_NO_MOVEMENT:
            return SMOOTHAF_EPISODE_RESULT_NO_MOVEMENT;
        case SMOOTHAF_VLOG_AF_RESULT_NO_IMPROVEMENT:
            return SMOOTHAF_EPISODE_RESULT_NO_IMPROVEMENT;
        case SMOOTHAF_VLOG_AF_RESULT_SEARCH_LIMIT:
            return SMOOTHAF_EPISODE_RESULT_SEARCH_LIMIT;
        case SMOOTHAF_VLOG_AF_RESULT_ARMED:
            return SMOOTHAF_EPISODE_RESULT_NONE;
        case SMOOTHAF_VLOG_AF_RESULT_BEST_RECOVERED:
            return SMOOTHAF_EPISODE_RESULT_BEST_RECOVERED;
        case SMOOTHAF_VLOG_AF_RESULT_BEST_NOT_RECOVERED:
            return SMOOTHAF_EPISODE_RESULT_BEST_NOT_RECOVERED;
        case SMOOTHAF_VLOG_AF_RESULT_DRY_RUN:
            return SMOOTHAF_EPISODE_RESULT_DRY_RUN;
        default:
            return SMOOTHAF_EPISODE_RESULT_NONE;
    }
}

/* result is already in smoothaf_episode_result_t.  Callers convert the
 * controller-domain result before entering this publication boundary; this
 * function deliberately does not interpret or remap it again. */
static void smoothaf_episode_summary_publish(smoothaf_episode_result_t result,
                                             uint32_t ended_ms)
{
    struct smoothaf_episode_summary summary;
    if (!smoothaf_af_episode_id) return;
    if (smoothaf_af_episode_complete) return;
    /* The episode owner snapshots the terminal state. SD telemetry must not
     * depend on acquiring the UI history semaphore before the next episode. */
    summary.episode_id = smoothaf_af_episode_id;
    summary.started_ms = smoothaf_vlog_af.started_ms;
    summary.ended_ms = ended_ms;
    summary.image_ms = smoothaf_vlog_af.image_ms;
    summary.wait_ms = smoothaf_vlog_af.wait_ms;
    summary.movement_ms = smoothaf_vlog_af.movement_ms;
    summary.stabilization_ms = smoothaf_vlog_af.stabilization_ms;
    summary.total_lens_ms = smoothaf_vlog_af.total_lens_ms;
    summary.total_settle_ms = smoothaf_vlog_af.total_settle_ms;
    summary.total_sample_wait_ms = smoothaf_vlog_af.total_sample_wait_ms;
    summary.commands = smoothaf_vlog_af.commands;
    summary.reversals = smoothaf_vlog_af.reversals;
    summary.initial_score = smoothaf_vlog_af.initial_score;
    summary.best_score = smoothaf_vlog_af.best;
    summary.final_score = smoothaf_af_post_move_valid
                        ? smoothaf_vlog_af.post_move_score : -1;
    summary.best_position = smoothaf_vlog_af.commands
                          ? smoothaf_vlog_af.best_position : -1;
    summary.final_position = smoothaf_vlog_af.commands
                           ? smoothaf_vlog_af.current_position : -1;
    summary.result = (int16_t)result;
    summary.lens_calls = (int16_t)smoothaf_vlog_af.lens_calls;
    summary.mode = (int16_t)smoothaf_vlog_af.mode;
    summary.block_reason = (int16_t)(smoothaf_af_episode_block_reason
        ? smoothaf_af_episode_block_reason
        : smoothaf_af_episode_technical_block_reason);
    summary.block_reason_domain = smoothaf_af_episode_block_reason ? 1 :
        (smoothaf_af_episode_technical_block_reason ? 0 : -1);
    summary.cancel_reason = (int16_t)smoothaf_af_episode_cancel_reason;
    summary.lens_return = (int16_t)smoothaf_af_episode_lens_return;
    summary.post_move_valid = (int16_t)smoothaf_af_post_move_valid;
    summary.confidence = (int16_t)smoothaf_af_confidence;
    summary.complete = 1;
    summary.adaptive_budget_configured = (int16_t)
        smoothaf_vlog_af.adaptive_budget_configured;
    summary.adaptive_budget_effective = (int16_t)
        (smoothaf_vlog_af.adaptive_enabled
         ? smoothaf_vlog_af.adaptive_budget_snapshot : 0);
    summary.adaptive_commands_remaining = (int16_t)
        (smoothaf_vlog_af.adaptive_enabled
         ? smoothaf_vlog_af_algorithm_commands_available(&smoothaf_vlog_af) : 0);
    summary.adaptive_stage = (int16_t)smoothaf_vlog_af.adaptive_stage;
    summary.adaptive_selected_step = (int16_t)smoothaf_stage_configured_step(
        smoothaf_vlog_af.adaptive_stage,
        smoothaf_vlog_af.adaptive_initial_step,
        smoothaf_vlog_af.adaptive_medium_step,
        smoothaf_vlog_af.adaptive_fine_step,
        smoothaf_vlog_af.command_step);
    summary.adaptive_sent_step = (int16_t)smoothaf_vlog_af.command_step;
    if (smoothaf_persist_episode_started && smoothaf_persist_session_episodes != UINT32_MAX)
        smoothaf_persist_session_episodes++;
    if (smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
        smoothaf_persist_log_c34_controller_v1(
            &smoothaf_persist_log, ended_ms, summary.episode_id,
            SMOOTHAF_PERSIST_LOG_C34_PACK(
                SMOOTHAF_PERSIST_LOG_C34_SCHEMA_VERSION,
                SMOOTHAF_PERSIST_LOG_C34_KIND_SNAPSHOT,
                smoothaf_vlog_af.adaptive_enabled
                    ? SMOOTHAF_PERSIST_LOG_C34_LANE_ADAPTIVE
                    : (smoothaf_vlog_af.classic_hold_enabled
                       ? SMOOTHAF_PERSIST_LOG_C34_LANE_CLASSIC_HOLD
                       : SMOOTHAF_PERSIST_LOG_C34_LANE_CONTROLLER),
                (uint32_t)(smoothaf_af_episode_block_reason ? 1u : 0u) |
                ((uint32_t)(smoothaf_af_episode_cancel_reason ? 1u : 0u) << 1)),
            (uint32_t)smoothaf_vlog_af.episode_result,
            (uint32_t)summary.commands,
            (uint32_t)(summary.block_reason < 0 ? 0 : summary.block_reason),
            (uint32_t)summary.cancel_reason,
            (uint32_t)(smoothaf_vlog_algorithm_pending_flag ||
                       smoothaf_adaptive_stages_pending_flag));
    smoothaf_af_current_block = SMOOTHAF_VLOG_AF_BLOCK_NONE;
    smoothaf_af_current_block_domain = 1;
    smoothaf_af_command_block = SMOOTHAF_VLOG_AF_BLOCK_NONE;
    if (smoothaf_persist_episode_started &&
        smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
        smoothaf_persist_log_episode_end(&smoothaf_persist_log, ended_ms,
                                         summary.episode_id,
                                         (uint8_t)result,
                                         summary.best_score, summary.best_position,
                                         summary.final_score, summary.final_position,
                                         (uint8_t)summary.commands);
    smoothaf_persist_episode_started = 0;
    smoothaf_persist_log_adaptive_state(
        ended_ms, SMOOTHAF_PERSIST_LOG_ADAPTIVE_TERMINATION);
    if (!smoothaf_lock())
    {
        smoothaf_af_episode_summary_pending = 1;
        return;
    }
    if (smoothaf_af_episode_complete)
    {
        smoothaf_unlock();
        return;
    }
    smoothaf_af_episode_complete = 1;
    smoothaf_af_last_terminal_result = smoothaf_vlog_af.episode_result;
    if (smoothaf_af_episode_block_reason)
    {
        smoothaf_af_last_terminal_reason = smoothaf_af_episode_block_reason;
        smoothaf_af_last_terminal_reason_is_block = 1;
        smoothaf_af_last_terminal_reason_domain = 1;
    }
    else if (smoothaf_af_episode_technical_block_reason)
    {
        smoothaf_af_last_terminal_reason = smoothaf_af_episode_technical_block_reason;
        smoothaf_af_last_terminal_reason_is_block = 1;
        smoothaf_af_last_terminal_reason_domain = 0;
    }
    else
    {
        smoothaf_af_last_terminal_reason = (int)smoothaf_vlog_af.episode_result;
        smoothaf_af_last_terminal_reason_is_block = 0;
        smoothaf_af_last_terminal_reason_domain = 0;
    }
    if (!smoothaf_af_terminal_command_budget_valid)
    {
        smoothaf_af_terminal_command_budget = (int)
            smoothaf_vlog_af_episode_command_limit(&smoothaf_vlog_af);
        smoothaf_af_terminal_command_budget_valid = 1;
    }
    smoothaf_authorization_end_episode(&smoothaf_authorization);
    smoothaf_af_publish_terminal_reason(smoothaf_af_last_terminal_reason);
    smoothaf_episode_log_summary(&smoothaf_episode_log, &summary);
    smoothaf_episode_log_event(&smoothaf_episode_log, ended_ms, summary.episode_id,
                               SMOOTHAF_EPISODE_EVENT_COMPLETE, result,
                               summary.final_score, summary.best_score,
                               summary.confidence, smoothaf_vlog_af.last_direction,
                               smoothaf_vlog_af.command_step, summary.final_position,
                               summary.best_position, summary.lens_return,
                               smoothaf_diag_elapsed(summary.started_ms, ended_ms));
    /* The composed budget was captured above.  The recovery reservation is
     * episode-scoped and must not leak into post-terminal diagnostics. */
    smoothaf_vlog_af_reserve_recovery(&smoothaf_vlog_af, 0);
    smoothaf_episode_log.events[(smoothaf_episode_log.event_head +
        SMOOTHAF_EPISODE_EVENT_CAPACITY - 1) %
        SMOOTHAF_EPISODE_EVENT_CAPACITY].relation = smoothaf_af_decision_relation;
    smoothaf_af_episode_summary_pending = 0;
    smoothaf_unlock();
    /* The episode is terminal now; apply a controller selection that was
     * deferred while this episode was armed or awaiting a result.  A queued
     * Start AF is consumed by the monitor after the caller has finished all
     * terminal logging and result handling. */
    smoothaf_vlog_algorithm_apply_at_episode_boundary();
    if (smoothaf_operation_mode == SMOOTHAF_OPERATION_EPISODE &&
        !smoothaf_vlog_af.armed)
        smoothaf_vlog_af.continuous_armed = 0;
}

/* Consume a restart only from the monitor's safe end-of-pass boundary.  This
 * keeps the old controller state intact for all terminal hooks that follow
 * smoothaf_episode_summary_publish(). */
static void smoothaf_start_af_consume_pending(void)
{
    if (!smoothaf_start_af_pending_can_consume(
            smoothaf_start_af_pending, smoothaf_monitor.enabled,
            smoothaf_monitor_task_requested, smoothaf_cancel,
            smoothaf_task_stop_requested, smoothaf_monitor_deinit,
            smoothaf_af_episode_id, smoothaf_af_episode_complete,
            smoothaf_af_episode_executable, smoothaf_af_episode_summary_pending,
            smoothaf_vlog_af.armed,
            smoothaf_vlog_af.awaiting_result))
        return;
    smoothaf_start_af_pending = 0;
    smoothaf_monitor.quiet_score = 0;
    smoothaf_monitor.scene_change_count = 0;
    /* ACTIVE CONTINUOUS may leave a reusable consent latch after a normal
     * terminal result.  An explicit Start AF supersedes that latch rather
     * than waiting for the automatic rearm path. */
    smoothaf_vlog_af.continuous_armed = 0;
    smoothaf_vlog_af_start_episode_now();
}

static void smoothaf_episode_begin(smoothaf_episode_event_type_t type)
{
    uint32_t now = (uint32_t)get_ms_clock();
    /* Persistent episode zero is reserved for session-level events. */
    smoothaf_af_episode_id++;
    if (!(uint16_t)smoothaf_af_episode_id) smoothaf_af_episode_id++;
#if SMOOTHAF_OBSERVABILITY_ENABLED
    if (type != SMOOTHAF_EPISODE_EVENT_ARM) {
        if (++smoothaf_observability_generation_counter == 0u)
            smoothaf_observability_generation_counter = 1u;
        smoothaf_observability_begin_context(
            SMOOTHAF_OBS_IDENTITY_AF, smoothaf_observability_generation_counter,
            smoothaf_observability_next_wire_id());
    }
#endif
    smoothaf_d1_gate_set_episode(&smoothaf_d1_gate, 1);
    smoothaf_af_episode_complete = 0;
    smoothaf_af_episode_summary_pending = 0;
    smoothaf_af_cancel_published = 0;
    /* Manual ACTIVE and DRY RUN use ARM as their only begin event. */
    smoothaf_af_episode_executable = type != SMOOTHAF_EPISODE_EVENT_ARM ||
                                    !smoothaf_vlog_af.continuous_armed;
    smoothaf_af_episode_block_reason = 0;
    smoothaf_af_episode_technical_block_reason = 0;
    smoothaf_af_terminal_command_budget = 0;
    smoothaf_af_terminal_command_budget_valid = 0;
    smoothaf_af_current_block = SMOOTHAF_VLOG_AF_BLOCK_NONE;
    smoothaf_af_current_block_domain = 1;
    smoothaf_af_command_block = SMOOTHAF_VLOG_AF_BLOCK_NONE;
    smoothaf_af_episode_cancel_reason = 0;
    smoothaf_af_episode_lens_return = 0;
    smoothaf_af_post_move_valid = 0;
    smoothaf_af_last_result_valid = 0;
    smoothaf_af_decision_relation = 0;
    smoothaf_vlog_af.started_ms = now;
    smoothaf_episode_event(type, SMOOTHAF_EPISODE_RESULT_NONE,
                           smoothaf_vlog_af.initial_score,
                           smoothaf_vlog_af.best, smoothaf_af_confidence,
                           smoothaf_vlog_af.direction,
                           smoothaf_vlog_af.command_step,
                           smoothaf_vlog_af.current_position, now, now);

    smoothaf_persist_episode_started = smoothaf_af_episode_executable &&
        smoothaf_persist_logger_is_enabled(&smoothaf_persist_log) &&
        smoothaf_persist_log_episode_start(&smoothaf_persist_log, now,
                                   (uint16_t)smoothaf_af_episode_id,
                                   (uint8_t)smoothaf_vlog_af.algorithm,
                                   smoothaf_vlog_af.initial_score);
    smoothaf_persist_log_adaptive_state(
        now, SMOOTHAF_PERSIST_LOG_ADAPTIVE_INITIAL);
    if (smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
        smoothaf_persist_log_c34_controller_v1(
            &smoothaf_persist_log, now,
            (uint16_t)smoothaf_af_episode_id,
            SMOOTHAF_PERSIST_LOG_C34_PACK(
                SMOOTHAF_PERSIST_LOG_C34_SCHEMA_VERSION,
                SMOOTHAF_PERSIST_LOG_C34_KIND_LIFECYCLE_EDGE,
                smoothaf_vlog_af.adaptive_enabled
                    ? SMOOTHAF_PERSIST_LOG_C34_LANE_ADAPTIVE
                    : (smoothaf_vlog_af.classic_hold_enabled
                       ? SMOOTHAF_PERSIST_LOG_C34_LANE_CLASSIC_HOLD
                       : SMOOTHAF_PERSIST_LOG_C34_LANE_CONTROLLER),
                (uint32_t)type),
            (uint32_t)smoothaf_vlog_af.state,
            (uint32_t)smoothaf_vlog_af.classic_hold_lifecycle,
            (uint32_t)smoothaf_vlog_af.adaptive_lifecycle,
            (uint32_t)smoothaf_vlog_af.algorithm,
            (uint32_t)smoothaf_vlog_af.commands);
}

static void smoothaf_log_preset(void)
{
    int smart = smoothaf_adaptive_stages_active &&
                smoothaf_vlog_algorithm_active == SMOOTHAF_ALGORITHM_CURRENT_VLOG;
    int32_t payload[6] = {smoothaf_scenario, smoothaf_profile, smoothaf_lighting,
        smart ? smoothaf_smart_peak : smoothaf_classic_peak,
        smart ? smoothaf_smart_loss : smoothaf_classic_loss,
        smart ? (smoothaf_extreme_step << 16) | smoothaf_adaptive_budget : -1};
    int32_t context[6] = {smoothaf_vlog_algorithm_active, smoothaf_adaptive_stages_active,
        smoothaf_vlog_metric, smoothaf_preset_matches(), smoothaf_tracking_preset_pending,
        smoothaf_operation_mode};
    if (smoothaf_persist_logger_is_enabled(&smoothaf_persist_log)) {
        smoothaf_persist_log_record(&smoothaf_persist_log, (uint32_t)get_ms_clock(),
            SMOOTHAF_PERSIST_LOG_PRESET, (uint16_t)smoothaf_af_episode_id, payload);
        smoothaf_persist_log_record(&smoothaf_persist_log, (uint32_t)get_ms_clock(),
            SMOOTHAF_PERSIST_LOG_PRESET_CONTEXT, (uint16_t)smoothaf_af_episode_id, context);
        int32_t background[6]={smoothaf_bg_use,smoothaf_scan_status,smoothaf_scene.count,
            smoothaf_scan_total,smoothaf_scene.width,smoothaf_scene.height};
        smoothaf_persist_log_record(&smoothaf_persist_log,(uint32_t)get_ms_clock(),
            SMOOTHAF_PERSIST_LOG_BACKGROUND_SCAN,(uint16_t)smoothaf_af_episode_id,background);
    }
}

static void smoothaf_persist_session_start(void)
{
    if (!smoothaf_persist_logger_is_enabled(&smoothaf_persist_log) ||
        smoothaf_persist_session_active)
        return;
    smoothaf_session_started_ms = (uint32_t)get_ms_clock();
    if (smoothaf_persist_log_session_start(
            &smoothaf_persist_log, smoothaf_session_started_ms,
            smoothaf_build_id_value(), SMOOTHAF_VLOG_AF_TIMEOUT_MS,
            (uint8_t)smoothaf_vlog_episode_limit,
            (uint8_t)smoothaf_vlog_direction_auto_selected()))
    {
        smoothaf_persist_log_c34_controller_v1(
            &smoothaf_persist_log, smoothaf_session_started_ms, 0u,
            SMOOTHAF_PERSIST_LOG_C34_PACK(
                SMOOTHAF_PERSIST_LOG_C34_SCHEMA_VERSION,
                SMOOTHAF_PERSIST_LOG_C34_KIND_LIFECYCLE_EDGE,
                SMOOTHAF_PERSIST_LOG_C34_LANE_SESSION, 1u),
            (uint32_t)smoothaf_vlog_algorithm_active,
            (uint32_t)smoothaf_adaptive_stages_active,
            (uint32_t)smoothaf_operation_mode,
            (uint32_t)smoothaf_vlog_episode_limit,
            (uint32_t)smoothaf_vlog_direction_auto_selected());
        memset(smoothaf_movie_reject_dedup, 0,
               sizeof(smoothaf_movie_reject_dedup));
        smoothaf_persist_session_episodes = 0;
        smoothaf_persist_session_active = 1;
        smoothaf_log_preset();
    }
}

static void smoothaf_persist_session_end(uint8_t reason)
{
#if SMOOTHAF_OBSERVABILITY_ENABLED
    smoothaf_observability_flush_pending_best_effort();
#endif
    smoothaf_logger_fio_enabled = 0;
    if (!smoothaf_persist_session_active)
        return;
    if (smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
    {
        smoothaf_session_finished_ms = (uint32_t)get_ms_clock();
        smoothaf_persist_log_c34_controller_v1(
            &smoothaf_persist_log, smoothaf_session_finished_ms, 0u,
            SMOOTHAF_PERSIST_LOG_C34_PACK(
                SMOOTHAF_PERSIST_LOG_C34_SCHEMA_VERSION,
                SMOOTHAF_PERSIST_LOG_C34_KIND_LIFECYCLE_EDGE,
                SMOOTHAF_PERSIST_LOG_C34_LANE_SESSION, 2u),
            (uint32_t)reason,
            smoothaf_session_finished_ms - smoothaf_session_started_ms,
            smoothaf_persist_session_episodes,
            (uint32_t)smoothaf_vlog_algorithm_active,
            (uint32_t)(smoothaf_vlog_algorithm_pending_flag ||
                       smoothaf_adaptive_stages_pending_flag));
        smoothaf_persist_log_session_end(
            &smoothaf_persist_log, smoothaf_session_finished_ms, reason,
            smoothaf_session_finished_ms - smoothaf_session_started_ms,
            (uint16_t)(smoothaf_persist_session_episodes > UINT16_MAX
                       ? UINT16_MAX : smoothaf_persist_session_episodes));
    }
    /* Clear the producer-side lifecycle latch even if logging was disabled
     * while the session was active.  A later session may then start normally. */
    smoothaf_persist_session_active = 0;
}

/* The monitor owns session and episode publication. A preference change
 * never truncates an episode or invents its missing beginning. */
static void smoothaf_logger_apply_pending(void)
{
    int requested = smoothaf_logger_enabled ? 1 : 0;
    if (requested == smoothaf_logger_effective) return;
    if (smoothaf_persist_episode_started ||
        (smoothaf_af_episode_executable && !smoothaf_af_episode_complete) ||
        smoothaf_af_episode_summary_pending || smoothaf_vlog_af.awaiting_result)
        return;
    if (!requested)
    {
        smoothaf_persist_session_end(3);
        smoothaf_logger_effective = 0;
        smoothaf_persist_logger_sync_config();
    }
    else
    {
        smoothaf_logger_effective = 1;
        smoothaf_persist_logger_sync_config();
        smoothaf_persist_session_start();
        if (!smoothaf_persist_session_active)
        {
            smoothaf_logger_effective = 0;
            smoothaf_persist_logger_sync_config();
            return;
        }
        if (smoothaf_fio_preference)
        {
            smoothaf_logger_fio_enabled = 1;
            if (!smoothaf_fio_task_created && !smoothaf_start_fio_task())
                smoothaf_logger_fio_enabled = 0;
            smoothaf_persist_logger_sync_config();
        }
    }
}

static int smoothaf_episode_cancel_requested(void)
{
    return smoothaf_cancel || smoothaf_task_stop_requested || smoothaf_rec_disarm_pending ||
           smoothaf_authorization_expired(&smoothaf_authorization) ||
           smoothaf_vlog_af_should_cancel(&smoothaf_vlog_af,
                                          smoothaf_vlog_af_mode) ||
           smoothaf_vlog_af_environment_cancel_requested(
               &smoothaf_vlog_af, smoothaf_vlog_af_mode,
               smoothaf_enabled, lv);
}

static void smoothaf_episode_cancel_observe_and_publish(uint32_t ended_ms,
                                                        int publish_pending,
                                                        int cancel_reason)
{
    /* This boundary is terminal for the current generation.  Treat the
     * marker as consumed even when logging is disabled so a later retry cannot
     * manufacture a second cancellation or inflate the no-episode count. */
    if (smoothaf_af_cancel_published)
        return;
    if (!smoothaf_af_episode_executable)
    {
        if (smoothaf_af_no_episode_cancellations != UINT32_MAX)
            smoothaf_af_no_episode_cancellations++;
        smoothaf_af_no_episode_cancel_reason = cancel_reason;
        smoothaf_af_cancel_published = 1;
        return;
    }
    if (!smoothaf_af_episode_id)
        return;
    if (!publish_pending ||
        !smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
    {
        smoothaf_af_cancel_published = 1;
        return;
    }
    if (smoothaf_persist_log_cancelled(&smoothaf_persist_log, ended_ms,
                                       (uint16_t)smoothaf_af_episode_id,
                                       (uint8_t)cancel_reason,
                                       (uint8_t)smoothaf_vlog_af.commands))
    {
        smoothaf_af_cancel_published = 1;
        if (smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
            smoothaf_persist_log_c34_controller_v1(
                &smoothaf_persist_log, ended_ms,
                (uint16_t)smoothaf_af_episode_id,
                SMOOTHAF_PERSIST_LOG_C34_PACK(
                    SMOOTHAF_PERSIST_LOG_C34_SCHEMA_VERSION,
                    SMOOTHAF_PERSIST_LOG_C34_KIND_STOP,
                    SMOOTHAF_PERSIST_LOG_C34_LANE_SESSION,
                    (uint32_t)cancel_reason),
                (uint32_t)smoothaf_vlog_af.state,
                (uint32_t)smoothaf_vlog_af.commands,
                (uint32_t)smoothaf_last_block,
                (uint32_t)cancel_reason,
                (uint32_t)smoothaf_vlog_af.episode_result);
    }
}

static void smoothaf_persist_no_episode_cancellations(uint32_t now,
                                                     uint8_t origin)
{
    uint32_t pending;
    if (!smoothaf_persist_logger_is_enabled(&smoothaf_persist_log) ||
        smoothaf_af_no_episode_cancellations == smoothaf_af_no_episode_cancellations_persisted)
        return;
    pending = smoothaf_af_no_episode_cancellations;
    if (smoothaf_persist_log_movie_gate_reject(
            &smoothaf_persist_log, now, origin,
            SMOOTHAF_MOVIE_REJECT_REASON_NO_EXECUTABLE_EPISODE,
            0, 0, 0, pending, 0))
        smoothaf_af_no_episode_cancellations_persisted = pending;
}

static void smoothaf_episode_stop(void)
{
    uint32_t ended_ms = (uint32_t)get_ms_clock();
#if SMOOTHAF_OBSERVABILITY_ENABLED
    /* Terminal boundaries flush only the bounded in-memory pair.  The logger
     * remains best-effort: disabled, full, or contended publication drops. */
    smoothaf_observability_flush_pending_best_effort();
#endif
    smoothaf_d1_gate_set_episode(&smoothaf_d1_gate, 0);
    int cancelled = smoothaf_episode_cancel_requested() ||
                    smoothaf_vlog_af.episode_result ==
                    SMOOTHAF_VLOG_AF_RESULT_CANCELLED;
    int publish_pending = !smoothaf_af_episode_complete;
    if (cancelled && (smoothaf_vlog_af.armed ||
                      smoothaf_vlog_af.continuous_armed ||
                      smoothaf_vlog_af.automatic_rearm_armed))
        smoothaf_vlog_af.episode_result = SMOOTHAF_VLOG_AF_RESULT_CANCELLED;
    smoothaf_af_episode_state_before_error = smoothaf_vlog_af.state;
    if (smoothaf_af_episode_executable &&
        !smoothaf_af_terminal_command_budget_valid)
    {
        smoothaf_af_terminal_command_budget = (int)
            smoothaf_vlog_af_episode_command_limit(&smoothaf_vlog_af);
        smoothaf_af_terminal_command_budget_valid = 1;
    }
    smoothaf_vlog_af_stop(&smoothaf_vlog_af);
    smoothaf_authorization_end_episode(&smoothaf_authorization);
    if (!smoothaf_af_episode_executable)
    {
        smoothaf_af_episode_complete = 1;
        smoothaf_af_episode_result = smoothaf_vlog_af.episode_result;
        smoothaf_af_episode_reason = smoothaf_vlog_af.episode_result;
        smoothaf_persist_episode_started = 0;
        smoothaf_persist_no_episode_cancellations(
            ended_ms, SMOOTHAF_MOVIE_REJECT_SOURCE_CANCEL_PATH);
        smoothaf_vlog_algorithm_apply_at_episode_boundary();
        return;
    }
    smoothaf_af_commands_episode = (int)smoothaf_vlog_af.commands;
    smoothaf_af_episode_reason = smoothaf_vlog_af.episode_result;
    smoothaf_af_episode_result = smoothaf_vlog_af.episode_result;
    if (smoothaf_vlog_af.episode_result == SMOOTHAF_VLOG_AF_RESULT_CANCELLED)
    {
        if (!smoothaf_last_block)
            smoothaf_last_block = SMOOTHAF_BLOCK_CANCELLED;
        smoothaf_af_episode_cancel_reason = smoothaf_last_block;
    }
    if (smoothaf_vlog_af.episode_result == SMOOTHAF_VLOG_AF_RESULT_CANCELLED)
        smoothaf_episode_cancel_observe_and_publish(
            ended_ms, publish_pending,
            smoothaf_task_stop_requested ? SMOOTHAF_PERSIST_LOG_CANCEL_STOP :
            (smoothaf_last_block == SMOOTHAF_BLOCK_DISABLED ||
             smoothaf_tracking_preset_pending || smoothaf_vlog_algorithm_pending_flag ||
             smoothaf_adaptive_stages_pending_flag
             ? SMOOTHAF_PERSIST_LOG_CANCEL_CONFIG
             : SMOOTHAF_PERSIST_LOG_CANCEL_PANIC));
    smoothaf_episode_summary_publish(
        (smoothaf_episode_result_t)smoothaf_episode_result_map(
            smoothaf_vlog_af.episode_result), ended_ms);
    /* Cancellation publication was handled at the lifecycle boundary above. */
}

static void smoothaf_episode_cancel(void)
{
    smoothaf_vlog_af.episode_result = SMOOTHAF_VLOG_AF_RESULT_CANCELLED;
    smoothaf_episode_stop();
    smoothaf_af_episode_result = SMOOTHAF_VLOG_AF_RESULT_CANCELLED;
}

/* Menu/recording callbacks request cancellation while the monitor task owns
 * the episode.  The worker performs the final snapshot after its loop exits. */
static void smoothaf_request_episode_stop(void)
{
    /* STOP also invalidates any queued manual restart and the current
     * authorization generation.  A stop/deinit boundary must never turn into
     * a new authorization cycle. */
    smoothaf_authorization_invalidate(&smoothaf_authorization);
    if (smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
        smoothaf_persist_log_c34_controller_v1(
            &smoothaf_persist_log, (uint32_t)get_ms_clock(),
            (uint16_t)smoothaf_af_episode_id,
            SMOOTHAF_PERSIST_LOG_C34_PACK(
                SMOOTHAF_PERSIST_LOG_C34_SCHEMA_VERSION,
                SMOOTHAF_PERSIST_LOG_C34_KIND_STOP,
                SMOOTHAF_PERSIST_LOG_C34_LANE_SESSION, 0u),
            (uint32_t)(smoothaf_monitor.enabled ? 1 : 0) |
            ((uint32_t)(smoothaf_task_running ? 1 : 0) << 1),
            (uint32_t)(smoothaf_task_stop_requested ? 1 : 0),
            (uint32_t)smoothaf_last_block, 1u, 0u);
    smoothaf_start_af_pending = 0;
    /* STOP is an urgent cancellation signal.  It must not wait behind the
     * semaphore held by a focus/measurement task. */
    smoothaf_d1_gate_signal_stop_urgent(&smoothaf_d1_gate);
    if (smoothaf_is_task_running())
    {
        smoothaf_cancel = 1;
        smoothaf_task_stop_requested = 1;
        smoothaf_monitor_stop(&smoothaf_monitor);
        return;
    }
    smoothaf_episode_stop();
}

static void smoothaf_monitor_log_transitions(void)
{
    int from;
    int to;
    if (smoothaf_monitor_take_transition(&smoothaf_monitor, &from, &to))
    {
        smoothaf_log_event_extended(SMOOTHAF_LOG_MONITOR, from, to,
                                    smoothaf_monitor.reference,
                                    smoothaf_monitor.smoothed,
                                    smoothaf_monitor.metrics.valid);
        if (smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
            smoothaf_persist_log_c34_controller_v1(
                &smoothaf_persist_log, (uint32_t)get_ms_clock(),
                (uint16_t)smoothaf_af_episode_id,
                SMOOTHAF_PERSIST_LOG_C34_PACK(
                    SMOOTHAF_PERSIST_LOG_C34_SCHEMA_VERSION,
                    SMOOTHAF_PERSIST_LOG_C34_KIND_MONITOR_EDGE,
                    SMOOTHAF_PERSIST_LOG_C34_LANE_MONITOR, 0u),
                (uint32_t)smoothaf_monitor.state,
                ((uint32_t)(from & 0xff) << 8) | (uint32_t)(to & 0xff),
                (uint32_t)smoothaf_monitor.reference_state,
                (uint32_t)smoothaf_monitor.metrics.valid,
                (uint32_t)smoothaf_monitor.reference_epoch);
    }
}

/* ADAPTIVE_V1 is a producer-side snapshot.  It is emitted only when a
 * lifecycle/stage/step/budget field changes, so observability cannot turn a
 * monitor pass into synchronous storage work or flood the fixed ring. */
static void smoothaf_persist_log_adaptive_state(uint32_t now, uint8_t reason)
{
    struct smoothaf_vlog_af *af = &smoothaf_vlog_af;
    int configured_step;
    int effective_step;
    int budget;
    int changed;

    if (!smoothaf_persist_logger_is_enabled(&smoothaf_persist_log)) return;
    if (af->algorithm != SMOOTHAF_ALGORITHM_CURRENT_VLOG) return;

    configured_step = smoothaf_stage_configured_step(
        af->adaptive_stage, af->adaptive_initial_step,
        af->adaptive_medium_step, af->adaptive_fine_step,
        af->command_step);
    effective_step = configured_step > 0
                   ? smoothaf_stage_effective_step(configured_step,
                                                   af->command_step) : 0;
    budget = af->adaptive_enabled
           ? smoothaf_stage_effective_budget(af->adaptive_budget_snapshot)
           : (af->algorithm_command_limit <= 255u
              ? (int)af->algorithm_command_limit : 255);
    changed = af->adaptive_last_logged_enabled != af->adaptive_enabled ||
              af->adaptive_last_logged_lifecycle != af->adaptive_lifecycle ||
              af->adaptive_last_logged_stage != af->adaptive_stage ||
              af->adaptive_last_logged_step != effective_step ||
              af->adaptive_last_logged_budget != budget;
    if (!changed && reason != SMOOTHAF_PERSIST_LOG_ADAPTIVE_TERMINATION)
        return;
    if (reason != SMOOTHAF_PERSIST_LOG_ADAPTIVE_TERMINATION)
    {
        if (af->adaptive_last_logged_enabled != af->adaptive_enabled ||
            af->adaptive_last_logged_lifecycle != af->adaptive_lifecycle)
            reason = SMOOTHAF_PERSIST_LOG_ADAPTIVE_LIFECYCLE;
        else if (af->adaptive_last_logged_stage != af->adaptive_stage)
            reason = SMOOTHAF_PERSIST_LOG_ADAPTIVE_STAGE;
        else if (af->adaptive_last_logged_step != effective_step)
            reason = SMOOTHAF_PERSIST_LOG_ADAPTIVE_STEP;
        else if (af->adaptive_last_logged_budget != budget)
            reason = SMOOTHAF_PERSIST_LOG_ADAPTIVE_BUDGET;
    }
    if (!smoothaf_persist_log_adaptive_v1(
            &smoothaf_persist_log, now, (uint16_t)smoothaf_af_episode_id,
            (uint8_t)af->adaptive_enabled, (uint8_t)af->adaptive_lifecycle,
            (uint8_t)af->adaptive_stage, (uint8_t)configured_step,
            (uint8_t)effective_step, (uint8_t)budget, reason))
        return;
    af->adaptive_last_logged_enabled = af->adaptive_enabled;
    af->adaptive_last_logged_lifecycle = af->adaptive_lifecycle;
    af->adaptive_last_logged_stage = af->adaptive_stage;
    af->adaptive_last_logged_step = effective_step;
    af->adaptive_last_logged_budget = budget;
}

static void smoothaf_diag_refresh(void)
{
    size_t total;
    if (!smoothaf_lock()) return;
    smoothaf_diag_count = smoothaf_log_snapshot(&smoothaf_log,
                                                smoothaf_diag_snapshot,
                                                SMOOTHAF_DIAG_CAPACITY);
    total = smoothaf_log_total(&smoothaf_log);
    smoothaf_diag_page = smoothaf_diag_page_after_refresh(
        smoothaf_diag_count, total, smoothaf_diag_page,
        &smoothaf_diag_seen_total);
    smoothaf_unlock();
}

static int smoothaf_direction_value(void)
{
    return smoothaf_direction_choice ? 1 : -1;
}

static int smoothaf_af_direction_value(void)
{
    return smoothaf_af_direction_choice ? 1 : -1;
}

static int smoothaf_vlog_direction_value(void)
{
    return smoothaf_vlog_direction_forced_sign(smoothaf_vlog_direction);
}

static int smoothaf_vlog_direction_auto_selected(void)
{
    return smoothaf_vlog_direction_is_auto(smoothaf_vlog_direction);
}

static int smoothaf_vlog_direction_for_episode(void)
{
    return smoothaf_vlog_direction_auto_selected()
         ? -1 : smoothaf_vlog_direction_value();
}

static int smoothaf_vlog_probe_step(void)
{
    return smoothaf_vlog_af.step_ceiling;
}

static int smoothaf_vlog_adaptive_enabled(void)
{
    /* Adaptive Stages is an integration feature of Current Vlog.  Keep the
     * menu flag visible for all algorithms, but never advertise or configure
     * stages for Legacy HC/Adaptive HC/Normal AF. */
    return smoothaf_adaptive_stages_active &&
           smoothaf_vlog_algorithm_active == SMOOTHAF_ALGORITHM_CURRENT_VLOG;
}

static int smoothaf_controller_for_state(int state)
{
    return smoothaf_controller_algorithm_for_state(state);
}

static int smoothaf_controller_from_config(int algorithm, int adaptive)
{
    return smoothaf_controller_state_from_config(algorithm, adaptive);
}

static const char *smoothaf_controller_name_for(int state)
{
    switch (state)
    {
        case SMOOTHAF_CONTROLLER_CLASSIC_VLOG: return "Classic AF";
        case SMOOTHAF_CONTROLLER_LEGACY_HC: return "Legacy HC";
        case SMOOTHAF_CONTROLLER_ADAPTIVE_HC: return "Adaptive HC";
        case SMOOTHAF_CONTROLLER_NORMAL_AF: return "Normal AF";
        default: return "Smart AF";
    }
}

static int smoothaf_controller_root_for_state(int state)
{
    return state == SMOOTHAF_CONTROLLER_ADAPTIVE
         ? SMOOTHAF_CONTROLLER_ADAPTIVE
         : SMOOTHAF_CONTROLLER_CLASSIC_VLOG;
}

static int smoothaf_controller_display_state(void)
{
    int algorithm = smoothaf_vlog_algorithm_pending_flag
        ? smoothaf_vlog_algorithm_pending : smoothaf_vlog_algorithm_active;
    int adaptive = smoothaf_vlog_algorithm_pending_flag ||
                   smoothaf_adaptive_stages_pending_flag
        ? smoothaf_adaptive_stages_pending : smoothaf_adaptive_stages_active;
    return smoothaf_controller_from_config(algorithm, adaptive);
}

static void smoothaf_controller_selection_refresh(void)
{
    int state = smoothaf_controller_display_state();
    /* Keep the last Classic child as presentation state when the historical
     * Current Vlog + Adaptive OFF translation is active.  The root is derived
     * from effective config, while the child is never rewritten by opening a
     * menu or refreshing a pending marker. */
    if (state == SMOOTHAF_CONTROLLER_CLASSIC_VLOG &&
        (smoothaf_controller_selection < SMOOTHAF_CONTROLLER_LEGACY_HC ||
         smoothaf_controller_selection > SMOOTHAF_CONTROLLER_NORMAL_AF))
        smoothaf_controller_selection = SMOOTHAF_CONTROLLER_LEGACY_HC;
    else if (state != SMOOTHAF_CONTROLLER_CLASSIC_VLOG)
        smoothaf_controller_selection = state;
    smoothaf_controller_root_selection = smoothaf_controller_root_for_state(state);
    if (smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
        smoothaf_persist_log_c34_controller_v1(
            &smoothaf_persist_log, (uint32_t)get_ms_clock(),
            (uint16_t)smoothaf_af_episode_id,
            SMOOTHAF_PERSIST_LOG_C34_PACK(
                SMOOTHAF_PERSIST_LOG_C34_SCHEMA_VERSION,
                SMOOTHAF_PERSIST_LOG_C34_KIND_CONTROLLER_EDGE,
                SMOOTHAF_PERSIST_LOG_C34_LANE_CONTROLLER,
                (uint32_t)(smoothaf_vlog_algorithm_pending_flag ||
                           smoothaf_adaptive_stages_pending_flag)),
            (uint32_t)state,
            (uint32_t)smoothaf_vlog_af.algorithm,
            (uint32_t)smoothaf_controller_selection,
            (uint32_t)smoothaf_vlog_algorithm_active,
            (uint32_t)smoothaf_vlog_algorithm_pending);
}

static void smoothaf_controller_select_state(int state)
{
    int algorithm;
    if (state < SMOOTHAF_CONTROLLER_ADAPTIVE ||
        state > SMOOTHAF_CONTROLLER_NORMAL_AF)
        state = SMOOTHAF_CONTROLLER_ADAPTIVE;
    algorithm = smoothaf_controller_for_state(state);
    smoothaf_controller_selection = state;
    smoothaf_vlog_algorithm = algorithm;
    /* Keep the historical Adaptive preference while an alternative controller
     * is selected.  The effective gate still requires Current Vlog, so the
     * flag cannot activate stages in Legacy HC, Adaptive HC, or Normal AF. */
    if (state == SMOOTHAF_CONTROLLER_ADAPTIVE)
        smoothaf_adaptive_stages = 1;
    else if (state == SMOOTHAF_CONTROLLER_CLASSIC_VLOG)
        smoothaf_adaptive_stages = 0;
    smoothaf_vlog_algorithm_apply_at_episode_boundary();
    smoothaf_controller_selection_refresh();
}

static int smoothaf_vlog_adaptive_budget(void)
{
    /* Normalize once at the episode boundary.  Adaptive Stages remains
     * Current-Vlog-only and never changes the legacy algorithm limit. */
    return smoothaf_stage_effective_budget(smoothaf_adaptive_budget);
}

static void smoothaf_vlog_configure_adaptive_episode(int blur_confirmed,
                                                      int confidence)
{
    int adaptive_enabled = smoothaf_vlog_adaptive_enabled();
    struct smoothaf_vlog_af *af = &smoothaf_vlog_af;
    int ceiling = adaptive_enabled ? smoothaf_smart_max : smoothaf_vlog_step;
    int floor = adaptive_enabled ? smoothaf_fine_step : smoothaf_classic_min;
    int loss = adaptive_enabled ? smoothaf_smart_loss : smoothaf_classic_loss;
    ceiling = ceiling == 2 ? 2 : 3;
    floor = floor == 3 ? ceiling : 2;
    smoothaf_episode_configure_adaptive(
        &smoothaf_vlog_af, adaptive_enabled, confidence,
        confidence, blur_confirmed, smoothaf_extreme_step,
        smoothaf_medium_step, floor, ceiling,
        adaptive_enabled ? smoothaf_vlog_adaptive_budget()
                          : smoothaf_vlog_episode_limit);
    af->step_floor = floor;
    af->step_ceiling = ceiling;
    af->peak_pct = adaptive_enabled ? smoothaf_smart_peak : smoothaf_classic_peak;
    if (af->peak_pct < 1 || af->peak_pct > 10) af->peak_pct = 5;
    af->far_enabled = smoothaf_far_effective(adaptive_enabled ? smoothaf_smart_far : smoothaf_far_focus_recovery, floor, ceiling);
    af->far_budget = smoothaf_recovery_clamp_budget(
        adaptive_enabled ? smoothaf_smart_far_budget : smoothaf_far_budget,
        af->far_enabled);
    af->episode_cooldown_ms = smoothaf_ep_cooldown_ms_for(smoothaf_ep_cooldown);
    {
        int far_flat = adaptive_enabled ? smoothaf_smart_far_flat : smoothaf_far_flat;
        af->far_flat_trigger = (far_flat >= 0 && far_flat <= 3) ? far_flat : 0;
    }
    smoothaf_monitor.loss_pct = af->continuous_armed
        ? (loss >= 10 && loss <= 40 ? loss : 15) : 0;
    if (adaptive_enabled)
    {
        af->adaptive_initial_step = ceiling;
        af->adaptive_medium_step = smoothaf_medium_step == 3 ? ceiling : floor;
        if (floor == 3 || ceiling == 2)
            smoothaf_stage_travel_begin(&af->adaptive_travel, ceiling, ceiling);
    }
}

static int smoothaf_test_direction_value(void)
{
    return smoothaf_test_direction == SMOOTHAF_TEST_DIRECTION_B ? 1 : -1;
}

static int smoothaf_active_metric(void)
{
    return smoothaf_test_session ? smoothaf_test_metric : smoothaf_vlog_metric;
}

static int smoothaf_vlog_algorithm_value(void)
{
    int selected = smoothaf_algorithm_normalize(smoothaf_vlog_algorithm);
    if (smoothaf_vlog_algorithm != selected)
        smoothaf_vlog_algorithm = SMOOTHAF_ALGORITHM_CURRENT_VLOG;
    return selected;
}

static const char *smoothaf_vlog_algorithm_name(void)
{
    return smoothaf_algorithm_name_for(
        smoothaf_vlog_algorithm_pending_flag
        ? smoothaf_vlog_algorithm_pending : smoothaf_vlog_algorithm_active);
}


static void smoothaf_monitor_update_from_measurement(int score, int mean, int sad,
                                                       int laplacian, int valid,
                                                       uint32_t duration)
{
    struct smoothaf_monitor_sample sample;
    int from;
    int to;
    if (!smoothaf_monitor.enabled) return;
    sample.score = score;
    sample.mean = mean;
    sample.sad = sad;
    sample.laplacian = laplacian;
    sample.valid = valid;
    sample.confident = valid && smoothaf_has_confidence(score, mean);
    sample.metric = smoothaf_active_metric() == SMOOTHAF_METRIC_LAPLACIAN
                  ? SMOOTHAF_MONITOR_METRIC_LAPLACIAN
                  : SMOOTHAF_MONITOR_METRIC_SAD;
    sample.duration_ms = duration;
    smoothaf_monitor_accept(&smoothaf_monitor, &sample, (uint32_t)get_ms_clock());
    if (smoothaf_monitor_take_transition(&smoothaf_monitor, &from, &to))
    {
        smoothaf_telemetry_update(score, (int)duration, 0, smoothaf_vlog_step,
                                  to, valid ? 0 : 1, valid ? 0 : SMOOTHAF_BLOCK_FRAME);
        smoothaf_log_event_extended(SMOOTHAF_LOG_MONITOR, from, to,
                                    smoothaf_monitor.reference,
                                    smoothaf_monitor.smoothed,
                                    smoothaf_monitor.metrics.valid);
    }
}

static void smoothaf_publish_measurement(int score, int mean, int sad, int laplacian,
                                         int valid, int code)
{
    smoothaf_last_measure_code = code;
    smoothaf_last_mean = mean;
    smoothaf_last_sad = sad;
    smoothaf_last_laplacian = laplacian;
    smoothaf_last_measure_valid = valid ? 1 : 0;
    smoothaf_last_error = valid ? 0 : 1;
    if (!valid)
    {
        smoothaf_last_score = -1;
        if (smoothaf_last_block == SMOOTHAF_BLOCK_NONE)
            smoothaf_last_block = SMOOTHAF_BLOCK_FRAME;
        smoothaf_monitor_update_from_measurement(-1, mean, sad, laplacian,
                                                 0, 0);
        smoothaf_telemetry_update(-1, 0, 0, smoothaf_test_session ? smoothaf_test_step : smoothaf_vlog_step, smoothaf_status,
                                  1, smoothaf_last_block);
        smoothaf_log_event_extended(SMOOTHAF_LOG_ERROR, code, mean, sad,
                                    laplacian, 0);
        return;
    }
    smoothaf_last_score = score;
    smoothaf_last_best = score;
    smoothaf_monitor_update_from_measurement(score, mean, sad, laplacian,
                                             1, 0);
    smoothaf_telemetry_update(score, 0, 0, smoothaf_test_session ? smoothaf_test_step : smoothaf_vlog_step, smoothaf_status,
                              0, SMOOTHAF_BLOCK_NONE);
    smoothaf_log_event_extended(SMOOTHAF_LOG_MEASURE, score, mean, sad,
                                laplacian, code);
}

static int smoothaf_measure_block_reason(int allow_movie_diagnostic)
{
    int movie_dry_run = smoothaf_movie_dry_run_recording_allowed(
        smoothaf_vlog_af_mode, lv, is_movie_mode(), RECORDING_H264,
        RECORDING_CUSTOM, RECORDING_RAW);
    int movie_active = smoothaf_movie_recording_allowed(
        smoothaf_vlog_af_mode, lv,
        is_movie_mode(), RECORDING_H264, RECORDING_CUSTOM, RECORDING_RAW);
    int movie_diagnostic = allow_movie_diagnostic &&
        smoothaf_movie_diagnostic_measurement_allowed(
            lv, is_movie_mode(), RECORDING_H264, RECORDING_CUSTOM, RECORDING_RAW);
    if (smoothaf_cancel || smoothaf_task_stop_requested)
        return SMOOTHAF_BLOCK_CANCELLED;
    if (!lv) return SMOOTHAF_BLOCK_NO_LV;
    if (movie_dry_run || movie_active || movie_diagnostic)
    {
        /* Measurement is stationary: AF/MF selector state cannot invalidate
         * a valid VRAM read.  Physical movement applies these exclusions in
         * smoothaf_block_reason()/the lens-call gate below. */
        return SMOOTHAF_BLOCK_NONE;
    }
    if (is_movie_mode()) return SMOOTHAF_BLOCK_MOVIE;
    if (RECORDING_H264 || RECORDING_CUSTOM || RECORDING_RAW)
        return SMOOTHAF_BLOCK_RECORDING;
    return SMOOTHAF_BLOCK_NONE;
}

static void smoothaf_movie_recording_transition(int recording_class, uint32_t now);
static void smoothaf_movie_start_automatic(void);
static int smoothaf_movie_reject_publish(uint8_t origin, uint8_t reason);
static void smoothaf_movie_stop_automatic(void);

static unsigned int smoothaf_movie_recording_cbr(unsigned int ctx)
{
    int recording_class;
    (void)ctx;
    smoothaf_overlay_poll();
    recording_class = smoothaf_movie_recording_class(RECORDING_H264,
                                                     RECORDING_CUSTOM,
                                                     RECORDING_RAW);
    smoothaf_movie_recording_transition(recording_class,
                                       (uint32_t)get_ms_clock());
    if (recording_class == SMOOTHAF_MOVIE_RECORDING_H264 &&
        smoothaf_operation_allows_automatic_episode(smoothaf_operation_mode) &&
        smoothaf_movie_start_pending && !smoothaf_monitor.enabled &&
        !smoothaf_is_task_running())
    {
        smoothaf_movie_attempt_origin = SMOOTHAF_MOVIE_REJECT_SOURCE_REC_RETRY;
        smoothaf_movie_start_automatic();
    }
    return CBR_RET_CONTINUE;
}

static int smoothaf_movie_reject_publish(uint8_t origin, uint8_t reason)
{
    uint32_t gates = 0;
    uint32_t exclusions = 0;
    uint32_t state = 0;
    uint32_t now = (uint32_t)get_ms_clock();
    uint32_t signature;
    struct smoothaf_movie_reject_dedup *dedup;
    int recording_class = smoothaf_movie_recording_class(
        RECORDING_H264, RECORDING_CUSTOM, RECORDING_RAW);

    if (origin == 0 || origin >= SMOOTHAF_MOVIE_REJECT_ORIGIN_SLOTS)
        origin = SMOOTHAF_MOVIE_REJECT_SOURCE_REC_EDGE;
    if (!lv) gates |= SMOOTHAF_MOVIE_GATE_LIVEVIEW;
    if (!is_movie_mode()) gates |= SMOOTHAF_MOVIE_GATE_MOVIE_MODE;
    if (!RECORDING_H264) gates |= SMOOTHAF_MOVIE_GATE_H264;
    if (RECORDING_CUSTOM) gates |= SMOOTHAF_MOVIE_GATE_CUSTOM;
    if (RECORDING_RAW) gates |= SMOOTHAF_MOVIE_GATE_RAW;
    if (!smoothaf_enabled) gates |= SMOOTHAF_MOVIE_GATE_ENABLE;
    if (smoothaf_vlog_af_mode != SMOOTHAF_VLOG_AF_ACTIVE &&
        smoothaf_vlog_af_mode != SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS)
        gates |= SMOOTHAF_MOVIE_GATE_MODE;
    if (smoothaf_cancel) gates |= SMOOTHAF_MOVIE_GATE_CANCEL;
    if (smoothaf_d1_gate.state.owner != SMOOTHAF_D1_OWNER_NONE)
        gates |= SMOOTHAF_MOVIE_GATE_D1_OWNER;
    if (smoothaf_is_task_running() || smoothaf_monitor_task_requested)
        gates |= SMOOTHAF_MOVIE_GATE_TASK_LIFECYCLE;

    if (is_manual_focus()) exclusions |= SMOOTHAF_MOVIE_EXCLUDE_MF;
    if (is_continuous_af()) exclusions |= SMOOTHAF_MOVIE_EXCLUDE_CAF;
    if (is_follow_focus_active()) exclusions |= SMOOTHAF_MOVIE_EXCLUDE_FOLLOW;
    if (is_rack_focus_enabled()) exclusions |= SMOOTHAF_MOVIE_EXCLUDE_RACK;
    if (is_focus_stack_enabled()) exclusions |= SMOOTHAF_MOVIE_EXCLUDE_STACK;

    state = ((uint32_t)smoothaf_vlog_af_mode << SMOOTHAF_MOVIE_STATE_MODE_SHIFT) |
            (smoothaf_enabled ? SMOOTHAF_MOVIE_STATE_ENABLE_BIT : 0u) |
            (lv ? SMOOTHAF_MOVIE_STATE_LV_BIT : 0u) |
            (is_movie_mode() ? SMOOTHAF_MOVIE_STATE_MOVIE_BIT : 0u) |
            ((uint32_t)recording_class << SMOOTHAF_MOVIE_STATE_REC_SHIFT) |
            (smoothaf_monitor.enabled ? SMOOTHAF_MOVIE_STATE_MONITOR_BIT : 0u) |
            ((uint32_t)smoothaf_monitor.state << SMOOTHAF_MOVIE_STATE_MONITOR_STATE_SHIFT) |
            (smoothaf_is_task_running() ? SMOOTHAF_MOVIE_STATE_TASK_BIT : 0u) |
            (smoothaf_task_stop_requested ? SMOOTHAF_MOVIE_STATE_STOP_BIT : 0u) |
            (smoothaf_monitor_task_requested ? SMOOTHAF_MOVIE_STATE_REQUESTED_BIT : 0u) |
            ((uint32_t)smoothaf_d1_gate.state.owner << SMOOTHAF_MOVIE_STATE_D1_SHIFT);
    signature = ((uint32_t)reason * 0x9e3779b9u) ^ gates ^
                (exclusions * 33u) ^ (state * 65599u);
    dedup = &smoothaf_movie_reject_dedup[origin];
    if (!smoothaf_persist_logger_is_enabled(&smoothaf_persist_log)) return 0;
    smoothaf_persist_no_episode_cancellations(now, origin);
    if (dedup->seen && dedup->signature == signature &&
        (uint32_t)(now - dedup->last_publish_ms) < 1000u)
    {
        if (dedup->suppressed != UINT32_MAX) dedup->suppressed++;
        return 0;
    }
    if (dedup->seen && (uint32_t)(now - dedup->last_publish_ms) < 1000u)
    {
        if (dedup->suppressed != UINT32_MAX) dedup->suppressed++;
        return 0;
    }
    if (!smoothaf_persist_log_movie_gate_reject(
            &smoothaf_persist_log, now, origin, reason, gates, exclusions, state,
            smoothaf_af_no_episode_cancellations,
            dedup->suppressed))
        return 0;
    smoothaf_af_no_episode_cancellations_persisted =
        smoothaf_af_no_episode_cancellations;
    dedup->seen = 1;
    dedup->signature = signature;
    dedup->last_publish_ms = now;
    dedup->suppressed = 0;
    return 1;
}

static void smoothaf_movie_start_automatic(void)
{
    uint8_t origin = smoothaf_movie_attempt_origin;
    if (smoothaf_vlog_algorithm == SMOOTHAF_ALGORITHM_ADAPTIVE_HC &&
        (!smoothaf_movie_active_experimental || !RECORDING_H264)) return;
    /* REC may arm an existing passive monitor without taking ownership of it. */
    if (smoothaf_monitor.enabled && smoothaf_monitor_task_requested &&
        smoothaf_enabled && smoothaf_operation_allows_automatic_episode(smoothaf_operation_mode) &&
        !smoothaf_cancel && !smoothaf_task_stop_requested && !smoothaf_rec_disarm_pending &&
        !smoothaf_start_af_pending && !smoothaf_vlog_af.armed && !smoothaf_vlog_af.awaiting_result &&
        !smoothaf_vlog_af.continuous_armed && !smoothaf_vlog_af.automatic_rearm_armed &&
        smoothaf_movie_gate_allowed(smoothaf_vlog_af_mode, lv, is_movie_mode(),
            RECORDING_H264, RECORDING_CUSTOM, RECORDING_RAW, smoothaf_cancel,
            is_manual_focus(), is_continuous_af(), is_follow_focus_active(),
            is_rack_focus_enabled(), is_focus_stack_enabled()))
    {
        smoothaf_authorization_prepare_explicit_episode(&smoothaf_authorization);
        smoothaf_movie_automatic_session = 2;
        smoothaf_movie_start_pending = 0;
        smoothaf_start_af_pending = 1;
        return;
    }
    if (!smoothaf_operation_allows_automatic_episode(smoothaf_operation_mode) ||
        (smoothaf_vlog_af_mode != SMOOTHAF_VLOG_AF_ACTIVE &&
         smoothaf_vlog_af_mode != SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS) ||
        !smoothaf_enabled || smoothaf_monitor.enabled)
    {
        smoothaf_movie_reject_publish(origin,
            (smoothaf_vlog_af_mode != SMOOTHAF_VLOG_AF_ACTIVE &&
             smoothaf_vlog_af_mode != SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS)
                ? SMOOTHAF_MOVIE_REJECT_REASON_MODE
                : (!smoothaf_enabled ? SMOOTHAF_MOVIE_REJECT_REASON_ENABLE
                   : SMOOTHAF_MOVIE_REJECT_REASON_MONITOR_ACTIVE));
        return;
    }
    if (smoothaf_cancel)
    {
        smoothaf_movie_reject_publish(origin, SMOOTHAF_MOVIE_REJECT_REASON_CANCEL);
        smoothaf_movie_start_pending = 0;
        return;
    }
    if (smoothaf_is_task_running())
    {
        smoothaf_movie_reject_publish(origin, SMOOTHAF_MOVIE_REJECT_REASON_TASK_RUNNING);
        smoothaf_movie_start_pending = 1;
        return;
    }
    if (smoothaf_movie_start_pending == 0 && smoothaf_movie_recording.active)
        smoothaf_movie_start_pending = 1;
    if (!smoothaf_movie_gate_allowed(
            smoothaf_vlog_af_mode, lv,
            is_movie_mode(), RECORDING_H264, RECORDING_CUSTOM, RECORDING_RAW,
            smoothaf_cancel, is_manual_focus(), is_continuous_af(),
            is_follow_focus_active(), is_rack_focus_enabled(),
            is_focus_stack_enabled()))
    {
        smoothaf_movie_reject_publish(origin, SMOOTHAF_MOVIE_REJECT_REASON_GATE);
        return;
    }
    if (!smoothaf_d1_start_monitor_owner())
    {
        smoothaf_movie_reject_publish(origin, SMOOTHAF_MOVIE_REJECT_REASON_D1_OWNER);
        smoothaf_movie_start_pending = 0;
        return;
    }
    smoothaf_monitor.interval_index = smoothaf_monitor_normalize_interval(
        smoothaf_monitor_interval);
    smoothaf_monitor_start(&smoothaf_monitor, smoothaf_vlog_metric,
                           (uint32_t)get_ms_clock());
    smoothaf_vlog_algorithm_apply_at_episode_boundary();
    smoothaf_vlog_af_set_algorithm(&smoothaf_vlog_af,
                                   smoothaf_vlog_algorithm_active);
    smoothaf_vlog_af_set_post_move_settle(
        &smoothaf_vlog_af, smoothaf_post_move_settle_ms(smoothaf_post_move_settle));
    smoothaf_monitor_task_requested = 1;
    smoothaf_monitor_deinit = 0;
    smoothaf_task_stop_requested = 0;
    smoothaf_cancel = 0;
    smoothaf_logger_fio_enabled = smoothaf_fio_preference && smoothaf_logger_enabled;
    if (smoothaf_logger_fio_enabled && !smoothaf_fio_task_created && !smoothaf_start_fio_task())
        smoothaf_logger_fio_enabled = 0;
    smoothaf_persist_logger_sync_config();
    smoothaf_persist_session_start();
    smoothaf_vlog_af_reset_session(&smoothaf_vlog_af, smoothaf_vlog_af_mode);
    smoothaf_vlog_af_set_post_move_settle(
        &smoothaf_vlog_af, smoothaf_post_move_settle_ms(smoothaf_post_move_settle));
    if (smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS)
        smoothaf_vlog_af_arm_continuous(
            &smoothaf_vlog_af, smoothaf_vlog_direction_for_episode(),
            smoothaf_monitor.score);
    else
    {
        /* Movie standby may authorize the selected ACTIVE mode without
         * silently converting it to ACTIVE CONTINUOUS. */
        smoothaf_vlog_af_start_automatic_episode(
            &smoothaf_vlog_af, SMOOTHAF_VLOG_AF_ACTIVE,
            smoothaf_vlog_direction_for_episode(), smoothaf_monitor.score);
        smoothaf_vlog_af.armed = 0;
        smoothaf_vlog_af.automatic_rearm_armed = 1;
        smoothaf_vlog_af.state = SMOOTHAF_VLOG_AF_WAITING;
    }
    smoothaf_vlog_af_set_auto_probe(&smoothaf_vlog_af,
                                    smoothaf_vlog_direction_auto_selected());
    if (!smoothaf_authorization_begin_episode(&smoothaf_authorization))
    {
        smoothaf_vlog_af_stop(&smoothaf_vlog_af);
        smoothaf_monitor_stop(&smoothaf_monitor);
        smoothaf_monitor_task_requested = 0;
        smoothaf_d1_gate_set_episode(&smoothaf_d1_gate, 0);
        smoothaf_d1_gate_end(&smoothaf_d1_gate, SMOOTHAF_D1_OWNER_MONITOR);
        smoothaf_movie_automatic_session = 0;
        smoothaf_persist_session_end(2);
        smoothaf_last_block = SMOOTHAF_BLOCK_CANCELLED;
        return;
    }
    smoothaf_episode_begin(SMOOTHAF_EPISODE_EVENT_ARM);
    smoothaf_movie_automatic_session = 1;
    smoothaf_movie_start_pending = 0;
    smoothaf_vlog_af_set_episode_limit(&smoothaf_vlog_af,
                                       smoothaf_vlog_episode_limit);
    smoothaf_vlog_configure_adaptive_episode(
        smoothaf_monitor.state == SMOOTHAF_MONITOR_POSSIBLE_BLUR,
        smoothaf_monitor.confidence);
    smoothaf_af_episode_result = SMOOTHAF_VLOG_AF_RESULT_ARMED;
    smoothaf_af_episode_reason = SMOOTHAF_VLOG_AF_RESULT_ARMED;
    smoothaf_af_commands_episode = 0;
    smoothaf_af_overlay_publish(SMOOTHAF_VLOG_AF_BLOCK_NONE);
    smoothaf_log_event_extended(SMOOTHAF_LOG_RECORDING, 4, 1, 0, 0, 0);
    if (!smoothaf_start_task(SMOOTHAF_TASK_MONITOR, 0))
    {
        smoothaf_monitor_stop(&smoothaf_monitor);
        smoothaf_monitor_task_requested = 0;
        smoothaf_d1_gate_set_episode(&smoothaf_d1_gate, 0);
        smoothaf_d1_gate_end(&smoothaf_d1_gate, SMOOTHAF_D1_OWNER_MONITOR);
        smoothaf_movie_automatic_session = 0;
        smoothaf_episode_stop();
        smoothaf_persist_session_end(4);
    }
}

static void smoothaf_movie_stop_automatic(void)
{
    smoothaf_movie_start_pending = 0;
    if (!smoothaf_movie_automatic_session) return;
    if (smoothaf_movie_automatic_session == 2)
    {
        smoothaf_rec_disarm_pending = 1;
        smoothaf_start_af_pending = 0;
        smoothaf_authorization_invalidate(&smoothaf_authorization);
        smoothaf_movie_automatic_session = 0;
        return;
    }
    /* REC end is session-local. Never set or clear the user's STOP/PANIC
     * latch here. The worker observes task_stop_requested even in lens I/O. */
    if (smoothaf_monitor_task_requested)
    {
        smoothaf_task_stop_requested = 1;
        smoothaf_monitor_stop(&smoothaf_monitor);
    }
    smoothaf_movie_automatic_session = 0;
    if (!smoothaf_task_running)
        smoothaf_task_stop_requested = 0;
    /* The monitor task owns final EPISODE_END/SESSION_END ordering. */
    if (!smoothaf_task_running)
        smoothaf_persist_session_end(2);
    smoothaf_log_event_extended(SMOOTHAF_LOG_RECORDING, 5, 0, 0, 0, 0);
}

static void smoothaf_movie_recording_transition(int recording_class, uint32_t now)
{
    int edge = smoothaf_movie_recording_observe(
        &smoothaf_movie_recording, recording_class, now);
    if (edge == 1)
    {
        smoothaf_log_event_extended(SMOOTHAF_LOG_RECORDING, 1,
                                    recording_class, 0, 0, 0);
        if (smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
            smoothaf_persist_log_c34_controller_v1(
                &smoothaf_persist_log, now,
                (uint16_t)smoothaf_af_episode_id,
                SMOOTHAF_PERSIST_LOG_C34_PACK(
                    SMOOTHAF_PERSIST_LOG_C34_SCHEMA_VERSION,
                    SMOOTHAF_PERSIST_LOG_C34_KIND_REC,
                    SMOOTHAF_PERSIST_LOG_C34_LANE_RECORDING, 1u),
                (uint32_t)recording_class, 1u,
                (uint32_t)smoothaf_movie_recording.active,
                (uint32_t)smoothaf_movie_automatic_session,
                (uint32_t)smoothaf_movie_start_pending);
        if (smoothaf_movie_recording_edge_action(edge, recording_class) ==
            SMOOTHAF_MOVIE_RECORDING_ACTION_START_AUTO)
        {
            smoothaf_movie_attempt_origin = SMOOTHAF_MOVIE_REJECT_SOURCE_REC_EDGE;
            smoothaf_movie_start_automatic();
        }
        else if (smoothaf_movie_recording_edge_action(edge, recording_class) ==
                 SMOOTHAF_MOVIE_RECORDING_ACTION_REJECT)
        {
            smoothaf_movie_attempt_origin = SMOOTHAF_MOVIE_REJECT_SOURCE_REC_EDGE;
            smoothaf_movie_reject_publish(
                smoothaf_movie_attempt_origin, SMOOTHAF_MOVIE_REJECT_REASON_GATE);
            /* A direct H.264 -> RAW/custom switch has no intervening end edge. */
            smoothaf_movie_stop_automatic();
        }
    }
    else if (edge == 2)
    {
        smoothaf_log_event_extended(SMOOTHAF_LOG_RECORDING, 0,
                                    SMOOTHAF_MOVIE_RECORDING_NONE,
                                    (int)(now - smoothaf_movie_recording.started_ms),
                                    (int)smoothaf_movie_recording.samples,
                                    (int)smoothaf_movie_recording.valid);
        if (smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
            smoothaf_persist_log_c34_controller_v1(
                &smoothaf_persist_log, now,
                (uint16_t)smoothaf_af_episode_id,
                SMOOTHAF_PERSIST_LOG_C34_PACK(
                    SMOOTHAF_PERSIST_LOG_C34_SCHEMA_VERSION,
                    SMOOTHAF_PERSIST_LOG_C34_KIND_REC,
                    SMOOTHAF_PERSIST_LOG_C34_LANE_RECORDING, 2u),
                (uint32_t)smoothaf_movie_recording.class_id,
                (uint32_t)(now - smoothaf_movie_recording.started_ms),
                (uint32_t)smoothaf_movie_recording.samples,
                (uint32_t)smoothaf_movie_recording.valid,
                (uint32_t)smoothaf_movie_recording.invalid);
        if (smoothaf_movie_recording_edge_action(edge, recording_class) ==
            SMOOTHAF_MOVIE_RECORDING_ACTION_STOP_AUTO)
            smoothaf_movie_stop_automatic();
    }
}

static int smoothaf_scan_block(void)
{
    if (!smoothaf_enabled || smoothaf_cancel || smoothaf_task_stop_requested ||
        smoothaf_monitor_deinit || ml_shutdown_requested) return SMOOTHAF_BLOCK_CANCELLED;
    if (!lv || lv_paused) return SMOOTHAF_BLOCK_NO_LV;
    if (RECORDING_H264 || RECORDING_CUSTOM || RECORDING_RAW) return SMOOTHAF_BLOCK_RECORDING;
    if (is_manual_focus()) return SMOOTHAF_BLOCK_MANUAL_FOCUS;
    if (is_continuous_af() || is_follow_focus_active() || is_rack_focus_enabled() ||
        is_focus_stack_enabled()) return SMOOTHAF_BLOCK_BUSY;
    return 0;
}

static int smoothaf_block_reason(void)
{
    if (smoothaf_scan_active && smoothaf_test_session) return smoothaf_scan_block();
    int reason = smoothaf_measure_block_reason(0);
    if (reason) return reason;
    /* Keep Adaptive HC movie movement opt-in, including on the dispatch path. */
    if (is_movie_mode() && smoothaf_vlog_af.algorithm == SMOOTHAF_ALGORITHM_ADAPTIVE_HC &&
        (!smoothaf_movie_active_experimental || !RECORDING_H264))
        return SMOOTHAF_BLOCK_MOVIE;
    if (is_movie_mode() && !smoothaf_movie_recording_allowed(
            smoothaf_vlog_af_mode, lv,
            is_movie_mode(), RECORDING_H264, RECORDING_CUSTOM, RECORDING_RAW))
        return SMOOTHAF_BLOCK_MOVIE;
    if ((RECORDING_H264 || RECORDING_CUSTOM || RECORDING_RAW) &&
        !smoothaf_movie_recording_allowed(
            smoothaf_vlog_af_mode, lv,
            is_movie_mode(), RECORDING_H264, RECORDING_CUSTOM, RECORDING_RAW))
        return SMOOTHAF_BLOCK_RECORDING;
    if (is_manual_focus()) return SMOOTHAF_BLOCK_MANUAL_FOCUS;
    if (is_continuous_af()) return SMOOTHAF_BLOCK_CONTINUOUS_AF;
    if (is_follow_focus_active()) return SMOOTHAF_BLOCK_FOLLOW_FOCUS;
    if (is_rack_focus_enabled()) return SMOOTHAF_BLOCK_RACK_FOCUS;
    if (is_focus_stack_enabled()) return SMOOTHAF_BLOCK_FOCUS_STACK;
    return SMOOTHAF_BLOCK_NONE;
}

static int smoothaf_lens_call_block_reason(void)
{
    uint32_t now;
    if (smoothaf_cancel || smoothaf_task_stop_requested ||
        smoothaf_authorization_expired(&smoothaf_authorization))
        return SMOOTHAF_BLOCK_CANCELLED;
    now = (uint32_t)get_ms_clock();
    if (smoothaf_vlog_af.armed && smoothaf_vlog_af.command_started &&
        (int32_t)(now - smoothaf_vlog_af.deadline_ms) >= 0)
        return SMOOTHAF_BLOCK_TIMEOUT;
    if (!smoothaf_test_session && !smoothaf_enabled)
        return SMOOTHAF_BLOCK_DISABLED;
    if (!smoothaf_test_session &&
        (!smoothaf_vlog_af.armed ||
         (smoothaf_vlog_af.mode != SMOOTHAF_VLOG_AF_ACTIVE &&
          smoothaf_vlog_af.mode != SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS) ||
         smoothaf_vlog_af_mode != smoothaf_vlog_af.mode))
        return SMOOTHAF_BLOCK_CANCELLED;
    return smoothaf_block_reason();
}

#if SMOOTHAF_OBSERVABILITY_ENABLED
static void smoothaf_observability_prepare_manual_context(void)
{
    if (smoothaf_observability_identity_namespace == SMOOTHAF_OBS_IDENTITY_AF ||
        smoothaf_observability_identity_namespace == SMOOTHAF_OBS_IDENTITY_D1)
        return;
    if (++smoothaf_observability_generation_counter == 0u)
        smoothaf_observability_generation_counter = 1u;
    smoothaf_observability_begin_context(
        SMOOTHAF_OBS_IDENTITY_MANUAL,
        smoothaf_observability_generation_counter,
        smoothaf_observability_next_wire_id());
}

static void smoothaf_observability_prepare_monitor_context(void)
{
    if (smoothaf_observability_identity_namespace == SMOOTHAF_OBS_IDENTITY_MONITOR ||
        smoothaf_observability_identity_namespace == SMOOTHAF_OBS_IDENTITY_AF)
        return;
    if (++smoothaf_observability_generation_counter == 0u)
        smoothaf_observability_generation_counter = 1u;
    smoothaf_observability_begin_context(
        SMOOTHAF_OBS_IDENTITY_MONITOR,
        smoothaf_observability_generation_counter,
        smoothaf_observability_next_wire_id());
}
#endif

static void smoothaf_decision(int type, int a, int b, int c, int d, int e, int f)
{
    if (!smoothaf_persist_session_active || !smoothaf_persist_logger_is_enabled(&smoothaf_persist_log)) return;
    int32_t fields[6]={a,b,c,d,e,f};
    smoothaf_persist_log_record(&smoothaf_persist_log,(uint32_t)get_ms_clock(),
        type,(uint16_t)smoothaf_af_episode_id,fields);
}

static int smoothaf_vlog_profile(void)
{
    return smoothaf_profile_initialized && (!smoothaf_scenario || smoothaf_profile==3) &&
        smoothaf_vlog_adaptive_enabled() && smoothaf_vlog_algorithm==SMOOTHAF_ALGORITHM_CURRENT_VLOG
        ? smoothaf_profile : 2;
}

static int smoothaf_scene_measure(struct smoothaf_measurement_frame *f, int metric,
                                 int *mean, int *sad, int *lap)
{
    struct saf_scene *s=&smoothaf_scene;
    struct saf_view view={0};
    int last=s->target, previous=smoothaf_scene_active, old_side=smoothaf_monitor.roi_side;
    int moving=smoothaf_vlog_af.armed && (smoothaf_vlog_af.commands ||
        smoothaf_vlog_af.awaiting_result);
    int use=smoothaf_bg_use && s->count && !smoothaf_scenario &&
        smoothaf_vlog_adaptive_enabled() && smoothaf_monitor.enabled &&
        smoothaf_vlog_af.continuous_armed && !smoothaf_test_session;
    if (moving && smoothaf_monitor.enabled && !smoothaf_test_session) use=previous;
    if (use && (s->width!=f->width || s->height!=f->height)) {
        s->count=0;
        use=0;
    }
    smoothaf_scene_active=use;
    view.width=f->width; view.height=f->height;
    view.x=smoothaf_roi_left(f->width); view.y=smoothaf_roi_top(f->height);
    view.target=-1;
    if (use) {
        if (!saf_capture(f,&s->frame)) return 0;
        s->frame.focus_pos=lens_info.focus_pos;
        saf_match(s,!moving);
        view.active=1;
        view.match=s->similarity;
        view.target=s->target;
        for (int i=0;i<63;i++) view.foreground[i]=s->foreground[i];
        if (s->target>=0) {
            view.x=saf_left(s->target%9,9,f->width)&~1;
            view.y=saf_left(s->target/9,7,f->height);
        }
        smoothaf_measure_all(f->data+view.y*f->pitch+2*view.x,f->pitch,sad,lap,mean);
    } else if (smoothaf_monitor.enabled && smoothaf_vlog_af.continuous_armed && !smoothaf_test_session) {
        if (smoothaf_monitor.roi_side==2 && !smoothaf_edge_assist) smoothaf_monitor.roi_side=0;
        if (!smoothaf_measure_tracking_roi(f,metric,&smoothaf_monitor.roi_side,mean,sad,lap)) return 0;
        if (smoothaf_monitor.roi_side!=2) view.x+=64*smoothaf_monitor.roi_side;
    } else smoothaf_measure_all(f->data+view.y*f->pitch+2*view.x,f->pitch,sad,lap,mean);
    if (!use && old_side!=smoothaf_monitor.roi_side)
        smoothaf_decision(SMOOTHAF_PERSIST_LOG_ROI_CHANGE,old_side,smoothaf_monitor.roi_side,
                          view.x,view.y,-1,0);
    if (previous!=use || (use && last!=s->target)) {
        smoothaf_scene_changed=previous==use && use && last>=0 && view.target>=0 &&
            smoothaf_abs(last%9-view.target%9)+smoothaf_abs(last/9-view.target/9)==1 ? 2 : 1;
        smoothaf_decision(SMOOTHAF_PERSIST_LOG_ROI_CHANGE,last,view.target,view.x,view.y,s->matched,s->similarity);
    }
    if (smoothaf_focus_map==2 && smoothaf_overlay_enabled) saf_edges(f,&view,metric);
    uint32_t irq=cli();
    smoothaf_view=view;
    sei(irq);
    return 1;
}

static int smoothaf_measure_with_metric(int metric, int *score_out,
                                        int *mean_out, int *sad_out,
                                        int *laplacian_out)
{
    struct vram_info *vram;
    int sad;
    int laplacian;
    int mean;
    struct smoothaf_measurement_frame frame;
#if SMOOTHAF_OBSERVABILITY_ENABLED
    struct smoothaf_observability_snapshot before_snapshot;
    struct smoothaf_observability_snapshot after_snapshot;
    struct smoothaf_observability_result observation;
    struct smoothaf_observability_event before_event;
    struct smoothaf_observability_event after_event;
    uint16_t logical_id;
#endif
    if (score_out) *score_out = -1;
    if (mean_out) *mean_out = 0;
    if (sad_out) *sad_out = 0;
    if (laplacian_out) *laplacian_out = 0;
    if (!lv) return 0;
    if (!smoothaf_movie_dry_run_recording_allowed(
            smoothaf_vlog_af_mode, lv, is_movie_mode(), RECORDING_H264,
            RECORDING_CUSTOM, RECORDING_RAW) &&
        !smoothaf_movie_recording_allowed(
            smoothaf_vlog_af_mode, lv,
            is_movie_mode(), RECORDING_H264, RECORDING_CUSTOM, RECORDING_RAW) &&
        !smoothaf_movie_diagnostic_measurement_allowed(
            lv, is_movie_mode(), RECORDING_H264, RECORDING_CUSTOM, RECORDING_RAW) &&
        (is_movie_mode() || RECORDING_H264 || RECORDING_CUSTOM || RECORDING_RAW))
        return 0;
    vram = get_yuv422_vram();
    if (!vram) return 0;
    frame.data = vram->vram;
    frame.width = vram->width;
    frame.height = vram->height;
    frame.pitch = vram->pitch;
    if (!smoothaf_measurement_frame_valid(&frame)) return 0;
#if SMOOTHAF_OBSERVABILITY_ENABLED
    smoothaf_observability_snapshot_from_vram(
        &before_snapshot, vram, (uint32_t)get_ms_clock());
    logical_id = smoothaf_observability_next_logical_id(&smoothaf_observability);
#endif
    if (!smoothaf_scene_measure(&frame,metric,&mean,&sad,&laplacian)) return 0;
#if SMOOTHAF_OBSERVABILITY_ENABLED
    smoothaf_observability_snapshot_from_vram(
        &after_snapshot, vram, (uint32_t)get_ms_clock());
    if (smoothaf_observability_classify(
            &before_snapshot, &after_snapshot,
            SMOOTHAF_OBS_PROFILE_CORE, &observation) &&
        smoothaf_observability_make_event(
            &before_event, &before_snapshot, &observation,
            smoothaf_observability_wire_episode_id, 0u, logical_id,
            SMOOTHAF_OBS_PHASE_BEFORE) &&
        smoothaf_observability_make_event(
            &after_event, &after_snapshot, &observation,
            smoothaf_observability_wire_episode_id, 0u, logical_id,
            SMOOTHAF_OBS_PHASE_AFTER))
    {
        smoothaf_observability_event_set_identity(
            &before_event, smoothaf_observability_identity_namespace,
            smoothaf_observability_identity_generation);
        smoothaf_observability_event_set_identity(
            &after_event, smoothaf_observability_identity_namespace,
            smoothaf_observability_identity_generation);
        (void)smoothaf_observability_submit_pair(
            &smoothaf_observability, &before_event, &after_event,
            smoothaf_observability_publish, 0);
    }
#endif
    if (score_out) *score_out = metric == SMOOTHAF_METRIC_LAPLACIAN
                               ? laplacian : sad;
    if (mean_out) *mean_out = mean;
    if (sad_out) *sad_out = sad;
    if (laplacian_out) *laplacian_out = laplacian;
    return 1;
}

static int smoothaf_measure(int *score_out, int *mean_out, int *sad_out,
                            int *laplacian_out)
{
    return smoothaf_measure_with_metric(smoothaf_vlog_metric, score_out,
                                        mean_out, sad_out, laplacian_out);
}

static int smoothaf_measure_test(int *score_out, int *mean_out, int *sad_out,
                                 int *laplacian_out)
{
    return smoothaf_measure_with_metric(smoothaf_test_metric, score_out,
                                        mean_out, sad_out, laplacian_out);
}

static int smoothaf_move_with_step(int direction, int step)
{
    if (!smoothaf_test_session && (step < 2 || step > 3)) return 0;
    int start;
    uint8_t command_origin = SMOOTHAF_PERSIST_COMMAND_ORIGIN_OTHER;
    int result;
    int reason;
    int movie_active;
    int fast = !smoothaf_test_session && smoothaf_vlog_af.armed &&
               smoothaf_vlog_af.fast_tracking;
    smoothaf_last_block = SMOOTHAF_BLOCK_NONE;
    smoothaf_af_publish_current_block(SMOOTHAF_VLOG_AF_BLOCK_NONE);
    movie_active = smoothaf_movie_recording_allowed(
        smoothaf_vlog_af_mode, lv,
        is_movie_mode(), RECORDING_H264, RECORDING_CUSTOM, RECORDING_RAW);
    if (!smoothaf_test_session &&
        (smoothaf_vlog_af.armed || smoothaf_vlog_af.continuous_armed) &&
        (smoothaf_vlog_af_mode != SMOOTHAF_VLOG_AF_ACTIVE &&
         smoothaf_vlog_af_mode != SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS))
        reason = SMOOTHAF_BLOCK_DISABLED;
    else if (!smoothaf_test_session &&
             (smoothaf_vlog_af.armed || smoothaf_vlog_af.continuous_armed ||
              smoothaf_vlog_af.automatic_rearm_armed) &&
             (smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_ACTIVE ||
              smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS) &&
             !smoothaf_enabled)
        reason = SMOOTHAF_BLOCK_DISABLED;
    else if (direction != -1 && direction != 1) reason = SMOOTHAF_BLOCK_PARAMS;
    else if (!smoothaf_test_session && is_movie_mode() && movie_active &&
             !(smoothaf_vlog_af.armed || smoothaf_vlog_af.continuous_armed ||
               smoothaf_vlog_af.automatic_rearm_armed))
        reason = SMOOTHAF_BLOCK_DISABLED;
    else if (step < 1 || step > 3) reason = SMOOTHAF_BLOCK_PARAMS;
    else if (!smoothaf_scan_active && ((smoothaf_vlog_af_adaptive_stages_active(&smoothaf_vlog_af) &&
              smoothaf_vlog_af.adaptive_lifecycle != SMOOTHAF_ADAPTIVE_SEARCHING) ||
             (smoothaf_vlog_af_classic_hold_active(&smoothaf_vlog_af) &&
              smoothaf_vlog_af.classic_hold_lifecycle != SMOOTHAF_CLASSIC_HOLD_SEARCHING)))
        reason = SMOOTHAF_BLOCK_BUSY;
    else reason = smoothaf_block_reason();
    if (reason)
    {
        smoothaf_last_block = reason;
        smoothaf_last_error = 1;
        if (!smoothaf_test_session)
            smoothaf_episode_event(SMOOTHAF_EPISODE_EVENT_GATE,
                                   SMOOTHAF_EPISODE_RESULT_BLOCKED,
                                   smoothaf_last_score, smoothaf_vlog_af.best,
                                   smoothaf_af_confidence, direction, step,
                                   smoothaf_vlog_af.current_position,
                                   (uint32_t)get_ms_clock(), (uint32_t)get_ms_clock());
        smoothaf_log_event_extended(SMOOTHAF_LOG_ABORT, reason, direction,
                                    step, 0, 0);
        smoothaf_telemetry_update(smoothaf_last_score, 0, direction,
                                  step, smoothaf_status, 1, reason);
        smoothaf_af_episode_technical_block_reason = reason;
        smoothaf_af_publish_technical_block(reason);
        return 0;
    }
    if (smoothaf_af_move_attempts != INT32_MAX) smoothaf_af_move_attempts++;
    start = get_ms_clock();
    smoothaf_last_lens_called = 0;
    /* The control semaphore is held only for the reservation-to-dispatch
     * handoff. STOP/OFF never takes it, so revocation remains urgent while a
     * synchronous lens_focus() is in flight. The reservation is the
     * linearization point: revocation before it prevents dispatch; revocation
     * after it records an accepted in-flight command that may finish. */
    {
        struct smoothaf_command_reservation reservation = {0};
        int final_reason;
        if (!smoothaf_lock())
        {
            smoothaf_last_block = SMOOTHAF_BLOCK_SEMAPHORE;
            smoothaf_af_publish_technical_block(smoothaf_last_block);
            smoothaf_af_episode_technical_block_reason = smoothaf_last_block;
            smoothaf_last_error = 1;
            smoothaf_af_last_result_valid = 0;
            return 0;
        }
        final_reason = smoothaf_lens_call_block_reason();
        if (final_reason ||
            !smoothaf_authorization_reserve_command(&smoothaf_authorization,
                                                    &reservation))
        {
            reason = final_reason ? final_reason : SMOOTHAF_BLOCK_CANCELLED;
            if (smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
                smoothaf_persist_log_c34_controller_v1(
                    &smoothaf_persist_log, (uint32_t)get_ms_clock(),
                    (uint16_t)smoothaf_af_episode_id,
                    SMOOTHAF_PERSIST_LOG_C34_PACK(
                        SMOOTHAF_PERSIST_LOG_C34_SCHEMA_VERSION,
                        SMOOTHAF_PERSIST_LOG_C34_KIND_GATE,
                        SMOOTHAF_PERSIST_LOG_C34_LANE_CONTROLLER,
                        0u),
                    (uint32_t)smoothaf_vlog_af.state,
                    (uint32_t)smoothaf_vlog_af.commands,
                    (uint32_t)reason,
                    0u, 0u);
            smoothaf_unlock();
            smoothaf_last_block = reason;
            smoothaf_af_publish_technical_block(reason);
            smoothaf_af_episode_technical_block_reason = reason;
            smoothaf_last_error = 1;
            smoothaf_physical_movement_state = SMOOTHAF_MOVEMENT_FAILED;
            smoothaf_af_overlay_publish(smoothaf_af_current_block);
            smoothaf_af_last_result_valid = 0;
            smoothaf_log_event_extended(SMOOTHAF_LOG_ABORT, reason, direction,
                                        step, 0, 0);
            return 0;
        }
        smoothaf_status = SMOOTHAF_STATUS_MOVING;
        smoothaf_physical_movement_state = SMOOTHAF_MOVEMENT_MOVING;
        if (!smoothaf_scan_active && !fast && smoothaf_vlog_af.algorithm != SMOOTHAF_ALGORITHM_ADAPTIVE_HC &&
            smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
            smoothaf_persist_log_c34_controller_v1(
                &smoothaf_persist_log, (uint32_t)get_ms_clock(),
                (uint16_t)smoothaf_af_episode_id,
                SMOOTHAF_PERSIST_LOG_C34_PACK(
                    SMOOTHAF_PERSIST_LOG_C34_SCHEMA_VERSION,
                    SMOOTHAF_PERSIST_LOG_C34_KIND_GATE,
                    SMOOTHAF_PERSIST_LOG_C34_LANE_CONTROLLER,
                    1u),
                (uint32_t)smoothaf_vlog_af.state,
                (uint32_t)smoothaf_vlog_af.commands,
                0u,
                (uint32_t)reservation.generation,
                (uint32_t)smoothaf_authorization.command_in_flight);
        smoothaf_af_overlay_publish(smoothaf_af_current_block);
        smoothaf_last_lens_called = 1;
        smoothaf_vlog_af.last_lens_start_ms = (uint32_t)get_ms_clock();
        if (smoothaf_vlog_af.lens_attempts != UINT32_MAX)
            smoothaf_vlog_af.lens_attempts++;
        if (!smoothaf_test_session && smoothaf_vlog_af.armed)
            smoothaf_vlog_af_begin_deadline(&smoothaf_vlog_af,
                                            smoothaf_vlog_af.last_lens_start_ms);
        /* The authorization reservation, not smoothaf_sem, spans the physical
         * call.  This leaves STOP and unrelated diagnostics responsive even if
         * lens_focus() is slow or never returns; command_in_flight still blocks
         * every later physical dispatch until this call completes. */
        smoothaf_unlock();
        if (!smoothaf_test_session) smoothaf_af_post_move_valid = 0;
        smoothaf_vlog_af.last_feedback_ms = 0;
        result = lens_focus(direction, step, 1, 0);
        smoothaf_vlog_af.last_lens_end_ms = (uint32_t)get_ms_clock();
        smoothaf_authorization_release_command(&smoothaf_authorization,
                                               &reservation);
    }
    smoothaf_log_event_extended(SMOOTHAF_LOG_MOVE, direction, step,
                                smoothaf_last_score, 0, 0);
    if (!smoothaf_test_session)
        smoothaf_episode_event(SMOOTHAF_EPISODE_EVENT_DECISION, 0,
                               smoothaf_last_score, smoothaf_vlog_af.best,
                               smoothaf_af_confidence, direction, step,
                               smoothaf_vlog_af.current_position,
                               (uint32_t)start, (uint32_t)get_ms_clock());
    smoothaf_telemetry_update(smoothaf_last_score, 0, direction, step,
                              smoothaf_status, 0, SMOOTHAF_BLOCK_NONE);
    smoothaf_last_lens_called = 1;
    if (smoothaf_af_lens_calls != INT32_MAX) smoothaf_af_lens_calls++;
    if (!smoothaf_test_session && smoothaf_vlog_af.lens_calls != UINT32_MAX)
        smoothaf_vlog_af.lens_calls++;
    if (!smoothaf_test_session)
        smoothaf_episode_event(SMOOTHAF_EPISODE_EVENT_LENS_CALL,
                               SMOOTHAF_EPISODE_RESULT_NONE,
                               smoothaf_last_score, smoothaf_vlog_af.best,
                               smoothaf_af_confidence, direction, step,
                               smoothaf_vlog_af.current_position,
                               (uint32_t)start, (uint32_t)start);
    smoothaf_vlog_af.last_lens_duration_ms =
        smoothaf_vlog_af.last_lens_end_ms - smoothaf_vlog_af.last_lens_start_ms;
    if (smoothaf_vlog_af.total_lens_ms <= UINT32_MAX - smoothaf_vlog_af.last_lens_duration_ms)
        smoothaf_vlog_af.total_lens_ms += smoothaf_vlog_af.last_lens_duration_ms;
    if (smoothaf_vlog_af.last_lens_duration_ms > smoothaf_vlog_af.max_lens_duration_ms)
        smoothaf_vlog_af.max_lens_duration_ms = smoothaf_vlog_af.last_lens_duration_ms;
    if (smoothaf_vlog_af.lens_returns != UINT32_MAX)
        smoothaf_vlog_af.lens_returns++;
    if (result) {
        if (smoothaf_vlog_af.lens_successes != UINT32_MAX)
            smoothaf_vlog_af.lens_successes++;
    } else if (smoothaf_vlog_af.lens_failures != UINT32_MAX)
        smoothaf_vlog_af.lens_failures++;
    smoothaf_last_lens_return = result;
    if (!smoothaf_test_session) smoothaf_af_episode_lens_return = result;
    if (!smoothaf_test_session)
        smoothaf_episode_event(SMOOTHAF_EPISODE_EVENT_LENS_RETURN,
                               result ? 0 : SMOOTHAF_EPISODE_RESULT_LENS_FAILED,
                               smoothaf_last_score, smoothaf_vlog_af.best,
                               smoothaf_af_confidence, direction, step,
                               smoothaf_vlog_af.current_position,
                               (uint32_t)start, (uint32_t)get_ms_clock());

    /* Persistent Logger: COMMAND hook (non-blocking producer) */
    if (smoothaf_test_session)
        command_origin = SMOOTHAF_PERSIST_COMMAND_ORIGIN_FOCUS_TEST;
    else if (smoothaf_vlog_af.recovery.phase != SMOOTHAF_RECOVERY_IDLE &&
             smoothaf_vlog_af.recovery.phase != SMOOTHAF_RECOVERY_COMPLETE &&
             smoothaf_vlog_af.recovery.phase != SMOOTHAF_RECOVERY_ABORTED)
        command_origin = SMOOTHAF_PERSIST_COMMAND_ORIGIN_RECOVERY;
    else if (smoothaf_vlog_af.auto_probe_enabled &&
             !smoothaf_vlog_af.auto_probe_done)
        command_origin = SMOOTHAF_PERSIST_COMMAND_ORIGIN_AUTO_PROBE;
    else if (smoothaf_vlog_af.algorithm == SMOOTHAF_ALGORITHM_LEGACY_HC ||
             smoothaf_vlog_af.algorithm == SMOOTHAF_ALGORITHM_ADAPTIVE_HC ||
             smoothaf_vlog_af.algorithm == SMOOTHAF_ALGORITHM_NORMAL_AF)
        command_origin = SMOOTHAF_PERSIST_COMMAND_ORIGIN_HC;
    if (!smoothaf_scan_active && smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
    {
        if (!result || (!fast && smoothaf_vlog_af.algorithm != SMOOTHAF_ALGORITHM_ADAPTIVE_HC))
            smoothaf_persist_log_c34_controller_v1(
                &smoothaf_persist_log, smoothaf_vlog_af.last_lens_end_ms,
                (uint16_t)smoothaf_af_episode_id,
                SMOOTHAF_PERSIST_LOG_C34_PACK(
                    SMOOTHAF_PERSIST_LOG_C34_SCHEMA_VERSION,
                    SMOOTHAF_PERSIST_LOG_C34_KIND_GATE,
                    SMOOTHAF_PERSIST_LOG_C34_LANE_CONTROLLER,
                    result ? 2u : 3u),
                (uint32_t)smoothaf_vlog_af.state,
                (uint32_t)smoothaf_vlog_af.commands,
                result ? 0u : (uint32_t)smoothaf_last_block,
                (uint32_t)smoothaf_last_lens_return,
                (uint32_t)smoothaf_authorization.command_in_flight);
        uint32_t lens_ms = smoothaf_vlog_af.last_lens_end_ms - smoothaf_vlog_af.last_lens_start_ms;
        /* Adaptive HC emits its controller decision with the measured result. */
        if (!fast && smoothaf_vlog_af.algorithm != SMOOTHAF_ALGORITHM_ADAPTIVE_HC)
            smoothaf_persist_log_controller(&smoothaf_persist_log,
                                            smoothaf_vlog_af.last_lens_end_ms,
                                            (uint16_t)smoothaf_af_episode_id,
                                            (uint8_t)smoothaf_vlog_af.state,
                                            (uint8_t)smoothaf_vlog_af.controller_action,
                                            (uint8_t)smoothaf_af_confidence,
                                            smoothaf_vlog_af.best);
        smoothaf_persist_log_command(&smoothaf_persist_log,
                             smoothaf_vlog_af.last_lens_end_ms,
                             (uint16_t)smoothaf_af_episode_id,
                             (uint8_t)smoothaf_vlog_af.commands,
                             (int8_t)direction, (uint8_t)step,
                             lens_ms, smoothaf_test_session
                             ? smoothaf_post_move_settle_ms(smoothaf_post_move_settle)
                             : smoothaf_vlog_af.post_move_settle_ms, 0);
        smoothaf_persist_log_command_origin(&smoothaf_persist_log,
                              smoothaf_vlog_af.last_lens_end_ms,
                              (uint16_t)smoothaf_af_episode_id,
                              (uint8_t)smoothaf_vlog_af.commands,
                              command_origin, (int8_t)direction, (uint8_t)step,
                              (uint8_t)(result ? 1 : 0));
    }
    smoothaf_physical_movement_state = result ? SMOOTHAF_MOVEMENT_COMPLETE
                                               : SMOOTHAF_MOVEMENT_FAILED;
    smoothaf_af_overlay_publish(smoothaf_af_current_block);
    /* lens_focus() returning nonzero means the Canon call was accepted.  It
     * does not confirm that the image score improved; that is measured later. */
    smoothaf_af_last_result_valid = result ? 1 : 0;
    smoothaf_log_event_extended(SMOOTHAF_LOG_CONTROLLER, direction,
                                step, smoothaf_last_focus_pos,
                                result, smoothaf_last_block);
    if (result && smoothaf_af_move_successes != INT32_MAX)
        smoothaf_af_move_successes++;
    smoothaf_last_time = (int)((uint32_t)get_ms_clock() - (uint32_t)start);
    smoothaf_last_focus_pos = lens_info.focus_pos;
    smoothaf_telemetry_update(smoothaf_last_score, smoothaf_last_time, direction,
                              step, smoothaf_status, result ? 0 : 1,
                              result ? 0 : SMOOTHAF_BLOCK_NONE);
    if (!result)
    {
        smoothaf_af_episode_lens_return = result;
        smoothaf_physical_movement_state = SMOOTHAF_MOVEMENT_FAILED;
        smoothaf_af_overlay_publish(smoothaf_af_current_block);
        reason = smoothaf_block_reason();
        if (reason) smoothaf_last_block = reason;
        smoothaf_last_error = 1;
        smoothaf_log_event_extended(SMOOTHAF_LOG_ERROR, smoothaf_last_block,
                                    result, smoothaf_last_lens_return,
                                    smoothaf_af_move_attempts,
                                    smoothaf_af_current_position);
        return 0;
    }
    if (!fast) msleep(SMOOTHAF_COOLDOWN_MS);
    if (!smoothaf_test_session)
        smoothaf_episode_event(SMOOTHAF_EPISODE_EVENT_SETTLE, 0,
                               smoothaf_last_score, smoothaf_vlog_af.best,
                               smoothaf_af_confidence, direction, step,
                               smoothaf_vlog_af.current_position,
                               (uint32_t)start, (uint32_t)get_ms_clock());
    return 1;
}

static int smoothaf_move(int direction)
{
    return smoothaf_move_with_step(direction, smoothaf_vlog_step);
}

/* The monitor owns one episode at a time.  Apply a changed algorithm only at
 * that boundary; a pending menu edit can never rewrite a controller in flight. */
static void smoothaf_vlog_algorithm_apply_at_episode_boundary(void)
{
    int selected = smoothaf_vlog_algorithm_value();
    int selected_adaptive = smoothaf_adaptive_stages &&
                            selected == SMOOTHAF_ALGORITHM_CURRENT_VLOG;
    if (smoothaf_af_episode_summary_pending ||
        smoothaf_authorization.episode_active)
    {
        smoothaf_vlog_algorithm_pending_flag =
            smoothaf_vlog_algorithm_active != selected;
        smoothaf_adaptive_stages_pending_flag =
            smoothaf_adaptive_stages_active != selected_adaptive;
        smoothaf_vlog_algorithm_pending = selected;
        smoothaf_adaptive_stages_pending = selected_adaptive;
        return;
    }
    if (smoothaf_vlog_algorithm_active == selected &&
        smoothaf_adaptive_stages_active == selected_adaptive)
    {
        smoothaf_vlog_algorithm_pending_flag = 0;
        smoothaf_adaptive_stages_pending_flag = 0;
        smoothaf_vlog_algorithm_pending = selected;
        smoothaf_adaptive_stages_pending = selected_adaptive;
        return;
    }
    if (smoothaf_vlog_af.armed || smoothaf_vlog_af.awaiting_result) {
        smoothaf_vlog_algorithm_pending_flag =
            smoothaf_vlog_algorithm_active != selected;
        smoothaf_adaptive_stages_pending_flag =
            smoothaf_adaptive_stages_active != selected_adaptive;
        smoothaf_vlog_algorithm_pending = selected;
        smoothaf_adaptive_stages_pending = selected_adaptive;
        return;
    }
    smoothaf_vlog_algorithm_active = selected;
    smoothaf_adaptive_stages_active = selected_adaptive;
    smoothaf_vlog_algorithm_episode = selected;
    if (smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
        smoothaf_persist_log_c34_controller_v1(
            &smoothaf_persist_log, (uint32_t)get_ms_clock(),
            (uint16_t)smoothaf_af_episode_id,
            SMOOTHAF_PERSIST_LOG_C34_PACK(
                SMOOTHAF_PERSIST_LOG_C34_SCHEMA_VERSION,
                SMOOTHAF_PERSIST_LOG_C34_KIND_CONTROLLER_EDGE,
                SMOOTHAF_PERSIST_LOG_C34_LANE_CONTROLLER, 0u),
            (uint32_t)smoothaf_vlog_algorithm_active,
            (uint32_t)smoothaf_adaptive_stages_active,
            (uint32_t)selected,
            (uint32_t)smoothaf_vlog_algorithm_pending,
            (uint32_t)smoothaf_adaptive_stages_pending);
    smoothaf_vlog_algorithm_pending_flag = 0;
    smoothaf_adaptive_stages_pending_flag = 0;
    smoothaf_vlog_algorithm_pending = selected;
    smoothaf_adaptive_stages_pending = selected_adaptive;
}

static void smoothaf_vlog_algorithm_start_episode(void)
{
    smoothaf_vlog_algorithm_apply_at_episode_boundary();
    smoothaf_vlog_algorithm_episode = smoothaf_vlog_algorithm_active;
    smoothaf_vlog_af_set_algorithm(&smoothaf_vlog_af,
                                   smoothaf_vlog_algorithm_active);
}

static int smoothaf_vlog_controller_next(int *direction, int *step)
{
    /* Shared seam calls smoothaf_vlog_af_auto_needs_move() before the selected
     * controller, preserving the production AUTO ordering. */
    return smoothaf_episode_next_command(
        &smoothaf_vlog_af, smoothaf_vlog_af.auto_probe_enabled
            ? SMOOTHAF_VLOG_DIRECTION_AUTO : SMOOTHAF_VLOG_DIRECTION_A,
        smoothaf_vlog_af.controller_step, smoothaf_vlog_af.controller_step,
        direction, step);
}

static int smoothaf_vlog_controller_on_score(int score)
{
    return smoothaf_episode_on_score(&smoothaf_vlog_af, score);
}

static void smoothaf_vlog_adapter_prepare_score(int score, uint32_t now)
{
    smoothaf_episode_prepare_score(&smoothaf_vlog_af, score, now);
}

static void smoothaf_vlog_controller_rollback_move(int direction, int step)
{
    smoothaf_episode_rollback_move(&smoothaf_vlog_af, direction, step);
}

static void smoothaf_vlog_controller_rollback_recovery(void)
{
    smoothaf_episode_rollback_recovery(&smoothaf_vlog_af);
}

static int smoothaf_search_move(void *ctx, int dir)
{
    (void)ctx;
    return smoothaf_move_with_step(dir, smoothaf_test_step);
}

static int smoothaf_search_measure(void *ctx, int *score)
{
    int mean = 0;
    int sad = 0;
    int laplacian = 0;
    (void)ctx;
    smoothaf_status = SMOOTHAF_STATUS_MEASURING;
    msleep(smoothaf_post_move_settle_ms(smoothaf_post_move_settle));
    if (!smoothaf_measure_test(score, &mean, &sad, &laplacian))
    {
        smoothaf_publish_measurement(-1, mean, sad, laplacian, 0,
                                     SMOOTHAF_MEASURE_ERROR);
        return 0;
    }
    smoothaf_publish_measurement(*score, mean, sad, laplacian, 1,
                                 smoothaf_has_confidence(*score, mean)
                                 ? SMOOTHAF_MEASURE_OK : SMOOTHAF_MEASURE_LOW);
    return 1;
}

static int smoothaf_search_abort(void *ctx)
{
    uint32_t start = *(uint32_t *)ctx;
    int reason;
    if (smoothaf_cancel || smoothaf_task_stop_requested || !smoothaf_enabled)
    {
        smoothaf_last_block = !smoothaf_enabled
                           ? SMOOTHAF_BLOCK_DISABLED
                           : SMOOTHAF_BLOCK_CANCELLED;
        return SMOOTHAF_RESULT_CANCELLED;
    }
    if ((uint32_t)get_ms_clock() - start > SMOOTHAF_TIMEOUT_MS)
        return SMOOTHAF_RESULT_TIMEOUT;
    reason = smoothaf_block_reason();
    if (reason)
    {
        smoothaf_last_block = reason;
        return (reason == SMOOTHAF_BLOCK_CANCELLED ||
                reason == SMOOTHAF_BLOCK_DISABLED)
             ? SMOOTHAF_RESULT_CANCELLED : SMOOTHAF_RESULT_ERROR;
    }
    return 0;
}

static int smoothaf_auto_move(void *ctx, int direction)
{
    (void)ctx;
    return smoothaf_move_with_step(direction, smoothaf_test_step);
}

static int smoothaf_auto_measure(void *ctx, int *score)
{
    (void)ctx;
    if (!smoothaf_search_measure(ctx, score))
        return SMOOTHAF_AUTO_MEASURE_INVALID;
    if (!smoothaf_last_measure_valid)
        return SMOOTHAF_AUTO_MEASURE_INVALID;
    if (!smoothaf_has_confidence(*score, smoothaf_last_mean))
        return SMOOTHAF_AUTO_MEASURE_LOW;
    return SMOOTHAF_AUTO_MEASURE_VALID;
}

static int smoothaf_auto_abort(void *ctx)
{
    return smoothaf_search_abort(ctx);
}

static int smoothaf_status_from_result(enum smoothaf_result result)
{
    switch (result)
    {
        case SMOOTHAF_RESULT_LOCKED: return SMOOTHAF_STATUS_LOCKED;
        case SMOOTHAF_RESULT_LIMIT: return SMOOTHAF_STATUS_SEARCH_LIMIT;
        case SMOOTHAF_RESULT_NO_CONFIDENCE: return SMOOTHAF_STATUS_NO_CONFIDENCE;
        case SMOOTHAF_RESULT_CANCELLED: return SMOOTHAF_STATUS_CANCELLED;
        case SMOOTHAF_RESULT_TIMEOUT: return SMOOTHAF_STATUS_TIMEOUT;
        case SMOOTHAF_RESULT_LENS_ERROR: return SMOOTHAF_STATUS_LENS_ERROR;
        default: return SMOOTHAF_STATUS_ERROR;
    }
}

#define SMOOTHAF_VLOG_AF_ERROR_LOG_BASE 100

static void smoothaf_vlog_af_fail(int result, int block)
{
    if (smoothaf_vlog_af.recovery.phase != SMOOTHAF_RECOVERY_IDLE &&
        smoothaf_vlog_af.recovery.phase != SMOOTHAF_RECOVERY_COMPLETE &&
        smoothaf_vlog_af.recovery.phase != SMOOTHAF_RECOVERY_ABORTED)
    {
        /* Keep the reservation latched until the terminal summary captures the
         * composed budget.  The episode stop/new-episode boundary clears it. */
        smoothaf_recovery_cancel(&smoothaf_vlog_af.recovery);
    }
    int telemetry_result = smoothaf_episode_result_map(result);
    int probing_auto = smoothaf_vlog_af.auto_probe_enabled && !smoothaf_vlog_af.auto_probe_done;
    int automatic = (smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_ACTIVE ||
                     smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS) &&
                    smoothaf_vlog_af.automatic_rearm_armed;
    uint32_t now = (uint32_t)get_ms_clock();
    smoothaf_af_episode_state_before_error = smoothaf_vlog_af.state;
    smoothaf_af_episode_reason = result;
    smoothaf_af_episode_result = result;
    smoothaf_vlog_af.episode_result = result;
    smoothaf_af_terminal_command_budget = (int)
        smoothaf_vlog_af_episode_command_limit(&smoothaf_vlog_af);
    smoothaf_af_terminal_command_budget_valid = 1;
    if (result == SMOOTHAF_VLOG_AF_RESULT_CANCELLED)
        smoothaf_af_episode_cancel_reason = smoothaf_task_stop_requested
            ? SMOOTHAF_PERSIST_LOG_CANCEL_STOP
            : (block == SMOOTHAF_VLOG_AF_BLOCK_DISABLED
               ? SMOOTHAF_PERSIST_LOG_CANCEL_CONFIG
               : SMOOTHAF_PERSIST_LOG_CANCEL_PANIC);
    if (result == SMOOTHAF_VLOG_AF_RESULT_FAILED)
        smoothaf_af_episode_lens_return = 0;
    if (block != SMOOTHAF_VLOG_AF_BLOCK_NONE)
    {
        if (!smoothaf_af_current_block_domain)
            smoothaf_af_episode_technical_block_reason = smoothaf_af_current_block;
        else
        {
            smoothaf_af_episode_block_reason = block;
            smoothaf_af_publish_current_block(block);
        }
    }
    if (automatic)
    {
        if (smoothaf_vlog_af.acquisition_attempt_active)
            smoothaf_vlog_af_note_acquisition_failure(&smoothaf_vlog_af, now);
        if (smoothaf_vlog_af.fast_tracking && result == SMOOTHAF_VLOG_AF_RESULT_SEARCH_LIMIT)
            smoothaf_episode_finish_search(&smoothaf_vlog_af, result, now);
        else
            smoothaf_vlog_af_pause_automatic_with_block(
            &smoothaf_vlog_af, result, block, now);
    }
    else
    {
        smoothaf_vlog_af_stop(&smoothaf_vlog_af);
        smoothaf_vlog_af.state = SMOOTHAF_VLOG_AF_ERROR;
    }
    smoothaf_af_commands_episode = (int)smoothaf_vlog_af.commands;
    /* Persistent Logger: TIMEOUT/CANCELLED/LIMIT hooks (non-blocking producer) */
    if (result == SMOOTHAF_VLOG_AF_RESULT_CANCELLED)
    {
        uint8_t cancel_reason = (smoothaf_task_stop_requested
                                  ? SMOOTHAF_PERSIST_LOG_CANCEL_STOP
                                  : (block == SMOOTHAF_VLOG_AF_BLOCK_DISABLED
                                     ? SMOOTHAF_PERSIST_LOG_CANCEL_CONFIG
                                     : SMOOTHAF_PERSIST_LOG_CANCEL_PANIC));
        smoothaf_episode_cancel_observe_and_publish(now,
                                                     !smoothaf_af_episode_complete,
                                                     cancel_reason);
    }
    if (smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
    {
        if (automatic && smoothaf_vlog_af.safety_paused)
            smoothaf_persist_log_safety_paused(&smoothaf_persist_log, now,
                (uint16_t)smoothaf_af_episode_id, SMOOTHAF_PERSIST_LOG_SAFETY_FAILURES, 0);
        if (result == SMOOTHAF_VLOG_AF_RESULT_TIMEOUT)
        {
            /* Determine phase at timeout */
            uint8_t phase = 0;
            if (probing_auto)
                phase = 1; /* AUTO probe phase */
            else if (smoothaf_af_episode_state_before_error == SMOOTHAF_VLOG_AF_SETTLING)
                phase = 2; /* Settling phase */
            else if (smoothaf_af_episode_state_before_error == SMOOTHAF_VLOG_AF_PROBING)
                phase = 3; /* Algorithm phase */
            else
                phase = 4; /* Other/cooldown */
            smoothaf_persist_log_timeout(&smoothaf_persist_log, now,
                                 (uint16_t)smoothaf_af_episode_id,
                                 phase, now - smoothaf_vlog_af.started_ms,
                                 (uint8_t)smoothaf_vlog_af.commands);
        }
        else if (result == SMOOTHAF_VLOG_AF_RESULT_SEARCH_LIMIT ||
                 (result == SMOOTHAF_VLOG_AF_RESULT_BLOCKED &&
                  (block == SMOOTHAF_VLOG_AF_BLOCK_SESSION_LIMIT ||
                   block == SMOOTHAF_VLOG_AF_BLOCK_EPISODE_LIMIT)))
        {
            uint8_t limit_type = block != SMOOTHAF_VLOG_AF_BLOCK_SESSION_LIMIT
                               ? SMOOTHAF_PERSIST_LOG_LIMIT_EPISODE_CMDS
                               : SMOOTHAF_PERSIST_LOG_LIMIT_SESSION_CMDS;
            smoothaf_persist_log_limit(&smoothaf_persist_log, now,
                               (uint16_t)smoothaf_af_episode_id,
                               limit_type,
                               (uint32_t)smoothaf_vlog_af.commands);
        }
        else if (result == SMOOTHAF_VLOG_AF_RESULT_BLOCKED)
        {
            int32_t detail[6] = {block, smoothaf_last_block,
                smoothaf_af_episode_state_before_error, (int32_t)smoothaf_vlog_af.commands, 0, 0};
            smoothaf_persist_log_record(&smoothaf_persist_log, now,
                SMOOTHAF_PERSIST_LOG_BLOCKED, (uint16_t)smoothaf_af_episode_id, detail);
        }
    }
    smoothaf_episode_summary_publish(
        (smoothaf_episode_result_t)telemetry_result, now);
    smoothaf_log_event_extended(SMOOTHAF_LOG_ERROR,
                                SMOOTHAF_VLOG_AF_ERROR_LOG_BASE + result,
                                smoothaf_vlog_af.state,
                                (int)smoothaf_vlog_af.commands,
                                (int)smoothaf_vlog_af_commands_available(&smoothaf_vlog_af),
                                block);
}

/* Shared with the menu. Record edges only, never one event per idle frame. */
static int smoothaf_tracking_status(void)
{
    if (!smoothaf_vlog_af.continuous_armed || smoothaf_vlog_af.armed ||
        !smoothaf_monitor.enabled) return SMOOTHAF_TRACK_OTHER;
    if (smoothaf_vlog_af.safety_paused) return SMOOTHAF_TRACK_PAUSED;
    if (smoothaf_monitor.quiet_score) return SMOOTHAF_TRACK_QUIET;
    if (smoothaf_vlog_af_acquisition_exhausted(&smoothaf_vlog_af,
            smoothaf_monitor.reference_state, smoothaf_monitor.reference_epoch))
        return SMOOTHAF_TRACK_EXHAUSTED;
    if (smoothaf_monitor.reference_state == SMOOTHAF_MONITOR_REF_VALID &&
        smoothaf_monitor.state == SMOOTHAF_MONITOR_STABLE)
        return SMOOTHAF_TRACK_HOLD;
    return SMOOTHAF_TRACK_OTHER;
}

/* Preset changes are applied by the episode owner, never during a lens call.
 * The Movie experiment is a separate explicit permission and is preserved. */
static void smoothaf_tracking_preset_apply(void)
{
    struct smoothaf_preset p = smoothaf_preset_values(smoothaf_scenario, smoothaf_profile, smoothaf_lighting);
    smoothaf_tracking_preset_pending = 0;
    smoothaf_profile_initialized = 1;
    smoothaf_operation_mode = SMOOTHAF_OPERATION_AUTO;
    smoothaf_adaptive_stages = 1;
    smoothaf_post_move_settle = SMOOTHAF_POST_MOVE_SETTLE_50;
    smoothaf_vlog_direction = SMOOTHAF_VLOG_DIRECTION_AUTO;
    smoothaf_vlog_algorithm = SMOOTHAF_ALGORITHM_CURRENT_VLOG;
    smoothaf_vlog_metric = SMOOTHAF_METRIC_SAD;
    smoothaf_smart_peak = p.peak;
    smoothaf_smart_loss = p.loss;
    smoothaf_smart_far = p.far_mode;
    smoothaf_smart_far_budget = p.far_budget;
    smoothaf_smart_far_flat = p.far_flat;
    smoothaf_extreme_step = p.travel;
    smoothaf_smart_max = smoothaf_medium_step = p.max_step;
    smoothaf_fine_step = 2;
    smoothaf_adaptive_budget = p.budget;
    smoothaf_edge_assist = p.low_light;
    smoothaf_monitor.roi_side = p.low_light ? 2 : 0;
    smoothaf_spike_filter = 1;
    smoothaf_monitor_interval = SMOOTHAF_MONITOR_INTERVAL_50;
    smoothaf_monitor.interval_index = smoothaf_monitor_interval;
    smoothaf_ep_cooldown = SMOOTHAF_EP_COOLDOWN_1000;
    smoothaf_vlog_af.episode_cooldown_ms = smoothaf_ep_cooldown_ms_for(smoothaf_ep_cooldown);
    smoothaf_vlog_af_mode = SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS;
    smoothaf_vlog_algorithm_apply_at_episode_boundary();
    smoothaf_controller_selection_refresh();
    smoothaf_last_block = SMOOTHAF_BLOCK_NONE;
    if (smoothaf_persist_session_active) smoothaf_log_preset();
}

/* Return nonzero while the old movement is settling or its summary remains
 * unpublished. An existing user-approved AF session resumes on a fresh
 * measurement; a passive monitor remains passive. */
static int smoothaf_apply_pending_configuration(void)
{
    int preset = smoothaf_tracking_preset_pending;
    int controller = smoothaf_vlog_algorithm_pending_flag ||
                     smoothaf_adaptive_stages_pending_flag;
    if (!preset && !controller) return 0;
    if (smoothaf_vlog_af.awaiting_result &&
        !smoothaf_vlog_af_result_due(&smoothaf_vlog_af, (uint32_t)get_ms_clock()))
        return 1;
    if (smoothaf_af_episode_summary_pending)
    {
        smoothaf_episode_summary_publish(
            (smoothaf_episode_result_t)smoothaf_episode_result_map(
                smoothaf_vlog_af.episode_result), (uint32_t)get_ms_clock());
        if (smoothaf_af_episode_summary_pending) return 1;
    }
    if (smoothaf_vlog_af.armed || smoothaf_vlog_af.awaiting_result ||
        smoothaf_vlog_af.continuous_armed || smoothaf_vlog_af.automatic_rearm_armed)
    {
        int resume = (smoothaf_enabled ||
                      (!preset && smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_DRY_RUN)) &&
                     (!preset || smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_ACTIVE ||
                      smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS) &&
                     !smoothaf_authorization_expired(&smoothaf_authorization) &&
                     !smoothaf_episode_cancel_requested();
        if (smoothaf_af_episode_id && !smoothaf_af_episode_complete)
            smoothaf_episode_cancel();
        else
            smoothaf_vlog_af_stop(&smoothaf_vlog_af);
        if (resume && (smoothaf_enabled || smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_DRY_RUN) &&
            !smoothaf_cancel && !smoothaf_task_stop_requested)
            smoothaf_start_af_pending = 1;
        if (smoothaf_af_episode_summary_pending) return 1;
    }
    if (preset) smoothaf_tracking_preset_apply();
    else smoothaf_vlog_algorithm_apply_at_episode_boundary();
    smoothaf_monitor_invalidate_reference(&smoothaf_monitor);
    smoothaf_monitor.quiet_score = 0;
    smoothaf_monitor.exhausted_score = 0;
    return 0;
}

static void smoothaf_monitor_task(void)
{
#if SMOOTHAF_OBSERVABILITY_ENABLED
    smoothaf_observability_prepare_monitor_context();
#endif
    uint32_t completed;
    uint32_t start;
    int score = -1;
    int mean = 0;
    int sad = 0;
    int laplacian = 0;
    int valid;
    int result_processed;
    int gate_reason;
    int passive_after_limit;
    int safety_reason;
    int command_direction = 0;
    int command_step = 0;
    int adapter_continue;
    int recovery_direction = 0;
    int recovery_step = 0;
    int recovery_active;
    int auto_probe_measurement;
    int result_due;
    int measure_block;
    int post_move_sample;
    int post_move_settled;
    int post_move_lighting;
    int monitor_accept_done;
    int passive_measurement_result;
    int acquire_continuous;
    struct saf_guard guard={0};
    int cancelled_blur=0, last_match=-1, far_logged=-1, far_preferred=0, far_epoch=-1;
    uint32_t last_match_ms=0;
    smoothaf_scene_active=smoothaf_scene_lost=smoothaf_scene_changed=smoothaf_bg_hold=0;
    smoothaf_scene.target=-1;
    smoothaf_scene.prior_size=0;
    smoothaf_scene.have_previous=smoothaf_scene.streak=smoothaf_scene.product=smoothaf_scene.occupied=0;
    smoothaf_scene.missing=1;
    smoothaf_scene.missing_streak=0;
    smoothaf_scene.uncertain_streak=0;
    int previous_tracking = SMOOTHAF_TRACK_OTHER;
    int origin_peak;
    struct smoothaf_monitor_sample sample;
    while (smoothaf_monitor.enabled && !smoothaf_cancel &&
           !smoothaf_monitor_deinit && !smoothaf_task_stop_requested)
    {
        /* Monitoring is independent from Enable.  A disabled session may
         * continue stationary observations, but an active episode must not
         * issue another physical command because its lens-call gate checks
         * Enable and the episode cancellation seam handles the boundary. */
        smoothaf_logger_apply_pending();
        if (smoothaf_apply_pending_configuration())
        {
            msleep(20);
            continue;
        }
        /* Menu changes are observed at the monitor boundary.  An already-open
         * post-move deadline is immutable; the new settle applies to the next
         * movement/passive validity window without changing the physical
         * cooldown. */
        smoothaf_monitor_interval = smoothaf_monitor_normalize_interval(
            smoothaf_monitor_interval);
        smoothaf_monitor.interval_index = smoothaf_monitor_interval;
        smoothaf_post_move_settle = smoothaf_post_move_settle_normalize(
            smoothaf_post_move_settle);
        smoothaf_vlog_af_set_post_move_settle(
            &smoothaf_vlog_af,
            smoothaf_post_move_settle_ms(smoothaf_post_move_settle));
        /* Observe recording edges for telemetry.  Authorization is checked
         * independently immediately before every physical lens command. */
        smoothaf_movie_recording_transition(
            smoothaf_movie_recording_class(RECORDING_H264, RECORDING_CUSTOM,
                                           RECORDING_RAW),
            (uint32_t)get_ms_clock());
        if (smoothaf_measure_requested && !smoothaf_vlog_af.awaiting_result)
        {
            smoothaf_measure_requested = 0;
            smoothaf_measure_task();
        }
        /* STOP wins over a deadline observed in the same monitor pass;
         * cancellation must not be counted as a controller timeout/failure. */
        if (smoothaf_episode_cancel_requested())
         {
            smoothaf_episode_cancel();
            smoothaf_rec_disarm_pending = 0;
            smoothaf_af_episode_result = smoothaf_vlog_af.episode_result;
         }
        else if (smoothaf_vlog_af_timeout_due(&smoothaf_vlog_af,
                                              (uint32_t)get_ms_clock()))
            smoothaf_vlog_af_fail(SMOOTHAF_VLOG_AF_RESULT_TIMEOUT,
                                  SMOOTHAF_VLOG_AF_BLOCK_NONE);
        if (smoothaf_operation_mode == SMOOTHAF_OPERATION_EPISODE &&
            !smoothaf_vlog_af.armed)
            smoothaf_vlog_af.continuous_armed = 0;
        smoothaf_vlog_af_update_continuous_latch(
            &smoothaf_vlog_af, smoothaf_monitor.state,
            (uint32_t)get_ms_clock());
        recovery_active = smoothaf_vlog_af.recovery.phase != SMOOTHAF_RECOVERY_IDLE &&
                          smoothaf_vlog_af.recovery.phase != SMOOTHAF_RECOVERY_COMPLETE &&
                          smoothaf_vlog_af.recovery.phase != SMOOTHAF_RECOVERY_ABORTED;
        if (!smoothaf_monitor_due((uint32_t)get_ms_clock(),
                                  smoothaf_monitor.metrics.next_due_ms))
        {
            {
                uint32_t now = (uint32_t)get_ms_clock();
                uint32_t remaining = smoothaf_monitor.metrics.next_due_ms - now;
                msleep(remaining > 20u ? 20u : (remaining ? remaining : 1u));
            }
            continue;
        }
        measure_block = smoothaf_measure_block_reason(0);
        if (measure_block)
        {
            smoothaf_last_block = measure_block;
            smoothaf_af_publish_technical_block(measure_block);
            if (smoothaf_vlog_af.armed && smoothaf_vlog_af.awaiting_result)
                smoothaf_vlog_af_fail(SMOOTHAF_VLOG_AF_RESULT_BLOCKED,
                                      SMOOTHAF_VLOG_AF_BLOCK_SAFETY_GATE);
            smoothaf_monitor_record_blocked(&smoothaf_monitor);
            smoothaf_monitor_record_skip(&smoothaf_monitor);
            smoothaf_monitor_schedule_after(&smoothaf_monitor, (uint32_t)get_ms_clock());
            smoothaf_monitor_transition(&smoothaf_monitor, SMOOTHAF_MONITOR_PAUSED);
            smoothaf_monitor_log_transitions();
            msleep(20);
            continue;
        }
        start = (uint32_t)get_ms_clock();
        post_move_sample = smoothaf_vlog_af.awaiting_result;
        valid = smoothaf_measure(&score, &mean, &sad, &laplacian);
        completed = (uint32_t)get_ms_clock();
        sample.score = score;
        sample.mean = mean;
        sample.sad = sad;
        sample.laplacian = laplacian;
        sample.valid = valid;
        sample.confident = valid && smoothaf_has_confidence(score, mean);
        sample.metric = smoothaf_vlog_metric == SMOOTHAF_METRIC_LAPLACIAN
                      ? SMOOTHAF_MONITOR_METRIC_LAPLACIAN : SMOOTHAF_MONITOR_METRIC_SAD;
        sample.duration_ms = completed - start;
        post_move_settled = !post_move_sample ||
            smoothaf_vlog_af_result_due(&smoothaf_vlog_af, completed);
        if (post_move_sample && !post_move_settled)
        {
            /* A pre-settle capture is deliberately discarded as evidence.  It
             * must not look like an ordinary measurement in telemetry, the
             * persistent MEASUREMENT stream, DRY RUN counters, confidence,
             * image timing, or monitor metrics.  Keep one explicit diagnostic
             * record so the discard remains auditable without crediting the
             * sample to the controller. */
            if (smoothaf_monitor.metrics.skipped != UINT32_MAX)
                smoothaf_monitor.metrics.skipped++;
            smoothaf_monitor_schedule_after(&smoothaf_monitor, completed);
            if (smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
                smoothaf_persist_log_environmental(
                    &smoothaf_persist_log, completed,
                    (uint16_t)smoothaf_af_episode_id,
                    SMOOTHAF_PERSIST_LOG_ENV_PRE_SETTLE_DISCARD,
                    sample.valid ? sample.score : -1,
                    (int32_t)sample.duration_ms);
            smoothaf_log_event_extended(SMOOTHAF_LOG_RECORDING, 6,
                                        sample.valid ? sample.score : -1,
                                        (int)sample.duration_ms, sample.mean,
                                        SMOOTHAF_BLOCK_SETTLING);
            smoothaf_telemetry_update(-1, (int)sample.duration_ms, 0,
                                      smoothaf_vlog_af.command_step,
                                      smoothaf_monitor.state, 0,
                                      SMOOTHAF_BLOCK_SETTLING);
            continue;
        }
        if (valid && smoothaf_scene_changed) {
            int comparable=smoothaf_scene_changed==2 &&
                smoothaf_monitor.reference_state==SMOOTHAF_MONITOR_REF_VALID &&
                !smoothaf_monitor_lighting_changed(&smoothaf_monitor,mean) &&
                (int64_t)score*100 >= (int64_t)smoothaf_monitor.reference*(100-smoothaf_monitor.loss_pct) &&
                (int64_t)score*100 <= (int64_t)smoothaf_monitor.reference*(100+smoothaf_monitor.loss_pct);
            smoothaf_scene_changed=0;
            if (!comparable) smoothaf_monitor_invalidate_reference(&smoothaf_monitor);
            smoothaf_monitor.quiet_score=0;
            guard=(struct saf_guard){0};
            far_preferred=0;
            smoothaf_vlog_af.neutral_limit_streak=0;
        }
        if (valid && smoothaf_scene_active) {
            int missing=smoothaf_scene.missing || smoothaf_scene.matched<0 || smoothaf_scene.uncertain_streak>=3;
            if (missing!=smoothaf_scene_lost || last_match<0 ||
                (completed-last_match_ms>=1000 && smoothaf_abs(last_match-smoothaf_scene.similarity)>=10)) {
                last_match=smoothaf_scene.similarity;
                last_match_ms=completed;
                smoothaf_decision(SMOOTHAF_PERSIST_LOG_BACKGROUND_MATCH,smoothaf_scene.similarity,
                    smoothaf_scene.matched,smoothaf_scene.target,missing,smoothaf_scene.product,lens_info.focus_pos);
            }
            if (missing!=smoothaf_scene_lost)
                smoothaf_decision(missing?SMOOTHAF_PERSIST_LOG_TARGET_LOST:SMOOTHAF_PERSIST_LOG_TARGET_RETURN,
                    score,smoothaf_monitor.reference,smoothaf_scene.target,smoothaf_scene.similarity,mean,0);
            smoothaf_scene_lost=missing;
            smoothaf_bg_hold=missing;
            if (missing) {
                if (smoothaf_vlog_af.armed) {
                    smoothaf_vlog_af.recovery.phase=SMOOTHAF_RECOVERY_IDLE;
                    smoothaf_episode_finish_search(&smoothaf_vlog_af,SMOOTHAF_VLOG_AF_RESULT_UNCERTAIN,completed);
                    smoothaf_vlog_af.neutral_limit_streak=0;
                    smoothaf_episode_summary_publish(SMOOTHAF_EPISODE_RESULT_UNCERTAIN,completed);
                }
                if (smoothaf_af_episode_summary_pending)
                    smoothaf_episode_summary_publish(SMOOTHAF_EPISODE_RESULT_UNCERTAIN,completed);
                guard.waiting=0;
                smoothaf_monitor_schedule_after(&smoothaf_monitor,completed);
                continue;
            }
        } else if (!smoothaf_scene_active) smoothaf_bg_hold=smoothaf_scene_lost=0;
        smoothaf_monitor_record_start(&smoothaf_monitor, start);
        if (smoothaf_monitor.metrics.attempts != UINT32_MAX)
            smoothaf_monitor.metrics.attempts++;
        /* Instrumentation: capture sample time and accumulate settle/wait durations */
        smoothaf_vlog_af.last_sample_ms = completed;

        /* Persistent Logger: MEASUREMENT hook (non-blocking producer) */
        if (smoothaf_persist_logger_is_enabled(&smoothaf_persist_log) && smoothaf_vlog_af.armed)
        {
            smoothaf_persist_log_measurement(&smoothaf_persist_log, completed,
                                     (uint16_t)smoothaf_af_episode_id,
                                     score, mean, sad, laplacian,
                                     (uint8_t)(valid ? 1 : 0),
                                     (uint8_t)(sample.confident ? 1 : 0));
        }
        if (smoothaf_vlog_af.awaiting_result && sample.valid && recovery_active && smoothaf_vlog_af.recovery.mode==SMOOTHAF_FAR_CINEMATIC && (smoothaf_vlog_af.recovery.commands==1 || smoothaf_vlog_af.recovery.commands%4==0))
            smoothaf_decision(SMOOTHAF_PERSIST_LOG_SAMPLE_TIMING,sample.score,
                (int)sample.duration_ms,(int)(completed-smoothaf_vlog_af.last_lens_end_ms),
                (int)smoothaf_vlog_af.last_lens_duration_ms,smoothaf_vlog_af.command_step,
                smoothaf_vlog_af.recovery.phase);
        int suspect_lighting = sample.valid &&
            smoothaf_monitor_lighting_changed(&smoothaf_monitor, sample.mean);
        /* Repeated gains during the same-direction cinematic recovery
         * are already supported by the previous settled sample. Keep
         * first-gain, reversal, flat and exposure retries. */
        int smooth_gain=recovery_active && smoothaf_vlog_af.recovery.mode==SMOOTHAF_FAR_CINEMATIC &&
            smoothaf_vlog_af.recovery.phase==SMOOTHAF_RECOVERY_COARSE &&
            smoothaf_vlog_af.recovery.commands>1 && smoothaf_vlog_af.recovery.last_score_valid &&
            smoothaf_vlog_af.recovery.last_score==smoothaf_vlog_af.recovery.best_score &&
            smoothaf_vlog_af.recovery.best_position==smoothaf_vlog_af.recovery.position-2*smoothaf_vlog_af.recovery.direction &&
            sample.score>smoothaf_vlog_af.recovery.last_score;
        int spike = !smooth_gain && smoothaf_spike_filter && sample.valid && sample.confident && !suspect_lighting &&
            smoothaf_retry_spike(&smoothaf_vlog_af, sample.score, completed);
        if (spike || (sample.valid && (suspect_lighting
            ? smoothaf_retry_lighting_sample(&smoothaf_vlog_af, completed)
            : sample.confident && smoothaf_retry_flat_sample(
                &smoothaf_vlog_af, sample.score, completed))))
        {
            if (smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
            {
                int32_t detail[6] = {sample.score,
                    (int32_t)(completed - smoothaf_vlog_af.last_lens_end_ms),
                    spike ? 2 : suspect_lighting, sample.mean, 0, 0};
                smoothaf_persist_log_record(&smoothaf_persist_log, completed,
                    SMOOTHAF_PERSIST_LOG_SAMPLE_RETRY, (uint16_t)smoothaf_af_episode_id, detail);
            }
            smoothaf_monitor_record_duration(&smoothaf_monitor, sample.duration_ms);
            smoothaf_monitor.metrics.next_due_ms = smoothaf_vlog_af.settle_until_ms;
            continue;
        }
        if (smoothaf_vlog_af.awaiting_result && !smoothaf_vlog_af.controller_measure_only &&
            !smoothaf_vlog_af.adaptive_passive_measurement &&
            !smoothaf_vlog_af.classic_hold_passive_measurement &&
            smoothaf_vlog_af.mode != SMOOTHAF_VLOG_AF_DRY_RUN)
        {
            uint32_t settle = completed - smoothaf_vlog_af.last_settle_start_ms;
            uint32_t wait = completed - smoothaf_vlog_af.last_lens_end_ms;
            smoothaf_vlog_af.last_feedback_ms = wait;
            if (smoothaf_vlog_af.total_settle_ms <= UINT32_MAX - settle)
                smoothaf_vlog_af.total_settle_ms += settle;
            if (smoothaf_vlog_af.total_sample_wait_ms <= UINT32_MAX - wait)
                smoothaf_vlog_af.total_sample_wait_ms += wait;
        }
        if (smoothaf_movie_recording.active &&
            smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_DRY_RUN)
        {
            if (smoothaf_movie_recording.samples != UINT32_MAX)
                smoothaf_movie_recording.samples++;
            if (sample.valid && sample.confident)
            {
                if (smoothaf_movie_recording.valid != UINT32_MAX)
                    smoothaf_movie_recording.valid++;
            }
            else if (smoothaf_movie_recording.invalid != UINT32_MAX)
                smoothaf_movie_recording.invalid++;
            smoothaf_log_event_extended(SMOOTHAF_LOG_RECORDING,
                                        sample.valid ? 2 : 3,
                                        sample.score, (int)sample.duration_ms,
                                        sample.confident, smoothaf_monitor.state);
        }
        if (sample.duration_ms > smoothaf_monitor_interval_ms(smoothaf_monitor.interval_index) &&
            smoothaf_monitor.metrics.overruns != UINT32_MAX) smoothaf_monitor.metrics.overruns++;
        post_move_lighting = 0;
        monitor_accept_done = 0;
        if (!post_move_sample)
        {
            /* A provisional acquisition series is bounded per epoch.  Once
             * exhausted, a fresh valid/stable observation opens a new epoch;
             * this is the only re-arm path and it performs no movement.  The
             * session acquisition cap remains enforced by the AF gate. */
            if (smoothaf_vlog_af.algorithm != SMOOTHAF_ALGORITHM_ADAPTIVE_HC &&
                smoothaf_vlog_af_should_recalibrate_provisional(
                    &smoothaf_vlog_af, smoothaf_monitor.state,
                    smoothaf_monitor.reference_state,
                    smoothaf_monitor.reference_epoch, sample.valid,
                    sample.confident))
            {
                smoothaf_monitor_invalidate_reference(&smoothaf_monitor);
                smoothaf_vlog_af_rearm_after_valid_observation(
                    &smoothaf_vlog_af);
            }
            smoothaf_monitor_accept(&smoothaf_monitor, &sample, completed);
        }
        else if (!post_move_settled)
        {
            /* A monitor tick can occur before the configured post-move window.
             * It is telemetry only: never feed it to the controller, reference,
             * confirmation, HOLD, REACQUIRE, or reversal logic. */
            if (smoothaf_monitor.metrics.skipped != UINT32_MAX)
                smoothaf_monitor.metrics.skipped++;
            smoothaf_monitor_schedule_after(&smoothaf_monitor, completed);
        }
        else
        {
            /* Observe the exposure independently of the STM command result.
             * The sample is incorporated into the environmental reference only
             * after the controller has classified its own result. */
            int mean_delta = smoothaf_abs(sample.mean - smoothaf_monitor.reference_mean);
            int subject_albedo_ok = smoothaf_vlog_af.armed && sample.confident &&
                mean_delta < SMOOTHAF_MONITOR_LIGHT_DELTA * 2 &&
                (smoothaf_vlog_af.auto_probe_done
                 ? sample.score > smoothaf_vlog_af.best + smoothaf_deadband(smoothaf_vlog_af.best)
                 : sample.score >= SMOOTHAF_MIN_SCORE * 4);
            if (subject_albedo_ok && smoothaf_monitor.have_reference)
                smoothaf_monitor.reference_mean = sample.mean;
            if (subject_albedo_ok && !smoothaf_vlog_af.auto_probe_done) {
                smoothaf_vlog_af.auto_probe_min_mean = sample.mean;
                smoothaf_vlog_af.auto_probe_max_mean = sample.mean;
                smoothaf_vlog_af.auto_probe_lighting_valid = 1;
            }
            post_move_lighting = sample.valid && !subject_albedo_ok &&
                smoothaf_monitor_lighting_changed(&smoothaf_monitor, sample.mean);
            smoothaf_monitor_schedule_after(&smoothaf_monitor, completed);
        }
        smoothaf_af_confidence = sample.confident;
        if (smoothaf_vlog_af.awaiting_result && smoothaf_vlog_af.started_ms)
        {
            if (smoothaf_vlog_af.image_ms <= UINT32_MAX - sample.duration_ms)
                smoothaf_vlog_af.image_ms += sample.duration_ms;
        }
        smoothaf_telemetry_update(valid ? score : -1, (int)sample.duration_ms, 0,
                                  smoothaf_vlog_af.command_step,
                                  smoothaf_monitor.state, valid ? 0 : 1,
                                  valid ? 0 : SMOOTHAF_BLOCK_FRAME);
        result_processed = 0;
        origin_peak = 0;
        passive_measurement_result =
            (smoothaf_vlog_af.adaptive_passive_measurement ||
             smoothaf_vlog_af.classic_hold_passive_measurement) &&
            post_move_settled;
        if (passive_measurement_result)
        {
            /* This is only the post-settle capture boundary.  Defer the
             * lifecycle decision until smoothaf_monitor_accept() below has
             * classified the same sample; otherwise a stale STABLE state could
             * promote a candidate before lighting/texture changes are applied. */
            smoothaf_vlog_af.adaptive_passive_measurement = 0;
            smoothaf_vlog_af.classic_hold_passive_measurement = 0;
            smoothaf_vlog_af.awaiting_result = 0;
            smoothaf_vlog_af.last_result_ms = completed;
            smoothaf_vlog_af.state = SMOOTHAF_VLOG_AF_PROBING;
            result_processed = 1;
        }
        if (result_processed)
            smoothaf_monitor_schedule_after(&smoothaf_monitor, completed);
        /* Confirmed HOLD is a passive monitor lifecycle, not an AF result
         * transaction. Reuse ordinary samples for hysteretic loss detection
         * without setting awaiting_result or consuming a movement budget. */
        if (smoothaf_vlog_af.armed && !post_move_sample && !passive_measurement_result &&
            (smoothaf_vlog_af_adaptive_stages_active(&smoothaf_vlog_af) ||
             smoothaf_vlog_af_classic_hold_active(&smoothaf_vlog_af)) &&
            ((smoothaf_vlog_af_adaptive_stages_active(&smoothaf_vlog_af) &&
              smoothaf_vlog_af.adaptive_lifecycle == SMOOTHAF_ADAPTIVE_CONVERGED) ||
             (smoothaf_vlog_af_classic_hold_active(&smoothaf_vlog_af) &&
              smoothaf_vlog_af.classic_hold_lifecycle == SMOOTHAF_CLASSIC_HOLD_CONVERGED)))
        {
            int was_classic = smoothaf_vlog_af_classic_hold_active(&smoothaf_vlog_af);
            int held = was_classic
                ? smoothaf_vlog_af_classic_hold_observe(
                    &smoothaf_vlog_af, sample.score,
                    sample.valid && sample.confident,
                    sample.valid && sample.confident &&
                        smoothaf_monitor.state == SMOOTHAF_MONITOR_STABLE,
                    sample.valid && sample.confident &&
                        smoothaf_monitor.state == SMOOTHAF_MONITOR_STABLE)
                : smoothaf_vlog_af_adaptive_observe(
                    &smoothaf_vlog_af, sample.score, sample.valid && sample.confident,
                    sample.valid && sample.confident &&
                        smoothaf_monitor.state == SMOOTHAF_MONITOR_STABLE,
                    sample.valid && sample.confident &&
                        smoothaf_monitor.state == SMOOTHAF_MONITOR_STABLE);
            if (!held)
            {
                smoothaf_vlog_af.episode_result = SMOOTHAF_VLOG_AF_RESULT_WORSE;
                smoothaf_af_episode_result = SMOOTHAF_VLOG_AF_RESULT_WORSE;
                smoothaf_af_episode_reason = was_classic
                    ? SMOOTHAF_VLOG_AF_RESULT_WORSE
                    : smoothaf_vlog_af.adaptive_reacquire_reason;
                smoothaf_vlog_af.state = SMOOTHAF_VLOG_AF_PROBING;
            }
        }
        result_due = smoothaf_vlog_af_result_due(&smoothaf_vlog_af, completed);
        auto_probe_measurement = smoothaf_vlog_af.armed &&
                                 !smoothaf_vlog_af.auto_probe_done &&
                                 smoothaf_vlog_direction_auto_selected() &&
                                 result_due;
        if (smoothaf_vlog_af.armed && result_due)
        {
            if (smoothaf_vlog_af_timeout_due(&smoothaf_vlog_af, completed))
            {
                if (smoothaf_episode_cancel_requested())
                    smoothaf_episode_cancel();
                else
                {
                    smoothaf_vlog_af_fail(SMOOTHAF_VLOG_AF_RESULT_TIMEOUT,
                                          SMOOTHAF_VLOG_AF_BLOCK_NONE);
                    smoothaf_physical_movement_state = SMOOTHAF_MOVEMENT_FAILED;
                    smoothaf_af_overlay_publish(smoothaf_af_current_block);
                }
            }
            else if (post_move_lighting)
            {
                if (smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
                    smoothaf_persist_log_environmental(&smoothaf_persist_log, completed,
                                                       (uint16_t)smoothaf_af_episode_id,
                                                       1, sample.mean,
                                                       sample.mean - smoothaf_monitor.reference_mean);
                /* The exposure changed between the command and its result.
                 * Do not credit or blame the STM command, and do not add an AF
                 * failure to the safety streak. */
                smoothaf_vlog_af.post_move_score = sample.score;
                smoothaf_vlog_af.score_delta =
                    sample.score - smoothaf_vlog_af.previous_score;
                smoothaf_vlog_af.last_result_ms = completed;
                smoothaf_vlog_af.uncertain = 1;
                smoothaf_af_post_move_valid = 0;
                smoothaf_af_episode_reason = SMOOTHAF_VLOG_AF_RESULT_UNCERTAIN;
                smoothaf_af_episode_result = SMOOTHAF_VLOG_AF_RESULT_UNCERTAIN;
                smoothaf_af_episode_block_reason = SMOOTHAF_VLOG_AF_BLOCK_NONE;
                smoothaf_af_current_block = SMOOTHAF_VLOG_AF_BLOCK_NONE;
                smoothaf_af_current_block_domain = 1;
                smoothaf_af_post_move_score = smoothaf_vlog_af.post_move_score;
                smoothaf_af_best_score = smoothaf_vlog_af.best;
                smoothaf_af_score_delta = smoothaf_vlog_af.score_delta;
                smoothaf_af_best_position = smoothaf_vlog_af.best_position;
                smoothaf_af_current_position = smoothaf_vlog_af.current_position;
                smoothaf_af_last_direction = smoothaf_vlog_af.last_direction;
                smoothaf_af_decision_relation = 0;
                smoothaf_vlog_af_abort_environmental(&smoothaf_vlog_af, completed);
                smoothaf_physical_movement_state = SMOOTHAF_MOVEMENT_COMPLETE;
                smoothaf_af_overlay_publish(smoothaf_af_current_block);
                smoothaf_episode_event(SMOOTHAF_EPISODE_EVENT_POST_MOVE,
                    SMOOTHAF_EPISODE_RESULT_UNCERTAIN, sample.score,
                    smoothaf_vlog_af.best, sample.confident,
                    smoothaf_vlog_af.last_direction, smoothaf_vlog_af.command_step,
                    smoothaf_vlog_af.current_position,
                    smoothaf_vlog_af.last_command_ms, completed);
                smoothaf_episode_summary_publish(
                    (smoothaf_episode_result_t)smoothaf_episode_result_map(
                         SMOOTHAF_VLOG_AF_RESULT_UNCERTAIN),
                    completed);
                result_processed = 1;
            }
            else if (!sample.valid || !sample.confident || smoothaf_monitor.state == SMOOTHAF_MONITOR_UNCERTAIN)
            {
                smoothaf_vlog_af.uncertain = 1;
                smoothaf_af_post_move_valid = 0;
                smoothaf_vlog_af_fail(SMOOTHAF_VLOG_AF_RESULT_UNCERTAIN,
                                      SMOOTHAF_VLOG_AF_BLOCK_NONE);
                smoothaf_physical_movement_state = SMOOTHAF_MOVEMENT_FAILED;
                smoothaf_af_overlay_publish(smoothaf_af_current_block);
            }
            else
            {
                smoothaf_af_confidence = sample.confident;
                if (auto_probe_measurement)
                {
                    if (smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
                        smoothaf_persist_log_auto_probe(&smoothaf_persist_log, completed,
                                                        (uint16_t)smoothaf_af_episode_id,
                                                        (uint8_t)smoothaf_vlog_af.auto_probe_phase,
                                                        (int8_t)smoothaf_vlog_af.direction,
                                                        sample.score,
                                                        sample.score - smoothaf_vlog_af.previous_score,
                                                        (uint8_t)sample.confident);
                    smoothaf_vlog_adapter_prepare_score(sample.score, completed);
                    smoothaf_vlog_af_auto_observe_mean(&smoothaf_vlog_af, sample.mean);
                    adapter_continue = smoothaf_episode_on_auto_score(
                        &smoothaf_vlog_af, sample.score);
                    if (smoothaf_persist_logger_is_enabled(&smoothaf_persist_log) &&
                        smoothaf_vlog_af.auto_probe_done)
                    {
                        uint8_t probe_reason = smoothaf_vlog_af.auto_probe_result ==
                            SMOOTHAF_AUTO_FIRST_IMPROVED
                          ? SMOOTHAF_PERSIST_AUTO_REASON_FIRST_IMPROVED
                          : smoothaf_vlog_af.auto_probe_result ==
                            SMOOTHAF_AUTO_OPPOSITE_IMPROVED
                          ? SMOOTHAF_PERSIST_AUTO_REASON_OPPOSITE_IMPROVED
                          : (!smoothaf_vlog_af.auto_probe_lighting_valid
                             ? SMOOTHAF_PERSIST_AUTO_REASON_LIGHTING
                             : (smoothaf_vlog_af.auto_probe_first_delta <=
                                    smoothaf_auto_deadband(smoothaf_vlog_af.initial_score) &&
                                smoothaf_vlog_af.auto_probe_opposite_delta <=
                                    smoothaf_auto_deadband(smoothaf_vlog_af.initial_score)
                               ? SMOOTHAF_PERSIST_AUTO_REASON_DEADBAND
                               : SMOOTHAF_PERSIST_AUTO_REASON_UNCERTAIN));
                        smoothaf_persist_log_auto_probe_decision(
                            &smoothaf_persist_log, completed,
                            (uint16_t)smoothaf_af_episode_id,
                            smoothaf_vlog_af.initial_score, sample.score,
                            sample.score - smoothaf_vlog_af.initial_score,
                            smoothaf_vlog_af.best_position,
                            (int8_t)smoothaf_vlog_af.auto_probe_selected_direction,
                            probe_reason);
                    }
                    origin_peak = smoothaf_episode_origin_peak(&smoothaf_vlog_af);
                    if (origin_peak)
                        smoothaf_episode_finish_search(&smoothaf_vlog_af,
                            SMOOTHAF_VLOG_AF_RESULT_CONVERGED, completed);
                    else if (smoothaf_vlog_af.fast_tracking && smoothaf_vlog_af.adaptive_enabled &&
                             smoothaf_vlog_af.auto_probe_done && smoothaf_vlog_af.auto_probe_lighting_valid &&
                             smoothaf_vlog_af.auto_probe_result == SMOOTHAF_AUTO_UNCERTAIN &&
                             smoothaf_vlog_af.current_position == 0 &&
                             smoothaf_abs(sample.score - smoothaf_vlog_af.baseline) <=
                                 smoothaf_auto_deadband(smoothaf_vlog_af.baseline))
                        /* No evidence on either side. Stay at the measured origin
                         * instead of drifting another step on every retry. */
                        smoothaf_episode_finish_search(&smoothaf_vlog_af,
                            SMOOTHAF_VLOG_AF_RESULT_SEARCH_LIMIT, completed);
                    else
                        smoothaf_vlog_af.state = SMOOTHAF_VLOG_AF_PROBING;
                }
                else if (smoothaf_vlog_af.algorithm == SMOOTHAF_ALGORITHM_CURRENT_VLOG &&
                         !recovery_active && !smoothaf_vlog_af.controller_measure_only)
                {
                    smoothaf_vlog_af_record_result(&smoothaf_vlog_af, sample.score, completed);
                    /* A failed reversal is also a failed search. Otherwise repeated
                     * WORSE results never escalate beyond a two-unit probe. */
                    if (!smoothaf_vlog_af.armed && smoothaf_vlog_af.fast_tracking &&
                        smoothaf_vlog_af.adaptive_enabled &&
                        (smoothaf_vlog_af.episode_result == SMOOTHAF_VLOG_AF_RESULT_WORSE ||
                         smoothaf_vlog_af.episode_result == SMOOTHAF_VLOG_AF_RESULT_SEARCH_LIMIT) &&
                        !smoothaf_vlog_af.neutral_limit_streak)
                        smoothaf_vlog_af_note_neutral_limit(&smoothaf_vlog_af);
                    if (smoothaf_vlog_af.adaptive_enabled)
                        smoothaf_episode_record_adaptive_result(
                            &smoothaf_vlog_af, sample.score);
                }
                else
                    smoothaf_vlog_adapter_prepare_score(sample.score, completed);
                if (recovery_active)
                {
                    adapter_continue = smoothaf_recovery_on_score(
                        &smoothaf_vlog_af.recovery, sample.score);
                    smoothaf_decision(SMOOTHAF_PERSIST_LOG_FAR_PROGRESS,
                        smoothaf_vlog_af.recovery.phase, smoothaf_vlog_af.recovery.commands,
                        sample.score, smoothaf_vlog_af.recovery.best_score,
                        smoothaf_vlog_af.recovery.position, smoothaf_vlog_af.recovery.result);
                    if (!adapter_continue && smoothaf_vlog_af.recovery.result==SMOOTHAF_RECOVERY_BEST_RECOVERED &&
                        smoothaf_vlog_af.recovery.best_position) {
                        far_preferred=smoothaf_vlog_af.recovery.best_position<0 ? -1 : 1;
                        far_epoch=smoothaf_monitor.reference_epoch;
                    }
                    smoothaf_vlog_af.post_move_score = sample.score;
                    smoothaf_vlog_af.last_result_ms = completed;
                    smoothaf_vlog_af.best = smoothaf_vlog_af.recovery.best_score;
                    smoothaf_vlog_af.best_position =
                        smoothaf_vlog_af.recovery_origin_position +
                        smoothaf_vlog_af.recovery.best_position;
                    smoothaf_vlog_af.current_position =
                        smoothaf_vlog_af.recovery_origin_position +
                        smoothaf_vlog_af.recovery.position;
                    if (!adapter_continue &&
                        (smoothaf_vlog_af.recovery.phase == SMOOTHAF_RECOVERY_COMPLETE ||
                         smoothaf_vlog_af.recovery.phase == SMOOTHAF_RECOVERY_ABORTED))
                    {
                        recovery_active = 0;
                        /* Keep the recovery allowance latched for the rest of
                         * this episode so its commands remain part of the
                         * composed 16 + 4 + recovery ceiling.  New episodes and
                         * terminal stop paths clear the reservation. */
                        smoothaf_vlog_af.episode_result =
                                    smoothaf_vlog_af.recovery.result ==
                            SMOOTHAF_RECOVERY_BEST_RECOVERED
                          ? SMOOTHAF_VLOG_AF_RESULT_BEST_RECOVERED
                          : smoothaf_vlog_af.recovery.result ==
                            SMOOTHAF_RECOVERY_CANCELLED
                          ? SMOOTHAF_VLOG_AF_RESULT_CANCELLED
                          : smoothaf_vlog_af.recovery.result ==
                            SMOOTHAF_RECOVERY_LIMIT
                          ? SMOOTHAF_VLOG_AF_RESULT_SEARCH_LIMIT
                          : SMOOTHAF_VLOG_AF_RESULT_BEST_NOT_RECOVERED;
                        if (smoothaf_vlog_af.recovery.result ==
                            SMOOTHAF_RECOVERY_BEST_RECOVERED)
                            smoothaf_vlog_af_note_confirmed_success(
                                &smoothaf_vlog_af);
                        else
                            smoothaf_vlog_af_note_neutral_limit(
                                &smoothaf_vlog_af);
                        if ((smoothaf_vlog_af.mode == SMOOTHAF_VLOG_AF_ACTIVE ||
                            smoothaf_vlog_af.mode == SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS) &&
                            smoothaf_vlog_af.automatic_rearm_armed)
                            smoothaf_vlog_af_complete_automatic_episode(
                                &smoothaf_vlog_af, completed);
                        else
                        {
                            smoothaf_vlog_af.armed = 0;
                            smoothaf_vlog_af.state = SMOOTHAF_VLOG_AF_COMPLETE;
                        }
                    }
                }
                else if (!auto_probe_measurement &&
                         smoothaf_vlog_af.algorithm != SMOOTHAF_ALGORITHM_CURRENT_VLOG)
                {
                    /* Post-move and stationary confirmation samples go through
                     * the same transition. Finalize a terminal action once. */
                    adapter_continue = smoothaf_vlog_controller_on_score(sample.score);
                    if (smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
                        smoothaf_persist_log_controller(&smoothaf_persist_log, completed,
                                                        (uint16_t)smoothaf_af_episode_id,
                                                        (uint8_t)smoothaf_vlog_af.state,
                                                        (uint8_t)smoothaf_vlog_af.controller_action,
                                                        (uint8_t)sample.confident,
                                                        smoothaf_vlog_af.best);
                    if (adapter_continue == 2)
                    {
                        smoothaf_vlog_af.awaiting_result = 1;
                        smoothaf_vlog_af.settle_until_ms = completed + smoothaf_result_delay_ms(&smoothaf_vlog_af);
                        smoothaf_vlog_af.state = SMOOTHAF_VLOG_AF_SETTLING;
                    }
                    else if (!adapter_continue)
                    {
                        int controller_result = smoothaf_vlog_af_controller_result(
                            smoothaf_vlog_af.controller_action, sample.confident, 1);
                        int controller_locked = controller_result ==
                            SMOOTHAF_VLOG_AF_RESULT_CONVERGED;
                        smoothaf_vlog_af.episode_result = controller_result;
                        if (controller_locked)
                        {
                            smoothaf_vlog_af_note_confirmed_success(&smoothaf_vlog_af);
                            if ((smoothaf_vlog_af.mode == SMOOTHAF_VLOG_AF_ACTIVE ||
                                smoothaf_vlog_af.mode == SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS) &&
                                smoothaf_vlog_af.automatic_rearm_armed)
                                smoothaf_vlog_af_complete_automatic_episode(
                                    &smoothaf_vlog_af, completed);
                            else
                            {
                                smoothaf_vlog_af.armed = 0;
                                smoothaf_vlog_af.state = SMOOTHAF_VLOG_AF_COMPLETE;
                            }
                        }
                        else
                        {
                            smoothaf_vlog_af_note_neutral_limit(&smoothaf_vlog_af);
                            if ((smoothaf_vlog_af.mode == SMOOTHAF_VLOG_AF_ACTIVE ||
                                smoothaf_vlog_af.mode == SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS) &&
                                smoothaf_vlog_af.automatic_rearm_armed)
                                smoothaf_vlog_af_complete_automatic_episode(
                                    &smoothaf_vlog_af, completed);
                            else
                            {
                                smoothaf_vlog_af.armed = 0;
                                smoothaf_vlog_af.state = SMOOTHAF_VLOG_AF_COMPLETE;
                            }
                        }
                    }
                }
                if (smoothaf_vlog_af.episode_result == SMOOTHAF_VLOG_AF_RESULT_WORSE &&
                    smoothaf_vlog_af.direction != smoothaf_vlog_af.last_direction)
                    smoothaf_episode_event(SMOOTHAF_EPISODE_EVENT_REVERSAL,
                                           SMOOTHAF_EPISODE_RESULT_WORSE,
                                           sample.score, smoothaf_vlog_af.best,
                                           sample.confident, smoothaf_vlog_af.direction,
                                           smoothaf_vlog_af.command_step, smoothaf_vlog_af.current_position,
                                           smoothaf_vlog_af.last_command_ms, completed);
                {
                    uint32_t movement = smoothaf_vlog_af.last_result_ms >=
                                        smoothaf_vlog_af.last_command_ms
                                      ? smoothaf_vlog_af.last_result_ms -
                                        smoothaf_vlog_af.last_command_ms : 0;
                    smoothaf_vlog_af.movement_ms = movement;
                    if (smoothaf_vlog_af.stabilization_ms <=
                        UINT32_MAX - movement)
                        smoothaf_vlog_af.stabilization_ms += movement;
                    else
                        smoothaf_vlog_af.stabilization_ms = UINT32_MAX;
                }
                smoothaf_af_decision_relation = smoothaf_vlog_af.score_delta > 0 ? 1 :
                                               smoothaf_vlog_af.score_delta < 0 ? -1 : 0;
                smoothaf_episode_event(SMOOTHAF_EPISODE_EVENT_POST_MOVE,
                                       (smoothaf_episode_result_t)smoothaf_episode_result_map(
            smoothaf_vlog_af.episode_result),
                                       sample.score, smoothaf_vlog_af.best,
                                       sample.confident,
                                       smoothaf_vlog_af.last_direction,
                                       smoothaf_vlog_af.command_step,
                                       smoothaf_vlog_af.current_position,
                                       smoothaf_vlog_af.last_command_ms,
                                       completed);
                smoothaf_physical_movement_state = SMOOTHAF_MOVEMENT_COMPLETE;
                smoothaf_af_overlay_publish(smoothaf_af_current_block);
                smoothaf_af_post_move_valid = 1;
                smoothaf_af_episode_reason = smoothaf_vlog_af.episode_result;
                smoothaf_af_episode_result = smoothaf_vlog_af.episode_result;
                smoothaf_af_post_move_score = smoothaf_vlog_af.post_move_score;
                smoothaf_af_best_score = smoothaf_vlog_af.best;
                smoothaf_af_score_delta = smoothaf_vlog_af.score_delta;
                smoothaf_af_best_position = smoothaf_vlog_af.best_position;
                smoothaf_af_current_position = smoothaf_vlog_af.current_position;
                smoothaf_af_last_direction = smoothaf_vlog_af.last_direction;
                if (!smoothaf_vlog_af.armed &&
                    smoothaf_vlog_af.episode_result != SMOOTHAF_VLOG_AF_RESULT_NONE)
                    smoothaf_episode_summary_publish(
                        (smoothaf_episode_result_t)smoothaf_episode_result_map(
            smoothaf_vlog_af.episode_result),
                        completed);
                result_processed = 1;
            }
        }
        if (post_move_sample && post_move_settled && !monitor_accept_done)
        {
            /* Incorporate the deferred post-move sample exactly once, after
             * the controller has finished interpreting its own result. */
            smoothaf_monitor_accept(&smoothaf_monitor, &sample, completed);
            monitor_accept_done = 1;
            if (passive_measurement_result)
            {
                int passive_confidence = sample.valid && sample.confident &&
                                          smoothaf_monitor.state == SMOOTHAF_MONITOR_STABLE;
                int classic_passive = smoothaf_vlog_af_classic_hold_active(&smoothaf_vlog_af);
                int was_reacquire = classic_passive
                    ? smoothaf_vlog_af.classic_hold_lifecycle == SMOOTHAF_CLASSIC_HOLD_REACQUIRE
                    : smoothaf_vlog_af.adaptive_lifecycle == SMOOTHAF_ADAPTIVE_REACQUIRE;
                if (was_reacquire && !classic_passive)
                    smoothaf_vlog_af.adaptive_passive_reacquires =
                        smoothaf_vlog_af.adaptive_passive_reacquires == INT32_MAX
                          ? INT32_MAX : smoothaf_vlog_af.adaptive_passive_reacquires + 1;
                if (was_reacquire && !classic_passive && sample.valid && sample.confident &&
                    smoothaf_monitor.state == SMOOTHAF_MONITOR_POSSIBLE_BLUR)
                    passive_confidence = 1;
                if (was_reacquire && !classic_passive && smoothaf_vlog_af.fast_tracking &&
                    smoothaf_vlog_af.adaptive_passive_reacquires >= 3)
                {
                    smoothaf_episode_finish_search(&smoothaf_vlog_af,
                        SMOOTHAF_VLOG_AF_RESULT_SEARCH_LIMIT, completed);
                    smoothaf_episode_summary_publish(
                        (smoothaf_episode_result_t)smoothaf_episode_result_map(
                            SMOOTHAF_VLOG_AF_RESULT_SEARCH_LIMIT), completed);
                }
                else if (post_move_lighting || !passive_confidence)
                {
                    if (classic_passive)
                    {
                        (void)smoothaf_vlog_af_classic_hold_observe(
                            &smoothaf_vlog_af, sample.score, 0, 0, 0);
                    }
                    else
                    {
                        smoothaf_vlog_af.adaptive_confidence = 0;
                        smoothaf_vlog_af.adaptive_texture_valid = 0;
                        smoothaf_vlog_af.adaptive_lifecycle = SMOOTHAF_ADAPTIVE_REACQUIRE;
                        smoothaf_vlog_af.adaptive_stage = SMOOTHAF_STAGE_REACQUIRE;
                        smoothaf_vlog_af.adaptive_reacquire_reason = post_move_lighting ? 4 : 3;
                    }
                }
                else
                {
                    int confirmed = classic_passive
                        ? smoothaf_vlog_af_classic_hold_observe(
                            &smoothaf_vlog_af, sample.score, 1, 1, 1)
                        : smoothaf_vlog_af_adaptive_observe(
                            &smoothaf_vlog_af, sample.score, 1, 1, 1);
                    if (confirmed)
                    {
                        smoothaf_vlog_af.episode_result = SMOOTHAF_VLOG_AF_RESULT_CONVERGED;
                        smoothaf_af_episode_result = SMOOTHAF_VLOG_AF_RESULT_CONVERGED;
                        smoothaf_af_episode_reason = SMOOTHAF_VLOG_AF_RESULT_CONVERGED;
                        if (!classic_passive && smoothaf_vlog_af.continuous_armed &&
                            smoothaf_vlog_af.automatic_rearm_armed)
                        {
                            /* End the search, leave the monitor armed. Only
                             * persistent blur can start a new movement. */
                            smoothaf_vlog_af.post_move_score = sample.score;
                            smoothaf_af_post_move_score = sample.score;
                            smoothaf_af_post_move_valid = 1;
                            smoothaf_episode_finish_search(&smoothaf_vlog_af,
                                SMOOTHAF_VLOG_AF_RESULT_CONVERGED, completed);
                            smoothaf_episode_summary_publish(
                                SMOOTHAF_EPISODE_RESULT_CONVERGED, completed);
                        }
                    }
                }
                if (smoothaf_vlog_af.armed)
                    smoothaf_vlog_af.state = SMOOTHAF_VLOG_AF_PROBING;
            }
            smoothaf_monitor_log_transitions();
        }
        if (result_processed && post_move_settled && !post_move_lighting &&
            (smoothaf_monitor.reference_state != SMOOTHAF_MONITOR_REF_VALID ||
             (smoothaf_vlog_af.continuous_armed && smoothaf_vlog_af.episode_result == SMOOTHAF_VLOG_AF_RESULT_CONVERGED)) &&
            (!smoothaf_vlog_af.armed ||
             smoothaf_vlog_af.episode_result == SMOOTHAF_VLOG_AF_RESULT_CONVERGED) &&
            (origin_peak || smoothaf_episode_confirmed_peak(&smoothaf_vlog_af, sample.score) ||
             smoothaf_vlog_af_result_qualifies_reference(
                smoothaf_vlog_af.episode_result,
                smoothaf_vlog_af.auto_probe_done,
                smoothaf_vlog_af.auto_probe_result,
                (int)smoothaf_vlog_af.algorithm_commands,
                smoothaf_vlog_af.best,
                smoothaf_vlog_af.initial_score,
                sample.score,
                sample.valid && sample.confident,
                !smoothaf_vlog_af.auto_probe_enabled ||
                smoothaf_vlog_af.auto_probe_lighting_valid)) &&
            sample.valid && sample.confident)
        {
            smoothaf_monitor_qualify_reference(&smoothaf_monitor, sample.score,
                                               sample.mean, sample.metric,
                                               completed);
            if (smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
                smoothaf_persist_log_reference_set(&smoothaf_persist_log, completed,
                                                   (uint16_t)smoothaf_af_episode_id,
                                                   (uint8_t)smoothaf_monitor.reference_state,
                                                   sample.score,
                                                   smoothaf_vlog_af.current_position);
            smoothaf_vlog_af.acquisition_attempt_active = 0;
            smoothaf_monitor_log_transitions();
        }
        else if (result_processed && !post_move_lighting &&
                 (!smoothaf_vlog_af.armed ||
                  smoothaf_vlog_af.episode_result == SMOOTHAF_VLOG_AF_RESULT_CONVERGED) &&
                 smoothaf_vlog_af.acquisition_attempt_active)
            smoothaf_vlog_af_note_acquisition_failure(
                &smoothaf_vlog_af, completed);
        smoothaf_monitor_tracking_update(&smoothaf_monitor, &smoothaf_vlog_af,
                                         &sample, post_move_sample);
        int profile=smoothaf_vlog_profile();
        int valid_ref=smoothaf_monitor.reference_state==SMOOTHAF_MONITOR_REF_VALID &&
            smoothaf_monitor.reference>0;
        int blurred=smoothaf_monitor.state==SMOOTHAF_MONITOR_POSSIBLE_BLUR;
        int loss=smoothaf_monitor.loss_pct ? smoothaf_monitor.loss_pct : 15;
        int product=smoothaf_scene_active && smoothaf_scene.product;
        int permit_resume=1;
        if (!smoothaf_vlog_af.armed && valid_ref && smoothaf_vlog_af.continuous_armed) {
            int ref=smoothaf_monitor.reference;
            if (guard.last_epoch!=smoothaf_monitor.reference_epoch) {
                guard=(struct saf_guard){0};
                guard.last_epoch=smoothaf_monitor.reference_epoch;
            }
            if (sample.confident && !post_move_sample) {
                int prev=guard.filled ? guard.recent[(guard.index+3)%4] : 0;
                if (profile!=2 && !product && !guard.protecting && prev>ref*8/10 &&
                    score<ref/3) {
                    guard.protecting=1;
                    guard.protect_until=completed+(profile?750u:1500u);
                }
                guard.recent[guard.index]=score;
                guard.index=(guard.index+1)%4;
                if (guard.filled<4) guard.filled++;
            }
            int waiting=guard.waiting;
            permit_resume=saf_resume(&guard,completed,profile,score,ref,loss,
                sample.confident && !post_move_sample,blurred,product);
            if (blurred && sample.confident && score*100>=ref*(100-loss)) {
                if (!cancelled_blur)
                    smoothaf_decision(SMOOTHAF_PERSIST_LOG_REFOCUS_CANCEL,score,ref,
                        smoothaf_monitor.smoothed,loss,mean,profile);
                if (++cancelled_blur>=2) {
                    smoothaf_monitor.possible_blur=0;
                    smoothaf_monitor.blur_bad_count=smoothaf_monitor.tracking_drop_count=0;
                    smoothaf_monitor.smoothed=score;
                    smoothaf_monitor_transition(&smoothaf_monitor,SMOOTHAF_MONITOR_STABLE);
                }
                smoothaf_vlog_af.neutral_limit_streak=0;
            } else cancelled_blur=0;
            if (guard.waiting && !waiting)
                smoothaf_decision(SMOOTHAF_PERSIST_LOG_HOLD_RECHECK,score,ref,
                    smoothaf_monitor.smoothed,loss,mean,profile);
        } else guard.waiting=0;
        acquire_continuous = sample.valid && sample.confident &&
            smoothaf_monitor.state == SMOOTHAF_MONITOR_STABLE &&
            smoothaf_vlog_af_should_acquire_automatic(
                &smoothaf_vlog_af, smoothaf_monitor.reference_state,
                smoothaf_monitor.reference_epoch, smoothaf_vlog_af_mode,
                smoothaf_enabled, completed);
        measure_block = smoothaf_measure_block_reason(0);
        if (smoothaf_operation_allows_automatic_episode(smoothaf_operation_mode) &&
            !smoothaf_monitor.quiet_score && !measure_block && !smoothaf_block_reason() &&
            ((permit_resume && smoothaf_vlog_af_should_resume_automatic(
                &smoothaf_vlog_af, smoothaf_monitor.state,
                smoothaf_vlog_af_mode, smoothaf_enabled, completed)) ||
             acquire_continuous))
        {
            smoothaf_vlog_algorithm_start_episode();
            smoothaf_vlog_af_start_automatic_episode(
                &smoothaf_vlog_af, smoothaf_vlog_af_mode,
                smoothaf_vlog_direction_for_episode(), sample.score);
            if (acquire_continuous)
                smoothaf_vlog_af_begin_acquisition(
                    &smoothaf_vlog_af, smoothaf_monitor.reference_epoch);
            smoothaf_vlog_af_set_auto_probe(&smoothaf_vlog_af,
                                            smoothaf_vlog_direction_auto_selected());
            if (smoothaf_vlog_af.auto_probe_enabled)
                smoothaf_vlog_af_auto_begin_measurement(
                    &smoothaf_vlog_af, sample.mean);
            smoothaf_vlog_af.image_ms = 0;
            smoothaf_vlog_af.wait_ms = 0;
            smoothaf_vlog_af.movement_ms = 0;
            smoothaf_vlog_af.stabilization_ms = 0;
            smoothaf_vlog_af_set_episode_limit(&smoothaf_vlog_af,
                                               smoothaf_vlog_episode_limit);
            smoothaf_vlog_configure_adaptive_episode(
                acquire_continuous, sample.confident);
            if (!acquire_continuous && valid_ref && smoothaf_vlog_af.adaptive_enabled &&
                smoothaf_vlog_af.step_floor==2 && profile!=2 && !product &&
                !smoothaf_vlog_af.neutral_limit_streak &&
                score*100>=smoothaf_monitor.reference*(profile?50:30)) {
                smoothaf_vlog_af.step_ceiling=2;
                smoothaf_vlog_af.adaptive_medium_step=smoothaf_vlog_af.adaptive_initial_step=2;
                smoothaf_stage_travel_begin(&smoothaf_vlog_af.adaptive_travel,2,2);
                if (smoothaf_vlog_af.far_enabled==SMOOTHAF_FAR_FAST) smoothaf_vlog_af.far_enabled=0;
            }
            smoothaf_vlog_af.fast_tracking =
                smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS &&
                (smoothaf_vlog_af.algorithm == SMOOTHAF_ALGORITHM_ADAPTIVE_HC ||
                 smoothaf_vlog_af_adaptive_stages_active(&smoothaf_vlog_af)) &&
                smoothaf_monitor_interval_ms(smoothaf_monitor.interval_index) <= 100u;
            /* ARM may already own the first authorization. Keep its generation. */
            if (smoothaf_authorization.episode_active
                ? smoothaf_authorization_expired(&smoothaf_authorization)
                : !smoothaf_authorization_begin_episode(&smoothaf_authorization))
            {
                smoothaf_vlog_af_stop(&smoothaf_vlog_af);
                smoothaf_cancel = 1;
                smoothaf_task_stop_requested = 1;
                smoothaf_monitor_stop(&smoothaf_monitor);
                continue;
            }
            smoothaf_episode_begin(acquire_continuous
                                   ? SMOOTHAF_EPISODE_EVENT_ACQUIRE
                                   : SMOOTHAF_EPISODE_EVENT_BLUR);
            smoothaf_af_episode_result = SMOOTHAF_VLOG_AF_RESULT_ARMED;
            smoothaf_af_episode_reason = SMOOTHAF_VLOG_AF_RESULT_ARMED;
            smoothaf_af_commands_episode = 0;
            smoothaf_af_overlay_publish(SMOOTHAF_VLOG_AF_BLOCK_NONE);
            smoothaf_af_initial_score = sample.score;
            smoothaf_af_post_move_valid = 0;
            smoothaf_af_last_result_valid = 0;
        }
        if (smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
        {
            int tracking = smoothaf_tracking_status();
            if (tracking != previous_tracking)
            {
                if (tracking==SMOOTHAF_TRACK_HOLD || previous_tracking==SMOOTHAF_TRACK_HOLD) {
                    smoothaf_decision(tracking==SMOOTHAF_TRACK_HOLD ? SMOOTHAF_PERSIST_LOG_HOLD_ENTER :
                        SMOOTHAF_PERSIST_LOG_HOLD_EXIT,score,smoothaf_monitor.reference,
                        smoothaf_monitor.smoothed,smoothaf_monitor.state,mean,
                        smoothaf_scene_active ? smoothaf_scene.target : smoothaf_monitor.roi_side);
                    if (previous_tracking==SMOOTHAF_TRACK_HOLD)
                        smoothaf_decision(SMOOTHAF_PERSIST_LOG_HOLD_HISTORY,
                            guard.recent[guard.index],guard.recent[(guard.index+1)%4],
                            guard.recent[(guard.index+2)%4],guard.recent[(guard.index+3)%4],
                            guard.filled,loss);
                }
                int32_t detail[6] = {tracking, sample.score, smoothaf_monitor.reference,
                    smoothaf_monitor.state, smoothaf_monitor.reference_epoch,
                    smoothaf_vlog_af.neutral_limit_streak};
                if (smoothaf_persist_log_record(&smoothaf_persist_log, completed,
                        SMOOTHAF_PERSIST_LOG_TRACKING, (uint16_t)smoothaf_af_episode_id, detail))
                    previous_tracking = tracking;
            }
        }
        if (sample.valid && sample.confident &&
            smoothaf_vlog_af_should_probe_reference(
                &smoothaf_vlog_af, smoothaf_monitor.state,
                smoothaf_monitor.reference_state, smoothaf_vlog_af_mode))
        {
            smoothaf_episode_choose_probe(&smoothaf_vlog_af, &smoothaf_monitor,
                                          &sample, smoothaf_vlog_probe_step());
            if (smoothaf_vlog_af.continuous_armed &&
                smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
            {
                smoothaf_decision(SMOOTHAF_PERSIST_LOG_STEP_REASON,smoothaf_vlog_af.controller_step,
                    score,smoothaf_monitor.reference,profile,product,smoothaf_vlog_af.neutral_limit_streak);
                int32_t config[6] = {smoothaf_vlog_af.algorithm, smoothaf_vlog_af.adaptive_enabled,
                    sample.metric, (int32_t)smoothaf_monitor_interval_ms(smoothaf_monitor.interval_index),
                    (int32_t)smoothaf_vlog_af.post_move_settle_ms, smoothaf_vlog_af.controller_step};
                smoothaf_persist_log_record(&smoothaf_persist_log, completed,
                    SMOOTHAF_PERSIST_LOG_AF_CONFIG, (uint16_t)smoothaf_af_episode_id, config);
                int32_t tuning[6] = {smoothaf_vlog_af.peak_pct, smoothaf_monitor.loss_pct,
                    smoothaf_vlog_af.step_floor, smoothaf_vlog_af.step_ceiling,
                    smoothaf_vlog_af.far_enabled, smoothaf_monitor.roi_side};
                smoothaf_persist_log_record(&smoothaf_persist_log, completed,
                    SMOOTHAF_PERSIST_LOG_AF_TUNING, (uint16_t)smoothaf_af_episode_id, tuning);
            }
            smoothaf_vlog_af.state = SMOOTHAF_VLOG_AF_PROBING;
            if (smoothaf_monitor.reference_state ==
                    SMOOTHAF_MONITOR_REF_PROVISIONAL &&
                smoothaf_monitor.state != SMOOTHAF_MONITOR_POSSIBLE_BLUR)
                smoothaf_vlog_af.acquisition_epoch =
                    smoothaf_monitor.reference_epoch;
        }
        int far_reason=smoothaf_far_reason_for(smoothaf_vlog_af.far_enabled, sample.score,
            smoothaf_monitor.reference,valid_ref,loss,blurred,
            smoothaf_vlog_af.neutral_limit_streak,
            smoothaf_vlog_af.far_flat_trigger,
            suspect_lighting || smoothaf_monitor.state==SMOOTHAF_MONITOR_UNCERTAIN);
        if (!recovery_active && smoothaf_vlog_af.armed &&
            smoothaf_vlog_af.mode != SMOOTHAF_VLOG_AF_DRY_RUN &&
            smoothaf_vlog_af.far_enabled && smoothaf_enabled &&
            smoothaf_vlog_af.recovery.phase == SMOOTHAF_RECOVERY_IDLE &&
            ((!smoothaf_vlog_af_adaptive_stages_active(&smoothaf_vlog_af) ||
              smoothaf_vlog_af.adaptive_lifecycle == SMOOTHAF_ADAPTIVE_SEARCHING) &&
             (!smoothaf_vlog_af_classic_hold_active(&smoothaf_vlog_af) ||
              smoothaf_vlog_af.classic_hold_lifecycle == SMOOTHAF_CLASSIC_HOLD_SEARCHING)) &&
            sample.valid && sample.confident &&
            smoothaf_vlog_af.state == SMOOTHAF_VLOG_AF_PROBING &&
            smoothaf_vlog_af.commands == 0)
        {
            if (far_logged != smoothaf_af_episode_id) {
                far_logged=smoothaf_af_episode_id;
                smoothaf_decision(SMOOTHAF_PERSIST_LOG_FAR_GATE,far_reason,
                    sample.score,smoothaf_monitor.reference,valid_ref,
                    smoothaf_vlog_af.neutral_limit_streak,smoothaf_vlog_af.far_enabled);
            }
            if (far_reason) {
                /* Replace AUTO, never stack two searches. Reuse the last
                 * successful direction only on the same reference epoch. */
                int dir=smoothaf_vlog_af.direction;
                if (smoothaf_vlog_af.auto_probe_enabled && far_preferred &&
                    far_epoch==smoothaf_monitor.reference_epoch) dir=far_preferred;
                smoothaf_vlog_af.auto_probe_done=1;
                smoothaf_decision(SMOOTHAF_PERSIST_LOG_FAR_REASON,
                    far_reason==1 ? (smoothaf_recovery_should_start(smoothaf_vlog_af.far_enabled, score) ? 0 : 1) : 2,
                    score,smoothaf_monitor.reference,loss,profile,product);
                smoothaf_decision(SMOOTHAF_PERSIST_LOG_FAR_START,sample.score,
                    smoothaf_vlog_af.neutral_limit_streak,dir,smoothaf_monitor.roi_side,
                    smoothaf_vlog_af.far_enabled,valid_ref);
                smoothaf_episode_begin_recovery(&smoothaf_vlog_af,sample.score,dir);
                smoothaf_vlog_af_reserve_recovery(&smoothaf_vlog_af,1);
                smoothaf_vlog_af.state=SMOOTHAF_VLOG_AF_PROBING;
                recovery_active=1;
            }
        }
        if (!result_processed && smoothaf_vlog_af.armed &&
            smoothaf_vlog_af_timeout_due(&smoothaf_vlog_af, completed))
        {
            if (smoothaf_episode_cancel_requested())
                smoothaf_episode_cancel();
            else
            {
                smoothaf_physical_movement_state = SMOOTHAF_MOVEMENT_FAILED;
                smoothaf_af_overlay_publish(smoothaf_af_current_block);
                smoothaf_vlog_af_fail(SMOOTHAF_VLOG_AF_RESULT_TIMEOUT,
                                      SMOOTHAF_VLOG_AF_BLOCK_NONE);
            }
            result_processed = 1;
        }
        /* Reuse the settled frame immediately. Command authorization, STOP,
         * recording class and deadline are still checked on every move. */
        if ((!result_processed || smoothaf_vlog_af.fast_tracking) &&
            sample.valid && sample.confident &&
            smoothaf_monitor.state != SMOOTHAF_MONITOR_UNCERTAIN &&
            smoothaf_vlog_af.armed && smoothaf_vlog_af.state == SMOOTHAF_VLOG_AF_PROBING &&
            !smoothaf_vlog_af.awaiting_result)
        {
            /* Blur evidence can arrive after the episode was armed. Resolve
             * it before adaptive stage selection, not after a HOLD decision. */
            if (smoothaf_vlog_af.adaptive_enabled &&
                smoothaf_monitor.state == SMOOTHAF_MONITOR_POSSIBLE_BLUR)
                smoothaf_episode_mark_adaptive_blur(
                    &smoothaf_vlog_af, smoothaf_af_confidence);
            gate_reason = smoothaf_vlog_af_command_block_reason_for(
                &smoothaf_vlog_af, smoothaf_vlog_af_mode,
                smoothaf_enabled, completed);
            passive_after_limit = smoothaf_vlog_af_passive_after_limit_allowed(
                &smoothaf_vlog_af, smoothaf_vlog_af_mode,
                smoothaf_enabled, completed);
            if ((gate_reason || (!smoothaf_vlog_af.fast_tracking &&
                                 smoothaf_vlog_af.algorithm != SMOOTHAF_ALGORITHM_ADAPTIVE_HC)) &&
                smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
                smoothaf_persist_log_c34_controller_v1(
                    &smoothaf_persist_log, completed,
                    (uint16_t)smoothaf_af_episode_id,
                    SMOOTHAF_PERSIST_LOG_C34_PACK(
                        SMOOTHAF_PERSIST_LOG_C34_SCHEMA_VERSION,
                        SMOOTHAF_PERSIST_LOG_C34_KIND_GATE,
                        smoothaf_vlog_af.adaptive_enabled
                            ? SMOOTHAF_PERSIST_LOG_C34_LANE_ADAPTIVE
                            : (smoothaf_vlog_af.classic_hold_enabled
                               ? SMOOTHAF_PERSIST_LOG_C34_LANE_CLASSIC_HOLD
                               : SMOOTHAF_PERSIST_LOG_C34_LANE_CONTROLLER),
                        passive_after_limit ? 1u : 0u),
                    (uint32_t)smoothaf_vlog_af.state,
                    (uint32_t)smoothaf_vlog_af.commands,
                    (uint32_t)gate_reason,
                    (uint32_t)smoothaf_monitor.state,
                    (uint32_t)smoothaf_monitor.reference_state);
            if (gate_reason != SMOOTHAF_VLOG_AF_BLOCK_NONE && !passive_after_limit)
            {
                smoothaf_af_command_block = gate_reason;
                smoothaf_af_publish_current_block(gate_reason);
                if (gate_reason == SMOOTHAF_VLOG_AF_BLOCK_DISABLED)
                    smoothaf_last_block = SMOOTHAF_BLOCK_DISABLED;
                if (gate_reason == SMOOTHAF_VLOG_AF_BLOCK_EPISODE_LIMIT)
                    smoothaf_vlog_af_fail(SMOOTHAF_VLOG_AF_RESULT_SEARCH_LIMIT, gate_reason);
                else
                    smoothaf_vlog_af_fail(SMOOTHAF_VLOG_AF_RESULT_BLOCKED, gate_reason);
            }
            else if (smoothaf_vlog_af_uses_dry_run(&smoothaf_vlog_af,
                                                     smoothaf_vlog_af_mode))
            {
                if (!smoothaf_vlog_af_dry_run_request(&smoothaf_vlog_af,
                                                      smoothaf_enabled, completed))
                {
                    if (smoothaf_episode_cancel_requested())
                        smoothaf_episode_cancel();
                    else
                        smoothaf_vlog_af_fail(SMOOTHAF_VLOG_AF_RESULT_BLOCKED,
                                              SMOOTHAF_VLOG_AF_BLOCK_SAFETY_GATE);
                }
                else
                {
                    smoothaf_af_commands_episode = (int)smoothaf_vlog_af.commands;
                    smoothaf_af_episode_result = SMOOTHAF_VLOG_AF_RESULT_DRY_RUN;
                if (smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
                    smoothaf_persist_log_command(&smoothaf_persist_log, completed,
                                                 (uint16_t)smoothaf_af_episode_id,
                                                 (uint8_t)smoothaf_vlog_af.commands,
                                                 (int8_t)smoothaf_vlog_af.direction,
                                                 (uint8_t)smoothaf_vlog_af.command_step,
                                                 0, 0, 0);
                }
            }
            else if ((safety_reason = smoothaf_block_reason()) != 0)
            {
                smoothaf_last_block = safety_reason;
                smoothaf_af_publish_technical_block(safety_reason);
                smoothaf_vlog_af_fail(SMOOTHAF_VLOG_AF_RESULT_BLOCKED,
                                      SMOOTHAF_VLOG_AF_BLOCK_SAFETY_GATE);
            }
            else if (recovery_active &&
                     !smoothaf_recovery_next(&smoothaf_vlog_af.recovery,
                                             &recovery_direction, &recovery_step))
            {
                recovery_active = 0;
                /* Keep the allowance latched until this episode terminates;
                 * recovery commands already consumed remain accounted for. */
                smoothaf_vlog_af_fail(SMOOTHAF_VLOG_AF_RESULT_SEARCH_LIMIT,
                                      SMOOTHAF_VLOG_AF_BLOCK_NONE);
            }
            else if (recovery_active)
            {
                command_direction = recovery_direction;
                command_step = recovery_step;
                if (smoothaf_episode_cancel_requested())
                {
                    smoothaf_vlog_controller_rollback_recovery();
                    smoothaf_episode_cancel();
                }
                else if (!smoothaf_move_with_step(command_direction, command_step))
                {
                    smoothaf_vlog_controller_rollback_recovery();
                    if (smoothaf_episode_cancel_requested())
                        smoothaf_episode_cancel();
                    else
                        smoothaf_vlog_af_fail(
                            smoothaf_last_block == SMOOTHAF_BLOCK_TIMEOUT
                              ? SMOOTHAF_VLOG_AF_RESULT_TIMEOUT
                              : SMOOTHAF_VLOG_AF_RESULT_FAILED,
                            SMOOTHAF_VLOG_AF_BLOCK_NONE);
                }
                else
                {
                    smoothaf_episode_commit_recovery_move(
                        &smoothaf_vlog_af, command_direction, command_step,
                        (uint32_t)get_ms_clock());
                    smoothaf_af_commands_episode =
                        (int)smoothaf_vlog_af.commands;
                    smoothaf_af_current_position = smoothaf_vlog_af.current_position;
                    smoothaf_af_last_direction = command_direction;
                    if (smoothaf_episode_cancel_requested())
                        smoothaf_episode_cancel();
                }
            }
            else
            {
                uint32_t decision_start = (uint32_t)get_ms_clock();
                int next_command;
                uint32_t decision_end;
                uint32_t decision_duration;
                next_command = smoothaf_vlog_controller_next(
                    &command_direction, &command_step);
                decision_end = (uint32_t)get_ms_clock();
                decision_duration = decision_end - decision_start;
                if (smoothaf_vlog_af.decision_calls != UINT32_MAX)
                    smoothaf_vlog_af.decision_calls++;
                smoothaf_vlog_af.last_decision_ms = decision_duration;
                if (smoothaf_vlog_af.total_decision_ms <= UINT32_MAX - decision_duration)
                    smoothaf_vlog_af.total_decision_ms += decision_duration;
                if (decision_duration > smoothaf_vlog_af.max_decision_ms)
                    smoothaf_vlog_af.max_decision_ms = decision_duration;
                if (next_command == 2)
                {
                    /* CANDIDATE gets a bounded post-settle confirmation.  A
                     * confirmed HOLD is fully passive: leave the episode armed
                     * for monitoring, but never create another result wait or
                     * consume a movement budget.  Legacy/adaptive HC retains
                     * its historical terminal handling below. */
                    if ((smoothaf_vlog_af_adaptive_stages_active(&smoothaf_vlog_af) &&
                         smoothaf_vlog_af.adaptive_lifecycle == SMOOTHAF_ADAPTIVE_CANDIDATE) ||
                        (smoothaf_vlog_af_classic_hold_active(&smoothaf_vlog_af) &&
                         smoothaf_vlog_af.classic_hold_lifecycle == SMOOTHAF_CLASSIC_HOLD_CANDIDATE))
                    {
                        smoothaf_vlog_af.adaptive_passive_measurement =
                            smoothaf_vlog_af_adaptive_stages_active(&smoothaf_vlog_af);
                        smoothaf_vlog_af.classic_hold_passive_measurement =
                            smoothaf_vlog_af_classic_hold_active(&smoothaf_vlog_af);
                        smoothaf_vlog_af.awaiting_result = 1;
                        smoothaf_vlog_af.settle_until_ms =
                            (uint32_t)get_ms_clock() + smoothaf_post_move_settle_ms(smoothaf_post_move_settle);
                        smoothaf_vlog_af.state = SMOOTHAF_VLOG_AF_SETTLING;
                    }
                    else if ((smoothaf_vlog_af_adaptive_stages_active(&smoothaf_vlog_af) &&
                             smoothaf_vlog_af.adaptive_lifecycle == SMOOTHAF_ADAPTIVE_CONVERGED) ||
                             (smoothaf_vlog_af_classic_hold_active(&smoothaf_vlog_af) &&
                              smoothaf_vlog_af.classic_hold_lifecycle == SMOOTHAF_CLASSIC_HOLD_CONVERGED))
                    {
                        smoothaf_vlog_af.state = SMOOTHAF_VLOG_AF_WAITING;
                    }
                    else if ((smoothaf_vlog_af_adaptive_stages_active(&smoothaf_vlog_af) &&
                             smoothaf_vlog_af.adaptive_lifecycle == SMOOTHAF_ADAPTIVE_REACQUIRE) ||
                             (smoothaf_vlog_af_classic_hold_active(&smoothaf_vlog_af) &&
                              smoothaf_vlog_af.classic_hold_lifecycle == SMOOTHAF_CLASSIC_HOLD_REACQUIRE))
                    {
                        smoothaf_vlog_af.adaptive_passive_measurement =
                            smoothaf_vlog_af_adaptive_stages_active(&smoothaf_vlog_af);
                        smoothaf_vlog_af.classic_hold_passive_measurement =
                            smoothaf_vlog_af_classic_hold_active(&smoothaf_vlog_af);
                        smoothaf_vlog_af.awaiting_result = 1;
                        smoothaf_vlog_af.settle_until_ms =
                            (uint32_t)get_ms_clock() + smoothaf_post_move_settle_ms(smoothaf_post_move_settle);
                        smoothaf_vlog_af.state = SMOOTHAF_VLOG_AF_SETTLING;
                    }
                    else
                    {
                        smoothaf_vlog_af.episode_result =
                            SMOOTHAF_VLOG_AF_RESULT_UNCERTAIN;
                        smoothaf_vlog_af.armed = 0;
                        smoothaf_vlog_af.state = SMOOTHAF_VLOG_AF_COMPLETE;
                        smoothaf_af_episode_result =
                            SMOOTHAF_VLOG_AF_RESULT_UNCERTAIN;
                        smoothaf_af_episode_reason =
                            SMOOTHAF_VLOG_AF_RESULT_UNCERTAIN;
                        smoothaf_af_commands_episode =
                            (int)smoothaf_vlog_af.commands;
                        smoothaf_episode_summary_publish(
                            SMOOTHAF_EPISODE_RESULT_UNCERTAIN,
                            (uint32_t)get_ms_clock());
                        result_processed = 1;
                    }
                }
                else if (!next_command)
                {
                    smoothaf_vlog_af_fail(SMOOTHAF_VLOG_AF_RESULT_SEARCH_LIMIT,
                                          SMOOTHAF_VLOG_AF_BLOCK_NONE);
                }
                else if (next_command == 1 &&
                         smoothaf_episode_cancel_requested())
                {
                    smoothaf_vlog_controller_rollback_move(command_direction,
                                                           command_step);
                    smoothaf_episode_cancel();
                }
                else if (next_command == 1 &&
                         !smoothaf_move_with_step(command_direction, command_step))
                {
                    smoothaf_vlog_controller_rollback_move(command_direction,
                                                           command_step);
                    if (smoothaf_episode_cancel_requested())
                        smoothaf_episode_cancel();
                    else
                        smoothaf_vlog_af_fail(
                            smoothaf_last_block == SMOOTHAF_BLOCK_TIMEOUT
                              ? SMOOTHAF_VLOG_AF_RESULT_TIMEOUT
                              : SMOOTHAF_VLOG_AF_RESULT_FAILED,
                            SMOOTHAF_VLOG_AF_BLOCK_NONE);
                }
                else if (next_command == 1)
                {
                    /* lens_focus() was accepted; commit the adapter position before
                     * observing a cancellation that may have arrived during the call. */
                    smoothaf_episode_commit_move(
                        &smoothaf_vlog_af, command_direction, command_step,
                        (uint32_t)get_ms_clock());
                    smoothaf_af_commands_episode = (int)smoothaf_vlog_af.commands;
                    smoothaf_af_current_position = smoothaf_vlog_af.current_position;
                    smoothaf_af_last_direction = smoothaf_vlog_af.direction;
                    if (smoothaf_episode_cancel_requested())
                    {
                        smoothaf_episode_cancel();
                        smoothaf_af_episode_result = smoothaf_vlog_af.episode_result;
                    }
                }
            }
        }
        smoothaf_monitor_log_transitions();
        if (smoothaf_vlog_af.fast_tracking ||
            smoothaf_vlog_af.algorithm == SMOOTHAF_ALGORITHM_ADAPTIVE_HC)
            smoothaf_monitor_schedule_episode(&smoothaf_monitor, &smoothaf_vlog_af,
                                           completed, result_processed);
        smoothaf_persist_log_adaptive_state(
            (uint32_t)get_ms_clock(), SMOOTHAF_PERSIST_LOG_ADAPTIVE_LIFECYCLE);
        /* Advance COOLDOWN only after this pass.  The state change itself never
         * commands the lens; a later monitor pass may act on PROBING. */
        smoothaf_vlog_af_advance_cooldown(&smoothaf_vlog_af,
                                          (uint32_t)get_ms_clock());
        /* Consume queued Start AF only after this pass has finished all
         * terminal result, controller, persistence, and cooldown handling. */
        smoothaf_start_af_consume_pending();

        /* FIO is serviced by the independent logger task. The AF task only
         * publishes fixed-size RAM records and never performs card I/O. */
    }
    smoothaf_cancel_pending_measure();
    if (smoothaf_af_episode_id && !smoothaf_af_episode_complete)
        smoothaf_episode_stop();
    else if (smoothaf_vlog_af.continuous_armed)
        smoothaf_vlog_af_stop(&smoothaf_vlog_af);
    if (smoothaf_af_episode_summary_pending && !smoothaf_af_episode_complete)
        smoothaf_episode_summary_publish(
            (smoothaf_episode_result_t)smoothaf_episode_result_map(
                smoothaf_vlog_af.episode_result),
            (uint32_t)get_ms_clock());

    smoothaf_bg_hold=0;
    smoothaf_persist_session_end(smoothaf_cancel ? 2 : 1);
    smoothaf_logger_effective = smoothaf_logger_enabled ? 1 : 0;
#if SMOOTHAF_OBSERVABILITY_ENABLED
    smoothaf_observability_end_context_best_effort();
#endif
    smoothaf_persist_no_episode_cancellations(
        (uint32_t)get_ms_clock(), SMOOTHAF_MOVIE_REJECT_SOURCE_CANCEL_PATH);

    smoothaf_persist_logger_sync_config();
    /* STOP may have queued MONITOR -> IDLE while the worker was
     * sleeping. Drain that terminal transition before the task exits. */
    smoothaf_monitor_log_transitions();
    smoothaf_start_af_consume_pending();
    smoothaf_monitor_task_requested = 0;
    smoothaf_movie_automatic_session = 0;
    smoothaf_rec_disarm_pending = 0;
}

static int smoothaf_measure_task_block_reason(void *context)
{
    (void)context;
    return smoothaf_measure_block_reason(1);
}

static int smoothaf_measure_task_read(void *context, int metric, int *score,
                                      int *mean, int *sad, int *laplacian)
{
    (void)context;
    return smoothaf_measure_with_metric(metric, score, mean, sad, laplacian);
}

static int smoothaf_measure_task_confidence(void *context, int score, int mean)
{
    (void)context;
    return smoothaf_has_confidence(score, mean);
}

static void smoothaf_measure_task_set_status(void *context, int status)
{
    (void)context;
    smoothaf_status = status;
}

static void smoothaf_measure_task_set_code(void *context, int code)
{
    (void)context;
    smoothaf_last_measure_code = code;
    smoothaf_last_measure_valid = 0;
}

static void smoothaf_measure_task_set_block(void *context, int reason)
{
    (void)context;
    smoothaf_last_block = reason;
}

static void smoothaf_measure_task_publish(void *context, int score, int mean,
                                          int sad, int laplacian, int valid,
                                          int code)
{
    (void)context;
    if (valid) smoothaf_last_block = SMOOTHAF_BLOCK_NONE;
    smoothaf_publish_measurement(score, mean, sad, laplacian, valid, code);
}

static void smoothaf_measure_task(void)
{
    struct smoothaf_measure_task_io io;
    uint32_t start = (uint32_t)get_ms_clock();

#if SMOOTHAF_OBSERVABILITY_ENABLED
    smoothaf_observability_prepare_manual_context();
#endif
    io.context = 0;
    io.block_reason = smoothaf_measure_task_block_reason;
    io.read = smoothaf_measure_task_read;
    io.has_confidence = smoothaf_measure_task_confidence;
    io.set_status = smoothaf_measure_task_set_status;
    io.set_code = smoothaf_measure_task_set_code;
    io.set_block = smoothaf_measure_task_set_block;
    io.publish = smoothaf_measure_task_publish;
    io.status_measuring = SMOOTHAF_STATUS_MEASURING;
    io.status_idle = SMOOTHAF_STATUS_IDLE;
    io.status_no_confidence = SMOOTHAF_STATUS_NO_CONFIDENCE;
    io.status_error = SMOOTHAF_STATUS_ERROR;
    io.status_cancelled = SMOOTHAF_STATUS_CANCELLED;
    io.code_waiting = SMOOTHAF_MEASURE_WAITING;
    io.code_ok = SMOOTHAF_MEASURE_OK;
    io.code_low = SMOOTHAF_MEASURE_LOW;
    io.code_error = SMOOTHAF_MEASURE_ERROR;
    io.cancelled_block = SMOOTHAF_BLOCK_CANCELLED;
    io.disabled_block = SMOOTHAF_BLOCK_DISABLED;
    (void)smoothaf_measure_task_run(&io, smoothaf_active_metric());
    smoothaf_last_time = (int)((uint32_t)get_ms_clock() - start);
}

static uint32_t smoothaf_d1_cadence_value(void)
{
    if (smoothaf_d1_cadence_ms < SMOOTHAF_D1_CADENCE_MIN_MS)
        smoothaf_d1_cadence_ms = SMOOTHAF_D1_CADENCE_MIN_MS;
    if (smoothaf_d1_cadence_ms > SMOOTHAF_D1_CADENCE_MAX_MS)
        smoothaf_d1_cadence_ms = SMOOTHAF_D1_CADENCE_MAX_MS;
    return (uint32_t)smoothaf_d1_cadence_ms;
}

static uint32_t smoothaf_d1_context_hash(const char *value)
{
    uint32_t hash = 2166136261u;
    unsigned char ch;
    if (!value) return hash;
    while (*value)
    {
        ch = (unsigned char)*value++;
        hash ^= (uint32_t)ch;
        hash *= 16777619u;
    }
    return hash;
}

static int smoothaf_d1_publish_start(const void *value, void *context)
{
    const struct smoothaf_d1_series *series = value;
    const struct smoothaf_d1_context *capture = &series->context;
    uint16_t series_id;
    (void)context;
    if (!smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
        return SMOOTHAF_D1_PUBLISH_OK;
    if (series->id > SMOOTHAF_D1_LOG_ID_MAX)
        return SMOOTHAF_D1_PUBLISH_ERROR;
    series_id = (uint16_t)series->id;
    return smoothaf_persist_log_d1_start(
             &smoothaf_persist_log, series->started_ms, series_id,
             series->requested, smoothaf_d1_cadence_value(),
             smoothaf_d1_context_hash(capture->build_id))
         ? SMOOTHAF_D1_PUBLISH_OK : SMOOTHAF_D1_PUBLISH_DROP;
}

static int smoothaf_d1_publish_context(const void *value, void *context)
{
    const struct smoothaf_d1_series *series = value;
    const struct smoothaf_d1_context *capture = &series->context;
    uint16_t series_id;
    (void)context;
    if (!smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
        return SMOOTHAF_D1_PUBLISH_OK;
    if (series->id > SMOOTHAF_D1_LOG_ID_MAX)
        return SMOOTHAF_D1_PUBLISH_ERROR;
    series_id = (uint16_t)series->id;
    return smoothaf_persist_log_d1_context(
             &smoothaf_persist_log, series->started_ms, series_id,
             smoothaf_d1_context_hash(capture->scene),
             smoothaf_d1_context_hash(capture->distance),
             smoothaf_d1_context_hash(capture->lighting),
             smoothaf_d1_context_hash(capture->exposure),
             smoothaf_d1_context_hash(capture->roi),
             smoothaf_d1_context_hash(capture->metric))
         ? SMOOTHAF_D1_PUBLISH_OK : SMOOTHAF_D1_PUBLISH_DROP;
}

static int smoothaf_d1_publish_context_aux(const void *value, void *context)
{
    const struct smoothaf_d1_series *series = value;
    const struct smoothaf_d1_context *capture = &series->context;
    uint16_t series_id;
    (void)context;
    if (!smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
        return SMOOTHAF_D1_PUBLISH_OK;
    if (series->id > SMOOTHAF_D1_LOG_ID_MAX)
        return SMOOTHAF_D1_PUBLISH_ERROR;
    series_id = (uint16_t)series->id;
    return smoothaf_persist_log_d1_context_aux(
             &smoothaf_persist_log, series->started_ms, series_id,
             smoothaf_d1_context_hash(capture->focus_state),
             smoothaf_d1_context_hash(capture->capture_mode),
             smoothaf_d1_context_hash(capture->recording),
             smoothaf_d1_context_hash(capture->cadence),
             smoothaf_d1_context_hash(capture->build_id))
         ? SMOOTHAF_D1_PUBLISH_OK : SMOOTHAF_D1_PUBLISH_DROP;
}
static int smoothaf_d1_publish_sample(const void *value, void *context)
{
    const struct smoothaf_d1_sample *sample = value;
    const struct smoothaf_d1_series *series = context
        ? (const struct smoothaf_d1_series *)context : &smoothaf_d1_series;
    if (!smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
        return SMOOTHAF_D1_PUBLISH_OK;
    if (series->id > SMOOTHAF_D1_LOG_ID_MAX)
        return SMOOTHAF_D1_PUBLISH_ERROR;
    return smoothaf_persist_log_d1_sample(
               &smoothaf_persist_log, sample->timestamp_ms, (uint16_t)series->id,
               sample->sequence, sample->score, sample->mean,
               (uint8_t)sample->valid, (uint8_t)sample->confident)
         ? SMOOTHAF_D1_PUBLISH_OK : SMOOTHAF_D1_PUBLISH_DROP;
}

static int smoothaf_d1_publish_end(const void *value, void *context)
{
    const struct smoothaf_d1_series *series = value;
    (void)context;
    if (!smoothaf_persist_logger_is_enabled(&smoothaf_persist_log))
        return SMOOTHAF_D1_PUBLISH_OK;
    if (series->id > SMOOTHAF_D1_LOG_ID_MAX)
        return SMOOTHAF_D1_PUBLISH_ERROR;
    return smoothaf_persist_log_d1_end(
               &smoothaf_persist_log, series->ended_ms, (uint16_t)series->id,
               (uint8_t)series->status, series->produced,
               series->dropped_count, series->error_count,
               series->sequence_gaps, series->partial_count,
               series->foreign_producer_count)
         ? SMOOTHAF_D1_PUBLISH_OK : SMOOTHAF_D1_PUBLISH_DROP;
}

static void smoothaf_d1_context_prepare(struct smoothaf_d1_context *context)
{
    int recording = smoothaf_movie_recording_class(RECORDING_H264,
                                                     RECORDING_CUSTOM,
                                                     RECORDING_RAW);
    smoothaf_d1_context_clear(context);
    smoothaf_d1_copy_text(context->scene, sizeof(context->scene),
                          SMOOTHAF_D1_CONTEXT_SCENE);
    smoothaf_d1_copy_text(context->distance, sizeof(context->distance),
                          SMOOTHAF_D1_CONTEXT_EXTERNAL);
    smoothaf_d1_copy_text(context->lighting, sizeof(context->lighting),
                          SMOOTHAF_D1_CONTEXT_EXTERNAL);
    smoothaf_d1_copy_text(context->exposure, sizeof(context->exposure),
                          SMOOTHAF_D1_CONTEXT_EXTERNAL);
    smoothaf_d1_copy_text(context->roi, sizeof(context->roi), "64x64 central");
    smoothaf_d1_copy_text(context->metric, sizeof(context->metric),
                          smoothaf_vlog_metric == SMOOTHAF_METRIC_LAPLACIAN
                              ? "Laplacian" : "SAD");
    smoothaf_d1_copy_text(context->focus_state, sizeof(context->focus_state),
                          is_manual_focus() ? "manual" : "visual/AF");
    smoothaf_d1_copy_text(context->capture_mode, sizeof(context->capture_mode),
                          is_movie_mode() ? "Movie" : "LiveView");
    smoothaf_d1_copy_text(context->recording, sizeof(context->recording),
                          recording ? "REC ON" : "REC OFF");
    smoothaf_d1_copy_text(context->cadence, sizeof(context->cadence),
                          "100-120 ms");
    smoothaf_d1_copy_text(context->build_id, sizeof(context->build_id),
                          smoothaf_build_id_value());
}

static void smoothaf_d1_task(void)
{
    int score;
    int mean;
    int sad;
    int laplacian;
    int valid;
    int reason;
    uint32_t completed;
    uint32_t now;

    while (smoothaf_d1_series.status == SMOOTHAF_D1_STATUS_ACTIVE)
    {
        if (smoothaf_cancel || smoothaf_task_stop_requested ||
            smoothaf_d1_gate_cancelled(&smoothaf_d1_gate))
            break;
        now = (uint32_t)get_ms_clock();
        if (smoothaf_d1_next_due_ms &&
            (int32_t)(now - smoothaf_d1_next_due_ms) < 0)
        {
            msleep(20);
            continue;
        }
        smoothaf_d1_series.rec_class_current = smoothaf_movie_recording_class(
            RECORDING_H264, RECORDING_CUSTOM, RECORDING_RAW);
        if (smoothaf_d1_series.rec_class_current !=
            smoothaf_d1_series.rec_class_initial)
        {
            smoothaf_d1_series.integrity = 0;
            smoothaf_d1_series.status = SMOOTHAF_D1_STATUS_CONTEXT_INVALID;
            smoothaf_d1_series.ended_ms = now;
            break;
        }
        reason = smoothaf_d1_runtime_block_reason();
        if (reason)
        {
            smoothaf_last_block = reason;
            smoothaf_last_error = 1;
            smoothaf_d1_series_finish(&smoothaf_d1_series,
                                      SMOOTHAF_D1_STATUS_ERROR, now);
            break;
        }
        score = -1;
        mean = 0;
        sad = 0;
        laplacian = 0;
        valid = smoothaf_measure_with_metric(smoothaf_vlog_metric, &score,
                                             &mean, &sad, &laplacian);
        completed = (uint32_t)get_ms_clock();
        smoothaf_d1_last_timestamp_ms = completed;
        smoothaf_d1_last_score = score;
        smoothaf_d1_last_mean = mean;
        smoothaf_d1_last_valid = valid ? 1 : 0;
        smoothaf_last_score = valid ? score : -1;
        smoothaf_last_mean = mean;
        smoothaf_last_sad = sad;
        smoothaf_last_laplacian = laplacian;
        smoothaf_last_measure_valid = valid ? 1 : 0;
        smoothaf_last_block = valid ? SMOOTHAF_BLOCK_NONE : SMOOTHAF_BLOCK_FRAME;
        if (!smoothaf_d1_series_record_metric(
                &smoothaf_d1_series, smoothaf_d1_series.produced, completed,
                valid ? score : -1, mean, sad, laplacian, valid,
                valid && smoothaf_has_confidence(score, mean),
                SMOOTHAF_D1_OWNER_D1))
            break;
        if (smoothaf_d1_series.produced >= smoothaf_d1_series.requested)
        {
            smoothaf_d1_series_finish(&smoothaf_d1_series,
                                      SMOOTHAF_D1_STATUS_NORMAL, completed);
            break;
        }
        smoothaf_d1_next_due_ms = completed + smoothaf_d1_cadence_value();
    }
    if (smoothaf_d1_series.status == SMOOTHAF_D1_STATUS_ACTIVE)
        smoothaf_d1_series_cancel(&smoothaf_d1_series, (uint32_t)get_ms_clock());
    else if (!smoothaf_d1_series.end_published)
        smoothaf_d1_series_finish(&smoothaf_d1_series,
                                  smoothaf_d1_series.status,
                                  (uint32_t)get_ms_clock());
#if SMOOTHAF_OBSERVABILITY_ENABLED
    smoothaf_observability_end_context_best_effort();
#endif
    smoothaf_d1_active = 0;
    smoothaf_status = smoothaf_d1_series.status == SMOOTHAF_D1_STATUS_NORMAL
                    ? SMOOTHAF_STATUS_IDLE
                    : smoothaf_d1_series.status == SMOOTHAF_D1_STATUS_CANCELLED
                    ? SMOOTHAF_STATUS_CANCELLED : SMOOTHAF_STATUS_ERROR;
}

static void smoothaf_step_task(void)
{
    uint32_t start = (uint32_t)get_ms_clock();
    int score = -1;
    int mean = 0;
    int sad = 0;
    int laplacian = 0;
    int reason;
    smoothaf_status = SMOOTHAF_STATUS_MEASURING;
    reason = smoothaf_block_reason();
    if (reason)
    {
        smoothaf_last_block = reason;
        smoothaf_last_error = 1;
        smoothaf_status = SMOOTHAF_STATUS_ERROR;
        goto done;
    }
    if (!smoothaf_move(smoothaf_direction_value()))
    {
        smoothaf_last_error = 1;
        smoothaf_status = smoothaf_last_block ? SMOOTHAF_STATUS_ERROR
                                              : SMOOTHAF_STATUS_LENS_ERROR;
        goto done;
    }
    if (smoothaf_cancel)
    {
        smoothaf_status = SMOOTHAF_STATUS_CANCELLED;
        goto done;
    }
    msleep(smoothaf_post_move_settle_ms(smoothaf_post_move_settle));
    if (!smoothaf_measure(&score, &mean, &sad, &laplacian))
    {
        smoothaf_publish_measurement(-1, mean, sad, laplacian, 0,
                                     SMOOTHAF_MEASURE_ERROR);
        smoothaf_status = SMOOTHAF_STATUS_ERROR;
        goto done;
    }
    smoothaf_publish_measurement(score, mean, sad, laplacian, 1,
                                 smoothaf_has_confidence(score, mean)
                                 ? SMOOTHAF_MEASURE_OK : SMOOTHAF_MEASURE_LOW);
    smoothaf_status = smoothaf_has_confidence(score, mean)
                    ? SMOOTHAF_STATUS_IDLE : SMOOTHAF_STATUS_NO_CONFIDENCE;
done:
    smoothaf_last_time = (int)((uint32_t)get_ms_clock() - start);
}

static enum smoothaf_result smoothaf_normal_run(struct smoothaf_normal_af *normal,
                                                int initial_score, uint32_t *start)
{
    enum smoothaf_normal_action action;
    int direction;
    int step;
    int score;
    int stop;
    smoothaf_normal_af_init(normal, initial_score, smoothaf_search_direction,
                            smoothaf_test_step);
    action = smoothaf_normal_af_begin(normal);
    for (;;)
    {
        if (action == SMOOTHAF_NORMAL_LOCKED) return SMOOTHAF_RESULT_LOCKED;
        if (action == SMOOTHAF_NORMAL_LIMIT) return SMOOTHAF_RESULT_LIMIT;
        if (action == SMOOTHAF_NORMAL_NO_CONFIDENCE)
            return SMOOTHAF_RESULT_NO_CONFIDENCE;
        stop = smoothaf_search_abort(start);
        if (stop) return (enum smoothaf_result)stop;
        if (action == SMOOTHAF_NORMAL_STEP)
        {
            if (!smoothaf_normal_af_next_step(normal, &direction, &step) ||
                step != smoothaf_test_step) return SMOOTHAF_RESULT_LIMIT;
            if (!smoothaf_search_move(0, direction)) return SMOOTHAF_RESULT_LENS_ERROR;
            stop = smoothaf_search_abort(start);
            if (stop) return (enum smoothaf_result)stop;
        }
        if (!smoothaf_search_measure(0, &score)) return SMOOTHAF_RESULT_MEASURE_ERROR;
        stop = smoothaf_search_abort(start);
        if (stop) return (enum smoothaf_result)stop;
        action = smoothaf_normal_af_on_score(normal, score);
    }
}

static enum smoothaf_result smoothaf_adaptive_run(
        struct smoothaf_adaptive_hc *adaptive, int initial_score, uint32_t *start)
{
    enum smoothaf_adaptive_action action;
    struct smoothaf_adaptive_policy policy;
    int direction;
    int abstract_step;
    int score;
    int stop;
    smoothaf_adaptive_policy_default(&policy);
    policy.min_step = smoothaf_test_step;
    policy.initial_step = smoothaf_test_step;
    policy.max_step = smoothaf_test_step;
    smoothaf_adaptive_hc_init(adaptive, &policy, initial_score,
                              smoothaf_search_direction);
    action = smoothaf_adaptive_hc_begin(adaptive);
    for (;;)
    {
        if (action == SMOOTHAF_ADAPTIVE_LOCKED) return SMOOTHAF_RESULT_LOCKED;
        if (action == SMOOTHAF_ADAPTIVE_NO_PROGRESS ||
            action == SMOOTHAF_ADAPTIVE_LIMIT) return SMOOTHAF_RESULT_LIMIT;
        if (action == SMOOTHAF_ADAPTIVE_NO_CONFIDENCE)
            return SMOOTHAF_RESULT_NO_CONFIDENCE;
        stop = smoothaf_search_abort(start);
        if (stop) return (enum smoothaf_result)stop;
        if (action == SMOOTHAF_ADAPTIVE_STEP)
        {
            if (!smoothaf_adaptive_hc_next_step(adaptive, &direction,
                                                &abstract_step))
                return SMOOTHAF_RESULT_LIMIT;
            (void)abstract_step;
            if (!smoothaf_search_move(0, direction)) return SMOOTHAF_RESULT_LENS_ERROR;
            stop = smoothaf_search_abort(start);
            if (stop) return (enum smoothaf_result)stop;
        }
        if (!smoothaf_search_measure(0, &score)) return SMOOTHAF_RESULT_MEASURE_ERROR;
        stop = smoothaf_search_abort(start);
        if (stop) return (enum smoothaf_result)stop;
        action = smoothaf_adaptive_hc_on_score(adaptive, score);
    }
}

static void smoothaf_search_task(void)
{
#if SMOOTHAF_OBSERVABILITY_ENABLED
    smoothaf_observability_prepare_manual_context();
#endif
    uint32_t start = (uint32_t)get_ms_clock();
    struct smoothaf_adaptive_hc adaptive;
    struct smoothaf_normal_af normal;
    struct smoothaf_hc hc;
    int score = -1;
    int mean = 0;
    int sad = 0;
    int laplacian = 0;
    int reason;
    int use_adaptive = smoothaf_af_mode == SMOOTHAF_HC_ADAPTIVE;
    int use_normal = smoothaf_af_mode == SMOOTHAF_AF_NORMAL;
    enum smoothaf_result result = SMOOTHAF_RESULT_ERROR;
    smoothaf_test_session = 1;
    smoothaf_last_algorithm_valid = 0;
    smoothaf_last_algorithm_status = SMOOTHAF_STATUS_MEASURING;
    smoothaf_search_direction = smoothaf_test_direction_value();
    smoothaf_hc_init(&hc, 0, smoothaf_search_direction);
    smoothaf_status = SMOOTHAF_STATUS_MEASURING;
    smoothaf_last_commands = 0;
    smoothaf_last_reversals = 0;
    smoothaf_test_auto_result = SMOOTHAF_AUTO_INVALID;
    smoothaf_test_auto_commands = 0;
    smoothaf_test_auto_reversals = 0;
    smoothaf_test_auto_first_score = score;
    smoothaf_test_auto_opposite_score = 0;
    smoothaf_test_auto_first_delta = 0;
    smoothaf_test_auto_opposite_delta = 0;
    reason = smoothaf_block_reason();
    if (reason)
    {
        smoothaf_last_block = reason;
        smoothaf_last_error = 1;
        smoothaf_status = SMOOTHAF_STATUS_ERROR;
        goto done;
    }
    if (!smoothaf_measure_test(&score, &mean, &sad, &laplacian))
    {
        smoothaf_publish_measurement(-1, mean, sad, laplacian, 0,
                                     SMOOTHAF_MEASURE_ERROR);
        smoothaf_status = SMOOTHAF_STATUS_ERROR;
        goto done;
    }
    smoothaf_publish_measurement(score, mean, sad, laplacian, 1,
                                 smoothaf_has_confidence(score, mean)
                                 ? SMOOTHAF_MEASURE_OK : SMOOTHAF_MEASURE_LOW);
    if (!smoothaf_has_confidence(score, mean))
    {
        smoothaf_status = SMOOTHAF_STATUS_NO_CONFIDENCE;
        goto done;
    }
    if (smoothaf_test_direction == SMOOTHAF_TEST_DIRECTION_AUTO)
    {
        struct smoothaf_auto_probe_config probe_config;
        struct smoothaf_auto_probe probe;
        /* The probe is complete before the selected controller starts. */
        probe_config.first_direction = -1;
        probe_config.initial_score = score;
        probe_config.max_commands = SMOOTHAF_AUTO_MAX_COMMANDS;
        probe_config.max_reversals = SMOOTHAF_AUTO_MAX_REVERSALS;
        smoothaf_test_auto_result = smoothaf_auto_probe_run(
            &probe, &probe_config, smoothaf_auto_move, smoothaf_auto_measure,
            smoothaf_auto_abort, &start);
        smoothaf_test_auto_commands = probe.commands;
        smoothaf_test_auto_reversals = probe.reversals;
        smoothaf_test_auto_first_score = probe.first_score;
        smoothaf_test_auto_opposite_score = probe.opposite_score;
        smoothaf_test_auto_first_delta = probe.first_delta;
        smoothaf_test_auto_opposite_delta = probe.opposite_delta;
        smoothaf_last_commands = probe.commands;
        smoothaf_last_reversals = probe.reversals;
        if (smoothaf_test_auto_result == SMOOTHAF_AUTO_ABORTED)
        {
            result = smoothaf_cancel ? SMOOTHAF_RESULT_CANCELLED : SMOOTHAF_RESULT_ERROR;
            goto done;
        }
        if (probe.selected_direction == 0)
        {
            result = smoothaf_test_auto_result == SMOOTHAF_AUTO_LOW_CONFIDENCE
                   ? SMOOTHAF_RESULT_NO_CONFIDENCE : SMOOTHAF_RESULT_LIMIT;
            goto done;
        }
        smoothaf_search_direction = probe.selected_direction;
    }
    if (use_normal)
    {
        result = smoothaf_normal_run(&normal, score, &start);
        smoothaf_last_mode = SMOOTHAF_AF_NORMAL;
        smoothaf_last_phase = normal.phase;
        smoothaf_last_commands = normal.commands;
        smoothaf_last_reversals = normal.reversals;
        smoothaf_last_best = normal.best;
        smoothaf_last_focus_pos = normal.best_pos;
        smoothaf_last_algorithm_focus_pos = normal.best_pos;
        smoothaf_last_score = normal.current;
    }
    else if (use_adaptive)
    {
        result = smoothaf_adaptive_run(&adaptive, score, &start);
        smoothaf_last_mode = SMOOTHAF_HC_ADAPTIVE;
        smoothaf_last_phase = adaptive.phase;
        smoothaf_last_commands = adaptive.commands;
        smoothaf_last_reversals = adaptive.reversals;
        smoothaf_last_best = adaptive.best;
        smoothaf_last_focus_pos = adaptive.best_pos;
        smoothaf_last_algorithm_focus_pos = adaptive.best_pos;
        smoothaf_last_score = adaptive.current;
    }
    else
    {
        result = smoothaf_hc_run(&hc, score, smoothaf_search_direction,
                                 smoothaf_search_move, smoothaf_search_measure,
                                 smoothaf_search_abort, &start);
        smoothaf_last_mode = SMOOTHAF_HC_LEGACY;
        smoothaf_last_phase = hc.local_max ? 2 : 0;
        smoothaf_last_commands = hc.commands;
        smoothaf_last_reversals = hc.reversals;
        smoothaf_last_best = hc.best;
        smoothaf_last_focus_pos = hc.best_pos;
        smoothaf_last_algorithm_focus_pos = hc.best_pos;
        smoothaf_last_score = hc.current;
    }
    smoothaf_status = smoothaf_status_from_result(result);
    smoothaf_last_algorithm_valid = 1;
    smoothaf_last_algorithm_status = smoothaf_status;
    smoothaf_physical_movement_state = result == SMOOTHAF_RESULT_LENS_ERROR
                                    ? SMOOTHAF_MOVEMENT_FAILED
                                    : SMOOTHAF_MOVEMENT_COMPLETE;
    if (result == SMOOTHAF_RESULT_LENS_ERROR ||
        result == SMOOTHAF_RESULT_MEASURE_ERROR ||
        result == SMOOTHAF_RESULT_TIMEOUT || result == SMOOTHAF_RESULT_ERROR)
        smoothaf_last_error = 1;
done:
    smoothaf_last_time = (int)((uint32_t)get_ms_clock() - start);
    smoothaf_af_overlay_publish(SMOOTHAF_VLOG_AF_BLOCK_NONE);
    if (result == SMOOTHAF_RESULT_LENS_ERROR || result == SMOOTHAF_RESULT_MEASURE_ERROR ||
        result == SMOOTHAF_RESULT_ERROR)
        smoothaf_physical_movement_state = SMOOTHAF_MOVEMENT_FAILED;
    smoothaf_af_overlay_publish(SMOOTHAF_VLOG_AF_BLOCK_NONE);
    smoothaf_log_event_extended(SMOOTHAF_LOG_TASK_END, result,
                                smoothaf_last_best, smoothaf_last_focus_pos,
                                smoothaf_last_commands, smoothaf_last_reversals);
    smoothaf_telemetry_update(smoothaf_last_score, smoothaf_last_time,
                              smoothaf_search_direction, smoothaf_test_step,
                              smoothaf_status, smoothaf_last_error,
                              smoothaf_last_block);
    smoothaf_test_session = 0;
}

/* The scan runs under the same exclusive owner, STOP generation and
 * command reservation as a focus test. Never chase a mechanical endpoint. */
static int smoothaf_scan_wait(int ms)
{
    while (ms>0) {
        if (smoothaf_scan_block() || smoothaf_authorization_expired(&smoothaf_authorization)) return 0;
        int slice=ms>20?20:ms;
        msleep(slice);
        ms-=slice;
    }
    return !smoothaf_scan_block() && !smoothaf_authorization_expired(&smoothaf_authorization);
}

static int smoothaf_scan_plane(int index)
{
    struct saf_scene *s=&smoothaf_scene;
    struct saf_plane *plane=&s->bank[index];
    for (int j=0;j<(smoothaf_scan_total==1?21:5);j++) {
        if (!smoothaf_scan_wait(j?90:160)) return 0;
        struct vram_info *v=get_yuv422_vram();
        if (!v) return 0;
        struct smoothaf_measurement_frame f={v->vram,v->width,v->height,v->pitch};
        if (!index && !j) {s->width=f.width; s->height=f.height;}
        if (s->width!=f.width || s->height!=f.height || !saf_capture(&f,&s->frame)) return 0;
        if (!j) { *plane=s->frame; plane->focus_pos=lens_info.focus_pos; }
        else saf_accumulate(plane,&s->frame,j);
    }
    s->stable=0;
    for (int i=0;i<63;i++) s->stable+=plane->cell[i].variation<=14;
    return s->stable>=32;
}

static void smoothaf_scan_task(void)
{
    const int radius=smoothaf_scan_total/2;
    int ok=0;
    if (!smoothaf_authorization_begin_episode(&smoothaf_authorization)) goto done;
    smoothaf_test_session=1;
    for (smoothaf_scan_seconds=5;smoothaf_scan_seconds>0;smoothaf_scan_seconds--)
        if (!smoothaf_scan_wait(1000)) goto stop;
    smoothaf_scene.count=0;
    smoothaf_scan_progress=0;
    if (!smoothaf_scan_plane(0)) goto stop;
    smoothaf_scan_progress=1;
    for (int direction=-1;direction<=1;direction+=2) {
        for (int i=0;i<radius;i++) {
            if (!smoothaf_move_with_step(direction,2)) goto rejected;
            if (!smoothaf_scan_plane(smoothaf_scan_progress)) goto stop;
            smoothaf_scan_progress++;
        }
        for (int i=0;i<radius;i++) {
            if (!smoothaf_move_with_step(-direction,2)) goto rejected;
            if (!smoothaf_scan_wait(100)) goto stop;
        }
    }
    ok=1;
    goto publish;
rejected:
    /* The driver does not distinguish an end stop from a communication
     * failure. Do not send any more commands after rejection. Retain only
     * complete planes if authorization and camera state are still safe. */
    if (!smoothaf_scan_block() && !smoothaf_authorization_expired(&smoothaf_authorization) &&
        smoothaf_scan_progress && smoothaf_last_lens_called && !smoothaf_last_block) ok=2;
    else goto stop;
publish:
    smoothaf_scene.count=smoothaf_scan_progress;
    smoothaf_scene.target=smoothaf_scene.candidate=-1;
    smoothaf_scene.prior_size=0;
    smoothaf_scene.missing=1;
    smoothaf_scene.missing_streak=0;
    smoothaf_scene.uncertain_streak=0;
    smoothaf_scene.streak=smoothaf_scene.have_previous=smoothaf_scene.product=0;
    smoothaf_bg_use=1;
stop:
    smoothaf_test_session=0;
    smoothaf_authorization_end_episode(&smoothaf_authorization);
done:
    smoothaf_scan_seconds=0;
    smoothaf_status=ok?SMOOTHAF_STATUS_IDLE:SMOOTHAF_STATUS_CANCELLED;
    smoothaf_scan_status=ok?ok:-1;
    smoothaf_scan_active=0;
}

static void smoothaf_task_entry(void *arg)
{
    int task_id = (int)(intptr_t)arg;
    switch (task_id)
    {
        case SMOOTHAF_TASK_MEASURE: smoothaf_measure_task(); break;
        case SMOOTHAF_TASK_STEP: smoothaf_step_task(); break;
        case SMOOTHAF_TASK_SCAN: smoothaf_scan_task(); break;
        case SMOOTHAF_TASK_SEARCH: smoothaf_search_task(); break;
        case SMOOTHAF_TASK_MONITOR: smoothaf_monitor_task(); break;
        case SMOOTHAF_TASK_D1: smoothaf_d1_task(); break;
        default: break;
    }
    if (task_id == SMOOTHAF_TASK_MONITOR)
        smoothaf_d1_gate_set_episode(&smoothaf_d1_gate, 0);
#if SMOOTHAF_OBSERVABILITY_ENABLED
    smoothaf_observability_end_context_best_effort();
#endif
    smoothaf_d1_end_task_owner(task_id);
    if (smoothaf_tracking_preset_pending) smoothaf_tracking_preset_apply();
    smoothaf_session_finished_ms = (uint32_t)get_ms_clock();
    if (smoothaf_lock())
    {
        smoothaf_task_running = 0;
        smoothaf_task_stop_requested = 0;
        smoothaf_task_exited = 1;
        smoothaf_unlock();
    }
    else
    {
        smoothaf_task_running = 0;
        smoothaf_task_stop_requested = 0;
        smoothaf_task_exited = 1;
    }
}

static int smoothaf_export_busy(void)
{
    return smoothaf_monitor_deinit || smoothaf_task_running || !smoothaf_task_exited ||
           smoothaf_monitor_task_requested || smoothaf_monitor.enabled ||
           RECORDING_H264 || RECORDING_CUSTOM || RECORDING_RAW;
}

/* Called only by the FIO worker. Export Pending Log drains after STOP and closes
 * the file. A failed batch stays in RAM until an explicit user retry. */
static void smoothaf_fio_tick(void)
{
    int saving = smoothaf_save_status == SMOOTHAF_SAVE_SAVING;
    smoothaf_persist_logger_sync_config();
    if (saving)
    {
        if (smoothaf_export_busy())
        {
            smoothaf_log_fio_set_enabled(&smoothaf_persist_fio, false);
            smoothaf_save_status = SMOOTHAF_SAVE_BUSY;
            return;
        }
        smoothaf_log_fio_request_enabled(&smoothaf_persist_fio, true);
        smoothaf_log_fio_request_close(&smoothaf_persist_fio);
    }
    smoothaf_log_fio_service(&smoothaf_persist_fio, &smoothaf_persist_log,
                             &smoothaf_persist_batch);
    if (smoothaf_persist_fio.enabled && (smoothaf_persist_fio.last_error < 0 ||
        (smoothaf_persist_fio.flush_pending && smoothaf_persist_log.consumer_pending)))
    {
        smoothaf_logger_fio_enabled = 0;
        /* Preserve the saved choice. The effective writer stays off until a retry. */
        smoothaf_log_fio_set_enabled(&smoothaf_persist_fio, false);
        smoothaf_save_status = SMOOTHAF_SAVE_ERROR;
    }
    else if (saving && smoothaf_log_fio_is_quiescent(&smoothaf_persist_fio) &&
             !smoothaf_persist_log.consumer_pending &&
             smoothaf_persist_log_is_empty(&smoothaf_persist_log))
        smoothaf_save_status = SMOOTHAF_SAVE_SAVED;
    smoothaf_persist_logger_record_fio_errors();
}

static void smoothaf_fio_task(void *arg)
{
    (void)arg;
    smoothaf_fio_task_running = 1;
    smoothaf_fio_task_exited = 0;
    while (!smoothaf_fio_shutdown_requested) {
        smoothaf_fio_tick();
        msleep(20);
    }
    /* The consumer owns shutdown. Give already-accepted RAM records a bounded
     * final service window, without making STOP/deinit wait for FIO from
     * the caller or introducing an unbounded card-I/O loop. */
    if (smoothaf_log_fio_is_enabled(&smoothaf_persist_fio) ||
        smoothaf_persist_fio.current_file)
    {
        uint32_t pass;
        smoothaf_log_fio_request_flush(&smoothaf_persist_fio);
        for (pass = 0; pass < SMOOTHAF_FIO_DRAIN_PASSES; ++pass)
        {
            smoothaf_fio_shutdown_passes++;
            if (smoothaf_persist_log_is_empty(&smoothaf_persist_log) &&
                !smoothaf_persist_log.consumer_pending)
                break;
            if (!smoothaf_log_fio_service(&smoothaf_persist_fio,
                                          &smoothaf_persist_log,
                                          &smoothaf_persist_batch))
                break;
            if (smoothaf_persist_fio.last_error < 0)
                break;
        }
        smoothaf_log_fio_set_enabled(&smoothaf_persist_fio, false);
    }
    smoothaf_fio_task_running = 0;
    smoothaf_fio_task_exited = 1;
}

static int smoothaf_start_fio_task(void)
{
    struct task *task;
    if (smoothaf_fio_task_running || smoothaf_fio_task_starting) return 1;
    smoothaf_fio_task_starting = 1;
    smoothaf_runtime_stage = SMOOTHAF_RUNTIME_STAGE_FIO_TASK;
    smoothaf_fio_task_created = 1;
    smoothaf_fio_task_exited = 0;
    smoothaf_runtime_increment(&smoothaf_runtime_fio_task_create_count);
    task = task_create("smoothaf_fio", SMOOTHAF_FIO_TASK_PRIORITY,
                       SMOOTHAF_FIO_TASK_STACK, smoothaf_fio_task, NULL);
    if (!task || (((uintptr_t)task) & 1)) {
        smoothaf_runtime_last_fio_task_create_result = task ? 3 : 2;
        if (smoothaf_runtime_first_fio_task_create_result == SMOOTHAF_RUNTIME_RESULT_NOT_CALLED)
            smoothaf_runtime_first_fio_task_create_result = task ? 3 : 2;
        smoothaf_runtime_fio_task_handle = (uintptr_t)task;
        smoothaf_runtime_fio_failed = 1;
        smoothaf_runtime_increment(&smoothaf_runtime_fio_task_create_failures);
        smoothaf_runtime_note_error(SMOOTHAF_RUNTIME_ERROR_FIO_TASK,
                                    task ? 3 : 2,
                                    SMOOTHAF_RUNTIME_STAGE_FIO_TASK);
        smoothaf_fio_task_created = 0;
        smoothaf_fio_task_running = 0;
        smoothaf_fio_task_exited = 1;
        smoothaf_fio_task_starting = 0;
        return 0;
    }
    smoothaf_runtime_last_fio_task_create_result = 1;
    if (smoothaf_runtime_first_fio_task_create_result == SMOOTHAF_RUNTIME_RESULT_NOT_CALLED)
        smoothaf_runtime_first_fio_task_create_result = 1;
    smoothaf_runtime_fio_task_handle = (uintptr_t)task;
    smoothaf_runtime_fio_failed = 0;
    smoothaf_runtime_stage = SMOOTHAF_RUNTIME_STAGE_READY;
    smoothaf_fio_task_starting = 0;
    return 1;
}

static int smoothaf_is_task_running(void)
{
    return smoothaf_task_running;
}

static int smoothaf_start_task(int task_id, int requires_enable)
{
    struct task *task;
    int d1_owner_acquired = 0;
    if (task_id == SMOOTHAF_TASK_D1)
    {
        d1_owner_acquired = 1; /* D1 series_start acquired the shared gate. */
    }
    else if (task_id != SMOOTHAF_TASK_MONITOR)
    {
        if (!smoothaf_d1_start_task_owner(task_id))
        {
            smoothaf_last_block = SMOOTHAF_BLOCK_BUSY;
            smoothaf_last_error = 1;
            return 0;
        }
        d1_owner_acquired = smoothaf_d1_owner_for_task(task_id) !=
                            SMOOTHAF_D1_OWNER_NONE;
    }
    if (!smoothaf_lock())
    {
        if (d1_owner_acquired) smoothaf_d1_end_task_owner(task_id);
        smoothaf_last_block = SMOOTHAF_BLOCK_SEMAPHORE;
        smoothaf_last_error = 1;
        return 0;
    }
    if ((requires_enable && !smoothaf_can_start(smoothaf_enabled,
                                                 smoothaf_task_running)) ||
        (!requires_enable && smoothaf_task_running))
    {
        smoothaf_unlock();
        if (d1_owner_acquired) smoothaf_d1_end_task_owner(task_id);
        return 0;
    }
    if (!smoothaf_task_reserve(&smoothaf_task_running, &smoothaf_task_exited))
    {
        smoothaf_unlock();
        if (d1_owner_acquired) smoothaf_d1_end_task_owner(task_id);
        return 0;
    }
    smoothaf_session_finished_ms = 0;
    smoothaf_cancel = 0;
    smoothaf_last_error = 0;
    smoothaf_last_block = SMOOTHAF_BLOCK_NONE;
    smoothaf_last_lens_called = 0;
    smoothaf_last_lens_return = 0;
    smoothaf_unlock();
    task = task_create("smoothaf_task", SMOOTHAF_TASK_PRIORITY, SMOOTHAF_TASK_STACK,
                       smoothaf_task_entry, (void *)(intptr_t)task_id);
    smoothaf_runtime_increment(&smoothaf_runtime_task_create_count);
    if (!task || (((uintptr_t)task) & 1))
    {
        smoothaf_runtime_last_task_create_result = task ? 3 : 2;
        smoothaf_runtime_task_handle = (uintptr_t)task;
        if (smoothaf_runtime_first_task_create_result == SMOOTHAF_RUNTIME_RESULT_NOT_CALLED)
            smoothaf_runtime_first_task_create_result = task ? 3 : 2;
        smoothaf_runtime_increment(&smoothaf_runtime_task_create_failures);
        smoothaf_runtime_stage = SMOOTHAF_RUNTIME_STAGE_TASK_CREATE;
        smoothaf_runtime_note_error(SMOOTHAF_RUNTIME_ERROR_TASK_CREATE,
                                    task ? 3 : 2,
                                    SMOOTHAF_RUNTIME_STAGE_TASK_CREATE);
        smoothaf_task_create_failed(&smoothaf_task_running,
                                    &smoothaf_task_exited);
        smoothaf_session_finished_ms = (uint32_t)get_ms_clock();
        smoothaf_last_block = SMOOTHAF_BLOCK_TASK_CREATE;
        smoothaf_last_error = 1;
        smoothaf_status = SMOOTHAF_STATUS_ERROR;
        if (d1_owner_acquired) smoothaf_d1_end_task_owner(task_id);
        return 0;
    }
    smoothaf_runtime_last_task_create_result = 1;
    smoothaf_runtime_task_handle = (uintptr_t)task;
    if (smoothaf_runtime_first_task_create_result == SMOOTHAF_RUNTIME_RESULT_NOT_CALLED)
        smoothaf_runtime_first_task_create_result = 1;
    smoothaf_runtime_stage = SMOOTHAF_RUNTIME_STAGE_TASK_RUNNING;
    return 1;
}

static uint32_t smoothaf_d1_owner_for_task(int task_id)
{
    switch (task_id)
    {
        case SMOOTHAF_TASK_MONITOR: return SMOOTHAF_D1_OWNER_MONITOR;
            case SMOOTHAF_TASK_STEP: return SMOOTHAF_D1_OWNER_MEASUREMENT;
        case SMOOTHAF_TASK_SCAN:
        case SMOOTHAF_TASK_SEARCH: return SMOOTHAF_D1_OWNER_FOCUS_TEST;
        case SMOOTHAF_TASK_MEASURE: return SMOOTHAF_D1_OWNER_MEASUREMENT;
        case SMOOTHAF_TASK_D1: return SMOOTHAF_D1_OWNER_D1;
        default: return SMOOTHAF_D1_OWNER_NONE;
    }
}

static int smoothaf_d1_start_task_owner(int task_id)
{
    int reason = SMOOTHAF_D1_REJECT_NONE;
    smoothaf_d1_reject_reason = SMOOTHAF_D1_REJECT_NONE;
    if (task_id == SMOOTHAF_TASK_MONITOR)
        return 1; /* monitor ownership is acquired before monitor_start() */
    smoothaf_d1_sync_stop_state();
    if (task_id == SMOOTHAF_TASK_SEARCH || task_id == SMOOTHAF_TASK_SCAN)
    {
        if (!smoothaf_d1_gate_start_focus_test(&smoothaf_d1_gate, &reason))
        {
            smoothaf_d1_reject_reason = reason;
            return 0;
        }
        return 1;
    }
    if (task_id == SMOOTHAF_TASK_STEP || task_id == SMOOTHAF_TASK_MEASURE)
    {
        if (!smoothaf_d1_gate_start_measurement(
                &smoothaf_d1_gate, SMOOTHAF_D1_OWNER_MEASUREMENT, &reason))
        {
            smoothaf_d1_reject_reason = reason;
            return 0;
        }
        return 1;
    }
    return 1;
}

static void smoothaf_d1_end_task_owner(int task_id)
{
    uint32_t owner = smoothaf_d1_owner_for_task(task_id);
    if (owner == SMOOTHAF_D1_OWNER_NONE) return;
    if (!smoothaf_d1_gate_end(&smoothaf_d1_gate, owner))
        smoothaf_d1_gate_end_urgent(&smoothaf_d1_gate, owner);
}

/* A queued Measure must not stay WAITING after its consumer disappears. */
static void smoothaf_cancel_pending_measure(void)
{
    if (!smoothaf_measure_requested) return;
    smoothaf_measure_requested = 0;
    smoothaf_last_measure_code = SMOOTHAF_MEASURE_ERROR;
    smoothaf_last_measure_valid = 0;
    smoothaf_last_error = 1;
    smoothaf_last_block = SMOOTHAF_BLOCK_CANCELLED;
    smoothaf_status = SMOOTHAF_STATUS_CANCELLED;
}

static MENU_SELECT_FUNC(smoothaf_save_log_select)
{
    if (smoothaf_save_status == SMOOTHAF_SAVE_SAVING) return;
    if (smoothaf_export_busy() || smoothaf_logger_fio_enabled ||
        !smoothaf_log_fio_is_quiescent(&smoothaf_persist_fio))
    {
        smoothaf_save_status = SMOOTHAF_SAVE_BUSY;
        return;
    }
    if (!smoothaf_persist_log.consumer_pending &&
        smoothaf_persist_log_is_empty(&smoothaf_persist_log))
    {
        smoothaf_save_status = SMOOTHAF_SAVE_EMPTY;
        return;
    }
    smoothaf_save_status = SMOOTHAF_SAVE_SAVING;
    if (!smoothaf_fio_task_created && !smoothaf_start_fio_task())
        smoothaf_save_status = SMOOTHAF_SAVE_TASK_FAILED;
}

static MENU_UPDATE_FUNC(smoothaf_save_log_update)
{
    switch (smoothaf_save_status)
    {
        case SMOOTHAF_SAVE_SAVING: MENU_SET_VALUE("SAVING"); break;
        case SMOOTHAF_SAVE_SAVED:
            if (!smoothaf_persist_log_is_empty(&smoothaf_persist_log) ||
                smoothaf_persist_log.consumer_pending)
            {
                MENU_SET_VALUE("NEW DATA");
                break;
            }
            MENU_SET_VALUE("%s %03d",
                smoothaf_persist_log_get_dropped(&smoothaf_persist_log) ? "DROPS" : "CLOSED",
                (int)smoothaf_persist_fio.file_index);
            break;
        case SMOOTHAF_SAVE_BUSY: MENU_SET_VALUE("BUSY"); break;
        case SMOOTHAF_SAVE_ERROR: MENU_SET_VALUE("ERROR %d", smoothaf_persist_fio.last_error); break;
        case SMOOTHAF_SAVE_EMPTY: MENU_SET_VALUE("EMPTY"); break;
        case SMOOTHAF_SAVE_TASK_FAILED: MENU_SET_VALUE("TASK ERROR"); break;
        default: MENU_SET_VALUE("SET"); break;
    }
}

static MENU_UPDATE_FUNC(smoothaf_logger_preference_update)
{
    MENU_SET_VALUE("%s%s", smoothaf_logger_enabled ? "ON" : "OFF",
                   (smoothaf_logger_enabled ? 1 : 0) != smoothaf_logger_effective ? " PENDING" : "");
    MENU_SET_HELP("Logging changes apply after the current episode finishes.");
}

static void smoothaf_logging_changed(void)
{
    if (smoothaf_save_status==SMOOTHAF_SAVE_ERROR && smoothaf_fio_preference)
        smoothaf_save_status=SMOOTHAF_SAVE_IDLE;
    if (smoothaf_monitor.enabled && !smoothaf_logger_enabled && smoothaf_logger_effective)
        return; /* Let the owner publish SESSION_END before stopping SD writes. */
    if (!smoothaf_monitor.enabled && !smoothaf_monitor_task_requested && !smoothaf_is_task_running())
        smoothaf_logger_effective = smoothaf_logger_enabled ? 1 : 0;
    smoothaf_logger_fio_enabled = smoothaf_fio_preference && smoothaf_monitor.enabled &&
        smoothaf_logger_effective;
    smoothaf_persist_logger_sync_config();
    if (smoothaf_logger_fio_enabled && smoothaf_logger_enabled &&
        !smoothaf_fio_task_running && !smoothaf_fio_task_created &&
        !smoothaf_monitor_deinit && !smoothaf_start_fio_task())
    {
        smoothaf_logger_fio_enabled = 0;
        smoothaf_last_error = 1;
        smoothaf_last_block = SMOOTHAF_BLOCK_TASK_CREATE;
    }
}

static MENU_SELECT_FUNC(smoothaf_persist_logger_config_select)
{
    if (smoothaf_save_status == SMOOTHAF_SAVE_SAVING) return;
    /* A custom .select replaces Legacy's automatic .priv toggle. */
    if (!smoothaf_logger_config_toggle(priv, delta, menu_numeric_toggle)) return;
    smoothaf_logging_changed();
}

static int smoothaf_log_mode(void)
{
    if (!smoothaf_logger_enabled) return smoothaf_debug_logging || smoothaf_fio_preference ? 4 : 0;
    if (!smoothaf_fio_preference) return smoothaf_debug_logging ? 4 : 1;
    return smoothaf_debug_logging ? 3 : 2;
}

static MENU_SELECT_FUNC(smoothaf_logging_select)
{
    if (smoothaf_save_status==SMOOTHAF_SAVE_SAVING) return;
    int mode=smoothaf_log_mode();
    if (mode==4) mode=delta<0 ? 0 : 3;
    menu_numeric_toggle(&mode, delta, 0, 3);
    smoothaf_logger_enabled=mode!=0;
    smoothaf_fio_preference=mode>=2;
    smoothaf_debug_logging=mode==3;
    smoothaf_log_set_enabled(&smoothaf_log,smoothaf_debug_logging);
    smoothaf_logging_changed();
}

static MENU_UPDATE_FUNC(smoothaf_logging_update)
{
    static const char *const names[]={"OFF","RAM Only","Auto Save","Diagnostic","Custom"};
    int mode=smoothaf_log_mode();
    static const char *const hints[]={"AF and debug logs off.","AF events in RAM; export after STOP.","AF events saved to SD during monitoring.","Auto Save plus debug history in RAM.","Custom advanced logging settings."};
    MENU_SET_VALUE("%s",names[mode]);
    MENU_SET_HELP("%s",hints[mode]);
}

static const char *smoothaf_log_status(void)
{
    if (smoothaf_save_status==SMOOTHAF_SAVE_SAVING) return "SAVING";
    if ((smoothaf_save_status==SMOOTHAF_SAVE_ERROR && !smoothaf_persist_fio.current_file) || smoothaf_persist_fio.last_error<0 ||
        (smoothaf_monitor.enabled && smoothaf_logger_enabled && smoothaf_logger_effective &&
         smoothaf_fio_preference && !smoothaf_logger_fio_enabled)) return "ERR";
    if (smoothaf_persist_log_get_fill(&smoothaf_persist_log)>=SMOOTHAF_LOG_BUF_ENTRIES-3) return "FULL";
    if (smoothaf_persist_log_get_dropped(&smoothaf_persist_log)) return "DROP";
    if (!!smoothaf_logger_enabled!=smoothaf_logger_effective) return "PENDING";
    if (smoothaf_persist_fio.enabled && !smoothaf_logger_fio_enabled) return "CLOSING";
    if (!smoothaf_logger_effective) return smoothaf_debug_logging ? "DBG RAM" : "OFF";
    if (!smoothaf_monitor.enabled) return smoothaf_persist_log_is_empty(&smoothaf_persist_log) ? "READY" : "RAM";
    if (!smoothaf_logger_fio_enabled) return smoothaf_debug_logging ? "DBG RAM" : "RAM";
    if (!smoothaf_persist_fio.enabled || !smoothaf_persist_fio.current_file) return "PENDING";
    return smoothaf_debug_logging ? "DBG SD" : "SD";
}

static MENU_UPDATE_FUNC(smoothaf_log_status_update)
{
    const char *state=smoothaf_log_status();
    MENU_SET_VALUE("%s",state);
    if (!strcmp(state,"SD") || !strcmp(state,"DBG SD")) MENU_SET_HELP("SD file open; AF events are being saved.");
    else if (!strcmp(state,"ERR")) MENU_SET_HELP("Log error; check SD and Logs > Storage.");
    else if (!strcmp(state,"FULL")) MENU_SET_HELP("RAM log almost full; export after STOP.");
    else if (!strcmp(state,"DROP")) MENU_SET_HELP("Events lost; check Logs > Storage.");
    else if (!strcmp(state,"READY")) MENU_SET_HELP("Logging ready; start monitoring.");
    else if (!strcmp(state,"RAM")) MENU_SET_HELP("AF events in RAM; export after STOP.");
    else if (!strcmp(state,"DBG RAM")) MENU_SET_HELP("Debug in RAM; check Logs > Log Diagnostics.");
    else if (!strcmp(state,"OFF")) MENU_SET_HELP("Logging is off.");
    else MENU_SET_HELP("Log change or save in progress; wait.");
}

static MENU_UPDATE_FUNC(smoothaf_log_file_update)
{
    if (smoothaf_persist_fio.current_file)
        MENU_SET_VALUE("SMTH%03d.LOG",(int)smoothaf_persist_fio.file_index);
    else MENU_SET_VALUE("--");
}

static int smoothaf_d1_runtime_block_reason(void)
{
    if (smoothaf_cancel || smoothaf_task_stop_requested)
        return SMOOTHAF_BLOCK_CANCELLED;
    if (smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS ||
        smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_ACTIVE ||
        smoothaf_vlog_af.continuous_armed ||
        smoothaf_vlog_af.automatic_rearm_armed)
        return SMOOTHAF_BLOCK_BUSY;
    /* D1 is stationary.  MF/CAF are movement exclusions, not image-read
     * exclusions; retain only the competing-controller and frame/mode checks. */
    if (is_follow_focus_active()) return SMOOTHAF_BLOCK_FOLLOW_FOCUS;
    if (is_rack_focus_enabled()) return SMOOTHAF_BLOCK_RACK_FOCUS;
    if (is_focus_stack_enabled()) return SMOOTHAF_BLOCK_FOCUS_STACK;
    return smoothaf_measure_block_reason(1);
}

static int smoothaf_d1_gate_reason(void)
{
    if (smoothaf_cancel || smoothaf_task_stop_requested)
        return SMOOTHAF_D1_REJECT_STOP;
    if (smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS ||
        smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_ACTIVE ||
        smoothaf_vlog_af.continuous_armed ||
        smoothaf_vlog_af.automatic_rearm_armed)
        return SMOOTHAF_D1_REJECT_BUSY;
    if (smoothaf_d1_runtime_block_reason())
        return SMOOTHAF_D1_REJECT_INVALID;
    return SMOOTHAF_D1_REJECT_NONE;
}

static MENU_SELECT_FUNC(smoothaf_d1_select)
{
    struct smoothaf_d1_context context;
    int reason = smoothaf_d1_gate_reason();
    uint32_t now;
    uint32_t block_reason = smoothaf_d1_runtime_block_reason();
    if (reason != SMOOTHAF_D1_REJECT_NONE || smoothaf_d1_active ||
        smoothaf_is_task_running() || !smoothaf_task_exited)
    {
        smoothaf_d1_reject_reason = reason ? reason : SMOOTHAF_D1_REJECT_BUSY;
        smoothaf_last_block = block_reason ? (int)block_reason : SMOOTHAF_BLOCK_BUSY;
        smoothaf_last_error = 1;
        return;
    }
    smoothaf_d1_sync_stop_state();
    if (smoothaf_d1_gate.state.stop_requested)
    {
        smoothaf_d1_reject_reason = SMOOTHAF_D1_REJECT_STOP;
        smoothaf_last_block = SMOOTHAF_BLOCK_CANCELLED;
        smoothaf_last_error = 1;
        return;
    }
    smoothaf_d1_context_prepare(&context);
    now = (uint32_t)get_ms_clock();
    if (smoothaf_d1_series_id >= SMOOTHAF_D1_LOG_ID_MAX)
        smoothaf_d1_series_id = 1;
    else
        smoothaf_d1_series_id++;
    if (!smoothaf_d1_series_start(&smoothaf_d1_series, &smoothaf_d1_gate,
                                  smoothaf_d1_series_id, now,
                                  SMOOTHAF_D1_MAX_SAMPLES, &context,
                                  smoothaf_d1_publish_start,
                                  smoothaf_d1_publish_context,
                                   smoothaf_d1_publish_context_aux,
                                   smoothaf_d1_publish_sample,
                                  smoothaf_d1_publish_end, &smoothaf_d1_series, &reason))
    {
        smoothaf_d1_reject_reason = reason;
        smoothaf_last_block = SMOOTHAF_BLOCK_BUSY;
        smoothaf_last_error = 1;
        return;
    }
    if (smoothaf_d1_series.status != SMOOTHAF_D1_STATUS_ACTIVE)
    {
        if (!smoothaf_d1_series.end_published)
            smoothaf_d1_series_finish(&smoothaf_d1_series,
                                      SMOOTHAF_D1_STATUS_ERROR, now);
        smoothaf_d1_reject_reason = SMOOTHAF_D1_REJECT_INVALID;
        smoothaf_last_block = SMOOTHAF_BLOCK_FRAME;
        smoothaf_last_error = 1;
        smoothaf_d1_active = 0;
        return;
    }
#if SMOOTHAF_OBSERVABILITY_ENABLED
    if (++smoothaf_observability_generation_counter == 0)
        smoothaf_observability_generation_counter = 1u;
    smoothaf_observability_begin_context(
        SMOOTHAF_OBS_IDENTITY_D1, smoothaf_observability_generation_counter,
        smoothaf_observability_next_wire_id());
#endif
    smoothaf_d1_series.rec_class_initial = smoothaf_movie_recording_class(
        RECORDING_H264, RECORDING_CUSTOM, RECORDING_RAW);
    smoothaf_d1_series.rec_class_current = smoothaf_d1_series.rec_class_initial;
    smoothaf_d1_active = 1;
    smoothaf_d1_next_due_ms = now;
    smoothaf_d1_reject_reason = SMOOTHAF_D1_REJECT_NONE;
    smoothaf_status = SMOOTHAF_STATUS_MEASURING;
    smoothaf_task_stop_requested = 0;
    smoothaf_cancel = 0;
    if (!smoothaf_start_task(SMOOTHAF_TASK_D1, 0))
    {
        if (smoothaf_d1_series.status != SMOOTHAF_D1_STATUS_IDLE)
            smoothaf_d1_series_finish(&smoothaf_d1_series,
                                      SMOOTHAF_D1_STATUS_ERROR,
                                      (uint32_t)get_ms_clock());
        smoothaf_d1_active = 0;
        smoothaf_last_block = SMOOTHAF_BLOCK_TASK_CREATE;
        smoothaf_last_error = 1;
    }
}

static MENU_UPDATE_FUNC(smoothaf_d1_status_update)
{
    MENU_SET_VALUE("%s %d/%d", smoothaf_d1_active ? "ACTIVE" :
                   smoothaf_d1_series.status == SMOOTHAF_D1_STATUS_NORMAL ? "OK" :
                   smoothaf_d1_series.status == SMOOTHAF_D1_STATUS_CANCELLED ? "CANCEL" :
                   smoothaf_d1_series.status == SMOOTHAF_D1_STATUS_CONTEXT_INVALID ? "CONTEXT" :
                   smoothaf_d1_series.status == SMOOTHAF_D1_STATUS_ERROR ? "ERROR" : "IDLE",
                   (int)smoothaf_d1_series.produced, (int)smoothaf_d1_series.requested);
    MENU_SET_HELP("id=%u cadence=%ums ts=%ums score=%d mean=%d valid=%d coll=%d pub=%d/%d drops=%u errors=%u gaps=%u partial=%u foreign=%u block=%d reject=%d",
                  (unsigned)smoothaf_d1_series.id,
                  (unsigned)smoothaf_d1_cadence_value(),
                  (unsigned)smoothaf_d1_last_timestamp_ms,
                  (int)smoothaf_d1_last_score, (int)smoothaf_d1_last_mean,
                  (int)smoothaf_d1_last_valid,
                  (int)smoothaf_d1_series.collection_integrity,
                  (int)smoothaf_d1_series.published,
                  (int)smoothaf_d1_series.sample_attempts,
                  (unsigned)smoothaf_d1_series.dropped_count,
                  (unsigned)smoothaf_d1_series.error_count,
                  (unsigned)smoothaf_d1_series.sequence_gaps,
                  (unsigned)smoothaf_d1_series.partial_count,
                  (unsigned)smoothaf_d1_series.foreign_producer_count,
                  (int)smoothaf_last_block,
                  (int)smoothaf_d1_series.last_reject);
}

static MENU_UPDATE_FUNC(smoothaf_d1_cadence_update)
{ MENU_SET_VALUE("%d ms", smoothaf_d1_cadence_value()); }

static MENU_SELECT_FUNC(smoothaf_measure_select)
{
    int route = smoothaf_measure_route_for(
        smoothaf_cancel || smoothaf_task_stop_requested, smoothaf_is_task_running(),
        smoothaf_monitor_task_requested && smoothaf_monitor.enabled &&
        !smoothaf_task_stop_requested);
    if (route == SMOOTHAF_MEASURE_ROUTE_QUEUED)
    {
        smoothaf_measure_requested = 1;
        smoothaf_last_measure_code = SMOOTHAF_MEASURE_WAITING;
        smoothaf_last_measure_valid = 0;
        smoothaf_last_error = 0;
        smoothaf_last_block = SMOOTHAF_BLOCK_NONE;
        smoothaf_status = SMOOTHAF_STATUS_MEASURING;
        return;
    }
    if (route == SMOOTHAF_MEASURE_ROUTE_BLOCKED)
    {
        smoothaf_last_block = smoothaf_task_stop_requested
                            ? SMOOTHAF_BLOCK_CANCELLED : SMOOTHAF_BLOCK_BUSY;
        smoothaf_last_error = 1;
        smoothaf_status = SMOOTHAF_STATUS_ERROR;
        return;
    }
    smoothaf_start_task(SMOOTHAF_TASK_MEASURE, 0);
}

static MENU_SELECT_FUNC(smoothaf_step_select)
{
    smoothaf_start_task(SMOOTHAF_TASK_STEP, 1);
}

static MENU_SELECT_FUNC(smoothaf_learn_select)
{
    if (smoothaf_scan_active) { smoothaf_stop_select(priv,delta); return; }
    if (smoothaf_export_busy() || smoothaf_scan_block() || smoothaf_save_status==SMOOTHAF_SAVE_SAVING) {
        smoothaf_scan_status=-2;
        return;
    }
    smoothaf_scan_total=smoothaf_scan_mode==2 ? SAF_PLANES : smoothaf_scan_mode==1 ? 7 : 1;
    smoothaf_scan_progress=0;
    smoothaf_scan_seconds=5;
    smoothaf_scan_active=1;
    if (!smoothaf_start_task(SMOOTHAF_TASK_SCAN,1)) {
        smoothaf_scan_active=0;
        smoothaf_scan_status=-2;
    }
}

static MENU_UPDATE_FUNC(smoothaf_scan_mode_update)
{
    static const char *const names[]={"Quick","Standard","Full"};
    static const char *const hints[]={"1 position; no lens movement.","7 positions around current focus; up to 12 Step 2 commands.","17 positions around current focus; up to 32 Step 2 commands."};
    int mode=smoothaf_scan_mode;
    if (mode<0 || mode>2) mode=1;
    MENU_SET_VALUE("%s",names[mode]);
    MENU_SET_HELP("%s",hints[mode]);
}

static MENU_UPDATE_FUNC(smoothaf_focus_map_update)
{
    static const char *const names[]={"OFF","ROI","Edges","Tracking"};
    static const char *const hints[]={"Focus map off.","Shows the focus measurement area.","White marks show detail in the focus area.","Shows learned background and target regions."};
    int mode=smoothaf_focus_map;
    if (mode<0 || mode>3) mode=0;
    MENU_SET_VALUE("%s",names[mode]);
    MENU_SET_HELP("%s",hints[mode]);
}

static MENU_UPDATE_FUNC(smoothaf_learn_update)
{
    if (smoothaf_scan_active) MENU_SET_VALUE("%d s %d/%d",smoothaf_scan_seconds,smoothaf_scan_progress,smoothaf_scan_total);
    else if (smoothaf_scan_status==-2) MENU_SET_VALUE("CHECK LV/ON/STOP");
    else if (smoothaf_scan_status==-1) MENU_SET_VALUE("ABORTED");
    else if (smoothaf_scan_status==2) { MENU_SET_VALUE("PARTIAL %d",smoothaf_scene.count); MENU_SET_HELP("Lens rejected a move. Saved complete planes; position may differ. Reframe before AF."); }
    else if (smoothaf_scene.count) MENU_SET_VALUE("READY %d",smoothaf_scene.count);
    else MENU_SET_VALUE("SET");
}

static MENU_SELECT_FUNC(smoothaf_clear_bg_select)
{
    if (!smoothaf_export_busy() && !smoothaf_scan_active) {
        smoothaf_scene.count=0;
        smoothaf_scan_status=0;
        smoothaf_bg_hold=0;
    }
}

static MENU_SELECT_FUNC(smoothaf_search_select)
{
    if (smoothaf_monitor.enabled || smoothaf_monitor_task_requested)
    {
        smoothaf_last_block = SMOOTHAF_BLOCK_BUSY;
        smoothaf_status = SMOOTHAF_STATUS_ERROR;
        return;
    }
    smoothaf_start_task(SMOOTHAF_TASK_SEARCH, 1);
}

static MENU_SELECT_FUNC(smoothaf_monitor_toggle_select)
{
    if (smoothaf_monitor.enabled)
    {
        smoothaf_request_episode_stop();
        if (smoothaf_af_episode_result == SMOOTHAF_VLOG_AF_RESULT_NONE ||
            smoothaf_af_episode_result == SMOOTHAF_VLOG_AF_RESULT_ARMED)
            smoothaf_af_episode_result = smoothaf_vlog_af.episode_result;
        smoothaf_af_episode_reason = smoothaf_vlog_af.episode_result;
        smoothaf_cancel_pending_measure();
#if SMOOTHAF_OBSERVABILITY_ENABLED
        smoothaf_observability_flush_pending_best_effort();
#endif
        smoothaf_task_stop_requested = 1;
        smoothaf_monitor_stop(&smoothaf_monitor);
        smoothaf_monitor_task_requested = 0;
        smoothaf_monitor_deinit = 0;
        smoothaf_monitor_log_transitions();
        return;
    }
    if (smoothaf_is_task_running() || !smoothaf_task_exited)
    {
        smoothaf_monitor_transition(&smoothaf_monitor, SMOOTHAF_MONITOR_ERROR);
        smoothaf_monitor_log_transitions();
        return;
    }
    if (!smoothaf_d1_start_monitor_owner())
        return;
    smoothaf_monitor.interval_index = smoothaf_monitor_normalize_interval(
        smoothaf_monitor_interval);
    smoothaf_monitor_start(&smoothaf_monitor, smoothaf_vlog_metric,
                           (uint32_t)get_ms_clock());
    smoothaf_logger_fio_enabled = smoothaf_fio_preference && smoothaf_logger_enabled;
    if (smoothaf_logger_fio_enabled && !smoothaf_fio_task_created && !smoothaf_start_fio_task())
        smoothaf_logger_fio_enabled = 0;
    smoothaf_persist_logger_sync_config();
    smoothaf_persist_session_start();
    smoothaf_vlog_af_reset_session(&smoothaf_vlog_af, smoothaf_vlog_af_mode);
    smoothaf_vlog_algorithm_apply_at_episode_boundary();
    smoothaf_vlog_af_set_algorithm(&smoothaf_vlog_af,
                                   smoothaf_vlog_algorithm_active);
    smoothaf_vlog_af_set_post_move_settle(
        &smoothaf_vlog_af, smoothaf_post_move_settle_ms(smoothaf_post_move_settle));
    smoothaf_af_episode_result = SMOOTHAF_VLOG_AF_RESULT_NONE;
    smoothaf_af_commands_episode = 0;
    smoothaf_measure_requested = 0;
    smoothaf_monitor_task_requested = 1;
    smoothaf_monitor_deinit = 0;
    smoothaf_task_stop_requested = 0;
    smoothaf_cancel = 0;
    smoothaf_monitor_log_transitions();
    if (!smoothaf_start_task(SMOOTHAF_TASK_MONITOR, 0))
    {
        smoothaf_persist_session_end(4);
        smoothaf_monitor_stop(&smoothaf_monitor);
        smoothaf_monitor_task_requested = 0;
        smoothaf_d1_gate_set_episode(&smoothaf_d1_gate, 0);
        smoothaf_d1_gate_end(&smoothaf_d1_gate, SMOOTHAF_D1_OWNER_MONITOR);
        smoothaf_monitor_transition(&smoothaf_monitor, SMOOTHAF_MONITOR_ERROR);
        smoothaf_monitor_log_transitions();
    }
}

static const char *smoothaf_monitor_task_state_name(void)
{
    return smoothaf_monitor_task_state_name_for(
        smoothaf_task_running, smoothaf_task_stop_requested,
        smoothaf_task_exited, smoothaf_monitor.state == SMOOTHAF_MONITOR_ERROR);
}

static MENU_UPDATE_FUNC(smoothaf_monitor_toggle_update)
{
    if (!smoothaf_monitor.enabled)
        MENU_SET_VALUE("%s", smoothaf_task_exited && !smoothaf_task_running &&
            smoothaf_monitor.state != SMOOTHAF_MONITOR_ERROR ? "OFF" : smoothaf_monitor_task_state_name());
    else if (smoothaf_start_af_pending || smoothaf_vlog_af.armed ||
             smoothaf_vlog_af.awaiting_result || smoothaf_vlog_af.continuous_armed ||
             smoothaf_vlog_af.automatic_rearm_armed)
        MENU_SET_VALUE("%s", smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_DRY_RUN ? "DRY RUN" : "AF ACTIVE");
    else MENU_SET_VALUE("MONITOR ON");
}

static MENU_UPDATE_FUNC(smoothaf_monitor_task_state_update)
{ MENU_SET_VALUE("%s", smoothaf_monitor_task_state_name()); }

static MENU_UPDATE_FUNC(smoothaf_monitor_configured_interval_update)
{
    MENU_SET_VALUE("%d ms", (int)smoothaf_monitor_interval_ms(smoothaf_monitor.interval_index));
    MENU_SET_HELP("Configured sampling interval; edit Timing > Monitor Interval.");
}

static MENU_UPDATE_FUNC(smoothaf_post_move_settle_update)
{
    MENU_SET_VALUE("%d ms", (int)smoothaf_post_move_settle_ms(smoothaf_post_move_settle));
    MENU_SET_HELP("Post-move validity window; default 120 ms. Physical cooldown remains 80 ms.");
}

static MENU_UPDATE_FUNC(smoothaf_monitor_actual_interval_update)
{
    MENU_SET_VALUE("%d ms", (int)smoothaf_monitor.metrics.actual_interval_ms);
}

static MENU_UPDATE_FUNC(smoothaf_monitor_last_duration_update)
{ MENU_SET_VALUE("%d ms", (int)smoothaf_monitor.metrics.duration_last); }

static MENU_UPDATE_FUNC(smoothaf_monitor_average_duration_update)
{ MENU_SET_VALUE("%d ms", (int)smoothaf_monitor_duration_average(&smoothaf_monitor)); }

static MENU_UPDATE_FUNC(smoothaf_monitor_max_duration_update)
{ MENU_SET_VALUE("%d ms", (int)smoothaf_monitor.metrics.duration_max); }

#define SMOOTHAF_MONITOR_COUNTER_UPDATE(name, field) \
static MENU_UPDATE_FUNC(name) \
{ MENU_SET_VALUE("%d", (int)smoothaf_monitor.metrics.field); }
SMOOTHAF_MONITOR_COUNTER_UPDATE(smoothaf_monitor_attempts_update, attempts)
SMOOTHAF_MONITOR_COUNTER_UPDATE(smoothaf_monitor_valid_update, valid)
SMOOTHAF_MONITOR_COUNTER_UPDATE(smoothaf_monitor_invalid_update, invalid)
SMOOTHAF_MONITOR_COUNTER_UPDATE(smoothaf_monitor_low_confidence_update, low_confidence)
SMOOTHAF_MONITOR_COUNTER_UPDATE(smoothaf_monitor_blocked_update, blocked)
SMOOTHAF_MONITOR_COUNTER_UPDATE(smoothaf_monitor_skipped_update, skipped)
SMOOTHAF_MONITOR_COUNTER_UPDATE(smoothaf_monitor_overruns_update, overruns)
SMOOTHAF_MONITOR_COUNTER_UPDATE(smoothaf_monitor_error_update, last_error)
#undef SMOOTHAF_MONITOR_COUNTER_UPDATE

static MENU_UPDATE_FUNC(smoothaf_monitor_status_update)
{
    MENU_SET_VALUE("%s", smoothaf_monitor_state_name(smoothaf_monitor.state));
    MENU_SET_HELP("SAD=%d Lap=%d smooth=%d ref=%d samples=%d blur=%s interval=%ums",
                  (int)smoothaf_monitor.sad,
                  (int)smoothaf_monitor.laplacian,
                  (int)smoothaf_monitor.smoothed,
                  (int)smoothaf_monitor.reference,
                  (int)smoothaf_monitor.metrics.attempts,
                  smoothaf_monitor.possible_blur ? "yes" : "no",
                  (unsigned)smoothaf_monitor_interval_ms(smoothaf_monitor.interval_index));
}
static MENU_UPDATE_FUNC(smoothaf_monitor_sad_update)
{ MENU_SET_VALUE("%d", smoothaf_monitor.sad); }
static MENU_UPDATE_FUNC(smoothaf_monitor_laplacian_update)
{ MENU_SET_VALUE("%d", smoothaf_monitor.laplacian); }
static MENU_UPDATE_FUNC(smoothaf_monitor_samples_update)
{ MENU_SET_VALUE("%d", smoothaf_monitor.metrics.attempts); }
static MENU_UPDATE_FUNC(smoothaf_monitor_smoothed_update)
{ MENU_SET_VALUE("%d", smoothaf_monitor.smoothed); }
static MENU_UPDATE_FUNC(smoothaf_monitor_reference_update)
{
    MENU_SET_VALUE("%d", smoothaf_monitor.reference);
    MENU_SET_HELP("state=%s src=%s",
                  smoothaf_monitor_reference_state_name(
                      smoothaf_monitor.reference_state),
                  smoothaf_monitor_reference_reason_name(
                      smoothaf_monitor.reference_reason));
}
static MENU_UPDATE_FUNC(smoothaf_monitor_blur_update)
{ MENU_SET_VALUE("%s", smoothaf_monitor.possible_blur ? "YES" : "NO"); }

static MENU_UPDATE_FUNC(smoothaf_movie_recording_update)
{
    MENU_SET_VALUE("%s %d/%d", smoothaf_movie_recording.active ? "REC" : "IDLE",
                   (int)smoothaf_movie_recording.valid,
                   (int)smoothaf_movie_recording.samples);
    MENU_SET_HELP("class=%d invalid=%d started=%ums ended=%ums",
                  smoothaf_movie_recording.class_id,
                  (int)smoothaf_movie_recording.invalid,
                  (unsigned)smoothaf_movie_recording.started_ms,
                  (unsigned)smoothaf_movie_recording.ended_ms);
}

static MENU_UPDATE_FUNC(smoothaf_af_no_episode_cancellations_update)
{
    MENU_SET_VALUE("%u", (unsigned)smoothaf_af_no_episode_cancellations);
    MENU_SET_HELP("last=%d", (int)smoothaf_af_no_episode_cancel_reason);
}

static MENU_UPDATE_FUNC(smoothaf_af_episode_lifecycle_update)
{
    MENU_SET_VALUE("%s pub=%s", smoothaf_af_episode_executable ? "EXEC" : "ARM",
                   smoothaf_af_cancel_published ? "DONE" : "PENDING");
}

static const char *smoothaf_vlog_af_mode_name(void)
{
    return smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS
             ? "ACTIVE CONTINUOUS" :
           smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_ACTIVE ? "ACTIVE" :
           smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_DRY_RUN ? "DRY RUN" : "OFF";
}

static const char *smoothaf_vlog_af_state_name_for(int state)
{
    switch (state)
    {
        case SMOOTHAF_VLOG_AF_PROBING: return "PROBING";
        case SMOOTHAF_VLOG_AF_SETTLING: return "SETTLING";
        case SMOOTHAF_VLOG_AF_COOLDOWN: return "COOLDOWN";
        case SMOOTHAF_VLOG_AF_COMPLETE: return "COMPLETE";
        case SMOOTHAF_VLOG_AF_ERROR: return "ERROR";
        default: return "WAITING";
    }
}

static const char *smoothaf_vlog_af_state_name(void)
{
    switch (smoothaf_tracking_status())
    {
        case SMOOTHAF_TRACK_QUIET: return "WAIT SCENE";
        case SMOOTHAF_TRACK_EXHAUSTED: return "ACQ LIMIT";
        case SMOOTHAF_TRACK_HOLD: return "HOLD";
        case SMOOTHAF_TRACK_PAUSED: return "SAFETY PAUSE";
    }
    return smoothaf_vlog_af_state_name_for(smoothaf_vlog_af.state);
}

static const char *smoothaf_vlog_af_session_state_name(void)
{
    if (smoothaf_vlog_af.continuous_armed || smoothaf_vlog_af.automatic_rearm_armed)
        return smoothaf_vlog_af.safety_paused ? "PAUSED" : "AUTHORIZED";
    return smoothaf_vlog_af.armed ? "EPISODE ACTIVE" : "INACTIVE";
}

static MENU_UPDATE_FUNC(smoothaf_vlog_af_mode_update)
{ MENU_SET_VALUE("%s", smoothaf_vlog_af_mode_name()); }

static MENU_SELECT_FUNC(smoothaf_vlog_af_mode_select)
{
    int previous;
    if (!priv) return;
    previous = smoothaf_vlog_af_mode;
    menu_numeric_toggle((int *)priv, delta, SMOOTHAF_VLOG_AF_OFF,
                        SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS);
    if (previous == smoothaf_vlog_af_mode) return;

    /* A mode edge is an authorization boundary too.  In particular, an
     * OFF->ON edge before the monitor's next pass must not resurrect the
     * continuous consent captured by the old mode.  The worker still owns
     * terminal cleanup for an armed episode; invalidation makes its next
     * physical-command reservation fail immediately. */
    smoothaf_authorization_invalidate(&smoothaf_authorization);
    smoothaf_vlog_af.continuous_armed = 0;
    smoothaf_vlog_af.automatic_rearm_armed = 0;
    smoothaf_last_block = SMOOTHAF_BLOCK_CANCELLED;
}

static const char *smoothaf_operation_mode_name(void)
{
    return smoothaf_operation_mode == SMOOTHAF_OPERATION_EPISODE
         ? "EPISODE" : "AUTO";
}

static const char *smoothaf_overlay_state_name(
    const struct smoothaf_af_overlay_snapshot *snapshot)
{
    struct smoothaf_start_af_presentation_snapshot presentation;
    if (!snapshot || !snapshot->valid) return "INACTIVE";
    presentation.enabled = snapshot->enabled;
    presentation.af_mode = snapshot->af_mode;
    presentation.monitor_enabled = snapshot->monitoring;
    presentation.pending = snapshot->start_pending;
    presentation.armed = snapshot->armed;
    presentation.awaiting_result = snapshot->awaiting_result;
    presentation.physical_state = snapshot->physical_state;
    presentation.episode_state = snapshot->episode_state;
    presentation.adaptive_enabled = snapshot->adaptive_enabled;
    presentation.adaptive_lifecycle = snapshot->adaptive_lifecycle;
    presentation.classic_hold_lifecycle =
        snapshot->classic_hold_lifecycle;
    presentation.next_episode_block = snapshot->next_episode_block;
    presentation.current_block = snapshot->current_block_is_command
                               ? snapshot->current_block : 0;
    return smoothaf_start_af_presentation(&presentation);
}

static const char *smoothaf_overlay_block_name(
    const struct smoothaf_af_overlay_snapshot *snapshot)
{
    if (!snapshot || !snapshot->current_block) return "NONE";
    return snapshot->current_block_domain
         ? smoothaf_vlog_af_block_name(snapshot->current_block)
         : smoothaf_block_name(snapshot->current_block);
}

static const char *smoothaf_overlay_last_name(
    const struct smoothaf_af_overlay_snapshot *snapshot)
{
    if (!snapshot || !snapshot->last_terminal_reason) return "NONE";
    return snapshot->last_terminal_reason_domain
         ? smoothaf_vlog_af_result_name(snapshot->last_terminal_reason)
         : smoothaf_block_name(snapshot->last_terminal_reason);
}

static void smoothaf_overlay_request_repaint(void)
{
    /* Legacy has no region-owned restore API.  The supported Canon/ML redraw
     * path is the only cleanup operation used here; it repaints other UI too. */
    if (smoothaf_overlay_visible)
    {
        smoothaf_overlay_visible = 0;
        redraw();
    }
}

/* Legacy BMP coordinates on the nominal 720x480 canvas. Draw only on
 * BMP, never in the YUV image consumed by the controller. */
static void smoothaf_map_draw(const struct saf_view *v, int mode, int color)
{
    if (!mode || v->width<64 || v->height<64) return;
    int x=v->x*720/v->width, y=v->y*480/v->height;
    int w=64*720/v->width, h=64*480/v->height;
    if (mode==3 && v->active) {
        for (int i=0;i<63;i++) {
            int marker=v->foreground[i]==1 ? COLOR_YELLOW : COLOR_TRANSPARENT_BLACK;
#ifdef COLOR_BLUE
            if (!v->foreground[i]) marker=COLOR_BLUE;
#endif
            bmp_fill(i==v->target && !smoothaf_bg_hold ? color : marker,
                saf_center(i%9,9,720)-2,saf_center(i/9,7,480)-2,5,5);
        }
    }
    if (smoothaf_bg_hold) return;
    bmp_draw_rect(color,x,y,w-1,h-1);
    if (mode==2 && w>=24 && h>=24) {
        for (int i=0;i<64;i++) {
            int px=x+saf_center(i%8,8,w), py=y+saf_center(i/8,8,h);
            bmp_fill(v->edges[i]>=24 ? COLOR_WHITE : COLOR_TRANSPARENT_BLACK,px-1,py-1,2,2);
        }
    }
}

static void smoothaf_overlay_draw(void)
{
    static int old_x, old_y, old_mode, old_hold, old_active;
    static uint32_t map_ms;
    struct saf_view view;
    uint32_t irq=cli();
    view=smoothaf_view;
    sei(irq);
    int map=smoothaf_monitor.enabled ? smoothaf_focus_map : 0;
    int changed=old_mode!=map || old_x!=view.x || old_y!=view.y ||
        old_hold!=smoothaf_bg_hold || old_active!=view.active;
    if (old_mode && changed) smoothaf_overlay_request_repaint();
    old_mode=map; old_x=view.x; old_y=view.y; old_hold=smoothaf_bg_hold; old_active=view.active;
    const char *log_state=smoothaf_log_status();
    uint32_t draw_time=(uint32_t)get_ms_clock();
    struct smoothaf_af_overlay_snapshot snapshot;
    const char *state;
    const char *block;
    const char *last;
    const char *stage;
    int color, progress;
    if (!smoothaf_af_overlay_snapshot_copy(&smoothaf_af_overlay_snapshot, &snapshot) || !bmp_vram())
        return;
    state = smoothaf_overlay_state_name(&snapshot);
    block = smoothaf_overlay_block_name(&snapshot);
    last = smoothaf_overlay_last_name(&snapshot);
    stage = snapshot.adaptive_enabled ? smoothaf_stage_name(snapshot.adaptive_stage) : "CLASSIC";
    color = !strcmp(state, "HOLD") ? COLOR_GREEN1 :
            snapshot.current_block ? COLOR_RED : COLOR_YELLOW;
    progress = snapshot.algorithm_budget > 0 ?
        160 * snapshot.algorithm_commands / snapshot.algorithm_budget : 0;
    if (progress > 160) progress = 160;
    if (progress < 0) progress = 0;
    BMP_LOCK(
        if (map && (changed || draw_time-map_ms>=200u)) {
            smoothaf_map_draw(&view,map,color);
            map_ms=draw_time;
        }
        bmp_fill(COLOR_TRANSPARENT_BLACK, SMOOTHAF_OVERLAY_X, SMOOTHAF_OVERLAY_Y,
                 SMOOTHAF_OVERLAY_WIDTH, SMOOTHAF_OVERLAY_HEIGHT);
        bmp_draw_rect(color, SMOOTHAF_OVERLAY_X, SMOOTHAF_OVERLAY_Y,
                      SMOOTHAF_OVERLAY_WIDTH, SMOOTHAF_OVERLAY_HEIGHT);
        bmp_printf(FONT_SMALL, SMOOTHAF_OVERLAY_X + 5, SMOOTHAF_OVERLAY_Y + 4,
                   "SmoothAF %s", RECORDING_H264 ? "REC" : "LV");
        bmp_printf(FONT_SMALL, SMOOTHAF_OVERLAY_X + 5, SMOOTHAF_OVERLAY_Y + 16,
                   "%.7s %.8s%s", smoothaf_overlay_controller_name(snapshot.effective_controller),
                   smoothaf_menu_mode ? "Advanced" : smoothaf_scenario_names[smoothaf_scenario],
                   smoothaf_menu_mode ? "" : smoothaf_tracking_preset_pending ? " P" :
                       smoothaf_preset_matches() ? "" : " *");
        if (!smoothaf_menu_mode)
            bmp_printf(FONT_SMALL, SMOOTHAF_OVERLAY_X + 5, SMOOTHAF_OVERLAY_Y + 28,
                       "%s / %s", smoothaf_profile_names[smoothaf_profile], smoothaf_lighting_names[smoothaf_lighting]);
        if (smoothaf_scan_active) {
            bmp_printf(FONT_SMALL,SMOOTHAF_OVERLAY_X+5,SMOOTHAF_OVERLAY_Y+44,
                "BG %ds %d/%d",smoothaf_scan_seconds,smoothaf_scan_progress,smoothaf_scan_total);
        } else bmp_printf(FONT_SMALL, SMOOTHAF_OVERLAY_X + 5, SMOOTHAF_OVERLAY_Y + 44,
                          "%.20s",smoothaf_bg_hold ? "HOLD BACKGROUND" : state);
        if (snapshot.step_valid)
            bmp_printf(FONT_SMALL, SMOOTHAF_OVERLAY_X + 5, SMOOTHAF_OVERLAY_Y + 58,
                       "%.9s STEP %d", stage, (int)snapshot.last_step);
        else
            bmp_printf(FONT_SMALL, SMOOTHAF_OVERLAY_X + 5, SMOOTHAF_OVERLAY_Y + 58,
                       "%.9s STEP --", stage);
        if (!smoothaf_scan_active) bmp_printf(FONT_SMALL, SMOOTHAF_OVERLAY_X + 5, SMOOTHAF_OVERLAY_Y + 72,
                   "Score %d", (int)snapshot.score);
        bmp_printf(FONT_SMALL, SMOOTHAF_OVERLAY_X + 5, SMOOTHAF_OVERLAY_Y + 84,
                   "Ref %d", (int)snapshot.reference);
        bmp_printf(FONT_SMALL, SMOOTHAF_OVERLAY_X + 5, SMOOTHAF_OVERLAY_Y + 98,
                   "ALGO CMD %d / %d", (int)snapshot.algorithm_commands, (int)snapshot.algorithm_budget);
        bmp_draw_rect(COLOR_WHITE, SMOOTHAF_OVERLAY_X + 5, SMOOTHAF_OVERLAY_Y + 111, 162, 6);
        if (progress) bmp_fill(color, SMOOTHAF_OVERLAY_X + 6, SMOOTHAF_OVERLAY_Y + 112, progress, 4);
        bmp_printf(FONT_SMALL, SMOOTHAF_OVERLAY_X + 5, SMOOTHAF_OVERLAY_Y + 122, "B:%.18s", block);
        bmp_printf(FONT_SMALL, SMOOTHAF_OVERLAY_X + 5, SMOOTHAF_OVERLAY_Y + 134, "Last:%.16s", last);
        bmp_fill(!strcmp(log_state,"ERR") || !strcmp(log_state,"DROP") || !strcmp(log_state,"FULL")
                 ? COLOR_RED : !strcmp(log_state,"SD") || !strcmp(log_state,"DBG SD")
                 ? COLOR_GREEN1 : !strcmp(log_state,"OFF") ? COLOR_WHITE : COLOR_YELLOW,
                 SMOOTHAF_OVERLAY_X+5,SMOOTHAF_OVERLAY_Y+157,6,6);
        bmp_printf(FONT_SMALL,SMOOTHAF_OVERLAY_X+15,SMOOTHAF_OVERLAY_Y+154,"LOG %s",log_state);
        if (smoothaf_scan_active)
            bmp_printf(FONT_SMALL,SMOOTHAF_OVERLAY_X+5,SMOOTHAF_OVERLAY_Y+72,
                       "Stable %d/63",smoothaf_scene.stable);
    )
    smoothaf_overlay_visible = 1;
    smoothaf_overlay_last_sequence = snapshot.sequence;
}

static int smoothaf_overlay_enter(void)
{
    uint32_t old_irq = cli();
    if (smoothaf_overlay_deinitializing)
    {
        sei(old_irq);
        return 0;
    }
    smoothaf_overlay_inflight++;
    sei(old_irq);
    return 1;
}

static void smoothaf_overlay_leave(void)
{
    uint32_t old_irq = cli();
    if (smoothaf_overlay_inflight > 0) smoothaf_overlay_inflight--;
    sei(old_irq);
}

static const char *smoothaf_overlay_controller_name(int state)
{
    switch (state)
    {
        case SMOOTHAF_CONTROLLER_CLASSIC_VLOG: return "CLASSIC";
        case SMOOTHAF_CONTROLLER_LEGACY_HC: return "LEGACY";
        case SMOOTHAF_CONTROLLER_ADAPTIVE_HC: return "ADAPTHC";
        case SMOOTHAF_CONTROLLER_NORMAL_AF: return "NORMAL";
        default: return "SMART";
    }
}

static void smoothaf_overlay_poll(void)
{
    struct smoothaf_overlay_gate gate;
    uint8_t *vram;
    uint32_t now;
    int safe;
    if (!smoothaf_overlay_enter()) return;
    /* Refresh the read-only producer contract from the callback context too;
     * this bounds presentation staleness even when no gate transition occurs. */
    now = (uint32_t)get_ms_clock();
    if ((uint32_t)(now - smoothaf_overlay_last_snapshot_ms) >= SMOOTHAF_OVERLAY_PERIOD_MS)
    {
        smoothaf_af_overlay_publish(smoothaf_af_current_block);
        smoothaf_overlay_last_snapshot_ms = now;
    }
    gate.preference_enabled = smoothaf_overlay_enabled ? 1 : 0;
    gate.liveview = lv ? 1 : 0;
    gate.liveview_paused = lv_paused ? 1 : 0;
    gate.display_idle = liveview_display_idle();
    gate.global_draw = get_global_draw();
    gate.menu_shown = gui_menu_shown() || menu_active_and_not_hidden();
    vram = bmp_vram();
    gate.buffer_valid = vram != 0;
    gate.shutdown = ml_shutdown_requested ? 1 : 0;
    gate.deinitializing = smoothaf_overlay_deinitializing;
    safe = smoothaf_overlay_gate_safe(&gate);
    if (!safe)
    {
        smoothaf_overlay_request_repaint();
        smoothaf_overlay_last_safe = 0;
        smoothaf_overlay_leave();
        return;
    }
    now = (uint32_t)get_ms_clock();
    if (smoothaf_overlay_last_safe && !smoothaf_overlay_update_due(
            now, smoothaf_overlay_last_draw_ms,
            smoothaf_overlay_last_preference != smoothaf_overlay_enabled ||
            smoothaf_overlay_last_sequence != smoothaf_af_overlay_snapshot.sequence))
    {
        smoothaf_overlay_leave();
        return;
    }
    smoothaf_overlay_last_draw_ms = now;
    smoothaf_overlay_last_safe = 1;
    smoothaf_overlay_last_preference = smoothaf_overlay_enabled;
    smoothaf_overlay_draw();
    smoothaf_overlay_leave();
}

static MENU_UPDATE_FUNC(smoothaf_overlay_enable_update)
{
    MENU_SET_VALUE("%s", smoothaf_overlay_enabled ? "ON" : "OFF");
}

static MENU_SELECT_FUNC(smoothaf_overlay_enable_select)
{
    if (!priv) return;
    menu_numeric_toggle((int *)priv, delta, 0, 1);
    if (!smoothaf_overlay_enabled) smoothaf_overlay_request_repaint();
    smoothaf_overlay_last_safe = 0;
}

static MENU_UPDATE_FUNC(smoothaf_overlay_status_update)
{
    MENU_SET_VALUE("%s", smoothaf_overlay_visible ? "ACTIVE" : "INACTIVE");
    MENU_SET_HELP("Preference=%s; visibility is suppressed by unsafe LiveView, menu, buffer or shutdown conditions.",
                  smoothaf_overlay_enabled ? "ON" : "OFF");
}

static MENU_UPDATE_FUNC(smoothaf_operation_status_update)
{
    MENU_SET_VALUE("%s %s", smoothaf_operation_mode_name(),
                   smoothaf_monitor.enabled ? "MON" : "NO MON");
    MENU_SET_HELP("AUTO permits existing automatic acquisition; EPISODE waits for Start AF. AF Mode remains %s.",
                  smoothaf_vlog_af_mode_name());
}

static MENU_UPDATE_FUNC(smoothaf_episode_status_update)
{
    MENU_SET_VALUE("%s", smoothaf_vlog_af.armed
                   ? (smoothaf_vlog_af.awaiting_result ? "AWAIT RESULT" : "ACTIVE")
                   : smoothaf_vlog_af_result_name(smoothaf_af_last_terminal_result));
    MENU_SET_HELP("last=%s block=%s pending=%s",
                  smoothaf_vlog_af_result_name(smoothaf_af_last_terminal_result),
                  smoothaf_af_current_block_domain
                    ? smoothaf_vlog_af_block_name(smoothaf_af_current_block)
                    : smoothaf_block_name(smoothaf_af_current_block),
                  smoothaf_start_af_pending ? "YES" : "NO");
}

static MENU_UPDATE_FUNC(smoothaf_classic_status_update)
{
    MENU_SET_VALUE("%s%s", smoothaf_controller_name_for(smoothaf_controller_selection),
                   smoothaf_vlog_algorithm_pending_flag || smoothaf_adaptive_stages_pending_flag
                     ? " PENDING" : "");
    MENU_SET_HELP("Configuration only; selected controller is not changed by opening this submenu.");
}

static MENU_UPDATE_FUNC(smoothaf_classic_commands_update)
{ MENU_SET_VALUE("%d / %d", (int)smoothaf_vlog_af.commands,
                 (int)smoothaf_vlog_episode_limit); }

static MENU_SELECT_FUNC(smoothaf_start_af_select)
{
    (void)priv;
    (void)delta;
    if (smoothaf_is_task_running() && !smoothaf_monitor_task_requested)
    {
        smoothaf_last_block = SMOOTHAF_BLOCK_OWNERSHIP;
        return;
    }
    if (!smoothaf_monitor.enabled && !smoothaf_task_exited)
    {
        smoothaf_last_block = SMOOTHAF_BLOCK_ENDING;
        return;
    }
    /* Start is explicit consent to enable movement in an active AF mode.
     * OFF and DRY RUN keep their existing meaning. */
    if (smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_OFF)
    {
        smoothaf_last_block = SMOOTHAF_BLOCK_DISABLED;
        return;
    }
    if (smoothaf_vlog_af_mode != SMOOTHAF_VLOG_AF_DRY_RUN && !smoothaf_enabled)
        smoothaf_enable_select((void *)&smoothaf_enabled, 1);
    if (!smoothaf_monitor.enabled)
        smoothaf_monitor_toggle_select(0, 0);
    if (smoothaf_monitor.enabled && smoothaf_monitor_task_requested &&
        !smoothaf_cancel && !smoothaf_task_stop_requested)
    {
        smoothaf_authorization_prepare_explicit_episode(&smoothaf_authorization);
        smoothaf_start_af_pending = 1;
        smoothaf_last_block = SMOOTHAF_BLOCK_NONE;
    }
}

static MENU_SELECT_FUNC(smoothaf_controller_root_select)
{
    int *selection = (int *)priv;
    int state;
    if (!selection) return;
    state = *selection;
    if (state < SMOOTHAF_CONTROLLER_ADAPTIVE ||
        state > SMOOTHAF_CONTROLLER_CLASSIC_VLOG)
        state = SMOOTHAF_CONTROLLER_ADAPTIVE;
    state += delta;
    if (state < SMOOTHAF_CONTROLLER_ADAPTIVE)
        state = SMOOTHAF_CONTROLLER_CLASSIC_VLOG;
    if (state > SMOOTHAF_CONTROLLER_CLASSIC_VLOG)
        state = SMOOTHAF_CONTROLLER_ADAPTIVE;
    *selection = state;
    if (state == SMOOTHAF_CONTROLLER_ADAPTIVE)
        smoothaf_controller_select_state(SMOOTHAF_CONTROLLER_ADAPTIVE);
    else
    {
        /* Entering Classic AF selects the retained Classic child rather than
         * the presentation-only Current Vlog translation. */
        int child = smoothaf_controller_selection;
        if (child < SMOOTHAF_CONTROLLER_LEGACY_HC ||
            child > SMOOTHAF_CONTROLLER_NORMAL_AF)
            child = SMOOTHAF_CONTROLLER_LEGACY_HC;
        smoothaf_controller_select_state(child);
    }
}

static MENU_UPDATE_FUNC(smoothaf_controller_root_update)
{
    /* Selection and preset handlers publish edges. A menu repaint is
     * read-only and must not fill the RAM log. */
    int root = smoothaf_controller_root_for_state(smoothaf_controller_display_state());
    MENU_SET_VALUE("%s", root ==
                   SMOOTHAF_CONTROLLER_ADAPTIVE ? "Smart AF" : "Classic AF");
}

static MENU_SELECT_FUNC(smoothaf_classic_controller_select)
{
    int *selection = (int *)priv;
    int state;
    if (!selection) return;
    state = *selection;
    if (state < SMOOTHAF_CONTROLLER_LEGACY_HC ||
        state > SMOOTHAF_CONTROLLER_NORMAL_AF)
        state = SMOOTHAF_CONTROLLER_LEGACY_HC;
    state += delta;
    if (state < SMOOTHAF_CONTROLLER_LEGACY_HC)
        state = SMOOTHAF_CONTROLLER_NORMAL_AF;
    if (state > SMOOTHAF_CONTROLLER_NORMAL_AF)
        state = SMOOTHAF_CONTROLLER_LEGACY_HC;
    *selection = state;
    smoothaf_controller_select_state(state);
}

static MENU_UPDATE_FUNC(smoothaf_adaptive_status_update)
{
    int pending = smoothaf_vlog_algorithm_pending_flag ||
                  smoothaf_adaptive_stages_pending_flag;
    int active = smoothaf_vlog_adaptive_enabled();
    MENU_SET_VALUE("%s", pending ? "PENDING" : (active ? "ACTIVE" : "INACTIVE"));
    MENU_SET_HELP("selected=%s effective=%s Enable=%s AF Mode=%s",
                  smoothaf_controller_name_for(smoothaf_controller_selection),
                  smoothaf_controller_name_for(smoothaf_controller_from_config(
                      smoothaf_vlog_algorithm_active, smoothaf_adaptive_stages_active)),
                  smoothaf_enabled ? "ON" : "OFF",
                  smoothaf_vlog_af_mode_name());
}

static MENU_UPDATE_FUNC(smoothaf_vlog_algorithm_update)
{
    /* Compatibility callback retained for diagnostics and old integrations. */
    smoothaf_vlog_algorithm_apply_at_episode_boundary();
    MENU_SET_VALUE("%s%s", smoothaf_vlog_algorithm_name(),
                   smoothaf_vlog_algorithm_pending_flag ? " PENDING" : "");
    MENU_SET_HELP("Active for the current/next safe episode: %s; invalid values fall back to Current Vlog.",
                  smoothaf_algorithm_name_for(smoothaf_vlog_algorithm_active));
}

static MENU_UPDATE_FUNC(smoothaf_adaptive_setting_update)
{
    MENU_SET_VALUE("%d%s", smoothaf_adaptive_budget,
                   smoothaf_vlog_adaptive_enabled() ? "" : " INACTIVE");
    MENU_SET_HELP("Configured=%d effective=%s; used only by Adaptive.",
                  smoothaf_stage_effective_budget(smoothaf_adaptive_budget),
                  smoothaf_vlog_adaptive_enabled() ? "ACTIVE" : "INACTIVE");
}

static MENU_UPDATE_FUNC(smoothaf_extreme_setting_update)
{
    MENU_SET_VALUE("%d%s", smoothaf_extreme_step,
                   smoothaf_vlog_adaptive_enabled() ? "" : " INACTIVE");
    MENU_SET_HELP("Logical travel request; physical commands remain 1..3.");
}

static MENU_UPDATE_FUNC(smoothaf_medium_setting_update)
{
    MENU_SET_VALUE("%d%s", smoothaf_medium_step,
                   smoothaf_vlog_adaptive_enabled() ? "" : " INACTIVE");
}

static MENU_UPDATE_FUNC(smoothaf_fine_setting_update)
{
    MENU_SET_VALUE("%d%s", smoothaf_fine_step,
                   smoothaf_vlog_adaptive_enabled() ? "" : " INACTIVE");
}

static MENU_UPDATE_FUNC(smoothaf_vlog_step_update)
{
    MENU_SET_VALUE("%d%s", smoothaf_vlog_step,
                   smoothaf_vlog_adaptive_enabled() ? " NOT USED" : "");
    MENU_SET_HELP("Classic Vlog step; not used by Adaptive EXTREME/MEDIUM/FINE stages.");
}

static MENU_UPDATE_FUNC(smoothaf_vlog_recovery_update)
{
    int smart=entry->priv==&smoothaf_smart_far;
    int mode=smoothaf_far_normalize(smart?smoothaf_smart_far:smoothaf_far_focus_recovery);
    int max_step=smart?smoothaf_smart_max:smoothaf_vlog_step;
    int min_step=smart?smoothaf_fine_step:smoothaf_classic_min;
    if (max_step==2) min_step=2; /* same effective cap as controller */
    const char *const names[]={"OFF","Fast","Cinematic"};
    MENU_SET_VALUE("%s%s",names[mode],mode && !smoothaf_far_effective(mode,min_step,max_step)?" INACTIVE":"");
    if (mode && !smoothaf_far_effective(mode,min_step,max_step))
        MENU_SET_HELP("Fast needs Step 2-3. Cinematic needs Step 2 available.");
    else if (mode==SMOOTHAF_FAR_CINEMATIC)
        MENU_SET_HELP("Severe blur: rapid successive Step 2 moves, no Step 3, bounded return to best.");
    else if (mode==SMOOTHAF_FAR_FAST)
        MENU_SET_HELP("Severe blur: follow improvement with Step 3, refine and verify with Step 2.");
    else MENU_SET_HELP("No wide recovery. Normal AF and HOLD still work.");
}

static MENU_UPDATE_FUNC(smoothaf_profile_update)
{
    const char *const hints[]={
        "Stable: stronger HOLD; Vlog uses smooth Step 2 recovery.",
        "Balanced: compromise between response and stability.",
        "Fast: immediate response; can use Step 3.",
        "Cinematic: only Step 2, 25 percent HOLD (28 in Low Light), smooth Far Focus."
    };
    MENU_SET_HELP("%s",hints[smoothaf_profile]);
}

static MENU_UPDATE_FUNC(smoothaf_vlog_af_state_update)
{ MENU_SET_VALUE("%s", smoothaf_vlog_af_state_name()); }

static MENU_UPDATE_FUNC(smoothaf_vlog_af_session_state_update)
{ MENU_SET_VALUE("%s", smoothaf_vlog_af_session_state_name()); }

static MENU_UPDATE_FUNC(smoothaf_vlog_af_result_update)
{ MENU_SET_VALUE("%s", smoothaf_vlog_af_result_name(smoothaf_af_last_terminal_result)); }

static MENU_UPDATE_FUNC(smoothaf_af_move_attempts_update)
{ MENU_SET_VALUE("%d", (int)smoothaf_af_move_attempts); }

static MENU_UPDATE_FUNC(smoothaf_af_lens_calls_update)
{ MENU_SET_VALUE("%d", (int)smoothaf_af_lens_calls); }

static MENU_UPDATE_FUNC(smoothaf_af_timing_update)
{
    uint32_t feedback = smoothaf_vlog_af.last_feedback_ms;
    uint32_t lens = smoothaf_vlog_af.last_lens_end_ms - smoothaf_vlog_af.last_lens_start_ms;
    if (feedback)
        MENU_SET_VALUE("%u + %u ms", (unsigned)lens, (unsigned)feedback);
    else
        MENU_SET_VALUE("--");
}

static MENU_UPDATE_FUNC(smoothaf_af_move_successes_update)
{ MENU_SET_VALUE("%d", (int)smoothaf_af_move_successes); }

static MENU_UPDATE_FUNC(smoothaf_af_last_block_update)
{ MENU_SET_VALUE("%s", smoothaf_block_name(smoothaf_last_block)); }

static MENU_UPDATE_FUNC(smoothaf_af_current_block_update)
{
    MENU_SET_VALUE("%s", smoothaf_af_current_block_domain
                   ? smoothaf_vlog_af_block_name(smoothaf_af_current_block)
                   : smoothaf_block_name(smoothaf_af_current_block));
}

static MENU_UPDATE_FUNC(smoothaf_af_last_terminal_reason_update)
{
    MENU_SET_VALUE("%s", smoothaf_af_last_terminal_reason_is_block
                   ? (smoothaf_af_last_terminal_reason_domain
                      ? smoothaf_vlog_af_block_name(smoothaf_af_last_terminal_reason)
                      : smoothaf_block_name(smoothaf_af_last_terminal_reason))
                   : smoothaf_vlog_af_result_name(smoothaf_af_last_terminal_reason));
}

static MENU_UPDATE_FUNC(smoothaf_af_last_move_result_update)
{ MENU_SET_VALUE("%d", (int)smoothaf_last_lens_return); }

static MENU_UPDATE_FUNC(smoothaf_af_command_block_update)
{
    MENU_SET_VALUE("%s", smoothaf_af_current_block_domain
                   ? smoothaf_vlog_af_block_name(smoothaf_af_command_block)
                   : smoothaf_block_name(smoothaf_af_command_block));
}

static MENU_UPDATE_FUNC(smoothaf_af_episode_reason_update)
{ MENU_SET_VALUE("%s", smoothaf_vlog_af_result_name(smoothaf_af_episode_reason)); }

static MENU_UPDATE_FUNC(smoothaf_af_episode_state_before_error_update)
{ MENU_SET_VALUE("%s", smoothaf_vlog_af_state_name_for(smoothaf_af_episode_state_before_error)); }

static MENU_UPDATE_FUNC(smoothaf_af_post_move_valid_update)
{ MENU_SET_VALUE("%s", smoothaf_af_post_move_valid ? "YES" : "NO"); }

static MENU_UPDATE_FUNC(smoothaf_af_last_result_valid_update)
{ MENU_SET_VALUE("%s", smoothaf_af_last_result_valid ? "YES" : "NO"); }

static MENU_UPDATE_FUNC(smoothaf_af_commands_episode_update)
{ MENU_SET_VALUE("%d", (int)smoothaf_af_commands_episode); }

static MENU_UPDATE_FUNC(smoothaf_af_auto_probe_commands_update)
{ MENU_SET_VALUE("%d", smoothaf_vlog_af.auto_probe_commands); }

static MENU_UPDATE_FUNC(smoothaf_af_algorithm_commands_update)
{ MENU_SET_VALUE("%d", (int)smoothaf_vlog_af.algorithm_commands); }

static MENU_UPDATE_FUNC(smoothaf_af_initial_score_update)
{ MENU_SET_VALUE("%d", (int)smoothaf_af_initial_score); }

static MENU_UPDATE_FUNC(smoothaf_af_post_move_score_update)
{ MENU_SET_VALUE("%d", (int)smoothaf_af_post_move_score); }

static MENU_UPDATE_FUNC(smoothaf_af_best_score_update)
{ MENU_SET_VALUE("%d", (int)smoothaf_af_best_score); }

static MENU_UPDATE_FUNC(smoothaf_af_score_delta_update)
{ MENU_SET_VALUE("%d", (int)smoothaf_af_score_delta); }

static MENU_UPDATE_FUNC(smoothaf_af_best_position_update)
{ MENU_SET_VALUE("%d", (int)smoothaf_af_best_position); }

static MENU_UPDATE_FUNC(smoothaf_af_current_position_update)
{ MENU_SET_VALUE("%d", (int)smoothaf_af_current_position); }

static MENU_UPDATE_FUNC(smoothaf_af_last_direction_update)
{ MENU_SET_VALUE("%d", (int)smoothaf_af_last_direction); }

static MENU_UPDATE_FUNC(smoothaf_af_continuous_update)
{ MENU_SET_VALUE("%s", smoothaf_vlog_af.continuous_armed ? "YES" : "NO"); }

static MENU_UPDATE_FUNC(smoothaf_af_next_block_update)
{
    int reason = smoothaf_vlog_af_next_episode_block_reason_for(
        &smoothaf_vlog_af, smoothaf_monitor.state,
        smoothaf_monitor.reference_state, smoothaf_monitor.reference_epoch,
        smoothaf_vlog_af_mode, smoothaf_enabled, (uint32_t)get_ms_clock());
    int gate = 0;
    if (smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS)
        gate = smoothaf_measure_block_reason(0);
    if (!smoothaf_enabled)
        MENU_SET_VALUE("GATE:%s", smoothaf_block_name(SMOOTHAF_BLOCK_DISABLED));
    else if (gate)
        MENU_SET_VALUE("GATE:%s", smoothaf_block_name(gate));
    else if (smoothaf_monitor.quiet_score) MENU_SET_VALUE("WAIT SCENE");
    else
        MENU_SET_VALUE("%s", smoothaf_vlog_af_next_block_name(reason));
}

static MENU_UPDATE_FUNC(smoothaf_af_recheck_update)
{
    uint32_t now = (uint32_t)get_ms_clock();
    if (!smoothaf_vlog_af.wait_for_blur_clear)
        MENU_SET_VALUE("CLEAR");
    else if ((int32_t)(now - smoothaf_vlog_af.blur_recheck_until_ms) >= 0)
        MENU_SET_VALUE("DUE");
    else
        MENU_SET_VALUE("%d ms", (int)(smoothaf_vlog_af.blur_recheck_until_ms - now));
}

static MENU_UPDATE_FUNC(smoothaf_af_movement_update)
{ MENU_SET_VALUE("%s", smoothaf_movement_state_name()); }

static int smoothaf_vlog_af_arm_block_reason(void)
{
    int reason = smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_DRY_RUN
               ? smoothaf_measure_block_reason(0) : smoothaf_block_reason();
    if ((smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_ACTIVE ||
         smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS) &&
        !smoothaf_movie_recording_allowed(
            smoothaf_vlog_af_mode, lv,
            is_movie_mode(), RECORDING_H264, RECORDING_CUSTOM, RECORDING_RAW) &&
        is_movie_mode())
        return SMOOTHAF_BLOCK_MOVIE;
    if (reason) return reason;
    if (is_manual_focus()) return SMOOTHAF_BLOCK_MANUAL_FOCUS;
    if (is_continuous_af()) return SMOOTHAF_BLOCK_CONTINUOUS_AF;
    if (is_follow_focus_active()) return SMOOTHAF_BLOCK_FOLLOW_FOCUS;
    if (is_rack_focus_enabled()) return SMOOTHAF_BLOCK_RACK_FOCUS;
    if (is_focus_stack_enabled()) return SMOOTHAF_BLOCK_FOCUS_STACK;
    if (smoothaf_vlog_step < 1 || smoothaf_vlog_step > 3) return SMOOTHAF_BLOCK_PARAMS;
    return SMOOTHAF_BLOCK_NONE;
}

static void smoothaf_menu_visibility(void);
static MENU_SELECT_FUNC(smoothaf_tracking_preset_select)
{
    /* Reapply the shown selection first when configuration was customized. */
    if (smoothaf_tracking_preset_pending || smoothaf_preset_matches())
    {
        if (priv == &smoothaf_scenario) menu_numeric_toggle(&smoothaf_scenario, delta, 0, 3);
        if (priv == &smoothaf_profile) menu_numeric_toggle(&smoothaf_profile, delta, 0, 3);
        if (priv == &smoothaf_lighting) menu_numeric_toggle(&smoothaf_lighting, delta, 0, 1);
    }
    smoothaf_tracking_preset_pending = 1;
    if (!smoothaf_is_task_running() && !smoothaf_monitor_task_requested)
        smoothaf_tracking_preset_apply();
}

static int smoothaf_preset_matches(void)
{
    struct smoothaf_preset p = smoothaf_preset_values(smoothaf_scenario, smoothaf_profile, smoothaf_lighting);
    return smoothaf_adaptive_stages &&
        smoothaf_vlog_algorithm == SMOOTHAF_ALGORITHM_CURRENT_VLOG &&
        smoothaf_smart_peak == p.peak && smoothaf_smart_loss == p.loss &&
        smoothaf_extreme_step == p.travel && smoothaf_adaptive_budget == p.budget &&
        smoothaf_edge_assist == p.low_light &&
        smoothaf_vlog_metric == SMOOTHAF_METRIC_SAD &&
        smoothaf_smart_max == p.max_step && smoothaf_medium_step == p.max_step && smoothaf_fine_step == 2 &&
        smoothaf_smart_far == p.far_mode &&
        smoothaf_smart_far_budget == p.far_budget &&
        smoothaf_smart_far_flat == p.far_flat && smoothaf_spike_filter &&
        smoothaf_monitor_interval == SMOOTHAF_MONITOR_INTERVAL_50 &&
        smoothaf_post_move_settle == SMOOTHAF_POST_MOVE_SETTLE_50 &&
        smoothaf_ep_cooldown == SMOOTHAF_EP_COOLDOWN_1000 &&
        smoothaf_operation_mode == SMOOTHAF_OPERATION_AUTO &&
        smoothaf_vlog_direction == SMOOTHAF_VLOG_DIRECTION_AUTO &&
        smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS;
}

static MENU_UPDATE_FUNC(smoothaf_preset_update)
{
    MENU_SET_VALUE("%s%s", smoothaf_scenario_names[smoothaf_scenario],
        smoothaf_tracking_preset_pending ? " PENDING" : smoothaf_preset_matches() ? "" : " *");
}

static MENU_UPDATE_FUNC(smoothaf_settings_update)
{
    smoothaf_menu_visibility();
}

static MENU_SELECT_FUNC(smoothaf_menu_mode_select)
{
    menu_numeric_toggle(&smoothaf_menu_mode, delta, 0, 1);
    smoothaf_menu_visibility();
}

static MENU_SELECT_FUNC(smoothaf_monitor_press)
{
    if (smoothaf_monitor.enabled && !smoothaf_start_af_pending &&
        !smoothaf_vlog_af.armed && !smoothaf_vlog_af.awaiting_result &&
        !smoothaf_vlog_af.continuous_armed && !smoothaf_vlog_af.automatic_rearm_armed)
        smoothaf_start_af_select(0, 0);
    else if (smoothaf_monitor.enabled)
        smoothaf_stop_select(priv, delta);
    else
        smoothaf_monitor_toggle_select(priv, delta);
}

static MENU_SELECT_FUNC(smoothaf_debug_select)
{
    menu_numeric_toggle(&smoothaf_debug_logging, delta, 0, 1);
    smoothaf_log_set_enabled(&smoothaf_log, smoothaf_debug_logging);
}
static void smoothaf_vlog_af_start_episode_now(void)
{
    int reason;
    /* The monitor task is the sole episode owner.  A direct menu edge is
     * admitted only when no terminal publication or resource handoff is in
     * progress; otherwise the caller queues one deterministic restart. */
    if (smoothaf_af_episode_summary_pending ||
        (smoothaf_af_episode_id && smoothaf_af_episode_executable &&
         !smoothaf_af_episode_complete))
    {
        smoothaf_start_af_pending = 1;
        smoothaf_last_block = SMOOTHAF_BLOCK_BUSY;
        return;
    }
    if ((smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_ACTIVE ||
         smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS) &&
        !smoothaf_enabled)
    {
        smoothaf_last_block = SMOOTHAF_BLOCK_DISABLED;
        smoothaf_af_publish_direct_block(smoothaf_last_block, 0);
        smoothaf_af_episode_result = SMOOTHAF_VLOG_AF_RESULT_BLOCKED;
        smoothaf_af_episode_reason = SMOOTHAF_VLOG_AF_RESULT_BLOCKED;
        return;
    }
    if (smoothaf_operation_mode == SMOOTHAF_OPERATION_EPISODE &&
        !smoothaf_vlog_af.armed && smoothaf_vlog_af.continuous_armed)
        smoothaf_vlog_af.continuous_armed = 0;
    if (smoothaf_vlog_af.continuous_armed)
    {
        smoothaf_last_block = SMOOTHAF_BLOCK_BUSY;
        smoothaf_af_publish_direct_block(smoothaf_last_block, 0);
        smoothaf_af_episode_result = SMOOTHAF_VLOG_AF_RESULT_BLOCKED;
        smoothaf_af_episode_reason = SMOOTHAF_VLOG_AF_RESULT_BLOCKED;
        return;
    }
    if (!smoothaf_vlog_af_can_arm(smoothaf_vlog_af_mode,
                                  smoothaf_monitor.enabled,
                                  smoothaf_is_task_running(),
                                  smoothaf_monitor_task_requested,
                                  smoothaf_vlog_af.armed))
    {
        smoothaf_last_block = smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_OFF
                            ? SMOOTHAF_BLOCK_DISABLED
                            : !smoothaf_monitor.enabled
                              ? SMOOTHAF_BLOCK_NO_MONITOR
                              : smoothaf_vlog_af.armed
                                ? SMOOTHAF_BLOCK_BUSY
                                : smoothaf_is_task_running()
                                  ? SMOOTHAF_BLOCK_OWNERSHIP
                                  : SMOOTHAF_BLOCK_BUSY;
        smoothaf_af_publish_direct_block(smoothaf_last_block, 0);
        smoothaf_af_episode_result = SMOOTHAF_VLOG_AF_RESULT_BLOCKED;
        smoothaf_af_episode_reason = SMOOTHAF_VLOG_AF_RESULT_BLOCKED;
        return;
    }
    /* SESSION_CMDS is episode-scoped admission state now.  The new-episode
     * boundary snapshots the cumulative telemetry before any command; a prior
     * terminal attempt must not reject this fresh authorization. */
    reason = smoothaf_vlog_af_arm_block_reason();
    if (reason)
    {
        smoothaf_last_block = reason;
        smoothaf_af_command_block = SMOOTHAF_VLOG_AF_BLOCK_NONE;
        smoothaf_af_publish_direct_block(reason, 0);
        smoothaf_af_episode_reason = SMOOTHAF_VLOG_AF_RESULT_BLOCKED;
        smoothaf_af_episode_state_before_error = smoothaf_vlog_af.state;
        smoothaf_af_episode_result = SMOOTHAF_VLOG_AF_RESULT_BLOCKED;
        return;
    }
    smoothaf_vlog_algorithm_start_episode();
    if (smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS)
    {
        if (smoothaf_operation_mode == SMOOTHAF_OPERATION_EPISODE)
        {
            /* In EPISODE policy, ACTIVE CONTINUOUS remains an execution mode
             * for this explicit episode, not consent to rearm afterward. */
            smoothaf_vlog_af_new_episode(
                &smoothaf_vlog_af, SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS,
                smoothaf_vlog_direction_for_episode(), smoothaf_monitor.score);
            smoothaf_vlog_af.continuous_armed = 0;
        }
        else
            smoothaf_vlog_af_arm_continuous(&smoothaf_vlog_af,
                                            smoothaf_vlog_direction_for_episode(),
                                            smoothaf_monitor.score);
        smoothaf_vlog_af_set_auto_probe(&smoothaf_vlog_af,
                                        smoothaf_vlog_direction_auto_selected());
        smoothaf_vlog_af_set_episode_limit(&smoothaf_vlog_af,
                                           smoothaf_vlog_episode_limit);
        smoothaf_vlog_configure_adaptive_episode(
            smoothaf_monitor.state == SMOOTHAF_MONITOR_POSSIBLE_BLUR,
            smoothaf_monitor.confidence);
    }
    else
    {
        smoothaf_vlog_af_new_episode(&smoothaf_vlog_af, smoothaf_vlog_af_mode,
                                     smoothaf_vlog_direction_for_episode(),
                                     smoothaf_monitor.score);
        if (smoothaf_operation_mode == SMOOTHAF_OPERATION_AUTO &&
            smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_ACTIVE)
            smoothaf_vlog_af.automatic_rearm_armed = 1;
        smoothaf_vlog_af_set_auto_probe(&smoothaf_vlog_af,
                                        smoothaf_vlog_direction_auto_selected());
        smoothaf_vlog_af_set_episode_limit(&smoothaf_vlog_af,
                                           smoothaf_vlog_episode_limit);
    }
    smoothaf_start_af_pending = 0;
    if (!smoothaf_authorization_begin_episode(&smoothaf_authorization))
    {
        smoothaf_vlog_af_stop(&smoothaf_vlog_af);
        smoothaf_last_block = SMOOTHAF_BLOCK_CANCELLED;
        smoothaf_af_episode_result = SMOOTHAF_VLOG_AF_RESULT_BLOCKED;
        smoothaf_af_episode_reason = SMOOTHAF_VLOG_AF_RESULT_BLOCKED;
        return;
    }
    smoothaf_episode_begin(SMOOTHAF_EPISODE_EVENT_ARM);
    smoothaf_vlog_configure_adaptive_episode(
        smoothaf_monitor.state == SMOOTHAF_MONITOR_POSSIBLE_BLUR,
        smoothaf_monitor.confidence);
    smoothaf_af_commands_episode = 0;
    smoothaf_af_episode_result = SMOOTHAF_VLOG_AF_RESULT_ARMED;
    smoothaf_af_episode_reason = SMOOTHAF_VLOG_AF_RESULT_ARMED;
    smoothaf_af_command_block = SMOOTHAF_VLOG_AF_BLOCK_NONE;
    smoothaf_af_episode_state_before_error = SMOOTHAF_VLOG_AF_WAITING;
    smoothaf_af_post_move_valid = 0;
    smoothaf_af_last_result_valid = 0;
    smoothaf_af_initial_score = smoothaf_monitor.score;
    smoothaf_af_post_move_score = 0;
    smoothaf_af_overlay_publish(SMOOTHAF_VLOG_AF_BLOCK_NONE);
    smoothaf_af_best_score = smoothaf_monitor.score;
    smoothaf_af_score_delta = 0;
    smoothaf_af_best_position = 0;
    smoothaf_af_current_position = 0;
    smoothaf_af_last_direction = smoothaf_af_direction_value();
}

static MENU_SELECT_FUNC(smoothaf_diag_previous_select)
{
    smoothaf_diag_refresh();
    if (smoothaf_diag_page) smoothaf_diag_page--;
}

static MENU_SELECT_FUNC(smoothaf_diag_next_select)
{
    smoothaf_diag_refresh();
    if (smoothaf_diag_page + 1 < smoothaf_diag_count) smoothaf_diag_page++;
}

static MENU_UPDATE_FUNC(smoothaf_episode_summary_update)
{
    if (!smoothaf_lock())
    {
        MENU_SET_VALUE("BUSY");
        return;
    }
    smoothaf_episode_summary_count = smoothaf_episode_summaries_snapshot(
        &smoothaf_episode_log, smoothaf_episode_summary_snapshot,
        SMOOTHAF_EPISODE_SUMMARY_CAPACITY);
    smoothaf_unlock();
    if (!smoothaf_episode_summary_count)
    {
        MENU_SET_VALUE("EMPTY");
        return;
    }
    if (smoothaf_episode_summary_page >= smoothaf_episode_summary_count)
        smoothaf_episode_summary_page = smoothaf_episode_summary_count - 1;
    if (smoothaf_episode_summary_seen_count != smoothaf_episode_summary_count)
    {
        smoothaf_episode_summary_page = smoothaf_episode_summary_count - 1;
        smoothaf_episode_summary_seen_count = smoothaf_episode_summary_count;
    }
    MENU_SET_VALUE("%d/%d id=%u %s", (int)(smoothaf_episode_summary_page + 1),
                   (int)smoothaf_episode_summary_count,
                   (unsigned)smoothaf_episode_summary_snapshot[smoothaf_episode_summary_page].episode_id,
                   smoothaf_episode_result_name(smoothaf_episode_summary_snapshot[
                       smoothaf_episode_summary_page].result));
    MENU_SET_HELP("best=%d final=%d img=%ums wait=%ums move=%ums settle=%ums lens=%ums wait2=%ums smpw=%ums cmds=%u rev=%u budget=%d/%d left=%d stage=%d step=%d sent=%d",
                  (int)smoothaf_episode_summary_snapshot[smoothaf_episode_summary_page].best_score,
                  (int)smoothaf_episode_summary_snapshot[smoothaf_episode_summary_page].final_score,
                  (unsigned)smoothaf_episode_summary_snapshot[smoothaf_episode_summary_page].image_ms,
                  (unsigned)smoothaf_episode_summary_snapshot[smoothaf_episode_summary_page].wait_ms,
                  (unsigned)smoothaf_episode_summary_snapshot[smoothaf_episode_summary_page].movement_ms,
                  (unsigned)smoothaf_episode_summary_snapshot[smoothaf_episode_summary_page].stabilization_ms,
                  (unsigned)smoothaf_episode_summary_snapshot[smoothaf_episode_summary_page].total_lens_ms,
                  (unsigned)smoothaf_episode_summary_snapshot[smoothaf_episode_summary_page].total_settle_ms,
                  (unsigned)smoothaf_episode_summary_snapshot[smoothaf_episode_summary_page].total_sample_wait_ms,
                  (unsigned)smoothaf_episode_summary_snapshot[smoothaf_episode_summary_page].commands,
                  (unsigned)smoothaf_episode_summary_snapshot[smoothaf_episode_summary_page].reversals,
                  (int)smoothaf_episode_summary_snapshot[smoothaf_episode_summary_page].adaptive_budget_configured,
                  (int)smoothaf_episode_summary_snapshot[smoothaf_episode_summary_page].adaptive_budget_effective,
                  (int)smoothaf_episode_summary_snapshot[smoothaf_episode_summary_page].adaptive_commands_remaining,
                  (int)smoothaf_episode_summary_snapshot[smoothaf_episode_summary_page].adaptive_stage,
                  (int)smoothaf_episode_summary_snapshot[smoothaf_episode_summary_page].adaptive_selected_step,
                  (int)smoothaf_episode_summary_snapshot[smoothaf_episode_summary_page].adaptive_sent_step);
}

static MENU_SELECT_FUNC(smoothaf_episode_summary_previous_select)
{
    if (smoothaf_episode_summary_page) smoothaf_episode_summary_page--;
}

static MENU_SELECT_FUNC(smoothaf_episode_summary_next_select)
{
    if (smoothaf_episode_summary_page + 1 < smoothaf_episode_summary_count)
        smoothaf_episode_summary_page++;
}

static MENU_SELECT_FUNC(smoothaf_diag_clear_select)
{
    if (smoothaf_is_task_running() || smoothaf_monitor.enabled)
        return;
    if (smoothaf_lock())
    {
        smoothaf_log_clear(&smoothaf_log);
        smoothaf_episode_log_clear(&smoothaf_episode_log);
        smoothaf_diag_count = 0;
        smoothaf_diag_page = 0;
        smoothaf_diag_seen_total = 0;
        smoothaf_episode_summary_count = 0;
        smoothaf_episode_summary_page = 0;
        smoothaf_unlock();
    }
}

static MENU_UPDATE_FUNC(smoothaf_diag_page_update)
{
    smoothaf_diag_refresh();
    MENU_SET_VALUE("%d/%d", (int)(smoothaf_diag_count ? smoothaf_diag_page + 1 : 0),
                   (int)smoothaf_diag_count);
    MENU_SET_HELP("Logging %s; newest record selected automatically.",
                  smoothaf_log.enabled ? "ON" : "OFF");
}

static MENU_UPDATE_FUNC(smoothaf_diag_entry_update)
{
    struct smoothaf_log_entry *record;
    smoothaf_diag_refresh();
    if (!smoothaf_diag_count)
    {
        MENU_SET_VALUE("EMPTY");
        MENU_SET_HELP("No records. Enable Debug Logging before an action.");
        return;
    }
    record = &smoothaf_diag_snapshot[smoothaf_diag_page];
    MENU_SET_VALUE("%s t=%ums", smoothaf_log_type_name(record->type),
                   (unsigned)record->timestamp_ms);
    switch (record->type)
    {
        case SMOOTHAF_LOG_MOVE:
            MENU_SET_HELP("dir=%d step=%d score=%d", (int)record->value1,
                          (int)record->value2, (int)record->value3);
            break;
        case SMOOTHAF_LOG_MEASURE:
            MENU_SET_HELP("score=%d mean=%d sad=%d lap=%d code=%d",
                          (int)record->value1, (int)record->value2,
                          (int)record->value3, (int)record->value4,
                          (int)record->value5);
            break;
        case SMOOTHAF_LOG_CONTROLLER:
            MENU_SET_HELP("action=%d best=%d bpos=%d pos=%d dir=%d",
                          (int)record->value1, (int)record->value2,
                          (int)record->value3, (int)record->value4,
                          (int)record->value5);
            break;
        case SMOOTHAF_LOG_ABORT:
            MENU_SET_HELP("result=%d dir=%d step=%d", (int)record->value1,
                          (int)record->value2, (int)record->value3);
            break;
        case SMOOTHAF_LOG_ERROR:
            MENU_SET_HELP("code=%d mean=%d sad=%d lap=%d", (int)record->value1,
                          (int)record->value2, (int)record->value3,
                          (int)record->value4);
            break;
        case SMOOTHAF_LOG_TASK_END:
            MENU_SET_HELP("result=%d best=%d pos=%d cmds=%d rev=%d",
                          (int)record->value1, (int)record->value2,
                          (int)record->value3, (int)record->value4,
                          (int)record->value5);
            break;
        case SMOOTHAF_LOG_MONITOR:
            MENU_SET_HELP("from=%d to=%d ref=%d smooth=%d valid=%d",
                          (int)record->value1, (int)record->value2,
                          (int)record->value3, (int)record->value4,
                          (int)record->value5);
            break;
        case SMOOTHAF_LOG_RECORDING:
            MENU_SET_HELP("edge/sample=%d class/score=%d duration=%d confidence=%d state=%d",
                          (int)record->value1, (int)record->value2,
                          (int)record->value3, (int)record->value4,
                          (int)record->value5);
            break;
        default:
            MENU_SET_HELP("v1=%d v2=%d v3=%d v4=%d v5=%d",
                          (int)record->value1, (int)record->value2,
                          (int)record->value3, (int)record->value4,
                          (int)record->value5);
            break;
    }
}

static MENU_UPDATE_FUNC(smoothaf_diag_dropped_update)
{ MENU_SET_VALUE("%d", (int)smoothaf_log.dropped); }

static MENU_UPDATE_FUNC(smoothaf_logger_fill_update)
{
    uint32_t committed = smoothaf_persist_log.reserved_tail;
    uint32_t pending = (smoothaf_persist_log.head - committed) & (SMOOTHAF_LOG_BUF_ENTRIES - 1);
    MENU_SET_VALUE("%d / %d", (int)pending, SMOOTHAF_LOG_BUF_ENTRIES - 1);
}

static MENU_UPDATE_FUNC(smoothaf_logger_dropped_update)
{ MENU_SET_VALUE("%d", (int)smoothaf_persist_log_get_dropped(&smoothaf_persist_log)); }

static MENU_UPDATE_FUNC(smoothaf_logger_fio_errors_update)
{ MENU_SET_VALUE("%d", (int)smoothaf_log_fio_get_write_errors(&smoothaf_persist_fio)); }

static MENU_UPDATE_FUNC(smoothaf_logger_fio_partials_update)
{ MENU_SET_VALUE("%d", (int)smoothaf_log_fio_get_partial_writes(&smoothaf_persist_fio)); }

static MENU_UPDATE_FUNC(smoothaf_logger_fio_files_update)
{ MENU_SET_VALUE("%d", (int)smoothaf_persist_fio.total_files_written); }

static MENU_UPDATE_FUNC(smoothaf_measure_result_update)
{
    switch (smoothaf_last_measure_code)
    {
        case SMOOTHAF_MEASURE_OK:
            MENU_SET_VALUE("OK score=%d", (int)smoothaf_last_score);
            break;
        case SMOOTHAF_MEASURE_LOW:
            MENU_SET_VALUE("LOW score=%d", (int)smoothaf_last_score);
            break;
        case SMOOTHAF_MEASURE_ERROR:
            MENU_SET_VALUE("ERROR %s", smoothaf_block_name(smoothaf_last_block));
            break;
        default:
            MENU_SET_VALUE("WAITING");
            break;
    }
    MENU_SET_HELP("mean=%d sad=%d lap=%d blk=%s t=%dms",
                  (int)smoothaf_last_mean, (int)smoothaf_last_sad,
                  (int)smoothaf_last_laplacian,
                  smoothaf_block_name(smoothaf_last_block),
                  (int)smoothaf_last_time);
}

static MENU_UPDATE_FUNC(smoothaf_vlog_af_commands_update)
{ MENU_SET_VALUE("%d", (int)smoothaf_vlog_af.session_commands); }

static MENU_UPDATE_FUNC(smoothaf_vlog_af_available_update)
{ MENU_SET_VALUE("%d", (int)smoothaf_vlog_af_commands_available(&smoothaf_vlog_af)); }

static MENU_UPDATE_FUNC(smoothaf_adaptive_budget_status_update)
{
    struct smoothaf_vlog_af *af = &smoothaf_vlog_af;
    int configured = smoothaf_stage_effective_budget(smoothaf_adaptive_budget);
    int effective = af->adaptive_enabled ? af->adaptive_budget_snapshot : 0;
    uint32_t remaining = af->adaptive_enabled
                       ? smoothaf_vlog_af_algorithm_commands_available(af) : 0;
    MENU_SET_VALUE("cfg=%d eff=%d used=%u left=%u stage=%s sel=%d sent=%d",
                   configured, effective, (unsigned)af->algorithm_commands,
                   (unsigned)remaining, smoothaf_stage_name(af->adaptive_stage),
                   smoothaf_stage_configured_step(
                       af->adaptive_stage, af->adaptive_initial_step,
                       af->adaptive_medium_step, af->adaptive_fine_step,
                       af->command_step), af->command_step);
}

static MENU_UPDATE_FUNC(smoothaf_vlog_af_last_command_update)
{
    uint32_t now = (uint32_t)get_ms_clock();
    MENU_SET_VALUE("%d ms", smoothaf_vlog_af.last_command_ms
                   ? (int)(now - smoothaf_vlog_af.last_command_ms) : -1);
}

static MENU_UPDATE_FUNC(smoothaf_vlog_af_timeout_update)
{ MENU_SET_VALUE("%d ms", (int)smoothaf_vlog_af_timeout_remaining(
                              &smoothaf_vlog_af, (uint32_t)get_ms_clock())); }

static MENU_UPDATE_FUNC(smoothaf_af_episodes_completed_update)
{ MENU_SET_VALUE("%d", (int)smoothaf_vlog_af.episodes_completed); }

static MENU_UPDATE_FUNC(smoothaf_af_consecutive_failures_update)
{ MENU_SET_VALUE("%d", smoothaf_vlog_af.consecutive_failures); }

static MENU_UPDATE_FUNC(smoothaf_af_cooldown_update)
{ MENU_SET_VALUE("%d ms", (int)smoothaf_vlog_af_cooldown_remaining(
                               &smoothaf_vlog_af, (uint32_t)get_ms_clock())); }

static const char *smoothaf_algorithm_name(void)
{
    return smoothaf_algorithm_name_for(smoothaf_test_session
                                       ? smoothaf_af_mode
                                       : smoothaf_vlog_algorithm_active);
}

static const char *smoothaf_algorithm_phase_name(void)
{
    if (!smoothaf_test_session && smoothaf_vlog_af.armed)
        return smoothaf_vlog_af_state_name();
    if (!smoothaf_test_session || !smoothaf_last_algorithm_valid) return "N/A";
    switch (smoothaf_last_phase)
    {
        case 1: return "ACQUISITION";
        case 2: return "REFINEMENT";
        case 3: return "CONFIRM";
        case 4: return "RETURN";
        default: return "SEARCH";
    }
}

static const char *smoothaf_movement_state_name(void)
{
    if (smoothaf_test_session)
    {
        if (smoothaf_status == SMOOTHAF_STATUS_MEASURING) return "TEST MEASURING";
        if (smoothaf_status == SMOOTHAF_STATUS_MOVING) return "TEST MOVING";
    }
    if (smoothaf_vlog_af.awaiting_result)
        return "POST-MOVE PENDING";
    switch (smoothaf_physical_movement_state)
    {
        case SMOOTHAF_MOVEMENT_MOVING: return "MOVING";
        case SMOOTHAF_MOVEMENT_COMPLETE: return "COMPLETE";
        case SMOOTHAF_MOVEMENT_FAILED: return "FAILED";
        default: return "IDLE";
    }
}

static const char *smoothaf_runtime_stage_name(void)
{
    switch (smoothaf_runtime_stage)
    {
        case SMOOTHAF_RUNTIME_STAGE_INIT: return "INIT";
        case SMOOTHAF_RUNTIME_STAGE_SEM_CREATE: return "SEM CREATE";
        case SMOOTHAF_RUNTIME_STAGE_READY: return "READY";
        case SMOOTHAF_RUNTIME_STAGE_SEM_TAKE: return "SEM TAKE";
        case SMOOTHAF_RUNTIME_STAGE_SEM_GIVE: return "SEM GIVE";
        case SMOOTHAF_RUNTIME_STAGE_FIO_TASK: return "FIO TASK";
        case SMOOTHAF_RUNTIME_STAGE_TASK_CREATE: return "TASK CREATE";
        case SMOOTHAF_RUNTIME_STAGE_TASK_RUNNING: return "TASK RUNNING";
        default: return "NONE";
    }
}

static const char *smoothaf_runtime_result_name(int result)
{
    switch (result)
    {
        case SMOOTHAF_RUNTIME_RESULT_NO_HANDLE: return "NO HANDLE";
        case SMOOTHAF_RUNTIME_RESULT_UNSET: return "UNSET";
        case SMOOTHAF_RUNTIME_RESULT_NOT_CALLED: return "N/A";
        case 0: return "OK";
        default: return "FAIL";
    }
}

static const char *smoothaf_runtime_task_result_name(int result)
{
    switch (result)
    {
        case SMOOTHAF_RUNTIME_RESULT_UNSET: return "UNSET";
        case 1: return "OK";
        case 2: return "NULL";
        case 3: return "INVALID";
        default: return "N/A";
    }
}

static MENU_UPDATE_FUNC(smoothaf_runtime_stage_update)
{ MENU_SET_VALUE("%s", smoothaf_runtime_stage_name()); }

static MENU_UPDATE_FUNC(smoothaf_runtime_init_state_update)
{
    MENU_SET_VALUE("S=%d F=%d X=%d D=%d St=%d E=%d L=%d", (int)smoothaf_runtime_init_started,
                   (int)smoothaf_runtime_init_finished, (int)smoothaf_runtime_init_failed,
                   (int)smoothaf_runtime_init_duplicates, (int)smoothaf_runtime_init_stage,
                   (int)smoothaf_runtime_init_first_error, (int)smoothaf_runtime_init_lifecycle);
}

static MENU_UPDATE_FUNC(smoothaf_runtime_sem_create_update)
{
    if (smoothaf_runtime_sem_create_result == 1)
        MENU_SET_VALUE("OK");
    else if (smoothaf_runtime_sem_create_result == 0)
        MENU_SET_VALUE("NULL");
    else
        MENU_SET_VALUE("UNSET");
}

static MENU_UPDATE_FUNC(smoothaf_runtime_sem_handle_update)
{ MENU_SET_VALUE("0x%08x", (unsigned)smoothaf_runtime_sem_handle); }

static MENU_UPDATE_FUNC(smoothaf_runtime_sem_current_update)
{ MENU_SET_VALUE("0x%08x", (unsigned)(uintptr_t)smoothaf_sem); }

static MENU_UPDATE_FUNC(smoothaf_runtime_sem_snapshot_update)
{
    MENU_SET_VALUE("S=0x%08x C=0x%08x", (unsigned)smoothaf_runtime_sem_storage_address,
                   (unsigned)smoothaf_runtime_sem_created_value);
}

static MENU_UPDATE_FUNC(smoothaf_runtime_sem_copy_update)
{
    MENU_SET_VALUE("P=0x%08x E=0x%08x", (unsigned)smoothaf_runtime_sem_copied_value,
                   (unsigned)smoothaf_runtime_sem_post_create_value);
}

static MENU_UPDATE_FUNC(smoothaf_runtime_sem_end_update)
{
    MENU_SET_VALUE("E=0x%08x N=0x%08x", (unsigned)smoothaf_runtime_sem_end_init_value,
                   (unsigned)smoothaf_runtime_sem_first_no_handle_value);
}

static MENU_UPDATE_FUNC(smoothaf_runtime_take_result_update)
{ MENU_SET_VALUE("%s(%d)", smoothaf_runtime_result_name(smoothaf_runtime_first_take_result), (int)smoothaf_runtime_first_take_result); }

static MENU_UPDATE_FUNC(smoothaf_runtime_last_take_update)
{ MENU_SET_VALUE("%s(%d)", smoothaf_runtime_result_name(smoothaf_runtime_last_take_result), (int)smoothaf_runtime_last_take_result); }

static MENU_UPDATE_FUNC(smoothaf_runtime_take_duration_update)
{
    if (smoothaf_runtime_first_take_result == SMOOTHAF_RUNTIME_RESULT_UNSET ||
        smoothaf_runtime_first_take_result == SMOOTHAF_RUNTIME_RESULT_NOT_CALLED ||
        smoothaf_runtime_first_take_result == SMOOTHAF_RUNTIME_RESULT_NO_HANDLE)
        MENU_SET_VALUE("N/A");
    else
        MENU_SET_VALUE("%d ms", (int)smoothaf_runtime_first_take_duration);
}

static MENU_UPDATE_FUNC(smoothaf_runtime_last_take_duration_update)
{
    if (smoothaf_runtime_take_count == 0 ||
        smoothaf_runtime_last_take_result == SMOOTHAF_RUNTIME_RESULT_NO_HANDLE)
        MENU_SET_VALUE("N/A");
    else
        MENU_SET_VALUE("%d ms", (int)smoothaf_runtime_last_take_duration);
}

static MENU_UPDATE_FUNC(smoothaf_runtime_give_result_update)
{ MENU_SET_VALUE("%s(%d)", smoothaf_runtime_result_name(smoothaf_runtime_first_give_result), (int)smoothaf_runtime_first_give_result); }

static MENU_UPDATE_FUNC(smoothaf_runtime_last_give_update)
{ MENU_SET_VALUE("%s(%d)", smoothaf_runtime_result_name(smoothaf_runtime_last_give_result), (int)smoothaf_runtime_last_give_result); }

static MENU_UPDATE_FUNC(smoothaf_runtime_give_duration_update)
{
    if (smoothaf_runtime_give_count == 0)
        MENU_SET_VALUE("N/A");
    else
        MENU_SET_VALUE("%d ms", (int)smoothaf_runtime_first_give_duration);
}

static MENU_UPDATE_FUNC(smoothaf_runtime_last_give_duration_update)
{
    if (smoothaf_runtime_give_count == 0)
        MENU_SET_VALUE("N/A");
    else
        MENU_SET_VALUE("%d ms", (int)smoothaf_runtime_last_give_duration);
}

static MENU_UPDATE_FUNC(smoothaf_runtime_counter_update)
{ MENU_SET_VALUE("T=%d F=%d", (int)smoothaf_runtime_take_count, (int)smoothaf_runtime_take_failures); }

static MENU_UPDATE_FUNC(smoothaf_runtime_give_counter_update)
{ MENU_SET_VALUE("G=%d F=%d", (int)smoothaf_runtime_give_count, (int)smoothaf_runtime_give_failures); }

static MENU_UPDATE_FUNC(smoothaf_runtime_caller_update)
{ MENU_SET_VALUE("T=0x%08x G=0x%08x", (unsigned)smoothaf_runtime_last_take_caller, (unsigned)smoothaf_runtime_last_give_caller); }

static MENU_UPDATE_FUNC(smoothaf_runtime_owner_update)
{ MENU_SET_VALUE("C=0x%08x L=0x%08x", (unsigned)smoothaf_runtime_owner, (unsigned)smoothaf_runtime_last_owner); }

static MENU_UPDATE_FUNC(smoothaf_runtime_hold_update)
{
    if (smoothaf_runtime_lock_held)
        MENU_SET_VALUE("HELD %d ms", (int)((uint32_t)get_ms_clock() - smoothaf_runtime_hold_start_ms));
    else if (smoothaf_runtime_give_count == 0)
        MENU_SET_VALUE("N/A");
    else
        MENU_SET_VALUE("LAST %d ms", (int)smoothaf_runtime_last_hold_duration);
}

static MENU_UPDATE_FUNC(smoothaf_runtime_task_create_update)
{ MENU_SET_VALUE("F=%s L=%s %d/%d", smoothaf_runtime_task_result_name(smoothaf_runtime_first_task_create_result), smoothaf_runtime_task_result_name(smoothaf_runtime_last_task_create_result), (int)smoothaf_runtime_task_create_count, (int)smoothaf_runtime_task_create_failures); }

static MENU_UPDATE_FUNC(smoothaf_runtime_task_state_update)
{
    if (smoothaf_task_running)
        MENU_SET_VALUE("RUNNING");
    else if (!smoothaf_task_exited)
        MENU_SET_VALUE("STOPPING");
    else if (smoothaf_runtime_last_task_create_result == 2 ||
             smoothaf_runtime_last_task_create_result == 3)
        MENU_SET_VALUE("CREATE ERROR");
    else
        MENU_SET_VALUE("IDLE");
}

static MENU_UPDATE_FUNC(smoothaf_runtime_logger_update)
{
    const char *task_state = smoothaf_fio_task_running
                           ? (smoothaf_fio_shutdown_requested ? "STOPPING" : "RUNNING")
                           : (smoothaf_runtime_fio_failed ? "FAILED" :
                              smoothaf_fio_task_starting ? "STARTING" :
                              smoothaf_fio_shutdown_requested ? "STOPPED" :
                              "INACTIVE");
    MENU_SET_VALUE("L=%s F=%s%s E=%s P=%s T=%s",
                   smoothaf_logger_enabled ? "ON" : "OFF",
                   smoothaf_logger_fio_enabled ? "ON" : "OFF",
                   smoothaf_runtime_fio_failed ? "!" : "",
                   smoothaf_log_fio_is_enabled(&smoothaf_persist_fio) ? "ON" : "OFF",
                   smoothaf_persist_fio.config_pending ? "YES" : "NO",
                   task_state);
    MENU_SET_HELP("path=%s file=%s idx=%d files=%d/%d exhaustions=%d err=%s(%d) task=0x%08x exit=%d drain=%d C=%s/%s %d/%d pub=%d fl=%d fill=%d ring=%s batch=%s retry=%s open=%d bytes=%d errcnt=%d part=%d",
                  SMOOTHAF_LOG_FIO_DIR,
                  smoothaf_persist_fio.current_filename[0]
                      ? smoothaf_persist_fio.current_filename : "(none)",
                  (int)smoothaf_persist_fio.file_index,
                  (int)smoothaf_persist_fio.total_files_written,
                  (int)smoothaf_persist_fio.max_files,
                  (int)smoothaf_persist_fio.max_files_reached,
                  smoothaf_log_fio_error_name(smoothaf_persist_fio.last_error),
                  (int)smoothaf_persist_fio.last_error,
                  (unsigned)smoothaf_runtime_fio_task_handle,
                  (int)smoothaf_fio_task_exited,
                  (int)smoothaf_fio_shutdown_passes,
                  smoothaf_runtime_task_result_name(smoothaf_runtime_first_fio_task_create_result),
                  smoothaf_runtime_task_result_name(smoothaf_runtime_last_fio_task_create_result),
                  (int)smoothaf_runtime_fio_task_create_count,
                  (int)smoothaf_runtime_fio_task_create_failures,
                  (int)smoothaf_persist_log_get_published(&smoothaf_persist_log),
                  (int)smoothaf_persist_log_get_flushed(&smoothaf_persist_log),
                  (int)smoothaf_persist_log_get_fill(&smoothaf_persist_log),
                  smoothaf_persist_log_is_empty(&smoothaf_persist_log) ? "NO" : "YES",
                  smoothaf_persist_log_consumer_pending(&smoothaf_persist_log) ? "YES" : "NO",
                  smoothaf_log_fio_retry_pending(&smoothaf_persist_fio) ? "YES" : "NO",
                  (int)smoothaf_persist_fio.file_open_attempts,
                  (int)smoothaf_persist_fio.bytes_written,
                  (int)smoothaf_persist_fio.write_errors,
                  (int)smoothaf_persist_fio.partial_writes);
}

static const char *smoothaf_runtime_error_name(int error)
{
    switch (error)
    {
        case SMOOTHAF_RUNTIME_ERROR_SEM_CREATE: return "SEM CREATE";
        case SMOOTHAF_RUNTIME_ERROR_SEM_TAKE: return "SEM TAKE";
        case SMOOTHAF_RUNTIME_ERROR_SEM_GIVE: return "SEM GIVE";
        case SMOOTHAF_RUNTIME_ERROR_TASK_CREATE: return "TASK CREATE";
        case SMOOTHAF_RUNTIME_ERROR_FIO_TASK: return "FIO TASK";
        case SMOOTHAF_RUNTIME_ERROR_READY: return "READY INVARIANT";
        case SMOOTHAF_RUNTIME_ERROR_INIT_DUPLICATE: return "INIT DUPLICATE";
        default: return "NONE";
    }
}

static MENU_UPDATE_FUNC(smoothaf_runtime_first_error_update)
{ MENU_SET_VALUE("%s(%d) r=%d", smoothaf_runtime_error_name(smoothaf_runtime_first_error), (int)smoothaf_runtime_first_error, (int)smoothaf_runtime_first_error_result); }

static MENU_UPDATE_FUNC(smoothaf_runtime_error_update)
{ MENU_SET_VALUE("%s(%d) r=%d", smoothaf_runtime_error_name(smoothaf_runtime_last_error), (int)smoothaf_runtime_last_error, (int)smoothaf_runtime_last_error_result); }

static MENU_UPDATE_FUNC(smoothaf_build_info_update)
{ MENU_SET_VALUE("%s", SMOOTHAF_BUILD_ID); }

static MENU_UPDATE_FUNC(smoothaf_algorithm_update)
{ MENU_SET_VALUE("%s", smoothaf_algorithm_name()); }

static MENU_UPDATE_FUNC(smoothaf_algorithm_phase_update)
{ MENU_SET_VALUE("%s", smoothaf_algorithm_phase_name()); }

static MENU_UPDATE_FUNC(smoothaf_algorithm_direction_step_update)
{ MENU_SET_VALUE("%d / %d", (int)smoothaf_search_direction, smoothaf_test_step); }

static MENU_UPDATE_FUNC(smoothaf_algorithm_best_score_update)
{
    if (smoothaf_test_session)
        MENU_SET_VALUE("%d", (int)smoothaf_last_best);
    else
        MENU_SET_VALUE("%d", (int)smoothaf_vlog_af.best);
}

static MENU_UPDATE_FUNC(smoothaf_algorithm_best_position_update)
{
    if (smoothaf_test_session)
        MENU_SET_VALUE("%d", (int)smoothaf_last_algorithm_focus_pos);
    else
        MENU_SET_VALUE("%d", (int)smoothaf_vlog_af.best_position);
}

static MENU_UPDATE_FUNC(smoothaf_algorithm_search_evolution_update)
{
    if (smoothaf_test_session)
        MENU_SET_VALUE("cmd=%d", (int)smoothaf_last_commands);
    else
        MENU_SET_VALUE("cmd=%d", (int)smoothaf_vlog_af.algorithm_commands);
}

static MENU_UPDATE_FUNC(smoothaf_test_commands_update)
{
    MENU_SET_VALUE("%d", (int)smoothaf_last_commands);
}

static MENU_UPDATE_FUNC(smoothaf_test_best_score_update)
{
    MENU_SET_VALUE("%d", (int)smoothaf_last_best);
}

static MENU_UPDATE_FUNC(smoothaf_test_best_position_update)
{
    MENU_SET_VALUE("%d", (int)smoothaf_last_algorithm_focus_pos);
}

static MENU_UPDATE_FUNC(smoothaf_algorithm_movement_update)
{ MENU_SET_VALUE("%s", smoothaf_movement_state_name()); }

static MENU_UPDATE_FUNC(smoothaf_algorithm_reversals_update)
{
    int reversals = smoothaf_test_session
                   ? (int)smoothaf_last_reversals
                   : (int)smoothaf_vlog_af.reversals;
    MENU_SET_VALUE("%d", reversals);
}

static MENU_UPDATE_FUNC(smoothaf_algorithm_convergence_update)
{ MENU_SET_VALUE("%s", smoothaf_vlog_af_result_name(smoothaf_af_episode_result)); }

static MENU_UPDATE_FUNC(smoothaf_algorithm_evaluation_update)
{
    MENU_SET_VALUE("%s", smoothaf_physical_movement_state == SMOOTHAF_MOVEMENT_MOVING
                   ? "Moving" : "Idle");
}

static MENU_UPDATE_FUNC(smoothaf_algorithm_last_result_update)
{
    MENU_SET_VALUE("%s", smoothaf_test_session && smoothaf_last_algorithm_valid
                   ? smoothaf_status_name_for(smoothaf_last_algorithm_status)
                   : smoothaf_vlog_af_result_name(smoothaf_vlog_af.episode_result));
}

static MENU_UPDATE_FUNC(smoothaf_algorithm_time_update)
{ MENU_SET_VALUE("%d ms", (int)smoothaf_last_time); }

static MENU_UPDATE_FUNC(smoothaf_test_auto_reversals_update)
{ MENU_SET_VALUE("%d / %d", (int)smoothaf_test_auto_reversals, SMOOTHAF_AUTO_MAX_REVERSALS); }

static const char *smoothaf_test_auto_result_name(int result)
{
    switch (result)
    {
        case SMOOTHAF_AUTO_FIRST_IMPROVED: return "FIRST IMPROVED";
        case SMOOTHAF_AUTO_OPPOSITE_IMPROVED: return "OPPOSITE IMPROVED";
        case SMOOTHAF_AUTO_UNCERTAIN: return "UNCERTAIN";
        case SMOOTHAF_AUTO_LOW_CONFIDENCE: return "LOW CONFIDENCE";
        case SMOOTHAF_AUTO_INVALID: return "INVALID";
        case SMOOTHAF_AUTO_ABORTED: return "ABORTED";
        case SMOOTHAF_AUTO_LIMIT: return "LIMIT";
        default: return "N/A";
    }
}

static MENU_UPDATE_FUNC(smoothaf_test_auto_result_update)
{ MENU_SET_VALUE("%s", smoothaf_test_auto_result_name(smoothaf_test_auto_result)); }

static MENU_UPDATE_FUNC(smoothaf_test_auto_commands_update)
{ MENU_SET_VALUE("%d / %d", (int)smoothaf_test_auto_commands, SMOOTHAF_AUTO_MAX_COMMANDS); }

static MENU_UPDATE_FUNC(smoothaf_test_auto_scores_update)
{
    MENU_SET_VALUE("%d -> %d", (int)smoothaf_test_auto_first_score,
                   (int)smoothaf_test_auto_opposite_score);
}

static MENU_UPDATE_FUNC(smoothaf_test_auto_deltas_update)
{
    MENU_SET_VALUE("%d / %d", (int)smoothaf_test_auto_first_delta,
                   (int)smoothaf_test_auto_opposite_delta);
}

static MENU_UPDATE_FUNC(smoothaf_monitor_confidence_update)
{ MENU_SET_VALUE("valid=%d low=%d", (int)smoothaf_monitor.metrics.valid,
                  (int)smoothaf_monitor.metrics.low_confidence); }

static void smoothaf_disable_runtime(void)
{
    int monitor_was_enabled = smoothaf_monitor.enabled;
    int monitor_task = monitor_was_enabled && smoothaf_task_running;
    smoothaf_start_af_pending = 0;
    smoothaf_enabled = 0;
    smoothaf_authorization_invalidate(&smoothaf_authorization);
    smoothaf_vlog_af.automatic_rearm_armed = 0;
    if (monitor_task)
    {
        /* Enable is movement authorization, not the monitor switch.  The
         * monitor remains alive for passive observations; its next pass sees
         * !smoothaf_enabled and cancels any armed physical episode. */
        smoothaf_cancel = 0;
        smoothaf_task_stop_requested = 0;
        smoothaf_d1_gate_clear_stop(&smoothaf_d1_gate);
    }
    else
    {
        smoothaf_d1_gate_signal_stop_urgent(&smoothaf_d1_gate);
        smoothaf_cancel = 1;
        smoothaf_task_stop_requested = 1;
        if (!smoothaf_task_running) smoothaf_status = SMOOTHAF_STATUS_IDLE;
        smoothaf_request_episode_stop();
    }
    if (smoothaf_af_episode_result == SMOOTHAF_VLOG_AF_RESULT_NONE ||
        smoothaf_af_episode_result == SMOOTHAF_VLOG_AF_RESULT_ARMED)
        smoothaf_af_episode_result = smoothaf_vlog_af.episode_result;
    smoothaf_cancel_pending_measure();
    smoothaf_movie_automatic_session = 0;
    smoothaf_movie_start_pending = 0;
}

static void smoothaf_enable_select(void *priv, int delta)
{
    int was_enabled = smoothaf_enabled;
    if (!priv) return;
    menu_numeric_toggle((int *)priv, delta, 0, 1);
    if (was_enabled && !smoothaf_enabled)
    {
        /* Direct Enable=OFF is the same lifecycle boundary as STOP. */
        smoothaf_disable_runtime();
    }
    else if (!was_enabled && smoothaf_enabled)
    {
        /* Enable=ON is the explicit recovery boundary after STOP/OFF. */
        smoothaf_authorization_prepare_explicit_episode(&smoothaf_authorization);
        if (!smoothaf_is_task_running() && !smoothaf_monitor.enabled)
        {
            smoothaf_cancel = 0;
            smoothaf_task_stop_requested = 0;
            smoothaf_d1_gate_clear_stop(&smoothaf_d1_gate);
            if (!smoothaf_authorization_expired(&smoothaf_authorization) &&
                (smoothaf_status == SMOOTHAF_STATUS_CANCELLED ||
                 smoothaf_status == SMOOTHAF_STATUS_IDLE))
                smoothaf_status = SMOOTHAF_STATUS_IDLE;
        }
    }
}

static MENU_SELECT_FUNC(smoothaf_stop_select)
{
    (void)priv;
    (void)delta;
    smoothaf_authorization_invalidate(&smoothaf_authorization);
    smoothaf_enabled = 0;
    smoothaf_vlog_af.automatic_rearm_armed = 0;
    smoothaf_request_episode_stop();
    smoothaf_cancel_pending_measure();
    smoothaf_movie_automatic_session = 0;
    smoothaf_movie_start_pending = 0;
}

/* Emergency stop does not acquire smoothaf_sem: it remains usable while a
 * focus task owns the semaphore or is blocked in lens_focus(). */
static MENU_UPDATE_FUNC(smoothaf_status_update)
{
    MENU_SET_VALUE("%s", smoothaf_status_name());
    if (smoothaf_last_block)
    {
        MENU_SET_HELP("score=%d mean=%d t=%dms pos=%d blk=%s call=%d ret=%d",
                      (int)smoothaf_last_score, (int)smoothaf_last_mean,
                      (int)smoothaf_last_time, (int)smoothaf_last_focus_pos,
                      smoothaf_block_name(smoothaf_last_block),
                      (int)smoothaf_last_lens_called,
                      (int)smoothaf_last_lens_return);
    }
    else
    {
        MENU_SET_HELP("score=%d best=%d mean=%d t=%dms pos=%d cmds=%d rev=%d",
                      (int)smoothaf_last_score, (int)smoothaf_last_best,
                      (int)smoothaf_last_mean, (int)smoothaf_last_time,
                      (int)smoothaf_last_focus_pos,
                      (int)smoothaf_last_commands,
                      (int)smoothaf_last_reversals);
    }
}

/* These pages are deliberately read-only and contain no operational callbacks.
 * The diagnostic root is registered before the mandatory semaphore attempt so
 * a failed module can still expose evidence without publishing AF handlers. */
static struct menu_entry smoothaf_runtime_menu[] =
{
    { .name = "Runtime Stage", .update = smoothaf_runtime_stage_update },
    { .name = "Init S/F/X/St/E", .update = smoothaf_runtime_init_state_update },
    { .name = "Semaphore Create", .update = smoothaf_runtime_sem_create_update },
    { .name = "Semaphore Handle", .update = smoothaf_runtime_sem_handle_update },
    { .name = "Semaphore Current", .update = smoothaf_runtime_sem_current_update },
    { .name = "Semaphore Snap S/C", .update = smoothaf_runtime_sem_snapshot_update },
    { .name = "Semaphore Snap P/E", .update = smoothaf_runtime_sem_copy_update },
    { .name = "Semaphore Snap E/N", .update = smoothaf_runtime_sem_end_update },
    { .name = "First Take Result", .update = smoothaf_runtime_take_result_update },
    { .name = "Last Take Result", .update = smoothaf_runtime_last_take_update },
    { .name = "First Take Duration", .update = smoothaf_runtime_take_duration_update },
    { .name = "Last Take Duration", .update = smoothaf_runtime_last_take_duration_update },
    { .name = "First Give Result", .update = smoothaf_runtime_give_result_update },
    { .name = "Last Give Result", .update = smoothaf_runtime_last_give_update },
    { .name = "First Give Duration", .update = smoothaf_runtime_give_duration_update },
    { .name = "Last Give Duration", .update = smoothaf_runtime_last_give_duration_update },
    { .name = "Take Counters", .update = smoothaf_runtime_counter_update },
    { .name = "Give Counters", .update = smoothaf_runtime_give_counter_update },
    { .name = "Last Callers", .update = smoothaf_runtime_caller_update },
    { .name = "Semaphore Owner", .update = smoothaf_runtime_owner_update },
    { .name = "Last Hold Duration", .update = smoothaf_runtime_hold_update },
    { .name = "Task Create Result", .update = smoothaf_runtime_task_create_update },
    { .name = "Task State", .update = smoothaf_runtime_task_state_update },
    { .name = "Logger/FIO State", .update = smoothaf_runtime_logger_update },
    { .name = "First Runtime Error", .update = smoothaf_runtime_first_error_update },
    { .name = "Last Runtime Error", .update = smoothaf_runtime_error_update },
    MENU_EOL,
};

/* The pre-init menu is flat by design.  It has no submenu callback, no
 * private configuration pointer and no task/FIO/controller reads. */
static struct menu_entry smoothaf_runtime_init_menu[] =
{
    { .name = "Runtime Stage", .update = smoothaf_runtime_stage_update },
    { .name = "Init S/F/X/St/E", .update = smoothaf_runtime_init_state_update },
    { .name = "Semaphore Create", .update = smoothaf_runtime_sem_create_update },
    { .name = "Semaphore Handle", .update = smoothaf_runtime_sem_handle_update },
    { .name = "Semaphore Current", .update = smoothaf_runtime_sem_current_update },
    { .name = "Semaphore Snap S/C", .update = smoothaf_runtime_sem_snapshot_update },
    { .name = "Semaphore Snap P/E", .update = smoothaf_runtime_sem_copy_update },
    { .name = "Semaphore Snap E/N", .update = smoothaf_runtime_sem_end_update },
    { .name = "First Take Result", .update = smoothaf_runtime_take_result_update },
    { .name = "Last Take Result", .update = smoothaf_runtime_last_take_update },
    { .name = "First Runtime Error", .update = smoothaf_runtime_first_error_update },
    { .name = "Last Runtime Error", .update = smoothaf_runtime_error_update },
};

static struct menu_entry smoothaf_menu[] =
{
    { .name = "Enable", .priv = (void *)&smoothaf_enabled, .max = 1,
      .select = smoothaf_enable_select,
      .help = "Enable autofocus movement; OFF cancels active work and prevents new movement." },
    { .name = "AF Controller", .priv = &smoothaf_controller_root_selection,
      .min = SMOOTHAF_CONTROLLER_ADAPTIVE, .max = SMOOTHAF_CONTROLLER_CLASSIC_VLOG,
      .choices = CHOICES("Smart AF", "Classic AF"),
      .select = smoothaf_controller_root_select,
      .update = smoothaf_controller_root_update,
      .help = "Choose Smart AF or Classic AF; Classic AF contains the legacy controller choices." },
    { .name = "AF Operation", .select = menu_open_submenu,
      .children = (struct menu_entry[]){
        { .name = "Movie Active Exp", .priv = &smoothaf_movie_active_experimental, .max = 1,
          .help = "Permit Adaptive HC movement during H.264 recording (saved preference)." },
        { .name = "Spike Filter", .priv = &smoothaf_spike_filter, .max = 1,
          .help = "Recheck a sudden sharpness gain once before moving again." },
        { .name = "Edge Assist Exp", .priv = &smoothaf_edge_assist, .max = 1,
          .help = "Try adjacent regions on a weak center. Restart monitoring to reselect." },
        { .name = "Mode", .priv = &smoothaf_operation_mode,
          .min = SMOOTHAF_OPERATION_AUTO, .max = SMOOTHAF_OPERATION_EPISODE,
          .choices = CHOICES("AUTO", "EPISODE"),
          .help = "AUTO permits automatic acquisition; EPISODE waits for Monitoring to arm AF." },
        { .name = "AF Mode", .priv = (void *)&smoothaf_vlog_af_mode,
          .min = SMOOTHAF_VLOG_AF_OFF, .max = SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS,
          .choices = CHOICES("OFF", "DRY RUN", "ACTIVE", "ACTIVE CONTINUOUS"),
          .select = smoothaf_vlog_af_mode_select,
          .update = smoothaf_vlog_af_mode_update,
          .help = "Execution permission; independent from Operation Mode." },
        { .name = "Scene Tracking", .select = menu_open_submenu,
          .children = (struct menu_entry[]){
            { .name = "Use Background", .priv = &smoothaf_bg_use, .max = 1,
              .help = "Smart Vlog; learned background clears at power off." },
            { .name = "Scan Mode", .priv = &smoothaf_scan_mode, .max = 2,
              .choices = CHOICES("Quick","Standard","Full"), .update = smoothaf_scan_mode_update,
              .help = "Select background scan range." },
            { .name = "Learn Background", .select = smoothaf_learn_select, .update = smoothaf_learn_update,
              .help = "Pre-focus on subject distance, STOP monitor, Enable ON, REC off. Exit frame in 5s." },
            { .name = "Clear Background", .select = smoothaf_clear_bg_select,
              .help = "Clear RAM reference after STOP." },
            { .name = "Focus Map", .priv = &smoothaf_focus_map, .max = 3,
              .choices = CHOICES("OFF","ROI","Edges","Tracking"), .update = smoothaf_focus_map_update,
              .help = "Requires Overlay and Global Draw." },
            MENU_EOL,
          } },
        { .name = "Operation Status", .update = smoothaf_operation_status_update },
        { .name = "Episode Status", .update = smoothaf_episode_status_update },
        MENU_EOL,
      } },
    { .name = "Menu Mode", .priv = &smoothaf_menu_mode, .max = 1,
      .choices = CHOICES("Simple", "Advanced"), .select = smoothaf_menu_mode_select,
      .help = "Switch menu presentation; preserves AF settings." },
    { .name = "Preset", .priv = &smoothaf_scenario, .max = 3,
      .choices = CHOICES("Vlog", "Subject", "Movement", "Static"), .select = smoothaf_tracking_preset_select,
      .update = smoothaf_preset_update, .help = "Choose scenario. * means manual tuning; select a profile to apply again." },
    { .name = "AF Profile", .priv = &smoothaf_profile, .max = 3,
      .choices = CHOICES("Stable", "Balanced", "Fast", "Cinematic"), .select = smoothaf_tracking_preset_select,
      .update = smoothaf_profile_update, .help = "Stable / Balanced / Fast / Cinematic (Step 2 only)." },
    { .name = "Lighting", .priv = &smoothaf_lighting, .max = 1,
      .choices = CHOICES("Normal", "Low Light"), .select = smoothaf_tracking_preset_select },
    { .name = "Monitoring", .select = smoothaf_monitor_press,
      .update = smoothaf_monitor_toggle_update,
      .help = "SET: start monitor, arm AF, then STOP (Enable OFF)." },
    { .name = "Settings", .select = menu_open_submenu, .update = smoothaf_settings_update,
      .children = (struct menu_entry[]){
        { .name = "Movie Active Exp", .priv = &smoothaf_movie_active_experimental, .max = 1,
          .help = "Permit Adaptive HC movement during H.264 recording (saved preference)." },
        { .name = "Peak Tolerance %", .priv = &smoothaf_smart_peak,
          .min = 1, .max = 10, .unit = UNIT_DEC,
          .help = "Continuous AF peak tolerance. Default 5 percent." },
        { .name = "HOLD Loss %", .priv = &smoothaf_smart_loss,
          .min = 10, .max = 40, .unit = UNIT_DEC,
          .help = "Sustained sharpness drop before resuming. Higher = more stable HOLD." },
        { .name = "Far Focus Recovery", .priv = &smoothaf_smart_far,
          .max = 2, .choices = CHOICES("OFF", "Fast", "Cinematic"), .update = smoothaf_vlog_recovery_update,
          .help = "Severe blur only: Fast uses 3 then 2; Cinematic uses only 2." },
        { .name = "Far Budget", .priv = &smoothaf_smart_far_budget,
          .min = SMOOTHAF_RECOVERY_MIN_COMMANDS, .max = SMOOTHAF_RECOVERY_MAX_COMMANDS,
          .unit = UNIT_DEC,
          .help = "Maximum Far Focus recovery commands (4..24)." },
        { .name = "Far Flat Retry", .priv = &smoothaf_smart_far_flat,
          .max = 3, .choices = CHOICES("OFF", "1x", "2x", "3x"),
          .help = "Flat local searches before Far Focus can start without severe ref drop." },
        { .name = "Spike Filter", .priv = &smoothaf_spike_filter, .max = 1,
          .help = "Recheck a sudden sharpness gain once before moving again." },
        { .name = "Edge Assist Exp", .priv = &smoothaf_edge_assist, .max = 1,
          .help = "Try adjacent regions on a weak center. Restart monitoring to reselect." },
        { .name = "AF Logging", .select = smoothaf_logging_select, .update = smoothaf_logging_update,
          .help = "RAM Only: export after STOP. Auto Save: SD. Diagnostic adds RAM debug." },
        { .name = "Log Status", .update = smoothaf_log_status_update },
        { .name = "Vlog Tracking", .select = menu_open_submenu,
          .children = (struct menu_entry[]){
            { .name = "Use Background", .priv = &smoothaf_bg_use, .max = 1,
              .help = "Smart Vlog; learned background clears at power off." },
            { .name = "Scan Mode", .priv = &smoothaf_scan_mode, .max = 2,
              .choices = CHOICES("Quick","Standard","Full"), .update = smoothaf_scan_mode_update,
              .help = "Select background scan range." },
            { .name = "Learn Background", .select = smoothaf_learn_select, .update = smoothaf_learn_update,
              .help = "Pre-focus on subject distance, STOP monitor, Enable ON, REC off. Exit frame in 5s." },
            { .name = "Clear Background", .select = smoothaf_clear_bg_select,
              .help = "Clear RAM reference after STOP." },
            { .name = "Focus Map", .priv = &smoothaf_focus_map, .max = 3,
              .choices = CHOICES("OFF","ROI","Edges","Tracking"), .update = smoothaf_focus_map_update,
              .help = "Requires Overlay and Global Draw." },
            MENU_EOL,
          } },
        { .name = "Overlay Enable", .priv = &smoothaf_overlay_enabled,
              .min = 0, .max = 1, .select = smoothaf_overlay_enable_select,
              .update = smoothaf_overlay_enable_update,
              .help = "Read-only LiveView panel preference; does not affect autofocus." },
        MENU_EOL,
      } },
    { .name = "Export Pending Log", .select = smoothaf_save_log_select,
          .update = smoothaf_save_log_update,
          .help = "After STOP and REC off, save pending events to SD and close the file." },
    { .name = "STOP", .select = smoothaf_stop_select,
          .help = "Cancel future movement; a synchronous lens command may finish first." },
    { .name = "Smart AF", .select = menu_open_submenu,
      .children = (struct menu_entry[]){
        { .name = "Max Step", .priv = &smoothaf_smart_max, .min = 2, .max = 3,
          .help = "Caps all Smart steps. At 2, Cinematic Far works; Fast Far is inactive." },
        { .name = "Peak Tolerance %", .priv = &smoothaf_smart_peak,
          .min = 1, .max = 10, .unit = UNIT_DEC,
          .help = "Continuous AF peak tolerance. Default 5 percent." },
        { .name = "HOLD Loss %", .priv = &smoothaf_smart_loss,
          .min = 10, .max = 40, .unit = UNIT_DEC,
          .help = "Sustained sharpness drop before resuming. Higher = more stable HOLD." },
        { .name = "AF Direction", .priv = &smoothaf_vlog_direction,
          .min = SMOOTHAF_VLOG_DIRECTION_AUTO, .max = SMOOTHAF_VLOG_DIRECTION_B,
          .choices = CHOICES("AUTO", "A", "B"),
          .help = "AUTO probes both sides once; A/B force the initial direction. Focus Test is independent." },
        { .name = "AF Metric", .priv = &smoothaf_vlog_metric,
          .min = SMOOTHAF_METRIC_SAD, .max = SMOOTHAF_METRIC_LAPLACIAN,
          .choices = CHOICES("SAD", "Laplacian"),
          .help = "Sharpness metric used by Vlog monitoring and AF." },
        { .name = "Adaptive Status", .update = smoothaf_adaptive_status_update,
          .help = "ACTIVE only when Smart AF is effective; PENDING means a safe episode boundary is required." },
        { .name = "Adaptive Budget", .priv = &smoothaf_adaptive_budget,
          .min = SMOOTHAF_STAGE_BUDGET_MIN, .max = SMOOTHAF_STAGE_BUDGET_MAX,
          .unit = UNIT_DEC, .update = smoothaf_adaptive_setting_update,
          .help = "Adaptive acquisition budget only: 1..16 physical commands; default 8." },
        { .name = "Extreme Travel", .priv = &smoothaf_extreme_step,
          .min = 2, .max = SMOOTHAF_STAGE_EXTREME_TRAVEL_MAX, .unit = UNIT_DEC,
          .update = smoothaf_extreme_setting_update,
          .help = "Logical bounded travel; physical steps 2 or 3." },
        { .name = "Medium Step", .priv = &smoothaf_medium_step,
          .min = 2, .max = SMOOTHAF_STAGE_DRIVER_MAX_STEP, .unit = UNIT_DEC,
          .update = smoothaf_medium_setting_update,
          .help = "Adaptive MEDIUM step; INACTIVE outside effective Smart AF." },
        { .name = "Fine Step", .priv = &smoothaf_fine_step,
          .min = 2, .max = SMOOTHAF_STAGE_DRIVER_MAX_STEP, .unit = UNIT_DEC,
          .update = smoothaf_fine_setting_update,
          .help = "Adaptive FINE step; INACTIVE outside effective Smart AF." },
        { .name = "Far Focus Recovery", .priv = &smoothaf_smart_far,
          .max = 2, .choices = CHOICES("OFF", "Fast", "Cinematic"), .update = smoothaf_vlog_recovery_update,
          .help = "Severe blur only: Fast uses 3 then 2; Cinematic uses only 2." },
        { .name = "Far Budget", .priv = &smoothaf_smart_far_budget,
          .min = SMOOTHAF_RECOVERY_MIN_COMMANDS, .max = SMOOTHAF_RECOVERY_MAX_COMMANDS,
          .unit = UNIT_DEC,
          .help = "Maximum Far Focus recovery commands (4..24)." },
        { .name = "Far Flat Retry", .priv = &smoothaf_smart_far_flat,
          .max = 3, .choices = CHOICES("OFF", "1x", "2x", "3x"),
          .help = "Flat local searches before Far Focus can start without severe ref drop." },
        { .name = "Budget Status", .update = smoothaf_adaptive_budget_status_update,
          .help = "Configured/effective snapshot, physical commands used/left, stage, selected step and sent step." },
        { .name = "Stage / Step Status", .update = smoothaf_adaptive_budget_status_update },
        { .name = "Session State", .update = smoothaf_vlog_af_session_state_update },
        { .name = "AF State", .update = smoothaf_vlog_af_state_update },
        { .name = "EP Result", .update = smoothaf_vlog_af_result_update,
          .help = "Latest bounded episode outcome; temporary waits are not terminal results." },
        { .name = "Current Block", .update = smoothaf_af_current_block_update,
          .help = "Current impediment only; COOLDOWN and SETTLING are temporary states." },
        { .name = "Last EP Reason", .update = smoothaf_af_last_terminal_reason_update,
          .help = "Last terminal reason; retained while monitoring and across new episodes." },
        { .name = "EP Lifecycle", .update = smoothaf_af_episode_lifecycle_update,
          .help = "Executable episode and cancellation publication state." },
        { .name = "No-EP Cancels", .update = smoothaf_af_no_episode_cancellations_update,
          .help = "Cancellations observed before an executable episode began." },
        MENU_EOL,
    } },
    { .name = "Classic AF", .select = menu_open_submenu,
      .children = (struct menu_entry[]){
        { .name = "Min Step", .priv = &smoothaf_classic_min, .min = 2, .max = 3,
          .help = "Adaptive HC minimum, capped by Vlog Step." },
        { .name = "Peak Tolerance %", .priv = &smoothaf_classic_peak,
          .min = 1, .max = 10, .unit = UNIT_DEC,
          .help = "Continuous AF peak tolerance. Default 5 percent." },
        { .name = "HOLD Loss %", .priv = &smoothaf_classic_loss,
          .min = 10, .max = 40, .unit = UNIT_DEC,
          .help = "Sustained sharpness drop before resuming. Higher = more stable HOLD." },
        { .name = "Classic Controller", .priv = &smoothaf_controller_selection,
          .min = SMOOTHAF_CONTROLLER_LEGACY_HC,
          .max = SMOOTHAF_CONTROLLER_NORMAL_AF,
          .choices = CHOICES("Legacy HC", "Adaptive HC", "Normal AF"),
          .select = smoothaf_classic_controller_select,
          .update = smoothaf_classic_status_update,
          .help = "Historical controller selection; applies at a safe episode boundary." },
        { .name = "AF Direction", .priv = &smoothaf_vlog_direction,
          .min = SMOOTHAF_VLOG_DIRECTION_AUTO, .max = SMOOTHAF_VLOG_DIRECTION_B,
          .choices = CHOICES("AUTO", "A", "B"),
          .help = "Shared Current Vlog direction; changing it does not select Classic AF." },
        { .name = "AF Metric", .priv = &smoothaf_vlog_metric,
          .min = SMOOTHAF_METRIC_SAD, .max = SMOOTHAF_METRIC_LAPLACIAN,
          .choices = CHOICES("SAD", "Laplacian"),
          .help = "Shared Current Vlog metric used by Smart AF and Classic AF." },
        { .name = "Vlog Step", .priv = &smoothaf_vlog_step, .min = 2, .max = 3,
          .unit = UNIT_DEC, .update = smoothaf_vlog_step_update,
          .help = "Shared Classic Vlog step; used when Adaptive Stages is OFF." },
        { .name = "AF CMD Limit", .priv = &smoothaf_vlog_episode_limit,
          .min = SMOOTHAF_VLOG_AF_MIN_EPISODE_LIMIT, .max = SMOOTHAF_VLOG_AF_MAX_COMMANDS,
          .help = "Classic Current Vlog episode command limit, 1..16." },
        { .name = "Far Focus Recovery", .priv = &smoothaf_far_focus_recovery,
          .max = 2, .choices = CHOICES("OFF", "Fast", "Cinematic"), .update = smoothaf_vlog_recovery_update,
          .help = "Severe blur only: Fast uses 3 then 2; Cinematic uses only 2." },
        { .name = "Far Budget", .priv = &smoothaf_far_budget,
          .min = SMOOTHAF_RECOVERY_MIN_COMMANDS, .max = SMOOTHAF_RECOVERY_MAX_COMMANDS,
          .unit = UNIT_DEC,
          .help = "Maximum Far Focus recovery commands (4..24)." },
        { .name = "Far Flat Retry", .priv = &smoothaf_far_flat,
          .max = 3, .choices = CHOICES("OFF", "1x", "2x", "3x"),
          .help = "Flat local searches before Far Focus can start without severe ref drop." },
        { .name = "Classic Status", .update = smoothaf_classic_status_update },
        { .name = "CMDs Used / Left", .update = smoothaf_classic_commands_update },
        { .name = "AF Result", .update = smoothaf_vlog_af_result_update },
        { .name = "Current Block", .update = smoothaf_af_current_block_update },
        { .name = "Last EP Reason", .update = smoothaf_af_last_terminal_reason_update },
        MENU_EOL,
      } },
    { .name = "Timing", .select = menu_open_submenu,
      .children = (struct menu_entry[]){
        { .name = "Monitor Interval", .priv = &smoothaf_monitor_interval,
          .min = SMOOTHAF_MONITOR_INTERVAL_1000, .max = SMOOTHAF_MONITOR_INTERVAL_50,
          .choices = CHOICES("1000 ms", "500 ms", "250 ms", "100 ms", "75 ms", "50 ms"),
          .help = "Monitor sampling interval; historical persisted indices are unchanged." },
        { .name = "Configured Interval", .update = smoothaf_monitor_configured_interval_update,
          .help = "Read-only normalized interval corresponding to Monitor Interval." },
        { .name = "Post-Move Settle", .priv = &smoothaf_post_move_settle,
          .min = SMOOTHAF_POST_MOVE_SETTLE_50, .max = SMOOTHAF_POST_MOVE_SETTLE_120,
          .choices = CHOICES("50 ms", "80 ms", "120 ms"),
          .update = smoothaf_post_move_settle_update,
          .help = "Validity window after lens movement; physical cooldown stays 80 ms." },
        { .name = "Episode Cooldown", .priv = &smoothaf_ep_cooldown,
          .min = SMOOTHAF_EP_COOLDOWN_1000, .max = SMOOTHAF_EP_COOLDOWN_200,
          .choices = CHOICES("1000 ms", "750 ms", "500 ms", "300 ms", "200 ms"),
          .help = "Pause after an episode that did not lock focus. Default 1000 ms." },
        { .name = "Actual Interval", .update = smoothaf_monitor_actual_interval_update },
        { .name = "Processing Duration", .update = smoothaf_monitor_last_duration_update },
        { .name = "Average Duration", .update = smoothaf_monitor_average_duration_update },
        { .name = "Maximum Duration", .update = smoothaf_monitor_max_duration_update },
        MENU_EOL,
    } },
    { .name = "Focus Tests", .select = menu_open_submenu,
      .children = (struct menu_entry[]){
        { .name = "Measure", .select = smoothaf_measure_select,
          .help = "Read-only central 64x64 ROI measurement; Enable may remain off." },
        { .name = "Measure Result", .update = smoothaf_measure_result_update,
          .help = "Latest manual measurement; WAITING means queued on the monitor task." },
        { .name = "D1 Collect", .select = smoothaf_d1_select,
          .help = "Collect 30 stationary samples; no lens movement or AF episode." },
        { .name = "D1 Cadence", .priv = &smoothaf_d1_cadence_ms,
          .min = SMOOTHAF_D1_CADENCE_MIN_MS, .max = SMOOTHAF_D1_CADENCE_MAX_MS,
          .unit = UNIT_DEC, .update = smoothaf_d1_cadence_update,
          .help = "D1 cadence in milliseconds, clamped to 100-120." },
        { .name = "D1 Status", .update = smoothaf_d1_status_update,
          .help = "D1 terminal status, series identity, validity and loss counters." },
        { .name = "Focus Step", .select = smoothaf_step_select,
          .help = "Execute one explicitly requested focus step." },
        { .name = "Manual Direction", .priv = &smoothaf_direction_choice, .min = 0,
          .max = 1, .choices = CHOICES("Direction A", "Direction B"),
          .help = "Diagnostic/manual relative motor direction; does not control automatic Vlog AF." },
        { .name = "Focus Test", .select = menu_open_submenu,
          .children = (struct menu_entry[]){
            { .name = "Start Focus Test", .select = smoothaf_search_select,
              .help = "Run the selected bounded controller; LiveView only." },
            { .name = "Test Controller", .priv = &smoothaf_af_mode,
              .min = SMOOTHAF_HC_LEGACY, .max = SMOOTHAF_AF_NORMAL,
              .choices = CHOICES("Legacy HC", "Adaptive HC", "Normal AF"),
              .help = "Manual Focus Test controller; AF Controller is independent." },
            { .name = "Test Metric", .priv = &smoothaf_test_metric,
              .min = SMOOTHAF_METRIC_SAD, .max = SMOOTHAF_METRIC_LAPLACIAN,
              .choices = CHOICES("SAD", "Laplacian"),
              .help = "Sharpness metric used only by Focus Test." },
            { .name = "Test Step", .priv = &smoothaf_test_step, .min = 1, .max = 3,
              .unit = UNIT_DEC, .help = "Physical step used only by Focus Test; default is 3." },
            { .name = "Test Direction", .priv = &smoothaf_test_direction,
              .min = SMOOTHAF_TEST_DIRECTION_AUTO, .max = SMOOTHAF_TEST_DIRECTION_B,
              .choices = CHOICES("AUTO", "A", "B"),
              .help = "AUTO probes both sides; A/B set the initial direction." },
            { .name = "Test Status", .update = smoothaf_status_update },
            { .name = "Test Result", .update = smoothaf_algorithm_last_result_update },
            { .name = "AUTO Result", .update = smoothaf_test_auto_result_update },
            { .name = "AUTO Commands", .update = smoothaf_test_auto_commands_update },
            { .name = "AUTO Reversals", .update = smoothaf_test_auto_reversals_update },
            { .name = "AUTO Scores", .update = smoothaf_test_auto_scores_update },
            { .name = "AUTO Deltas", .update = smoothaf_test_auto_deltas_update },
            { .name = "Test Duration", .update = smoothaf_algorithm_time_update },
            { .name = "Test Commands", .update = smoothaf_test_commands_update },
            { .name = "Best Score", .update = smoothaf_test_best_score_update },
            { .name = "Best Logical Position", .update = smoothaf_test_best_position_update },
            MENU_EOL,
        } },
        MENU_EOL,
    } },
    { .name = "Logs", .select = menu_open_submenu,
      .children = (struct menu_entry[]){
        { .name = "AF Logging", .select = smoothaf_logging_select, .update = smoothaf_logging_update,
          .help = "RAM Only: export after STOP. Auto Save: SD. Diagnostic adds RAM debug." },
        { .name = "Log Status", .update = smoothaf_log_status_update },
        { .name = "Current File", .update = smoothaf_log_file_update },
        { .name = "Export Pending Log", .select = smoothaf_save_log_select,
          .update = smoothaf_save_log_update,
          .help = "After STOP and REC off, save pending events to SD and close the file." },
        { .name = "Storage", .select = menu_open_submenu,
          .children = (struct menu_entry[]){
            { .name = "Max File KB", .priv = &smoothaf_logger_max_file_kb, .min = 64, .max = 1024,
              .unit = UNIT_DEC, .help = "Maximum KB per log file before rotation." },
            { .name = "Max Files", .priv = &smoothaf_logger_max_files, .min = 1, .max = SMOOTHAF_LOG_FIO_MAX_FILES,
              .help = "Maximum preserved files SMTH000.LOG..SMTH999.LOG." },
            { .name = "RAM Usage", .update = smoothaf_logger_fill_update },
            { .name = "Dropped Events", .update = smoothaf_logger_dropped_update },
            { .name = "SD Write Errors", .update = smoothaf_logger_fio_errors_update },
            { .name = "Partial Writes", .update = smoothaf_logger_fio_partials_update },
            { .name = "Files Created", .update = smoothaf_logger_fio_files_update },
            MENU_EOL,
        } },
        { .name = "Log Diagnostics", .select = menu_open_submenu,
          .children = (struct menu_entry[]){
            { .name = "Debug Logging", .priv = &smoothaf_debug_logging, .min = 0, .max = 1,
              .select = smoothaf_debug_select,
              .help = "Record bounded diagnostic events in RAM." },
            { .name = "RAM Log Viewer", .select = menu_open_submenu,
              .children = (struct menu_entry[]){
                { .name = "Log Page", .update = smoothaf_diag_page_update },
                { .name = "Log Entry", .update = smoothaf_diag_entry_update },
                { .name = "Previous", .select = smoothaf_diag_previous_select },
                { .name = "Next", .select = smoothaf_diag_next_select },
                { .name = "Clear History", .select = smoothaf_diag_clear_select },
                { .name = "Dropped", .update = smoothaf_diag_dropped_update },
                MENU_EOL,
            } },
            MENU_EOL,
          } },
        { .name = "Advanced Settings", .select = menu_open_submenu,
          .children = (struct menu_entry[]){
            { .name = "Capture AF Events", .priv = &smoothaf_logger_enabled, .min = 0, .max = 1,
              .select = smoothaf_persist_logger_config_select, .update = smoothaf_logger_preference_update,
              .help = "Enable RAM logging of AF episodes." },
            { .name = "Auto Write to SD", .priv = &smoothaf_fio_preference, .min = 0, .max = 1,
              .select = smoothaf_persist_logger_config_select,
              .help = "Saved SD-write preference; active only during monitoring. OFF keeps logs in RAM." },
            MENU_EOL,
          } },
        { .name = "Episode History", .select = menu_open_submenu,
          .children = (struct menu_entry[]){
            { .name = "EP Summary", .update = smoothaf_episode_summary_update },
            { .name = "Previous EP", .select = smoothaf_episode_summary_previous_select },
            { .name = "Next EP", .select = smoothaf_episode_summary_next_select },
            MENU_EOL,
        } },
        MENU_EOL,
    } },
    { .name = "Diagnostics", .select = menu_open_submenu,
      .children = (struct menu_entry[]){
        { .name = "Status", .update = smoothaf_status_update },
        { .name = "LiveView Overlay", .select = menu_open_submenu,
          .children = (struct menu_entry[]){
            { .name = "Overlay Enable", .priv = &smoothaf_overlay_enabled,
              .min = 0, .max = 1, .select = smoothaf_overlay_enable_select,
              .update = smoothaf_overlay_enable_update,
              .help = "Read-only LiveView panel preference; does not affect autofocus." },
            { .name = "Overlay Status", .update = smoothaf_overlay_status_update },
            MENU_EOL,
          } },
        { .name = "STOP", .select = smoothaf_stop_select,
          .help = "Cancel future movement; a synchronous lens command may finish first." },
        { .name = "Build Info", .update = smoothaf_build_info_update },
        { .name = "AF Performance", .select = menu_open_submenu,
          .children = (struct menu_entry[]){
            { .name = "AF Session", .update = smoothaf_vlog_af_session_state_update },
            { .name = "AF State", .update = smoothaf_vlog_af_state_update },
            { .name = "EP Result", .update = smoothaf_vlog_af_result_update },
            { .name = "Current Block", .update = smoothaf_af_current_block_update },
            { .name = "Last EP Reason", .update = smoothaf_af_last_terminal_reason_update },
            { .name = "EP Reason", .update = smoothaf_af_episode_reason_update },
            { .name = "AF EPs Done", .update = smoothaf_af_episodes_completed_update },
            { .name = "Move Attempts", .update = smoothaf_af_move_attempts_update },
            { .name = "Lens Calls", .update = smoothaf_af_lens_calls_update },
            { .name = "AF Timing", .update = smoothaf_af_timing_update },
            { .name = "Move Success", .update = smoothaf_af_move_successes_update },
            { .name = "AF CMDs This EP", .update = smoothaf_af_commands_episode_update },
            { .name = "AUTO Probe CMDs", .update = smoothaf_af_auto_probe_commands_update },
            { .name = "Algorithm CMDs", .update = smoothaf_af_algorithm_commands_update },
            { .name = "Adaptive Budget", .update = smoothaf_adaptive_budget_status_update },
            { .name = "AF CMDs Left", .update = smoothaf_vlog_af_available_update },
            { .name = "Initial Score", .update = smoothaf_af_initial_score_update },
            { .name = "Post Score", .update = smoothaf_af_post_move_score_update },
            { .name = "Best Score", .update = smoothaf_af_best_score_update },
            { .name = "Score Delta", .update = smoothaf_af_score_delta_update },
            { .name = "Post Valid", .update = smoothaf_af_post_move_valid_update },
            { .name = "Result Valid", .update = smoothaf_af_last_result_valid_update },
            { .name = "Current Pos", .update = smoothaf_af_current_position_update },
            { .name = "Best Pos", .update = smoothaf_af_best_position_update },
            { .name = "AF Fail Streak", .update = smoothaf_af_consecutive_failures_update },
            { .name = "AF CD Remain", .update = smoothaf_af_cooldown_update },
            { .name = "AF Since Move", .update = smoothaf_vlog_af_last_command_update },
            { .name = "Next EP Block", .update = smoothaf_af_next_block_update },
            { .name = "Blur Recheck", .update = smoothaf_af_recheck_update },
            { .name = "AF Armed", .update = smoothaf_af_continuous_update },
            { .name = "AF Last Dir", .update = smoothaf_af_last_direction_update },
            { .name = "Phys Move", .update = smoothaf_af_movement_update },
            { .name = "CMD Block", .update = smoothaf_af_command_block_update },
            { .name = "Last Block", .update = smoothaf_af_last_block_update },
            { .name = "Before Error", .update = smoothaf_af_episode_state_before_error_update },
            { .name = "Timeout Remain", .update = smoothaf_vlog_af_timeout_update },
            { .name = "Last Move Result", .update = smoothaf_af_last_move_result_update },
            MENU_EOL,
        } },
        { .name = "Monitor Performance", .select = menu_open_submenu,
          .children = (struct menu_entry[]){
            { .name = "Monitor Status", .update = smoothaf_monitor_status_update },
            { .name = "SAD Score", .update = smoothaf_monitor_sad_update },
            { .name = "Lap Score", .update = smoothaf_monitor_laplacian_update },
            { .name = "Smooth Score", .update = smoothaf_monitor_smoothed_update },
            { .name = "Ref Score", .update = smoothaf_monitor_reference_update },
            { .name = "Possible Blur", .update = smoothaf_monitor_blur_update },
            { .name = "Conf/Valid", .update = smoothaf_monitor_confidence_update },
            { .name = "Samples", .update = smoothaf_monitor_samples_update },
            { .name = "REC State", .update = smoothaf_movie_recording_update },
            { .name = "Movie Dry Run", .update = smoothaf_movie_recording_update },
            { .name = "Task State", .update = smoothaf_monitor_task_state_update },
            { .name = "Actual Int", .update = smoothaf_monitor_actual_interval_update },
            { .name = "Proc Dur", .update = smoothaf_monitor_last_duration_update },
            { .name = "Avg Dur", .update = smoothaf_monitor_average_duration_update },
            { .name = "Max Dur", .update = smoothaf_monitor_max_duration_update },
            { .name = "Valid Samples", .update = smoothaf_monitor_valid_update },
            { .name = "Invalid Samples", .update = smoothaf_monitor_invalid_update },
            { .name = "Low Conf", .update = smoothaf_monitor_low_confidence_update },
            { .name = "Blocked", .update = smoothaf_monitor_blocked_update },
            { .name = "Skipped", .update = smoothaf_monitor_skipped_update },
            { .name = "Overruns", .update = smoothaf_monitor_overruns_update },
            { .name = "Last Error", .update = smoothaf_monitor_error_update },
            MENU_EOL,
        } },
        { .name = "Algorithm Performance", .select = menu_open_submenu,
          .children = (struct menu_entry[]){
            { .name = "Algorithm", .update = smoothaf_algorithm_update },
            { .name = "Search Phase", .update = smoothaf_algorithm_phase_update },
            { .name = "Search Dir", .update = smoothaf_algorithm_direction_step_update },
            { .name = "Search Step", .update = smoothaf_algorithm_direction_step_update },
            { .name = "Best Score", .update = smoothaf_algorithm_best_score_update },
            { .name = "Best Pos", .update = smoothaf_algorithm_best_position_update },
            { .name = "Search Evol", .update = smoothaf_algorithm_search_evolution_update },
            { .name = "Reversals", .update = smoothaf_algorithm_reversals_update },
            { .name = "Converge Why", .update = smoothaf_algorithm_convergence_update },
            { .name = "Algo Eval", .update = smoothaf_algorithm_evaluation_update },
            { .name = "Eval Time", .update = smoothaf_algorithm_time_update },
            { .name = "Last Algo Result", .update = smoothaf_algorithm_last_result_update },
            { .name = "CMD Pos", .update = smoothaf_af_current_position_update },
            { .name = "Lens Pos", .update = smoothaf_af_current_position_update },
            MENU_EOL,
        } },
        { .name = "Runtime Diagnostics", .select = menu_open_submenu,
          .children = smoothaf_runtime_menu },
        MENU_EOL,
    } },
};
static void smoothaf_menu_visibility(void)
{
    unsigned i;
    for (i = 0; i < COUNT(smoothaf_menu); i++)
    {
        const char *name = smoothaf_menu[i].name;
        int shared = !strcmp(name, "Enable") || !strcmp(name, "Menu Mode") || !strcmp(name, "Monitoring");
        int simple = !strcmp(name, "Preset") || !strcmp(name, "AF Profile") ||
                     !strcmp(name, "Lighting") || !strcmp(name, "Settings") ||
                     !strcmp(name, "Export Pending Log") || !strcmp(name, "STOP");
        smoothaf_menu[i].shidden = !shared && (smoothaf_menu_mode ? simple : !simple);
        if (!strcmp(name,"Export Pending Log") && !smoothaf_menu_mode)
            smoothaf_menu[i].shidden = smoothaf_fio_preference &&
                smoothaf_persist_log_is_empty(&smoothaf_persist_log) &&
                !smoothaf_persist_log.consumer_pending && smoothaf_save_status!=SMOOTHAF_SAVE_ERROR;
        if (!strcmp(name, "Settings"))
        {
            struct menu_entry *entries = smoothaf_menu[i].children;
            int smart = smoothaf_adaptive_stages && smoothaf_vlog_algorithm == SMOOTHAF_ALGORITHM_CURRENT_VLOG;
            for (unsigned j = 0; entries[j].name || entries[j].select || entries[j].priv || entries[j].update; j++)
            {
                if (!entries[j].name) continue;
                if (!strcmp(entries[j].name, "Peak Tolerance %"))
                    entries[j].priv = smart ? &smoothaf_smart_peak : &smoothaf_classic_peak;
                else if (!strcmp(entries[j].name, "HOLD Loss %"))
                    entries[j].priv = smart ? &smoothaf_smart_loss : &smoothaf_classic_loss;
                else if (!strcmp(entries[j].name, "Far Focus Recovery"))
                    entries[j].priv = smart ? &smoothaf_smart_far : &smoothaf_far_focus_recovery;
                else if (!strcmp(entries[j].name, "Far Budget"))
                    entries[j].priv = smart ? &smoothaf_smart_far_budget : &smoothaf_far_budget;
                else if (!strcmp(entries[j].name, "Far Flat Retry"))
                    entries[j].priv = smart ? &smoothaf_smart_far_flat : &smoothaf_far_flat;
            }
        }
    }
}

static unsigned int smoothaf_init(void)
{
    int duplicate_init = smoothaf_runtime_init_lifecycle != SMOOTHAF_INIT_LIFECYCLE_NONE;
    smoothaf_runtime_increment(&smoothaf_runtime_init_started);
    if (duplicate_init)
    {
        smoothaf_runtime_increment(&smoothaf_runtime_init_duplicates);
        smoothaf_runtime_init_duplicate_failure();
        return 1;
    }
    smoothaf_runtime_init_stage = SMOOTHAF_INIT_STAGE_STARTED;
    smoothaf_runtime_init_lifecycle = SMOOTHAF_INIT_LIFECYCLE_RUNNING;
    smoothaf_runtime_sem_storage_address = (uintptr_t)&smoothaf_sem;
    smoothaf_runtime_stage = SMOOTHAF_RUNTIME_STAGE_INIT;
    smoothaf_runtime_sem_create_result = SMOOTHAF_RUNTIME_RESULT_UNSET;
    smoothaf_runtime_sem_handle = 0;
    smoothaf_runtime_first_take_result = SMOOTHAF_RUNTIME_RESULT_NOT_CALLED;
    smoothaf_runtime_first_take_duration = 0;
    smoothaf_runtime_last_take_result = SMOOTHAF_RUNTIME_RESULT_NOT_CALLED;
    smoothaf_runtime_last_take_duration = 0;
    smoothaf_runtime_first_give_result = SMOOTHAF_RUNTIME_RESULT_NOT_CALLED;
    smoothaf_runtime_last_give_result = SMOOTHAF_RUNTIME_RESULT_NOT_CALLED;
    smoothaf_runtime_first_give_duration = 0;
    smoothaf_runtime_last_give_duration = 0;
    smoothaf_runtime_take_count = 0;
    smoothaf_runtime_take_failures = 0;
    smoothaf_runtime_give_count = 0;
    smoothaf_runtime_give_failures = 0;
    smoothaf_runtime_last_take_caller = 0;
    smoothaf_runtime_last_give_caller = 0;
    smoothaf_runtime_owner = 0;
    smoothaf_runtime_last_owner = 0;
    smoothaf_runtime_hold_start_ms = 0;
    smoothaf_runtime_last_hold_duration = 0;
    smoothaf_runtime_lock_held = 0;
    smoothaf_runtime_first_task_create_result = SMOOTHAF_RUNTIME_RESULT_NOT_CALLED;
    smoothaf_runtime_last_task_create_result = SMOOTHAF_RUNTIME_RESULT_NOT_CALLED;
    smoothaf_runtime_task_create_count = 0;
    smoothaf_runtime_task_create_failures = 0;
    smoothaf_runtime_task_handle = 0;
    smoothaf_runtime_first_fio_task_create_result = SMOOTHAF_RUNTIME_RESULT_NOT_CALLED;
    smoothaf_runtime_last_fio_task_create_result = SMOOTHAF_RUNTIME_RESULT_NOT_CALLED;
    smoothaf_runtime_fio_task_create_count = 0;
    smoothaf_runtime_fio_task_create_failures = 0;
    smoothaf_runtime_fio_task_handle = 0;
    smoothaf_runtime_first_error = SMOOTHAF_RUNTIME_ERROR_NONE;
    smoothaf_runtime_first_error_result = 0;
    smoothaf_runtime_first_error_stage = SMOOTHAF_RUNTIME_STAGE_NONE;
    smoothaf_runtime_last_error = SMOOTHAF_RUNTIME_ERROR_NONE;
    smoothaf_runtime_last_error_result = 0;
    smoothaf_runtime_last_error_stage = SMOOTHAF_RUNTIME_STAGE_NONE;
    smoothaf_runtime_fio_failed = 0;
    smoothaf_d1_gate_init(&smoothaf_d1_gate,
                          smoothaf_d1_lock_adapter,
                          smoothaf_d1_unlock_adapter, 0);
    smoothaf_d1_active = 0;
    smoothaf_d1_series_id = 0;
    smoothaf_d1_reject_reason = SMOOTHAF_D1_REJECT_NONE;
    smoothaf_d1_next_due_ms = 0;
    smoothaf_d1_last_timestamp_ms = 0;
    smoothaf_d1_last_score = -1;
    smoothaf_d1_last_mean = 0;
    smoothaf_d1_last_valid = 0;
    smoothaf_d1_series_zero(&smoothaf_d1_series);
    smoothaf_d1_active = 0;
    smoothaf_runtime_init_reset_attempt_fields();
    smoothaf_fio_task_starting = 0;
    /* Publish only the read-only diagnostic page before mandatory resource
     * validation.  The operational menu must not expose callbacks while init
     * can still fail; Legacy skips deinit for errored modules. */
    menu_add("SmoothAF Runtime", smoothaf_runtime_init_menu, COUNT(smoothaf_runtime_init_menu));
    smoothaf_runtime_stage = SMOOTHAF_RUNTIME_STAGE_SEM_CREATE;
    smoothaf_runtime_init_stage = SMOOTHAF_INIT_STAGE_SEM_CREATE;
    smoothaf_sem = create_named_semaphore("smoothaf_sem", 1);
    smoothaf_runtime_sem_created_value = (uintptr_t)smoothaf_sem;
    smoothaf_runtime_sem_copied_value = (uintptr_t)smoothaf_sem;
    smoothaf_runtime_sem_handle = (uintptr_t)smoothaf_sem;
    smoothaf_runtime_sem_create_result = smoothaf_sem ? 1 : 0;
    smoothaf_runtime_sem_post_create_value = (uintptr_t)smoothaf_sem;
    if (!smoothaf_sem)
    {
        smoothaf_runtime_init_failure(SMOOTHAF_RUNTIME_ERROR_SEM_CREATE, 0,
                                      SMOOTHAF_INIT_STAGE_SEM_CREATE,
                                      SMOOTHAF_RUNTIME_STAGE_SEM_CREATE);
        return 1;
    }
    /* READY is a published invariant, not merely the next source line:
     * retain the create result and handle check at the publication boundary. */
    if (smoothaf_runtime_sem_create_result != 1 || !smoothaf_runtime_sem_handle)
    {
        smoothaf_runtime_stage = SMOOTHAF_RUNTIME_STAGE_SEM_CREATE;
        smoothaf_runtime_init_failure(SMOOTHAF_RUNTIME_ERROR_READY,
                                      smoothaf_runtime_sem_create_result,
                                      SMOOTHAF_INIT_STAGE_SEM_CREATE,
                                      SMOOTHAF_RUNTIME_STAGE_SEM_CREATE);
        return 1;
    }
    smoothaf_runtime_init_stage = SMOOTHAF_INIT_STAGE_READY;
    smoothaf_runtime_stage = SMOOTHAF_RUNTIME_STAGE_READY;
    smoothaf_enabled = 0;
    smoothaf_authorization_init(&smoothaf_authorization);
    smoothaf_cancel = 0;
    smoothaf_task_running = 0;
    smoothaf_task_stop_requested = 0;
    smoothaf_task_exited = 1;
    smoothaf_status = SMOOTHAF_STATUS_IDLE;
    smoothaf_last_algorithm_valid = 0;
    smoothaf_last_algorithm_status = SMOOTHAF_STATUS_IDLE;
    smoothaf_test_session = 0;
    smoothaf_test_auto_result = SMOOTHAF_AUTO_INVALID;
    smoothaf_test_auto_commands = 0;
    smoothaf_test_auto_reversals = 0;
    smoothaf_test_auto_first_score = 0;
    smoothaf_test_auto_opposite_score = 0;
    smoothaf_test_auto_first_delta = 0;
    smoothaf_test_auto_opposite_delta = 0;
    smoothaf_physical_movement_state = SMOOTHAF_MOVEMENT_IDLE;
    smoothaf_last_error = 0;
    smoothaf_last_block = SMOOTHAF_BLOCK_NONE;
    smoothaf_last_measure_code = SMOOTHAF_MEASURE_WAITING;
    smoothaf_af_move_attempts = 0;
    smoothaf_af_lens_calls = 0;
    smoothaf_af_move_successes = 0;
    smoothaf_af_commands_episode = 0;
    smoothaf_af_initial_score = 0;
    smoothaf_af_post_move_score = 0;
    smoothaf_af_best_score = 0;
    smoothaf_af_score_delta = 0;
    smoothaf_af_best_position = 0;
    smoothaf_af_current_position = 0;
    smoothaf_af_last_direction = 1;
    smoothaf_af_confidence = 0;
    smoothaf_af_decision_relation = 0;
    smoothaf_af_episode_id = 0;
    smoothaf_af_episode_complete = 0;
    smoothaf_af_episode_summary_pending = 0;
    smoothaf_persist_episode_started = 0;
    smoothaf_af_episode_executable = 0;
    smoothaf_af_cancel_published = 0;
    smoothaf_af_no_episode_cancellations = 0;
    smoothaf_af_no_episode_cancellations_persisted = 0;
    smoothaf_af_no_episode_cancel_reason = 0;
    smoothaf_af_episode_block_reason = 0;
    smoothaf_af_episode_technical_block_reason = 0;
    smoothaf_af_episode_cancel_reason = 0;
    smoothaf_af_episode_lens_return = 0;
    smoothaf_measure_requested = 0;
    smoothaf_persist_session_active = 0;
    smoothaf_persist_session_episodes = 0;
    smoothaf_session_started_ms = 0;
    smoothaf_session_finished_ms = 0;
    smoothaf_fio_shutdown_requested = 0;
    smoothaf_fio_task_created = 0;
    smoothaf_fio_task_running = 0;
    smoothaf_fio_task_exited = 1;
    smoothaf_fio_seen_errors = 0;
    smoothaf_fio_seen_partials = 0;
    memset(smoothaf_movie_reject_dedup, 0, sizeof(smoothaf_movie_reject_dedup));
    smoothaf_episode_log_init(&smoothaf_episode_log);
    smoothaf_episode_summary_count = 0;
    smoothaf_episode_summary_page = 0;
    smoothaf_episode_summary_seen_count = 0;
    smoothaf_af_episode_complete = 0;
    smoothaf_af_episode_summary_pending = 0;
    smoothaf_af_episode_block_reason = 0;
    smoothaf_af_episode_technical_block_reason = 0;
    smoothaf_af_terminal_command_budget = 0;
    smoothaf_af_terminal_command_budget_valid = 0;
    smoothaf_af_current_block = SMOOTHAF_VLOG_AF_BLOCK_NONE;
    smoothaf_af_current_block_domain = 1;
    smoothaf_af_last_terminal_reason = SMOOTHAF_VLOG_AF_RESULT_NONE;
    smoothaf_af_last_terminal_reason_is_block = 0;
    smoothaf_af_last_terminal_reason_domain = 0;
    smoothaf_af_episode_cancel_reason = 0;
    smoothaf_af_episode_lens_return = 0;
    smoothaf_monitor_init(&smoothaf_monitor, smoothaf_vlog_metric,
                          SMOOTHAF_MONITOR_INTERVAL_DEFAULT);
    smoothaf_movie_recording_init(&smoothaf_movie_recording);
    smoothaf_monitor_task_requested = 0;
    smoothaf_monitor_deinit = 0;
    smoothaf_overlay_enabled = smoothaf_overlay_enabled ? 1 : 0;
    smoothaf_overlay_visible = 0;
    smoothaf_overlay_deinitializing = 0;
    smoothaf_overlay_last_snapshot_ms = 0;
    smoothaf_overlay_last_draw_ms = 0;
    smoothaf_overlay_last_sequence = 0;
    smoothaf_overlay_last_safe = 0;
    smoothaf_overlay_last_preference = smoothaf_overlay_enabled;
    smoothaf_fio_shutdown_requested = 0;
    smoothaf_fio_task_created = 0;
    smoothaf_fio_task_running = 0;
    smoothaf_fio_task_exited = 1;
    smoothaf_fio_seen_errors = 0;
    smoothaf_fio_seen_partials = 0;
    smoothaf_af_last_terminal_result = SMOOTHAF_VLOG_AF_RESULT_NONE;
    smoothaf_vlog_af_init(&smoothaf_vlog_af);
    if (smoothaf_vlog_af_mode < SMOOTHAF_VLOG_AF_OFF ||
        smoothaf_vlog_af_mode > SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS)
        smoothaf_vlog_af_mode = SMOOTHAF_VLOG_AF_OFF;
    smoothaf_operation_mode = smoothaf_operation_mode_normalize(smoothaf_operation_mode);
    smoothaf_vlog_algorithm = smoothaf_algorithm_normalize(smoothaf_vlog_algorithm);
    smoothaf_adaptive_stages = smoothaf_adaptive_stages ? 1 : 0;
    /* Historical Current Vlog + Adaptive Stages is the Adaptive presentation;
     * all other legacy combinations migrate deterministically by translation. */
    smoothaf_adaptive_stages_active = smoothaf_adaptive_stages &&
                                      smoothaf_vlog_algorithm == SMOOTHAF_ALGORITHM_CURRENT_VLOG;
    smoothaf_vlog_algorithm_pending = smoothaf_vlog_algorithm;
    smoothaf_vlog_algorithm_active = smoothaf_vlog_algorithm;
    smoothaf_adaptive_stages_pending = smoothaf_adaptive_stages_active;
    smoothaf_adaptive_stages_pending_flag = 0;
    smoothaf_vlog_algorithm_pending_flag = 0;
    smoothaf_vlog_algorithm_episode = smoothaf_vlog_algorithm;
    smoothaf_controller_selection_refresh();
    smoothaf_far_focus_recovery = smoothaf_far_normalize(smoothaf_far_focus_recovery);
    smoothaf_smart_far = smoothaf_far_normalize(smoothaf_smart_far);
    smoothaf_adaptive_budget = smoothaf_stage_effective_budget(
        smoothaf_adaptive_budget);
    if (smoothaf_vlog_episode_limit < SMOOTHAF_VLOG_AF_MIN_EPISODE_LIMIT ||
        smoothaf_vlog_episode_limit > SMOOTHAF_VLOG_AF_MAX_COMMANDS)
        smoothaf_vlog_episode_limit = SMOOTHAF_VLOG_AF_DEFAULT_EPISODE_LIMIT;
    smoothaf_movie_automatic_session = 0;
    smoothaf_rec_disarm_pending = 0;
    smoothaf_movie_start_pending = 0;
    smoothaf_start_af_pending = 0;
    smoothaf_tracking_preset_pending = 0;
    smoothaf_af_episode_result = SMOOTHAF_VLOG_AF_RESULT_NONE;
    smoothaf_af_last_terminal_result = SMOOTHAF_VLOG_AF_RESULT_NONE;
    smoothaf_af_episode_technical_block_reason = 0;
    smoothaf_af_terminal_command_budget = 0;
    smoothaf_af_terminal_command_budget_valid = 0;
    smoothaf_af_current_block = SMOOTHAF_VLOG_AF_BLOCK_NONE;
    smoothaf_af_current_block_domain = 1;
    smoothaf_af_last_terminal_reason = SMOOTHAF_VLOG_AF_RESULT_NONE;
    smoothaf_af_last_terminal_reason_is_block = 0;
    smoothaf_af_last_terminal_reason_domain = 0;
    smoothaf_af_overlay_publish(SMOOTHAF_VLOG_AF_BLOCK_NONE);
    smoothaf_log_init(&smoothaf_log);
    smoothaf_log_set_enabled(&smoothaf_log, smoothaf_debug_logging);
    smoothaf_diag_count = 0;

    /* Persistent Logger (Phase 3A) - initialize but keep disabled by default */
    smoothaf_persist_logger_init(&smoothaf_persist_log);
#if SMOOTHAF_OBSERVABILITY_ENABLED
    smoothaf_observability_controller_init(&smoothaf_observability, 100u);
    smoothaf_observability_identity_namespace = SMOOTHAF_OBS_IDENTITY_NONE;
    smoothaf_observability_identity_generation = 0u;
    smoothaf_observability_generation_counter = 0u;
    smoothaf_observability_wire_episode_id = 0u;
    smoothaf_observability_next_wire_episode_id = 1u;
#endif
    smoothaf_logger_effective = smoothaf_logger_enabled ? 1 : 0;
    smoothaf_persist_logger_set_enabled(&smoothaf_persist_log, smoothaf_logger_effective ? true : false);
    smoothaf_log_fio_init(&smoothaf_persist_fio);
    smoothaf_logger_fio_enabled = 0;
    smoothaf_save_status = SMOOTHAF_SAVE_IDLE;
    smoothaf_persist_logger_sync_config();
    if (smoothaf_logger_fio_enabled && smoothaf_logger_enabled &&
        !smoothaf_start_fio_task()) {
        smoothaf_logger_fio_enabled = 0;
        smoothaf_persist_logger_sync_config();
        smoothaf_last_error = 1;
        smoothaf_last_block = SMOOTHAF_BLOCK_TASK_CREATE;
    }
    smoothaf_diag_page = 0;
    smoothaf_diag_seen_total = 0;
    smoothaf_telemetry_init(&smoothaf_telemetry);
    if (smoothaf_metric < SMOOTHAF_METRIC_SAD ||
        smoothaf_metric > SMOOTHAF_METRIC_LAPLACIAN) smoothaf_metric = SMOOTHAF_METRIC_SAD;
    if (smoothaf_test_metric < SMOOTHAF_METRIC_SAD ||
        smoothaf_test_metric > SMOOTHAF_METRIC_LAPLACIAN) smoothaf_test_metric = smoothaf_metric;
    if (smoothaf_vlog_metric < SMOOTHAF_METRIC_SAD ||
        smoothaf_vlog_metric > SMOOTHAF_METRIC_LAPLACIAN) smoothaf_vlog_metric = smoothaf_metric;
    smoothaf_metric = smoothaf_vlog_metric;
    if (smoothaf_step < 1 || smoothaf_step > 3) smoothaf_step = 3;
    if (smoothaf_test_step < 1 || smoothaf_test_step > 3)
        smoothaf_test_step = config_var_was_changed(&smoothaf_step)
                           ? smoothaf_step : 3;
    if (smoothaf_vlog_step < 1 || smoothaf_vlog_step > 3)
        smoothaf_vlog_step = config_var_was_changed(&smoothaf_step)
                          ? smoothaf_step : 3;
    if (smoothaf_extreme_step < 1 ||
        smoothaf_extreme_step > SMOOTHAF_STAGE_EXTREME_TRAVEL_MAX)
        smoothaf_extreme_step = SMOOTHAF_STAGE_EXTREME_TRAVEL_DEFAULT;
    /* The persisted legacy key is a logical travel request.  The physical
     * adapter still accepts only 1..3 for each individual lens_focus call. */
    if (!smoothaf_stage_step_valid(smoothaf_medium_step))
        smoothaf_medium_step = SMOOTHAF_STAGE_MEDIUM_CANDIDATE;
    if (!smoothaf_stage_step_valid(smoothaf_fine_step))
        smoothaf_fine_step = SMOOTHAF_STAGE_FINE_CANDIDATE;
    if (smoothaf_vlog_step < 2) smoothaf_vlog_step = 2;
    if (smoothaf_fine_step < 2) smoothaf_fine_step = 2;
    if (smoothaf_medium_step < 2) smoothaf_medium_step = 2;
    if (smoothaf_extreme_step < 2) smoothaf_extreme_step = 4;
    if (smoothaf_test_direction < SMOOTHAF_TEST_DIRECTION_AUTO ||
        smoothaf_test_direction > SMOOTHAF_TEST_DIRECTION_B)
        smoothaf_test_direction = SMOOTHAF_TEST_DIRECTION_AUTO;
    if (smoothaf_direction_choice < 0 || smoothaf_direction_choice > 1)
        smoothaf_direction_choice = 0;
    if (smoothaf_af_direction_choice < 0 || smoothaf_af_direction_choice > 1)
        smoothaf_af_direction_choice = 0;
    smoothaf_vlog_direction = smoothaf_vlog_direction_migrate(
        smoothaf_vlog_direction,
        config_var_was_changed(&smoothaf_vlog_direction),
        smoothaf_af_direction_choice,
        config_var_was_changed(&smoothaf_af_direction_choice));
    if (smoothaf_hc_mode < SMOOTHAF_HC_LEGACY ||
        smoothaf_hc_mode > SMOOTHAF_HC_ADAPTIVE) smoothaf_hc_mode = SMOOTHAF_HC_LEGACY;
    if (smoothaf_af_mode < SMOOTHAF_HC_LEGACY ||
        smoothaf_af_mode > SMOOTHAF_AF_NORMAL)
        smoothaf_af_mode = smoothaf_hc_mode == SMOOTHAF_HC_ADAPTIVE
                         ? SMOOTHAF_HC_ADAPTIVE : SMOOTHAF_HC_LEGACY;
    smoothaf_monitor_interval = smoothaf_monitor_normalize_interval(smoothaf_monitor_interval);
    smoothaf_post_move_settle = smoothaf_post_move_settle_normalize(smoothaf_post_move_settle);
    smoothaf_ep_cooldown = smoothaf_ep_cooldown_normalize(smoothaf_ep_cooldown);
    smoothaf_monitor.interval_index = smoothaf_monitor_interval;
    smoothaf_vlog_af_set_post_move_settle(
        &smoothaf_vlog_af, smoothaf_post_move_settle_ms(smoothaf_post_move_settle));
    smoothaf_vlog_af.episode_cooldown_ms = smoothaf_ep_cooldown_ms_for(smoothaf_ep_cooldown);
    (void)smoothaf_d1_cadence_value();
    if (smoothaf_scan_mode<0 || smoothaf_scan_mode>2) smoothaf_scan_mode=1;
    if (smoothaf_focus_map<0 || smoothaf_focus_map>3) smoothaf_focus_map=0;
    smoothaf_bg_use=!!smoothaf_bg_use;
    smoothaf_menu_mode = !!smoothaf_menu_mode;
    if (smoothaf_scenario < 0 || smoothaf_scenario > 3) smoothaf_scenario = 0;
    if (smoothaf_profile < 0 || smoothaf_profile > 3) smoothaf_profile = 0;
    smoothaf_lighting = !!smoothaf_lighting;
    smoothaf_smart_far_budget = smoothaf_recovery_clamp_budget(smoothaf_smart_far_budget, smoothaf_smart_far);
    smoothaf_far_budget = smoothaf_recovery_clamp_budget(smoothaf_far_budget, smoothaf_far_focus_recovery);
    if (smoothaf_smart_far_flat < 0 || smoothaf_smart_far_flat > 3) smoothaf_smart_far_flat = 2;
    if (smoothaf_far_flat < 0 || smoothaf_far_flat > 3) smoothaf_far_flat = 2;
    /* Preserve prior AF configuration across migration. The user applies a
     * preset explicitly; a mismatch is shown as CUSTOM (*). */
    smoothaf_menu_visibility();
    menu_add("SmoothAF", smoothaf_menu, COUNT(smoothaf_menu));
    smoothaf_runtime_sem_end_init_value = (uintptr_t)smoothaf_sem;
    smoothaf_runtime_init_stage = SMOOTHAF_INIT_STAGE_FINISHED;
    smoothaf_runtime_increment(&smoothaf_runtime_init_finished);
    smoothaf_runtime_init_lifecycle = SMOOTHAF_INIT_LIFECYCLE_SUCCESS;
    menu_remove("SmoothAF Runtime", smoothaf_runtime_init_menu, COUNT(smoothaf_runtime_init_menu));
    return 0;
}

static unsigned int smoothaf_deinit(void)
{
    int i;
    smoothaf_overlay_deinitializing = 1;
    smoothaf_overlay_request_repaint();
    smoothaf_monitor_deinit = 1;
    smoothaf_task_stop_requested = 1;
    for (i = 0; i < SMOOTHAF_DEINIT_WAIT_MS / 10 &&
         smoothaf_overlay_inflight; i++) msleep(10);
    if (smoothaf_overlay_inflight)
    {
        smoothaf_last_error = 1;
        smoothaf_last_block = SMOOTHAF_BLOCK_CANCELLED;
    }
    smoothaf_d1_gate_signal_stop_urgent(&smoothaf_d1_gate);
    smoothaf_fio_shutdown_requested = 0;
    smoothaf_cancel_pending_measure();
#if SMOOTHAF_OBSERVABILITY_ENABLED
    smoothaf_observability_flush_pending_best_effort();
#endif
    smoothaf_monitor_stop(&smoothaf_monitor);
    if (smoothaf_lock())
    {
        smoothaf_enabled = 0;
        smoothaf_cancel = 1;
        smoothaf_unlock();
    }
    else
    {
        smoothaf_enabled = 0;
        smoothaf_cancel = 1;
    }
    for (i = 0; i < SMOOTHAF_DEINIT_WAIT_MS / 10 &&
         (smoothaf_is_task_running() || !smoothaf_task_exited); i++) msleep(10);
    if (!smoothaf_is_task_running() && smoothaf_af_episode_id &&
        !smoothaf_af_episode_complete)
        smoothaf_episode_stop();
    if (smoothaf_is_task_running() || !smoothaf_task_exited)
    {
        smoothaf_last_error = 1;
        smoothaf_last_block = SMOOTHAF_BLOCK_CANCELLED;
    }

#if SMOOTHAF_OBSERVABILITY_ENABLED
    /* The worker has exited before logger resources are disabled.  End the
     * identity only now, after the final producer-side flush opportunity.  If
     * a non-cancellable worker remains active, retain the identity and leave
     * the module in its existing unload-hazard state instead of clearing
     * controller state underneath a producer. */
    if (!smoothaf_is_task_running() && smoothaf_task_exited)
        smoothaf_observability_end_context_best_effort();
#endif
    /* Stop the independent consumer without waiting for card I/O. The task
     * owns FILE * and will close it as part of its own exit path. If it is
     * already inside a non-cancellable FIO/lens primitive, leave the menu in
     * place and report the unload hazard instead of blocking deinit. */
    smoothaf_fio_shutdown_requested = 1;
    smoothaf_log_fio_request_close(&smoothaf_persist_fio);
    smoothaf_persist_logger_set_enabled(&smoothaf_persist_log, false);
    if (smoothaf_fio_task_created && !smoothaf_fio_task_exited)
    {
        smoothaf_last_error = 1;
        smoothaf_last_block = SMOOTHAF_BLOCK_CANCELLED;
    }

    if (smoothaf_overlay_inflight || smoothaf_is_task_running() || !smoothaf_task_exited ||
        (smoothaf_fio_task_created && !smoothaf_fio_task_exited))
        return 1;
    menu_remove("SmoothAF", smoothaf_menu, COUNT(smoothaf_menu));
    menu_remove("SmoothAF Runtime", smoothaf_runtime_init_menu, COUNT(smoothaf_runtime_init_menu));
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(smoothaf_init)
    MODULE_DEINIT(smoothaf_deinit)
MODULE_INFO_END()

MODULE_CBRS_START()
    MODULE_CBR(CBR_SHOOT_TASK, smoothaf_movie_recording_cbr, 0)
MODULE_CBRS_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(smoothaf_movie_active_experimental)
    MODULE_CONFIG(smoothaf_debug_logging)
    MODULE_CONFIG(smoothaf_fio_preference)
    MODULE_CONFIG(smoothaf_menu_mode)
    MODULE_CONFIG(smoothaf_scenario)
    MODULE_CONFIG(smoothaf_profile)
    MODULE_CONFIG(smoothaf_lighting)
    MODULE_CONFIG(smoothaf_profile_initialized)
    MODULE_CONFIG(smoothaf_metric)
    MODULE_CONFIG(smoothaf_test_metric)
    MODULE_CONFIG(smoothaf_vlog_metric)
    MODULE_CONFIG(smoothaf_step)
    MODULE_CONFIG(smoothaf_test_step)
    MODULE_CONFIG(smoothaf_vlog_step)
    MODULE_CONFIG(smoothaf_extreme_step)
    MODULE_CONFIG(smoothaf_medium_step)
    MODULE_CONFIG(smoothaf_fine_step)
    MODULE_CONFIG(smoothaf_adaptive_stages)
    MODULE_CONFIG(smoothaf_adaptive_budget)
    MODULE_CONFIG(smoothaf_direction_choice)
    MODULE_CONFIG(smoothaf_af_direction_choice)
    MODULE_CONFIG(smoothaf_vlog_direction)
    MODULE_CONFIG(smoothaf_test_direction)
    MODULE_CONFIG(smoothaf_hc_mode)
    MODULE_CONFIG(smoothaf_af_mode)
    MODULE_CONFIG(smoothaf_vlog_algorithm)
    MODULE_CONFIG(smoothaf_vlog_algorithm_pending)
    MODULE_CONFIG(smoothaf_vlog_af_mode)
    MODULE_CONFIG(smoothaf_operation_mode)
    MODULE_CONFIG(smoothaf_monitor_interval)
    MODULE_CONFIG(smoothaf_post_move_settle)
    MODULE_CONFIG(smoothaf_ep_cooldown)
    MODULE_CONFIG(smoothaf_vlog_episode_limit)
    MODULE_CONFIG(smoothaf_scan_mode)
    MODULE_CONFIG(smoothaf_focus_map)
    MODULE_CONFIG(smoothaf_bg_use)
    MODULE_CONFIG(smoothaf_edge_assist)
    MODULE_CONFIG(smoothaf_spike_filter)
    MODULE_CONFIG(smoothaf_smart_peak)
    MODULE_CONFIG(smoothaf_smart_loss)
    MODULE_CONFIG(smoothaf_smart_far)
    MODULE_CONFIG(smoothaf_smart_far_budget)
    MODULE_CONFIG(smoothaf_smart_far_flat)
    MODULE_CONFIG(smoothaf_smart_max)
    MODULE_CONFIG(smoothaf_classic_peak)
    MODULE_CONFIG(smoothaf_classic_loss)
    MODULE_CONFIG(smoothaf_classic_min)
    MODULE_CONFIG(smoothaf_far_focus_recovery)
    MODULE_CONFIG(smoothaf_far_budget)
    MODULE_CONFIG(smoothaf_far_flat)
    MODULE_CONFIG(smoothaf_d1_cadence_ms)
    MODULE_CONFIG(smoothaf_logger_enabled)
    MODULE_CONFIG(smoothaf_logger_max_file_kb)
    MODULE_CONFIG(smoothaf_logger_max_files)
    MODULE_CONFIG(smoothaf_overlay_enabled)
MODULE_CONFIGS_END()
