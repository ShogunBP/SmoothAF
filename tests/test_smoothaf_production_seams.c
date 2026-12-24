#include <stdio.h>
#include <string.h>
#include "../src/smoothaf_menu_toggle.h"
#include "../src/smoothaf_task_lifecycle.h"
#include "../src/smoothaf_af_lifecycle.h"
#include "../src/smoothaf_authorization.h"
#include "../src/smoothaf_d1.h"
#include "../src/smoothaf_runtime.h"
#include "../src/smoothaf_stage.h"
#include "../src/smoothaf_measurement.h"
#include "../src/smoothaf_measure_task.h"
#include "../src/smoothaf_monitor.h"

struct lifecycle_probe
{
    volatile int running;
    volatile int exited;
    int owner;
    int owner_releases;
};

static int probe_release_owner(struct lifecycle_probe *probe)
{
    if (!probe || !probe->owner) return 0;
    probe->owner = 0;
    probe->owner_releases++;
    return 1;
}

static int failures;

static int production_lock(void *context)
{
    (void)context;
    return 1;
}

static void production_unlock(void *context)
{
    (void)context;
}

static int toggle_calls;
static int toggle_min;
static int toggle_max;

#define CHECK(condition, message) \
    do { if (!(condition)) { printf("FAIL: %s\n", message); failures++; } } while (0)

static void mock_numeric_toggle(int *value, int delta, int min, int max)
{
    toggle_calls++;
    toggle_min = min;
    toggle_max = max;
    *value += delta;
    if (*value < min) *value = max;
    if (*value > max) *value = min;
}

static void test_logger_callback_contract(void)
{
    int logger_enabled = 0;
    int fio_enabled = 0;

    CHECK(smoothaf_logger_config_toggle(&logger_enabled, 1,
                                       mock_numeric_toggle),
          "logger selection accepts production priv/delta callback");
    CHECK(logger_enabled == 1 && toggle_calls == 1 &&
          toggle_min == 0 && toggle_max == 1,
          "Persistent Logger toggles OFF to ON through Legacy callback contract");
    CHECK(smoothaf_logger_config_toggle(&logger_enabled, -1,
                                       mock_numeric_toggle),
          "logger selection accepts reverse delta");
    CHECK(logger_enabled == 0,
          "Persistent Logger toggles ON to OFF through same callback contract");

    CHECK(smoothaf_logger_config_toggle(&fio_enabled, 1,
                                       mock_numeric_toggle),
          "FIO selection accepts production priv/delta callback");
    CHECK(fio_enabled == 1,
          "Logger FIO Enable toggles independently through same callback contract");
    CHECK(!smoothaf_logger_config_toggle(0, 1, mock_numeric_toggle) &&
          !smoothaf_logger_config_toggle(&fio_enabled, 1, 0),
          "invalid callback inputs do not authorize a logger change");
}

static void test_runtime_fio_lifecycle_state(void)
{
    struct smoothaf_runtime_state state;
    smoothaf_runtime_reset(&state);
    CHECK(state.fio_task_exited == 1,
          "reset state reports an exited consumer task");
}

static void test_stage_configuration_and_selection(void)
{
    struct smoothaf_stage_observation observation;

    CHECK(smoothaf_stage_configured_step(SMOOTHAF_STAGE_EXTREME, 5, 3, 2, 3) == 3,
          "driver-incompatible Extreme candidate fails closed to legacy step");
    CHECK(smoothaf_stage_configured_step(SMOOTHAF_STAGE_MEDIUM, 5, 3, 2, 3) == 3,
          "Medium step preserves the validated driver range");
    CHECK(smoothaf_stage_configured_step(SMOOTHAF_STAGE_FINE, 5, 3, 2, 3) == 2,
          "Fine step preserves the independent configured value");
    CHECK(smoothaf_stage_configured_step(SMOOTHAF_STAGE_HOLD, 5, 3, 2, 3) == 0,
          "HOLD is passive and never produces a lens step");
    CHECK(SMOOTHAF_STAGE_BUDGET_MIN == 1 &&
          SMOOTHAF_STAGE_BUDGET_DEFAULT == 8 &&
          SMOOTHAF_STAGE_BUDGET_EXTENDED == 16 &&
          SMOOTHAF_STAGE_BUDGET_MAX == 16,
          "adaptive budget exposes the documented 1..16 range and default");
    CHECK(smoothaf_stage_effective_budget(1) == 1 &&
          smoothaf_stage_effective_budget(2) == 2 &&
          smoothaf_stage_effective_budget(3) == 3 &&
          smoothaf_stage_effective_budget(4) == 4 &&
          smoothaf_stage_effective_budget(5) == 5 &&
          smoothaf_stage_effective_budget(8) == 8 &&
          smoothaf_stage_effective_budget(12) == 12 &&
          smoothaf_stage_effective_budget(15) == 15 &&
          smoothaf_stage_effective_budget(16) == 16 &&
          smoothaf_stage_effective_budget(0) == 8 &&
          smoothaf_stage_effective_budget(17) == 8,
          "adaptive budget normalization preserves every valid integer and defaults invalid values");
    CHECK(smoothaf_stage_effective_step(0, 3) == 3 &&
          smoothaf_stage_effective_step(9, 2) == 2,
          "invalid stage settings use the legacy fallback");
    {
        struct smoothaf_stage_travel travel;
        int step = 0;
        smoothaf_stage_travel_begin(&travel, 4, 3);
        for (int i = 0; i < 2; ++i)
        {
            CHECK(smoothaf_stage_travel_next(&travel, &step) && step == 2,
                  "travel four never leaves an implicit Step 1");
            smoothaf_stage_travel_commit(&travel);
        }
        CHECK(!travel.remaining, "two Step 2 commands complete travel four");
        smoothaf_stage_travel_begin(&travel, 5, 3);
        CHECK(smoothaf_stage_travel_next(&travel, &step) && step == 3 &&
              travel.remaining == 5,
              "Extreme Move reserves a legal first chunk without consuming travel");
        smoothaf_stage_travel_commit(&travel);
        CHECK(travel.remaining == 2,
              "accepted extreme chunk consumes logical travel");
        CHECK(smoothaf_stage_travel_next(&travel, &step) && step == 2,
              "remaining extreme travel is emitted as a second legal chunk");
        smoothaf_stage_travel_rollback(&travel);
        CHECK(travel.remaining == 2 && travel.pending == 0,
              "failed or cancelled extreme chunk rolls back reservation");
        smoothaf_stage_travel_begin(&travel, 99, 0);
        CHECK(smoothaf_stage_travel_next(&travel, &step) && step == 3,
              "invalid travel preserves the validated legacy fallback");
    }

    observation.trend = 0;
    observation.confidence = 1;
    observation.movement_count = 0;
    observation.score_stable = 1;
    observation.blur_confirmed = 0;
    CHECK(smoothaf_stage_select(&observation) == SMOOTHAF_STAGE_HOLD,
          "stable confident focus selects passive HOLD");
    observation.score_stable = 0;
    observation.blur_confirmed = 1;
    CHECK(smoothaf_stage_select(&observation) == SMOOTHAF_STAGE_EXTREME,
          "confirmed blur with no movement selects EXTREME exploration");
    observation.movement_count = 1;
    CHECK(smoothaf_stage_select(&observation) == SMOOTHAF_STAGE_MEDIUM,
          "early movement history selects MEDIUM");
    observation.movement_count = 3;
    CHECK(smoothaf_stage_select(&observation) == SMOOTHAF_STAGE_FINE,
          "later movement history selects FINE refinement");
    observation.trend = -1;
    CHECK(smoothaf_stage_select(&observation) == SMOOTHAF_STAGE_REACQUIRE,
          "negative trend selects passive REACQUIRE decision");
    observation.confidence = 0;
    CHECK(smoothaf_stage_select(&observation) == SMOOTHAF_STAGE_REACQUIRE,
          "low confidence selects REACQUIRE without movement");
}

static void test_measurement_frame_seam(void)
{
    uint8_t frame_data[720 * 480 * 2];
    struct smoothaf_measurement_frame frame;
    int score;
    int mean;
    int sad;
    int laplacian;

    memset(frame_data, 0, sizeof(frame_data));
    frame.data = frame_data;
    frame.width = 720;
    frame.height = 480;
    frame.pitch = 1440;
    CHECK(smoothaf_measurement_frame_valid(&frame),
          "simulated VRAM frame accepts valid 720x480 geometry");
    CHECK(smoothaf_measurement_frame_read(&frame, SMOOTHAF_METRIC_SAD,
                                          &score, &mean, &sad, &laplacian),
          "valid simulated VRAM frame is measurable");
    CHECK(score == 0 && mean == 0 && sad == 0 && laplacian == 0,
          "flat simulated VRAM publishes deterministic zero metrics");
    int side = 2;
    int x0 = smoothaf_roi_left(frame.width) + SMOOTHAF_ROI_SIZE;
    for (int y = 208; y < 272; ++y)
        for (int x = x0; x < x0 + 64; ++x)
            frame_data[y * frame.pitch + smoothaf_y_offset(x)] = (x & 2) ? 200 : 50;
    CHECK(smoothaf_measure_tracking_roi(&frame, SMOOTHAF_METRIC_SAD, &side, &mean, &sad, &laplacian)
          && side == 1 && sad > 256, "weak center selects textured right edge");
    memset(frame_data, 80, sizeof(frame_data));
    CHECK(smoothaf_measure_tracking_roi(&frame, SMOOTHAF_METRIC_SAD, &side, &mean, &sad, &laplacian)
          && side == 1 && sad == 0, "tracking does not switch windows during HOLD");
    frame.width = 64;
    CHECK(!smoothaf_measure_tracking_roi(&frame, SMOOTHAF_METRIC_SAD, &side, &mean, &sad, &laplacian),
          "geometry change cannot shift the selected side outside the frame");
    frame.width = 720;
    frame.data = 0;
    CHECK(!smoothaf_measurement_frame_valid(&frame) &&
          !smoothaf_measurement_frame_read(&frame, SMOOTHAF_METRIC_SAD,
                                            &score, &mean, &sad, &laplacian),
          "missing simulated VRAM fails closed without a lens call");
    frame.data = frame_data;
    frame.width = 63;
    CHECK(!smoothaf_measurement_frame_valid(&frame),
          "undersized simulated VRAM fails closed");
    frame.width = 720;
    frame.pitch = 1441;
    CHECK(!smoothaf_measurement_frame_valid(&frame),
          "odd simulated VRAM pitch fails closed");
}

struct measure_probe
{
    int block;
    int read_ok;
    int score;
    int mean;
    int sad;
    int laplacian;
    int confidence;
    int status;
    int code;
    int last_block;
    int published;
    int valid;
    int lens_calls;
};

static int measure_probe_block(void *context)
{
    struct measure_probe *probe = context;
    return probe->block;
}

static int measure_probe_read(void *context, int metric, int *score,
                              int *mean, int *sad, int *laplacian)
{
    struct measure_probe *probe = context;
    (void)metric;
    if (!probe->read_ok) return 0;
    *score = probe->score;
    *mean = probe->mean;
    *sad = probe->sad;
    *laplacian = probe->laplacian;
    return 1;
}

static int measure_probe_confidence(void *context, int score, int mean)
{
    struct measure_probe *probe = context;
    (void)score;
    (void)mean;
    return probe->confidence;
}

static void measure_probe_status(void *context, int status)
{
    ((struct measure_probe *)context)->status = status;
}

static void measure_probe_code(void *context, int code)
{
    ((struct measure_probe *)context)->code = code;
}

static void measure_probe_block_set(void *context, int block)
{
    ((struct measure_probe *)context)->last_block = block;
}

static void measure_probe_publish(void *context, int score, int mean, int sad,
                                  int laplacian, int valid, int code)
{
    struct measure_probe *probe = context;
    probe->published++;
    probe->score = score;
    probe->mean = mean;
    probe->sad = sad;
    probe->laplacian = laplacian;
    probe->valid = valid;
    probe->code = code;
}

static struct smoothaf_measure_task_io measure_probe_io(
    struct measure_probe *probe)
{
    struct smoothaf_measure_task_io io;
    memset(&io, 0, sizeof(io));
    io.context = probe;
    io.block_reason = measure_probe_block;
    io.read = measure_probe_read;
    io.has_confidence = measure_probe_confidence;
    io.set_status = measure_probe_status;
    io.set_code = measure_probe_code;
    io.set_block = measure_probe_block_set;
    io.publish = measure_probe_publish;
    io.status_measuring = 1;
    io.status_idle = 2;
    io.status_no_confidence = 3;
    io.status_error = 4;
    io.status_cancelled = 5;
    io.code_waiting = 10;
    io.code_ok = 11;
    io.code_low = 12;
    io.code_error = 13;
    io.cancelled_block = 20;
    io.disabled_block = 21;
    return io;
}

static void test_measure_task_execution(void)
{
    struct measure_probe probe;
    struct smoothaf_measure_task_io io;
    enum smoothaf_measure_task_path path;

    memset(&probe, 0, sizeof(probe));
    probe.read_ok = 1;
    probe.score = 321;
    probe.mean = 100;
    probe.sad = 321;
    probe.laplacian = 654;
    probe.confidence = 1;
    io = measure_probe_io(&probe);
    path = smoothaf_measure_task_run(&io, SMOOTHAF_METRIC_SAD);
    CHECK(path == SMOOTHAF_MEASURE_TASK_VALID_CONFIDENT &&
          probe.published == 1 && probe.valid && probe.score == 321 &&
          probe.status == 2 && probe.code == 11 && probe.lens_calls == 0,
          "integrated-style REC-OFF measurement publishes without lens calls");

    probe.confidence = 0;
    path = smoothaf_measure_task_run(&io, SMOOTHAF_METRIC_LAPLACIAN);
    CHECK(path == SMOOTHAF_MEASURE_TASK_VALID_LOW && probe.valid &&
          probe.published == 2 && probe.code == 12 && probe.status == 3 &&
          probe.lens_calls == 0,
          "integrated-style H.264 REC-ON low-confidence measurement stays read-only");

    probe.block = 30;
    path = smoothaf_measure_task_run(&io, SMOOTHAF_METRIC_SAD);
    CHECK(path == SMOOTHAF_MEASURE_TASK_BLOCKED && probe.published == 3 &&
          probe.valid == 0 && probe.code == 13 && probe.last_block == 30 &&
          probe.status == 4 && probe.lens_calls == 0,
          "RAW/custom-style gate rejects measurement before the frame read");

    probe.block = 20;
    path = smoothaf_measure_task_run(&io, SMOOTHAF_METRIC_SAD);
    CHECK(path == SMOOTHAF_MEASURE_TASK_BLOCKED && probe.status == 5 &&
          probe.lens_calls == 0,
          "cancellation publishes a blocked result without a lens call");

    probe.block = 0;
    probe.read_ok = 0;
    path = smoothaf_measure_task_run(&io, SMOOTHAF_METRIC_SAD);
    CHECK(path == SMOOTHAF_MEASURE_TASK_FRAME_ERROR && probe.status == 4 &&
          probe.lens_calls == 0,
          "missing VRAM publishes a frame error without a lens call");
}

static void test_auto_recording_boundary_owns_monitor_lifecycle(void)
{
    struct smoothaf_movie_recording_state recording;
    struct smoothaf_monitor monitor;
    int edge;

    smoothaf_movie_recording_init(&recording);
    smoothaf_monitor_init(&monitor, SMOOTHAF_MONITOR_METRIC_SAD,
                          SMOOTHAF_MONITOR_INTERVAL_500);

    edge = smoothaf_movie_recording_observe(
        &recording, SMOOTHAF_MOVIE_RECORDING_H264, 100);
    CHECK(edge == 1 && smoothaf_movie_recording_edge_action(
              edge, SMOOTHAF_MOVIE_RECORDING_H264) ==
              SMOOTHAF_MOVIE_RECORDING_ACTION_START_AUTO,
          "production REC-ON admits the automatic monitor start action");
    smoothaf_monitor_start(&monitor, SMOOTHAF_MONITOR_METRIC_SAD, 100);
    CHECK(monitor.enabled && monitor.state == SMOOTHAF_MONITOR_MONITORING &&
          monitor.metrics.next_due_ms == 100,
          "automatic REC-ON leaves monitoring owned and immediately due");

    edge = smoothaf_movie_recording_observe(
        &recording, SMOOTHAF_MOVIE_RECORDING_H264, 120);
    CHECK(edge == 0 && smoothaf_movie_recording_edge_action(
              edge, SMOOTHAF_MOVIE_RECORDING_H264) ==
              SMOOTHAF_MOVIE_RECORDING_ACTION_NONE,
          "steady REC does not retrigger or stop automatic monitoring");

    edge = smoothaf_movie_recording_observe(
        &recording, SMOOTHAF_MOVIE_RECORDING_NONE, 200);
    CHECK(edge == 2 && smoothaf_movie_recording_edge_action(
              edge, SMOOTHAF_MOVIE_RECORDING_NONE) ==
              SMOOTHAF_MOVIE_RECORDING_ACTION_STOP_AUTO,
          "production REC-OFF owns the automatic monitor stop action");
}

static void test_continuous_production_policy_adapter(void)
{
    struct smoothaf_vlog_af af;
    struct smoothaf_movie_recording_state recording;

    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_arm_continuous(&af, 1, 1000);
    CHECK(af.mode == SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS &&
          af.continuous_armed && !af.armed,
          "production-style continuous start separates session consent from episode armed state");
    CHECK(!smoothaf_vlog_af_should_resume_continuous(
              &af, SMOOTHAF_MONITOR_STABLE,
              SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 0),
          "production-style continuous policy is passive while stable");
    smoothaf_vlog_af_update_continuous_latch(
        &af, SMOOTHAF_MONITOR_POSSIBLE_BLUR, 100);
    CHECK(smoothaf_vlog_af_should_resume_continuous(
              &af, SMOOTHAF_MONITOR_POSSIBLE_BLUR,
              SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 100),
          "production-style continuous policy accepts confirmed blur");
    smoothaf_vlog_af_start_continuous_episode(&af, 1, 1000);
    af.state = SMOOTHAF_VLOG_AF_PROBING;
    CHECK(smoothaf_vlog_af_can_command(&af, 1, 100),
          "production-style episode owns one gated command");
    smoothaf_vlog_af_record_command(&af, 100);
    smoothaf_vlog_af_pause_continuous(&af, SMOOTHAF_VLOG_AF_RESULT_UNCERTAIN, 200);
    CHECK(af.continuous_armed && !af.armed,
          "bounded uncertain episode termination preserves continuous consent");
    smoothaf_vlog_af_stop(&af);
    CHECK(!af.continuous_armed && af.safety_paused,
          "STOP terminates the continuous production session");

    smoothaf_movie_recording_init(&recording);
    CHECK(smoothaf_movie_recording_observe(
              &recording, SMOOTHAF_MOVIE_RECORDING_H264, 10) == 1 &&
          recording.active,
          "production-style REC transition starts an H.264 episode boundary");
    CHECK(smoothaf_movie_recording_observe(
              &recording, SMOOTHAF_MOVIE_RECORDING_NONE, 20) == 2 &&
          !recording.active && recording.ended_ms == 20,
          "production-style REC transition closes the episode boundary");
}

static void test_auto_rearms_after_recoverable_terminal_results(void)
{
    struct smoothaf_vlog_af af;
    struct smoothaf_authorization authorization;

    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_arm_continuous(&af, 1, 1000);
    smoothaf_vlog_af_start_continuous_episode(&af, 1, 1000);
    smoothaf_authorization_init(&authorization);
    smoothaf_authorization_begin_episode(&authorization);
    smoothaf_vlog_af_pause_continuous(&af, SMOOTHAF_VLOG_AF_RESULT_TIMEOUT, 100);
    smoothaf_authorization_end_episode(&authorization);

    CHECK(af.continuous_armed && af.automatic_rearm_armed && !af.armed,
          "recoverable timeout keeps AUTO continuous consent after terminal publication");
    CHECK(!smoothaf_authorization_expired(&authorization),
          "terminal publication releases the episode authorization without revoking AUTO");
    smoothaf_vlog_af_update_continuous_latch(&af, SMOOTHAF_MONITOR_STABLE, 1000);
    CHECK(smoothaf_vlog_af_should_resume_continuous(
              &af, SMOOTHAF_MONITOR_POSSIBLE_BLUR,
              SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 1200),
          "AUTO can admit a later episode after a recoverable timeout");
}

static void test_auto_rearms_after_provisional_exhaustion(void)
{
    struct smoothaf_vlog_af af;

    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_arm_continuous(&af, 1, 1000);
    af.acquisition_epoch = 7;
    af.acquisition_attempts = SMOOTHAF_VLOG_AF_MAX_ACQUISITION_ATTEMPTS;
    af.session_acquisitions = 3;

    CHECK(!smoothaf_vlog_af_should_acquire_continuous(
              &af, SMOOTHAF_MONITOR_REF_PROVISIONAL, 7,
              SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 3000),
          "the exhausted provisional epoch still blocks its old acquisition");
    CHECK(smoothaf_vlog_af_next_episode_block_reason_for(
              &af, SMOOTHAF_MONITOR_STABLE,
              SMOOTHAF_MONITOR_REF_PROVISIONAL, 7,
              SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 3000) ==
              SMOOTHAF_VLOG_AF_NEXT_BLOCK_ACQUIRE_EXHAUSTED,
          "production seam reports provisional acquisition exhaustion");
    CHECK(smoothaf_vlog_af_should_recalibrate_provisional(
              &af, SMOOTHAF_MONITOR_STABLE,
              SMOOTHAF_MONITOR_REF_PROVISIONAL, 7, 1, 1),
          "a fresh valid stable sample opens the bounded rearm seam");

    af.session_acquisitions = SMOOTHAF_VLOG_AF_MAX_SESSION_ACQUISITIONS;
    CHECK(smoothaf_vlog_af_should_recalibrate_provisional(
              &af, SMOOTHAF_MONITOR_STABLE,
              SMOOTHAF_MONITOR_REF_PROVISIONAL, 7, 1, 1),
          "fresh valid evidence can reopen a capped production session");
    smoothaf_vlog_af_rearm_after_valid_observation(&af);
    CHECK(af.session_acquisitions == 0 &&
          af.automatic_rearm_armed && af.continuous_armed && !af.armed &&
          smoothaf_vlog_af_should_acquire_continuous(
              &af, SMOOTHAF_MONITOR_REF_PROVISIONAL, 7,
              SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 3000),
          "production seam admits a bounded acquisition after rearming");
}

static void test_d1_rejects_zero_valid_collection(void)
{
    struct smoothaf_d1_gate gate;
    struct smoothaf_d1_series series;
    int reason = SMOOTHAF_D1_REJECT_NONE;
    smoothaf_d1_gate_init(&gate, 0, 0, 0);
    CHECK(!smoothaf_d1_series_start(&series, &gate, 7, 1000, 1,
                                    0, 0, 0, 0, 0, 0, 0, &reason) &&
          reason == SMOOTHAF_D1_REJECT_LOCK,
          "D1 production seam fails closed when the shared lock is unavailable");

    smoothaf_d1_gate_init(&gate, production_lock, production_unlock, 0);
    CHECK(smoothaf_d1_series_start(&series, &gate, 8, 1000, 1,
                                   0, 0, 0, 0, 0, 0, 0, &reason),
          "D1 production seam starts a bounded collection");
    CHECK(smoothaf_d1_series_record_metric(&series, 0, 1100, -1, 0, 0, 0,
                                           0, 0, SMOOTHAF_D1_OWNER_D1),
          "D1 records the production invalid-frame sample provenance");
    CHECK(smoothaf_d1_series_finish(&series, SMOOTHAF_D1_STATUS_NORMAL, 1200) &&
          series.status == SMOOTHAF_D1_STATUS_ERROR,
          "D1 does not publish a normal result when its only frame is invalid");
}

static void test_first_start_pending_is_consumable(void)
{
    CHECK(smoothaf_start_af_pending_can_consume(
              1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0),
          "first Start AF is consumable without a prior episode");
    CHECK(!smoothaf_start_af_pending_can_consume(
              1, 1, 1, 0, 0, 0, 7, 0, 1, 0, 0, 0),
          "an incomplete executable episode keeps restart pending");
    CHECK(smoothaf_start_af_pending_can_consume(
              1, 1, 1, 0, 0, 0, 7, 1, 1, 0, 0, 0),
          "a terminal executable episode permits restart consumption");
    CHECK(smoothaf_start_af_pending_can_consume(
              1, 1, 1, 0, 0, 0, 7, 0, 0, 0, 0, 0),
          "a non-executable ARM lifecycle can be replaced safely");
    CHECK(!smoothaf_start_af_pending_can_consume(
              1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0) &&
          !smoothaf_start_af_pending_can_consume(
              1, 1, 1, 0, 1, 0, 0, 0, 0, 0, 0, 0),
          "STOP and cancellation preserve the safety gate");
    CHECK(!smoothaf_start_af_pending_can_consume(
              1, 1, 1, 0, 0, 0, 0, 0, 0, 1, 0, 0) &&
          !smoothaf_start_af_pending_can_consume(
              1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 1, 0),
          "summary publication and active episodes keep pending deferred");
}

static void test_production_lifecycle_owner_order(void)
{
    struct lifecycle_probe probe;

    memset(&probe, 0, sizeof(probe));
    probe.exited = 1;
    probe.owner = 1;
    CHECK(smoothaf_task_reserve(&probe.running, &probe.exited),
          "production-style task startup reserves lifecycle state");
    smoothaf_task_create_failed(&probe.running, &probe.exited);
    CHECK(probe.running == 0 && probe.exited == 1,
          "production-style task-create failure publishes exited state");
    CHECK(probe_release_owner(&probe) && !probe.owner &&
          probe.owner_releases == 1,
          "failed production task startup releases its acquired owner");
    CHECK(smoothaf_task_reserve(&probe.running, &probe.exited),
          "production-style retry is allowed after failure cleanup");
    probe.owner = 1;
    smoothaf_task_create_failed(&probe.running, &probe.exited);
    CHECK(probe_release_owner(&probe) && probe.running == 0 &&
          probe.exited == 1 && probe.owner_releases == 2,
          "second failed startup also leaves no stale owner or running state");
}

static void test_task_failure_publication(void)
{
    int running = 0;
    int exited = 1;

    CHECK(smoothaf_task_reserve(&running, &exited),
          "task starter reserves lifecycle only after start checks");
    CHECK(running == 1 && exited == 0,
          "successful task reservation publishes running state");
    smoothaf_task_create_failed(&running, &exited);
    CHECK(running == 0 && exited == 1,
          "task-create failure publishes no-running and exited state");

    running = 0;
    exited = 1;
    CHECK(!smoothaf_task_reserve(0, &exited) && running == 0 && exited == 1,
          "semaphore failure before reservation leaves prior lifecycle state");
    CHECK(smoothaf_task_reserve(&running, &exited),
          "Monitoring retry can reserve after pre-task failure");
    smoothaf_task_create_failed(&running, &exited);
    CHECK(smoothaf_task_reserve(&running, &exited),
          "Movie Active Exp retry is not blocked by stale lifecycle state");
}

static void test_continuous_peak_feedback(void)
{
    struct smoothaf_adaptive_policy policy;
    struct smoothaf_adaptive_hc hc;
    smoothaf_adaptive_policy_default(&policy);
    policy.continuous = 1;
    policy.min_step = policy.initial_step = policy.max_step = 2;
    smoothaf_adaptive_hc_init(&hc, &policy, 2970, 1);
    CHECK(smoothaf_adaptive_hc_begin(&hc) == SMOOTHAF_ADAPTIVE_STEP &&
          smoothaf_adaptive_hc_next_step(&hc, NULL, NULL), "begin peak approach");
    CHECK(smoothaf_adaptive_hc_on_score(&hc, 11573) == SMOOTHAF_ADAPTIVE_STEP &&
          smoothaf_adaptive_hc_next_step(&hc, NULL, NULL), "pass peak");
    CHECK(smoothaf_adaptive_hc_on_score(&hc, 10520) == SMOOTHAF_ADAPTIVE_STEP &&
          smoothaf_adaptive_hc_next_step(&hc, NULL, NULL), "return to peak");
    CHECK(smoothaf_adaptive_hc_on_score(&hc, 11359) == SMOOTHAF_ADAPTIVE_CONFIRM,
          "98 percent recovery needs a stationary reading");
    struct smoothaf_adaptive_hc lost = hc;
    CHECK(smoothaf_adaptive_hc_on_score(&hc, 11329) == SMOOTHAF_ADAPTIVE_LOCKED,
          "near-peak confirmation holds");
    CHECK(smoothaf_adaptive_hc_on_score(&lost, 10004) == SMOOTHAF_ADAPTIVE_NO_PROGRESS,
          "large loss cannot lock");
    struct smoothaf_vlog_af af;
    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_arm_continuous(&af, 1, 1000);
    smoothaf_vlog_af_start_continuous_episode(&af, 1, 1000);
    af.fast_tracking = 1;
    smoothaf_vlog_af_set_post_move_settle(&af, 120);
    smoothaf_vlog_af_record_command(&af, 300);
    CHECK(af.settle_until_ms == 420, "manual settle overrides fast default");
    uint32_t deadline = af.deadline_ms;
    CHECK(smoothaf_retry_lighting_sample(&af, 420) &&
          !smoothaf_retry_lighting_sample(&af, 470) && deadline == af.deadline_ms,
          "only one lighting retry per command with original timeout");
}

int main(void)
{
    test_continuous_peak_feedback();
    test_logger_callback_contract();
    test_runtime_fio_lifecycle_state();
    test_stage_configuration_and_selection();
    test_measurement_frame_seam();
    test_measure_task_execution();
    test_auto_recording_boundary_owns_monitor_lifecycle();
    test_continuous_production_policy_adapter();
    test_auto_rearms_after_recoverable_terminal_results();
    test_auto_rearms_after_provisional_exhaustion();
    test_d1_rejects_zero_valid_collection();
    test_first_start_pending_is_consumable();
    test_production_lifecycle_owner_order();
    test_task_failure_publication();
    if (failures) {
        printf("SmoothAF production seam tests failed: %d\n", failures);
        return 1;
    }
    printf("SmoothAF production seam tests passed\n");
    return 0;
}
