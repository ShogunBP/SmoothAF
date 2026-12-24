#include <stdio.h>
#include <string.h>
#include "../src/smoothaf_monitor.h"
#include "../src/smoothaf_episode.h"

static int failures;
#define CHECK(c, m) do { if (!(c)) { printf("FAIL: %s\n", m); failures++; } } while (0)

static void test_passive_classic_after_limit_is_not_physical_authorization(void)
{
    struct smoothaf_vlog_af af;

    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_set_algorithm(&af, SMOOTHAF_ALGORITHM_CURRENT_VLOG);
    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
    smoothaf_vlog_af_set_episode_limit(&af, 8);
    smoothaf_episode_configure_adaptive(&af, 0, 1, 1, 0, 3, 3, 2, 3, 8);
    af.state = SMOOTHAF_VLOG_AF_PROBING;
    af.commands = 8;
    af.classic_hold_lifecycle = SMOOTHAF_CLASSIC_HOLD_CANDIDATE;

    CHECK(!smoothaf_vlog_af_passive_after_limit_allowed(
              &af, SMOOTHAF_VLOG_AF_DRY_RUN, 1, 1000),
          "DRY RUN never uses the passive-after-LIMIT exception");
    CHECK(smoothaf_vlog_af_command_block_reason(&af, 1, 1000) ==
              SMOOTHAF_VLOG_AF_BLOCK_EPISODE_LIMIT,
          "physical command gate remains EPISODE_LIMIT at the budget");
    CHECK(smoothaf_vlog_af_passive_after_limit_allowed(
              &af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000),
          "Classic CANDIDATE reaches the passive controller seam after LIMIT");
    CHECK(smoothaf_episode_next_command(&af, SMOOTHAF_VLOG_DIRECTION_AUTO,
                                        3, 3, 0, 0) == 2 && af.commands == 8,
          "passive controller decision does not consume a command budget");

    af.adaptive_enabled = 1;
    af.classic_hold_enabled = 0;
    af.adaptive_lifecycle = SMOOTHAF_ADAPTIVE_CANDIDATE;
    CHECK(!smoothaf_vlog_af_passive_after_limit_allowed(
              &af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000),
          "Adaptive never uses the Classic passive-after-LIMIT exception");
}

static void test_monitor_task_state_tracks_lifecycle(void)
{
    CHECK(strcmp(smoothaf_monitor_task_state_name_for(0, 0, 1, 0), "STOPPED") == 0,
          "monitor menu reports STOPPED after task exit");
    CHECK(strcmp(smoothaf_monitor_task_state_name_for(1, 0, 0, 0), "RUNNING") == 0,
          "monitor menu reports RUNNING only while task is running");
    CHECK(strcmp(smoothaf_monitor_task_state_name_for(1, 1, 0, 0), "STOPPING") == 0,
          "monitor menu reports STOPPING during task shutdown");
    CHECK(strcmp(smoothaf_monitor_task_state_name_for(0, 0, 0, 0), "STARTING") == 0,
          "monitor menu reports STARTING during a task handoff");
    CHECK(strcmp(smoothaf_monitor_task_state_name_for(0, 0, 0, 1), "ERROR") == 0,
          "monitor menu reports ERROR when startup or task state fails");
}

static void test_monitor_session_preserves_mode(void)
{
    struct smoothaf_vlog_af af;
    smoothaf_vlog_af_init(&af);
    af.mode = SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS;
    af.continuous_armed = 1;
    smoothaf_vlog_af_reset_session(&af, af.mode);
    CHECK(af.mode == SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS &&
          !af.armed && !af.continuous_armed && !af.safety_paused,
          "monitor session reset preserves selected mode but clears authorization");
    smoothaf_vlog_af_reset_session(&af, SMOOTHAF_VLOG_AF_DRY_RUN);
    CHECK(af.mode == SMOOTHAF_VLOG_AF_DRY_RUN && !af.armed,
          "session reset accepts the selected DRY RUN mode");
    smoothaf_vlog_af_reset_session(&af, SMOOTHAF_VLOG_AF_OFF);
    CHECK(af.mode == SMOOTHAF_VLOG_AF_OFF && !af.armed,
          "session reset preserves an explicitly selected OFF mode");
}

static struct smoothaf_monitor_sample sample(int score, int mean, int valid, int confident)
{
    struct smoothaf_monitor_sample s;
    s.score = score;
    s.sad = score;
    s.laplacian = score + 1;
    s.mean = mean;
    s.valid = valid;
    s.confident = confident;
    s.metric = SMOOTHAF_MONITOR_METRIC_SAD;
    s.duration_ms = 12;
    return s;
}

struct lens_mock
{
    int args[SMOOTHAF_VLOG_AF_MAX_EPISODE_COMMANDS];
    int count;
};

static int mock_lens_focus(struct lens_mock *mock, int direction)
{
    if (mock->count >= SMOOTHAF_VLOG_AF_MAX_EPISODE_COMMANDS)
        return 0;
    mock->args[mock->count++] = direction;
    return 1;
}

static void issue_mock_command(struct smoothaf_vlog_af *af,
                               struct lens_mock *mock, uint32_t now)
{
    CHECK(af->state == SMOOTHAF_VLOG_AF_PROBING,
          "mock command is issued only while probing");
    CHECK(smoothaf_vlog_af_can_command(af, 1, now),
          "mock lens command passes the ACTIVE safety gate");
    CHECK(mock_lens_focus(mock, af->direction),
          "mock lens_focus accepts the requested direction");
    smoothaf_vlog_af_record_command(af, now);
    af->current_position += af->direction;
}

static void test_vlog_auto_probe_and_forced_directions(void)
{
    struct smoothaf_vlog_af af;
    int direction;
    int step;
    int algorithm;

    for (algorithm = SMOOTHAF_ALGORITHM_CURRENT_VLOG;
         algorithm <= SMOOTHAF_ALGORITHM_NORMAL_AF; algorithm++)
    {
        smoothaf_vlog_af_init(&af);
        af.algorithm = algorithm;
        smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE,
                                     -1, 1000);
        CHECK(smoothaf_vlog_af_auto_needs_move(
                  &af, SMOOTHAF_VLOG_DIRECTION_AUTO, 3, &direction, &step) &&
              step == 3,
              "Vlog AUTO is available for every Vlog algorithm");
    }

    smoothaf_vlog_af_init(&af);
    af.algorithm = SMOOTHAF_ALGORITHM_CURRENT_VLOG;
    af.generation = -1; /* deterministic A-side first probe for this seam test */
    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE,
                                 -1, 1000);
    CHECK(smoothaf_vlog_af_auto_needs_move(
              &af, SMOOTHAF_VLOG_DIRECTION_AUTO, 3, &direction, &step) &&
          direction == -1 && step == 3,
          "Vlog AUTO probes the first side with the configured step");
    smoothaf_vlog_af_auto_commit_move(&af);
    smoothaf_vlog_af_auto_on_score(&af, 1100);
    CHECK(smoothaf_vlog_af_auto_needs_move(
              &af, SMOOTHAF_VLOG_DIRECTION_AUTO, 3, &direction, &step) &&
          direction == 1,
          "Vlog AUTO returns to origin after the first probe");
    smoothaf_vlog_af_auto_commit_move(&af);
    smoothaf_vlog_af_auto_on_score(&af, 1000);
    CHECK(smoothaf_vlog_af_auto_needs_move(
              &af, SMOOTHAF_VLOG_DIRECTION_AUTO, 3, &direction, &step) &&
          direction == 1,
          "Vlog AUTO probes the opposite side");
    smoothaf_vlog_af_auto_commit_move(&af);
    smoothaf_vlog_af_auto_on_score(&af, 1200);
    CHECK(smoothaf_vlog_af_auto_needs_move(
              &af, SMOOTHAF_VLOG_DIRECTION_AUTO, 3, &direction, &step) &&
          direction == -1,
          "Vlog AUTO returns after the opposite probe");
    smoothaf_vlog_af_auto_commit_move(&af);
    smoothaf_vlog_af_auto_on_score(&af, 1000);
    CHECK(af.auto_probe_done && af.direction == 1 &&
          af.auto_probe_result == SMOOTHAF_AUTO_OPPOSITE_IMPROVED &&
          !smoothaf_vlog_af_auto_needs_move(
              &af, SMOOTHAF_VLOG_DIRECTION_AUTO, 3, &direction, &step),
          "Vlog AUTO selects the better side without a fixed direction");

    smoothaf_vlog_af_init(&af);
    af.algorithm = SMOOTHAF_ALGORITHM_NORMAL_AF;
    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE,
                                 -1, 1000);
    CHECK(!smoothaf_vlog_af_auto_needs_move(
              &af, SMOOTHAF_VLOG_DIRECTION_A, 3, &direction, &step),
          "forced A bypasses Vlog AUTO probing");
    af.direction = smoothaf_vlog_direction_forced_sign(
        SMOOTHAF_VLOG_DIRECTION_A);
    CHECK(af.direction == -1,
          "forced A remains the initial Vlog direction");
}

static void test_vlog_auto_probe_reserves_algorithm_budget(void)
{
    struct smoothaf_vlog_af af;
    int direction = -1;
    int step = 3;
    int probe;

    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, -1, 1000);
    smoothaf_vlog_af_set_auto_probe(&af, 1);
    smoothaf_vlog_af_set_episode_limit(&af, 1);
    af.state = SMOOTHAF_VLOG_AF_PROBING;

    /* Reproduce the monitor adapter: AUTO commands are real episode commands,
     * but they must not consume the Legacy HC command allowance. */
    for (probe = 0; probe < 4; probe++)
    {
        CHECK(smoothaf_vlog_af_auto_needs_move(
                  &af, SMOOTHAF_VLOG_DIRECTION_AUTO, 3, &direction, &step),
              "integrated AUTO probe requests each bounded move");
        CHECK(smoothaf_vlog_af_can_command(&af, 1, (uint32_t)probe),
              "AUTO probe move passes the physical safety gate");
        smoothaf_vlog_af_record_command(&af, (uint32_t)probe);
        af.current_position += direction * step;
        smoothaf_vlog_af_auto_commit_move(&af);
        af.awaiting_result = 0;
        af.state = SMOOTHAF_VLOG_AF_PROBING;
        smoothaf_vlog_af_auto_on_score(&af, 1000);
    }

    CHECK(af.auto_probe_done && af.commands == 4 &&
          af.current_position == 0,
          "AUTO probe returns to origin without losing its command trace");
    CHECK(smoothaf_vlog_af_can_command(&af, 1, 4),
          "Legacy HC remains eligible after the four-command AUTO probe");
    CHECK(smoothaf_vlog_af_commands_available(&af) >= 1,
          "algorithm budget remains after AUTO probing");
    smoothaf_vlog_af_record_command(&af, 4);
    af.current_position += direction * step;
    {
        int result = smoothaf_vlog_af_record_result(&af, 1100, 124);
        CHECK(result, "first algorithm result is accepted after AUTO");
        CHECK(af.episode_result == SMOOTHAF_VLOG_AF_RESULT_SEARCH_LIMIT,
              "configured one-command algorithm limit is enforced after AUTO");
        CHECK(af.algorithm_commands == 1,
              "first algorithm command is counted separately from AUTO");
    }
}

static void test_direction_is_physical_and_independent(void)
{
    struct smoothaf_vlog_af af;
    struct lens_mock mock;
    int diagnostic_direction;
    int episode;

    memset(&mock, 0, sizeof(mock));
    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, -1, 1000);
    diagnostic_direction = 1; /* changing Diagnostic A/B must not rewrite af.direction */
    af.state = SMOOTHAF_VLOG_AF_PROBING;
    issue_mock_command(&af, &mock, 0);
    CHECK(mock.args[0] == -1 && af.current_position == -1,
          "automatic ACTIVE sends its independent initial direction to lens_focus");
    diagnostic_direction = -1;
    (void)diagnostic_direction;
    af.awaiting_result = 0;
    af.state = SMOOTHAF_VLOG_AF_PROBING;
    CHECK(af.direction == -1,
          "Diagnostic A/B changes do not alter an active automatic direction");

    /* A WORSE result must reverse the next physical request, not just telemetry. */
    smoothaf_vlog_af_record_result(&af, 900, 120);
    CHECK(af.episode_result == SMOOTHAF_VLOG_AF_RESULT_WORSE &&
          af.direction == 1 && af.reversals == 1,
          "WORSE reverses the bounded automatic direction");
    issue_mock_command(&af, &mock, 200);
    CHECK(mock.args[1] == 1,
          "WORSE reversal reaches the next lens_focus direction argument");

    af.awaiting_result = 0;
    af.state = SMOOTHAF_VLOG_AF_PROBING;
    smoothaf_vlog_af_record_result(&af, 800, 320);
    CHECK(!af.armed && af.state == SMOOTHAF_VLOG_AF_COMPLETE &&
          af.reversals == SMOOTHAF_VLOG_AF_MAX_REVERSALS,
          "repeated WORSE terminates at the reversal limit");
    CHECK(mock.count == 2,
          "repeated WORSE cannot create an unbounded command loop");

    /* A new continuous episode gets the automatic source again; it does not
     * inherit a previous episode's reversal direction. */
    memset(&mock, 0, sizeof(mock));
    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_arm_continuous(&af, -1, 1000);
    for (episode = 0; episode < 3; episode++)
    {
        smoothaf_vlog_af_start_continuous_episode(&af,
                                                  episode & 1 ? 1 : -1,
                                                  1000);
        CHECK(af.direction == (episode & 1 ? 1 : -1),
              "continuous episode initializes from its automatic direction source");
        af.state = SMOOTHAF_VLOG_AF_PROBING;
        issue_mock_command(&af, &mock, 1000 + (uint32_t)episode);
        CHECK(mock.args[mock.count - 1] == (episode & 1 ? 1 : -1),
              "continuous episode sends its selected direction physically");
        af.awaiting_result = 0;
        smoothaf_vlog_af_stop(&af);
        if (episode != 2)
        {
            af.safety_paused = 0;
            af.continuous_armed = 1;
        }
    }

    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_arm_continuous(&af, 1, 1000);
    smoothaf_vlog_af_start_continuous_episode(&af, 1, 1000);
    af.state = SMOOTHAF_VLOG_AF_PROBING;
    smoothaf_vlog_af_pause_continuous(&af, SMOOTHAF_VLOG_AF_RESULT_UNCERTAIN, 0);
    CHECK(!smoothaf_vlog_af_can_command(&af, 1, 1) &&
          af.episode_result == SMOOTHAF_VLOG_AF_RESULT_UNCERTAIN,
          "UNCERTAIN blocks another physical command");

    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
    af.state = SMOOTHAF_VLOG_AF_PROBING;
    issue_mock_command(&af, &mock, 10);
    smoothaf_vlog_af_stop(&af);
    CHECK(!smoothaf_vlog_af_can_command(&af, 1, 11),
          "STOP blocks commands during a pending reversal path");
}

static void test_vlog_af_lifecycle(void)
{
    struct smoothaf_vlog_af af;
    uint32_t commands;
    int position;
    int best;

    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_DRY_RUN, 1, 1000);
    CHECK(af.armed && af.state == SMOOTHAF_VLOG_AF_WAITING,
          "episode starts armed and waiting");
    CHECK(!smoothaf_vlog_af_advance_cooldown(&af, 5000),
          "cooldown update does not disturb WAITING");
    CHECK(af.state == SMOOTHAF_VLOG_AF_WAITING,
          "WAITING stays WAITING without blur evidence");

    af.state = SMOOTHAF_VLOG_AF_PROBING;
    CHECK(smoothaf_vlog_af_can_command(&af, 0, 1000),
          "DRY RUN does not require Enable");
    commands = af.commands;
    position = af.current_position;
    best = af.best;
    CHECK(smoothaf_vlog_af_dry_run_request(&af, 0, 1000),
          "DRY RUN records a decision");
    CHECK(af.state == SMOOTHAF_VLOG_AF_SETTLING && af.awaiting_result &&
          af.settle_until_ms == 1120 && af.commands == commands + 1,
          "allowed decision enters SETTLING with a settle deadline");
    CHECK(af.current_position == position && af.best == best,
          "DRY RUN does not move or change the best position");
    CHECK(!smoothaf_vlog_af_result_due(&af, 1119) &&
          smoothaf_vlog_af_result_due(&af, 1120),
          "SETTLING waits for the configured settle time");

    smoothaf_vlog_af_record_result(&af, 1100, 1120);
    CHECK(af.state == SMOOTHAF_VLOG_AF_COOLDOWN && af.armed,
          "IMPROVED enters COOLDOWN");
    CHECK(af.cooldown_until_ms == 2120,
          "COOLDOWN uses the configured duration");
    best = af.best;
    CHECK(!smoothaf_vlog_af_advance_cooldown(&af, 2119),
          "COOLDOWN does not finish early");
    CHECK(!smoothaf_vlog_af_can_command(&af, 0, 2119),
          "COOLDOWN blocks commands before its deadline");
    CHECK(smoothaf_vlog_af_advance_cooldown(&af, 2120),
          "COOLDOWN finishes at its deadline");
    CHECK(af.state == SMOOTHAF_VLOG_AF_PROBING,
          "finished COOLDOWN returns to PROBING");
    CHECK(af.commands == commands + 1 && af.current_position == position &&
          af.best == best,
          "finishing COOLDOWN does not command or move the lens");
    CHECK(smoothaf_vlog_af_can_command(&af, 0, 2120),
          "PROBING permits the next decision after COOLDOWN");
    CHECK(smoothaf_vlog_af_dry_run_request(&af, 0, 2120) &&
          af.commands == commands + 2 &&
          af.state == SMOOTHAF_VLOG_AF_SETTLING,
          "next decision is recorded only after COOLDOWN");

    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
    af.state = SMOOTHAF_VLOG_AF_PROBING;
    CHECK(!smoothaf_vlog_af_can_command(&af, 0, 0),
          "ACTIVE requires Enable");
    CHECK(smoothaf_vlog_af_can_command(&af, 1, 0),
          "ACTIVE permits a command when enabled");
    af.armed = 0;
    CHECK(!smoothaf_vlog_af_can_command(&af, 1, 0),
          "disarmed ACTIVE episode cannot command");
    af.armed = 1;
    af.awaiting_result = 1;
    CHECK(!smoothaf_vlog_af_can_command(&af, 1, 0),
          "awaiting result blocks another command");
    af.awaiting_result = 0;
    af.commands = (uint32_t)af.episode_limit;
    CHECK(!smoothaf_vlog_af_can_command(&af, 1, 0),
          "default episode command limit is enforced");
    af.commands = 0;
    af.session_commands = smoothaf_vlog_af_session_command_limit(&af);
    CHECK(!smoothaf_vlog_af_can_command(&af, 1, 0),
          "session command limit is enforced");
    af.session_commands = 0;
    af.cooldown_until_ms = 500;
    CHECK(!smoothaf_vlog_af_can_command(&af, 1, 499) &&
          smoothaf_vlog_af_can_command(&af, 1, 500),
          "cooldown deadline blocks commands without changing state");

    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
    smoothaf_vlog_af_record_command(&af, 1000);
    CHECK(smoothaf_vlog_af_timeout_due(&af, 9000),
          "timeout fires at the fixed episode deadline");
    CHECK(smoothaf_vlog_af_timeout_due(&af, 9001),
          "timeout remains due after the deadline");
    smoothaf_vlog_af_stop(&af);
    CHECK(!smoothaf_vlog_af_timeout_due(&af, 11000),
          "stopped episode is not timed out");

    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
    CHECK(!smoothaf_vlog_af_should_cancel(&af, SMOOTHAF_VLOG_AF_ACTIVE),
          "active episode is not cancelled while the mode stays ACTIVE");
    CHECK(smoothaf_vlog_af_should_cancel(&af, SMOOTHAF_VLOG_AF_OFF),
          "switching the mode to OFF cancels an armed episode");
    smoothaf_vlog_af_stop(&af);
    af.mode = SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS;
    af.continuous_armed = 1;
    CHECK(smoothaf_vlog_af_should_cancel(&af, SMOOTHAF_VLOG_AF_OFF),
          "switching continuous consent to OFF cancels the session");
    CHECK(!smoothaf_vlog_af_uses_dry_run(&af, SMOOTHAF_VLOG_AF_ACTIVE),
          "ACTIVE episode may use physical commands while the mode is ACTIVE");
    CHECK(smoothaf_vlog_af_uses_dry_run(&af, SMOOTHAF_VLOG_AF_DRY_RUN),
          "switching an ACTIVE episode to DRY RUN stops physical commands");
    smoothaf_vlog_af_stop(&af);
    CHECK(!smoothaf_vlog_af_should_cancel(&af, SMOOTHAF_VLOG_AF_OFF),
          "stopped episode ignores a later OFF switch");

    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_DRY_RUN, 1, 1000);
    CHECK(smoothaf_vlog_af_uses_dry_run(&af, SMOOTHAF_VLOG_AF_DRY_RUN),
          "DRY RUN episode is dry");
    CHECK(smoothaf_vlog_af_uses_dry_run(&af, SMOOTHAF_VLOG_AF_ACTIVE),
          "DRY RUN episode cannot become physical after a mode change");

    {
        const int states[] = {
            SMOOTHAF_VLOG_AF_PROBING,
            SMOOTHAF_VLOG_AF_SETTLING,
            SMOOTHAF_VLOG_AF_COOLDOWN,
        };
        size_t i;
        for (i = 0; i < sizeof(states) / sizeof(states[0]); i++)
        {
            smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
            af.state = states[i];
            if (states[i] == SMOOTHAF_VLOG_AF_SETTLING) af.awaiting_result = 1;
            smoothaf_vlog_af_stop(&af);
            CHECK(!af.armed && af.state == SMOOTHAF_VLOG_AF_COMPLETE &&
                  !smoothaf_vlog_af_can_command(&af, 1, 9999),
                  "STOP ends PROBING, SETTLING and COOLDOWN episodes");
        }
    }
}

static void test_movie_recording_policy(void)
{
    CHECK(smoothaf_movie_recording_allowed(
              SMOOTHAF_VLOG_AF_ACTIVE, 1, 1, 1, 0, 0) &&
          smoothaf_movie_recording_allowed(
              SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 1, 1, 0, 0),
          "ACTIVE modes permit normal H.264 Movie recording without policy opt-in");
    CHECK(smoothaf_movie_recording_allowed(
              SMOOTHAF_VLOG_AF_ACTIVE, 1, 1, 0, 0, 0),
           "ACTIVE permits Movie standby when REC is the only absent condition");
    CHECK(!smoothaf_movie_recording_allowed(
              SMOOTHAF_VLOG_AF_ACTIVE, 1, 1, 0, 1, 0) &&
          !smoothaf_movie_recording_allowed(
              SMOOTHAF_VLOG_AF_ACTIVE, 1, 1, 0, 0, 1),
          "RAW and custom recording remain blocked");
    CHECK(!smoothaf_movie_recording_allowed(
              SMOOTHAF_VLOG_AF_ACTIVE, 1, 0, 1, 0, 0),
          "H.264 recording still requires Movie mode");
    CHECK(!smoothaf_movie_gate_allowed(
              SMOOTHAF_VLOG_AF_ACTIVE, 1, 1, 0, 0, 0,
              0, 1, 0, 0, 0, 0) &&
          !smoothaf_movie_gate_allowed(
              SMOOTHAF_VLOG_AF_ACTIVE, 1, 1, 0, 0, 0,
              0, 0, 0, 1, 0, 0),
          "MF, Follow Focus, Rack Focus and stacking remain safety gates");
    CHECK(smoothaf_movie_gate_allowed(
              SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 1, 1, 0, 0,
              0, 0, 0, 0, 0, 0),
          "ACTIVE gate accepts compatible H.264 state");
    CHECK(!smoothaf_movie_gate_allowed(
              SMOOTHAF_VLOG_AF_ACTIVE, 1, 1, 1, 0, 0,
              1, 0, 0, 0, 0, 0) &&
          !smoothaf_movie_gate_allowed(
              SMOOTHAF_VLOG_AF_ACTIVE, 1, 1, 1, 0, 0,
              0, 0, 1, 0, 0, 0),
          "cancel and Continuous AF remain blocked for Movie Active");

    CHECK(smoothaf_movie_dry_run_recording_allowed(
              SMOOTHAF_VLOG_AF_DRY_RUN, 1, 1, 1, 0, 0),
          "H.264 Movie Dry Run is explicitly allowed");
    CHECK(!smoothaf_movie_dry_run_recording_allowed(
              SMOOTHAF_VLOG_AF_ACTIVE, 1, 1, 1, 0, 0),
          "Movie ACTIVE remains unavailable during Dry Run validation");
    CHECK(!smoothaf_movie_dry_run_recording_allowed(
              SMOOTHAF_VLOG_AF_DRY_RUN, 0, 1, 1, 0, 0),
          "Movie Dry Run requires LiveView");
    CHECK(!smoothaf_movie_dry_run_recording_allowed(
              SMOOTHAF_VLOG_AF_DRY_RUN, 1, 0, 1, 0, 0),
          "Movie Dry Run requires Movie mode");
    CHECK(!smoothaf_movie_dry_run_recording_allowed(
              SMOOTHAF_VLOG_AF_DRY_RUN, 1, 1, 0, 0, 0),
          "Movie Dry Run requires recording");
    CHECK(!smoothaf_movie_dry_run_recording_allowed(
              SMOOTHAF_VLOG_AF_DRY_RUN, 1, 1, 1, 1, 0),
          "custom recording remains blocked");
    CHECK(!smoothaf_movie_dry_run_recording_allowed(
              SMOOTHAF_VLOG_AF_DRY_RUN, 1, 1, 1, 0, 1),
          "RAW recording remains blocked");
    CHECK(smoothaf_movie_diagnostic_measurement_allowed(1, 1, 0, 0, 0) &&
          smoothaf_movie_diagnostic_measurement_allowed(1, 1, 1, 0, 0),
          "stationary diagnostics allow Movie REC OFF and normal H.264 REC ON");
    CHECK(!smoothaf_movie_diagnostic_measurement_allowed(1, 0, 0, 0, 0) &&
          !smoothaf_movie_diagnostic_measurement_allowed(0, 1, 1, 0, 0) &&
          !smoothaf_movie_diagnostic_measurement_allowed(1, 1, 1, 1, 0) &&
          !smoothaf_movie_diagnostic_measurement_allowed(1, 1, 0, 0, 1),
          "stationary diagnostics require LV Movie and remain blocked for custom/RAW");
    CHECK(smoothaf_movie_dry_run_gate_allowed(
              SMOOTHAF_VLOG_AF_DRY_RUN, 1, 1, 1, 0, 0,
              0, 0, 0, 0, 0, 0),
          "Movie Dry Run safety gates are clear");
    CHECK(!smoothaf_movie_dry_run_gate_allowed(
              SMOOTHAF_VLOG_AF_DRY_RUN, 1, 1, 1, 0, 0,
              1, 0, 0, 0, 0, 0) &&
          !smoothaf_movie_dry_run_gate_allowed(
              SMOOTHAF_VLOG_AF_DRY_RUN, 1, 1, 1, 0, 0,
              0, 1, 0, 0, 0, 0) &&
          !smoothaf_movie_dry_run_gate_allowed(
              SMOOTHAF_VLOG_AF_DRY_RUN, 1, 1, 1, 0, 0,
              0, 0, 1, 0, 0, 0) &&
          !smoothaf_movie_dry_run_gate_allowed(
              SMOOTHAF_VLOG_AF_DRY_RUN, 1, 1, 1, 0, 0,
              0, 0, 0, 1, 0, 0),
          "cancel, MF, Continuous AF and Follow Focus remain blocked");
    CHECK(smoothaf_movie_recording_class(1, 0, 0) == SMOOTHAF_MOVIE_RECORDING_H264 &&
          smoothaf_movie_recording_class(0, 1, 0) == SMOOTHAF_MOVIE_RECORDING_CUSTOM &&
          smoothaf_movie_recording_class(0, 0, 1) == SMOOTHAF_MOVIE_RECORDING_RAW &&
          smoothaf_movie_recording_class(0, 0, 0) == SMOOTHAF_MOVIE_RECORDING_NONE,
          "recording classes distinguish H.264, custom, RAW and idle");
    {
        struct smoothaf_movie_recording_state recording;
        smoothaf_movie_recording_init(&recording);
        CHECK(smoothaf_movie_recording_observe(
                  &recording, SMOOTHAF_MOVIE_RECORDING_H264, 100) == 1 &&
              recording.active && recording.started_ms == 100,
              "recording start edge is observable");
        recording.samples = 3;
        recording.valid = 2;
        recording.invalid = 1;
        CHECK(smoothaf_movie_recording_observe(
                  &recording, SMOOTHAF_MOVIE_RECORDING_H264, 150) == 0,
              "steady recording has no repeated edge");
        CHECK(smoothaf_movie_recording_observe(
                  &recording, SMOOTHAF_MOVIE_RECORDING_NONE, 200) == 2 &&
              !recording.active && recording.ended_ms == 200 &&
              recording.samples == 3 && recording.valid == 2,
              "recording end edge preserves RAM counters");
        CHECK(smoothaf_movie_recording_edge_action(
                  1, SMOOTHAF_MOVIE_RECORDING_H264) ==
                  SMOOTHAF_MOVIE_RECORDING_ACTION_START_AUTO &&
              smoothaf_movie_recording_edge_action(
                  1, SMOOTHAF_MOVIE_RECORDING_CUSTOM) ==
                  SMOOTHAF_MOVIE_RECORDING_ACTION_REJECT &&
              smoothaf_movie_recording_edge_action(
                  2, SMOOTHAF_MOVIE_RECORDING_NONE) ==
                  SMOOTHAF_MOVIE_RECORDING_ACTION_STOP_AUTO,
              "recording edge maps REC-ON and REC-OFF to one production action");
    }
}

static void test_continuous_active(void)
{
    struct smoothaf_vlog_af af;
    int episode;

    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_arm_continuous(&af, 1, 1000);
    CHECK(af.mode == SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS &&
          af.continuous_armed && !af.armed,
          "continuous ACTIVE requires one persistent manual arm");
    CHECK(!smoothaf_vlog_af_should_resume_continuous(
              &af, SMOOTHAF_MONITOR_STABLE, SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 0),
          "continuous ACTIVE does not move without confirmed blur");

    for (episode = 0; episode < 3; episode++)
    {
        smoothaf_vlog_af_update_continuous_latch(
            &af, SMOOTHAF_MONITOR_STABLE, (uint32_t)(100 + episode * 3000));
        CHECK(smoothaf_vlog_af_should_resume_continuous(
                  &af, SMOOTHAF_MONITOR_POSSIBLE_BLUR,
                  SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1,
                  (uint32_t)(100 + episode * 3000)),
              "confirmed blur starts another continuous episode");
        smoothaf_vlog_af_start_continuous_episode(&af, 1, 1000);
        af.state = SMOOTHAF_VLOG_AF_PROBING;
        CHECK(smoothaf_vlog_af_can_command(&af, 1,
                                           (uint32_t)(100 + episode * 3000)),
              "continuous episode allows a gated command");
        smoothaf_vlog_af_record_command(&af,
                                        (uint32_t)(100 + episode * 3000));
        af.current_position++;
        CHECK(smoothaf_vlog_af_result_due(&af,
                                          (uint32_t)(220 + episode * 3000)),
              "continuous episode waits for post-move measurement");
        smoothaf_vlog_af_record_result(&af, 1100,
                                       (uint32_t)(220 + episode * 3000));
        CHECK(af.episodes_completed == (uint32_t)(episode + 1) &&
              !af.armed && af.continuous_armed,
              "continuous episode completes without cancelling authorization");
        CHECK(af.episode_result == SMOOTHAF_VLOG_AF_RESULT_IMPROVED,
              "partial improvement remains distinct from convergence");
        CHECK(!smoothaf_vlog_af_should_resume_continuous(
                  &af, SMOOTHAF_MONITOR_POSSIBLE_BLUR,
                  SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1,
                  (uint32_t)(220 + episode * 3000)),
              "cooldown blocks an immediate retrigger");
        CHECK(smoothaf_vlog_af_should_resume_continuous(
                  &af, SMOOTHAF_MONITOR_POSSIBLE_BLUR,
                  SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1,
                  (uint32_t)(1720 + episode * 3000)),
              "persistent blur recheck is eligible after its deadline");
        CHECK(smoothaf_vlog_af_next_episode_block_reason(
                  &af, SMOOTHAF_MONITOR_POSSIBLE_BLUR,
                  SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1,
                  (uint32_t)(719 + episode * 3000)) ==
                  SMOOTHAF_VLOG_AF_NEXT_BLOCK_COOLDOWN,
              "next-episode diagnostics identify an unexpired cooldown");
        CHECK(smoothaf_vlog_af_cooldown_remaining(
                  &af, (uint32_t)(1219 + episode * 3000)) == 1 &&
              smoothaf_vlog_af_cooldown_remaining(
                  &af, (uint32_t)(1220 + episode * 3000)) == 0,
              "continuous cooldown reports its exact expiry boundary");
        af.cooldown_next_episode = 0;
        CHECK(smoothaf_vlog_af_next_episode_block_reason(
                  &af, SMOOTHAF_MONITOR_POSSIBLE_BLUR,
                  SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1,
                  (uint32_t)(719 + episode * 3000)) ==
                  SMOOTHAF_VLOG_AF_NEXT_BLOCK_BLUR_RECHECK,
              "next-episode diagnostics identify an unexpired blur recheck");
        smoothaf_vlog_af_update_continuous_latch(
            &af, SMOOTHAF_MONITOR_POSSIBLE_BLUR,
            (uint32_t)(1220 + episode * 3000));
        CHECK(smoothaf_vlog_af_should_resume_continuous(
                  &af, SMOOTHAF_MONITOR_POSSIBLE_BLUR,
                  SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1,
                  (uint32_t)(1220 + episode * 3000)),
              "persistent blur recheck permits a gated retrigger after cooldown");
        smoothaf_vlog_af_update_continuous_latch(
            &af, SMOOTHAF_MONITOR_STABLE,
            (uint32_t)(1221 + episode * 3000));
    }
    CHECK(af.session_commands == 3,
          "continuous session telemetry accumulates across episodes");

    /* Controlled-clock endurance: no terminal COMPLETE state may erase the
     * durable authorization, even after a simulated run beyond two minutes. */
    smoothaf_vlog_af_update_continuous_latch(&af, SMOOTHAF_MONITOR_STABLE, 120000);
    for (episode = 0; episode < 3; episode++)
    {
        uint32_t now = 120000 + (uint32_t)episode * 3000;
        af.cooldown_next_episode = 0;
        af.wait_for_blur_clear = 0;
        CHECK(smoothaf_vlog_af_should_resume_continuous(
                  &af, SMOOTHAF_MONITOR_POSSIBLE_BLUR,
                  SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, now),
              "long controlled-clock run remains eligible for later episodes");
        smoothaf_vlog_af_start_continuous_episode(&af, 1, 1000);
        af.state = SMOOTHAF_VLOG_AF_PROBING;
        smoothaf_vlog_af_record_command(&af, now);
        smoothaf_vlog_af_record_result(&af, 1100, now + 120);
        CHECK(af.continuous_armed && !af.armed,
              "long controlled-clock episode completes without terminalizing session");
    }
    CHECK(af.episodes_completed >= 6 && af.continuous_armed,
          "controlled-clock run beyond 120 seconds preserves continuous authorization");
    smoothaf_vlog_af_update_continuous_latch(&af, SMOOTHAF_MONITOR_STABLE, 10000);
    smoothaf_vlog_af_start_continuous_episode(&af, 1, 1000);
    smoothaf_vlog_af_set_episode_limit(&af, 1);
    CHECK(af.episode_limit == 1 &&
          smoothaf_vlog_af_commands_available(&af) == 1,
          "configured episode limit applies to the next episode");
    smoothaf_vlog_af_set_episode_limit(&af, 0);
    CHECK(af.episode_limit == SMOOTHAF_VLOG_AF_DEFAULT_EPISODE_LIMIT,
          "invalid episode limit falls back to the default");
    smoothaf_vlog_af_set_episode_limit(&af, SMOOTHAF_VLOG_AF_MAX_COMMANDS + 1);
    CHECK(af.episode_limit == SMOOTHAF_VLOG_AF_DEFAULT_EPISODE_LIMIT &&
          af.algorithm_command_limit == SMOOTHAF_VLOG_AF_DEFAULT_EPISODE_LIMIT,
          "over-range episode limit falls back to the default");
    smoothaf_vlog_af_set_episode_limit(&af, 1);
    af.state = SMOOTHAF_VLOG_AF_PROBING;
    smoothaf_vlog_af_record_command(&af, 10000);
    af.awaiting_result = 0;
    af.state = SMOOTHAF_VLOG_AF_PROBING;
    CHECK(!smoothaf_vlog_af_can_command(&af, 1, 10100),
          "per-episode command budget remains enforced");

    smoothaf_vlog_af_pause_continuous(&af, SMOOTHAF_VLOG_AF_RESULT_UNCERTAIN,
                                      10100);
    CHECK(af.continuous_armed && !af.armed && af.wait_for_blur_clear,
          "invalid post-move score pauses without cancelling consent");
    smoothaf_vlog_af_stop(&af);
    CHECK(!af.continuous_armed && af.safety_paused && !af.armed,
          "STOP permanently disarms continuous authorization");
    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_arm_continuous(&af, 1, 1000);
    smoothaf_vlog_af_start_continuous_episode(&af, 1, 1000);
    af.state = SMOOTHAF_VLOG_AF_PROBING;
    af.safety_paused = 1;
    CHECK(!smoothaf_vlog_af_can_command(&af, 1, 0),
          "safety pause blocks a continuous command");
    CHECK(!smoothaf_vlog_af_should_resume_continuous(
              &af, SMOOTHAF_MONITOR_POSSIBLE_BLUR,
              SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 0),
          "safety pause blocks automatic episode creation");

    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_arm_continuous(&af, 1, 1000);
    CHECK(!smoothaf_vlog_af_should_resume_continuous(
              &af, SMOOTHAF_MONITOR_POSSIBLE_BLUR,
              SMOOTHAF_VLOG_AF_ACTIVE, 0, 0) &&
          !smoothaf_vlog_af_should_resume_continuous(
              &af, SMOOTHAF_MONITOR_POSSIBLE_BLUR,
              SMOOTHAF_VLOG_AF_DRY_RUN, 1, 0) &&
          !smoothaf_vlog_af_should_resume_continuous(
              &af, SMOOTHAF_MONITOR_POSSIBLE_BLUR,
              SMOOTHAF_VLOG_AF_OFF, 1, 0),
          "continuous auto-start requires ACTIVE, Enable, and blur gates");
    smoothaf_vlog_af_pause_continuous(&af, SMOOTHAF_VLOG_AF_RESULT_FAILED, 0);
    smoothaf_vlog_af_update_continuous_latch(&af, SMOOTHAF_MONITOR_STABLE, 2000);
    smoothaf_vlog_af_pause_continuous(&af, SMOOTHAF_VLOG_AF_RESULT_FAILED, 2000);
    CHECK(af.consecutive_failures == SMOOTHAF_VLOG_AF_MAX_CONSECUTIVE_FAILURES &&
          af.safety_paused,
          "two consecutive failures latch the continuous safety pause");

    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_arm_continuous(&af, 1, 1000);
    smoothaf_vlog_af_start_continuous_episode(&af, 1, 1000);
    af.state = SMOOTHAF_VLOG_AF_PROBING;
    smoothaf_vlog_af_record_command(&af, 0);
    CHECK(smoothaf_vlog_af_timeout_due(&af, SMOOTHAF_VLOG_AF_TIMEOUT_MS + 1),
          "timeout works when the first command occurs at clock zero");
    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_DRY_RUN, 1, 1000);
    CHECK(!smoothaf_vlog_af_should_cancel(&af, SMOOTHAF_VLOG_AF_DRY_RUN),
          "DRY RUN episode remains dry instead of self-cancelling");
}

static void start_qualified_monitor(struct smoothaf_monitor *m, int score,
                                    int mean)
{
    struct smoothaf_monitor_sample s = sample(score, mean, 1, 1);
    smoothaf_monitor_init(m, SMOOTHAF_MONITOR_METRIC_SAD,
                          SMOOTHAF_MONITOR_INTERVAL_500);
    smoothaf_monitor_start(m, SMOOTHAF_MONITOR_METRIC_SAD, 0);
    smoothaf_monitor_accept(m, &s, 10);
    smoothaf_monitor_qualify_reference(m, score, mean,
                                       SMOOTHAF_MONITOR_METRIC_SAD, 20);
}

static void test_reference_provisional_blocks_blur(void)
{
    struct smoothaf_monitor m;
    struct smoothaf_monitor_sample s = sample(1000, 120, 1, 1);
    smoothaf_monitor_init(&m, SMOOTHAF_MONITOR_METRIC_SAD,
                          SMOOTHAF_MONITOR_INTERVAL_500);
    smoothaf_monitor_start(&m, SMOOTHAF_MONITOR_METRIC_SAD, 0);
    smoothaf_monitor_accept(&m, &s, 10);
    CHECK(m.reference_state == SMOOTHAF_MONITOR_REF_PROVISIONAL &&
          m.have_reference && !m.possible_blur,
          "initialization creates a provisional reference");
    s = sample(100, 120, 1, 1);
    smoothaf_monitor_accept(&m, &s, 100);
    smoothaf_monitor_accept(&m, &s, 200);
    CHECK(!m.possible_blur && m.state != SMOOTHAF_MONITOR_POSSIBLE_BLUR &&
          m.reference_state == SMOOTHAF_MONITOR_REF_PROVISIONAL,
          "an unqualified initial scene cannot declare blur");
}

static void test_recalibration_requires_af_evidence(void)
{
    struct smoothaf_monitor m;
    struct smoothaf_monitor_sample s;
    start_qualified_monitor(&m, 1000, 120);
    s = sample(1000, 200, 1, 1);
    smoothaf_monitor_accept(&m, &s, 100);
    smoothaf_monitor_accept(&m, &s, 200);
    smoothaf_monitor_accept(&m, &s, 300);
    CHECK(m.reference_state == SMOOTHAF_MONITOR_REF_RECALIBRATE &&
          !m.have_reference,
          "confirmed lighting change invalidates the old reference");
    s = sample(100, 200, 1, 1);
    smoothaf_monitor_accept(&m, &s, 400);
    CHECK(m.reference_state == SMOOTHAF_MONITOR_REF_PROVISIONAL &&
          m.reference == 100 && !m.possible_blur,
          "the first post-recalibration sample is provisional, not focus evidence");
    s = sample(60, 200, 1, 1);
    smoothaf_monitor_accept(&m, &s, 500);
    smoothaf_monitor_accept(&m, &s, 600);
    CHECK(!m.possible_blur &&
          m.reference_state == SMOOTHAF_MONITOR_REF_PROVISIONAL,
          "a defocused new scene is not promoted to a qualified reference");
    smoothaf_monitor_qualify_reference(&m, 900, 200,
                                       SMOOTHAF_MONITOR_METRIC_SAD, 700);
    CHECK(m.reference_state == SMOOTHAF_MONITOR_REF_VALID && m.reference == 900,
          "bounded AF evidence promotes the recalibrated scene");
}

static void test_lighting_change_suppresses_defocus_decision(void)
{
    struct smoothaf_monitor m;
    struct smoothaf_monitor_sample s;
    start_qualified_monitor(&m, 1000, 120);
    /* Exposure and apparent sharpness change together: this is a new scene,
     * not proof that the old subject went out of focus. */
    s = sample(100, 200, 1, 1);
    smoothaf_monitor_accept(&m, &s, 100);
    smoothaf_monitor_accept(&m, &s, 200);
    smoothaf_monitor_accept(&m, &s, 300);
    CHECK(m.reference_state == SMOOTHAF_MONITOR_REF_RECALIBRATE &&
          !m.have_reference && !m.possible_blur,
          "a combined scene and exposure change recalibrates without declaring blur");
    s = sample(80, 200, 1, 1);
    smoothaf_monitor_accept(&m, &s, 400);
    smoothaf_monitor_accept(&m, &s, 500);
    smoothaf_monitor_accept(&m, &s, 600);
    CHECK(m.reference_state == SMOOTHAF_MONITOR_REF_PROVISIONAL &&
          !m.possible_blur,
          "the new scene stays provisional until AF provides evidence");
}

static void test_blur_confirmation_is_consecutive(void)
{
    struct smoothaf_monitor m;
    struct smoothaf_monitor_sample s;
    start_qualified_monitor(&m, 1000, 120);
    s = sample(100, 120, 1, 1);
    smoothaf_monitor_accept(&m, &s, 100);
    smoothaf_monitor_accept(&m, &s, 200);
    CHECK(!m.possible_blur && m.blur_bad_count == 1,
          "first blurred sample is not enough");
    s = sample(1300, 120, 1, 1);
    smoothaf_monitor_accept(&m, &s, 300);
    CHECK(!m.possible_blur && m.blur_bad_count == 0,
          "middle-band sample breaks blur consecutiveness");
    s = sample(100, 120, 1, 1);
    smoothaf_monitor_accept(&m, &s, 400);
    CHECK(!m.possible_blur && m.blur_bad_count == 1,
          "low / middle / low does not confirm blur");
    smoothaf_monitor_accept(&m, &s, 500);
    CHECK(m.possible_blur && m.state == SMOOTHAF_MONITOR_POSSIBLE_BLUR,
          "two genuinely consecutive low samples still confirm blur");
}

static void test_single_lighting_oscillation_preserves_reference(void)
{
    struct smoothaf_monitor m;
    struct smoothaf_monitor_sample s;
    int epoch;
    int i;
    start_qualified_monitor(&m, 1000, 120);
    epoch = m.reference_epoch;
    s = sample(1000, 200, 1, 1);
    smoothaf_monitor_accept(&m, &s, 100);
    CHECK(m.reference_state == SMOOTHAF_MONITOR_REF_VALID &&
          m.lighting_count == 1 && !m.possible_blur,
          "one lighting excursion does not invalidate the reference");
    s = sample(1000, 120, 1, 1);
    smoothaf_monitor_accept(&m, &s, 200);
    CHECK(m.reference_state == SMOOTHAF_MONITOR_REF_VALID &&
          m.lighting_count == 0 && m.state == SMOOTHAF_MONITOR_STABLE,
          "returning to the original exposure restores decisions without churn");

    for (i = 0; i < 8; i++)
    {
        s = sample(1000, (i & 1) ? 120 : 200, 1, 1);
        smoothaf_monitor_accept(&m, &s, (uint32_t)(300 + i * 100));
        CHECK(m.reference_state == SMOOTHAF_MONITOR_REF_VALID,
              "periodic flicker never invalidates a qualified reference");
    }
    CHECK(m.reference_epoch == epoch && m.have_reference &&
          !m.possible_blur,
          "flicker does not create new reference epochs or false blur");
}

static void test_low_texture_does_not_touch_reference(void)
{
    struct smoothaf_monitor m;
    struct smoothaf_monitor_sample s;
    start_qualified_monitor(&m, 1000, 120);
    s = sample(20, 120, 1, 0);
    smoothaf_monitor_accept(&m, &s, 100);
    CHECK(m.state == SMOOTHAF_MONITOR_UNCERTAIN && !m.possible_blur &&
          m.reference == 1000 &&
          m.reference_state == SMOOTHAF_MONITOR_REF_VALID,
          "a textureless sample neither changes the reference nor declares blur");
    smoothaf_monitor_accept(&m, &s, 200);
    smoothaf_monitor_accept(&m, &s, 300);
    CHECK(!m.possible_blur && m.reference == 1000 &&
          m.metrics.low_confidence == 3,
          "persistent low texture stays uncertain instead of forcing blur");
    s = sample(1000, 120, 1, 1);
    smoothaf_monitor_accept(&m, &s, 400);
    smoothaf_monitor_accept(&m, &s, 500);
    CHECK(m.state == SMOOTHAF_MONITOR_STABLE &&
          m.reference_state == SMOOTHAF_MONITOR_REF_VALID,
          "confidence returning restores decisions on the same reference");
}

static void test_low_confidence_breaks_blur_consecutiveness(void)
{
    struct smoothaf_monitor m;
    struct smoothaf_monitor_sample s;
    start_qualified_monitor(&m, 1000, 120);
    s = sample(100, 120, 1, 1);
    smoothaf_monitor_accept(&m, &s, 100);
    smoothaf_monitor_accept(&m, &s, 200);
    CHECK(m.blur_bad_count == 1 && !m.possible_blur,
          "confident blurred samples start a run");
    s = sample(100, 120, 1, 0);
    smoothaf_monitor_accept(&m, &s, 300);
    CHECK(m.blur_bad_count == 0 && !m.possible_blur,
          "an unconfident sample breaks the blur run");
    s = sample(100, 120, 1, 1);
    smoothaf_monitor_accept(&m, &s, 400);
    CHECK(m.blur_bad_count == 1 && !m.possible_blur,
          "the next low sample starts a fresh run instead of completing one");
    smoothaf_monitor_accept(&m, &s, 500);
    CHECK(m.possible_blur,
          "two genuinely adjacent confident low samples still confirm blur");
}

static void test_post_move_lighting_is_observable(void)
{
    struct smoothaf_monitor m;
    int reference;
    int reference_mean;
    start_qualified_monitor(&m, 1000, 120);
    reference = m.reference;
    reference_mean = m.reference_mean;
    CHECK(!smoothaf_monitor_lighting_changed(&m, 140),
          "small exposure noise is not a lighting change");
    CHECK(smoothaf_monitor_lighting_changed(&m, 152),
          "a post-move lighting change is detectable without moving the lens");
    CHECK(m.reference == reference && m.reference_mean == reference_mean,
          "observing post-move lighting does not mutate the reference");
}

static void test_initial_acquisition_policy(void)
{
    struct smoothaf_vlog_af af;
    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_arm_continuous(&af, 1, 1000);
    CHECK(smoothaf_vlog_af_should_acquire_continuous(
              &af, SMOOTHAF_MONITOR_REF_PROVISIONAL, 1,
              SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 0),
          "a provisional reference authorizes one bounded acquisition");
    CHECK(!smoothaf_vlog_af_should_acquire_continuous(
              &af, SMOOTHAF_MONITOR_REF_PROVISIONAL, 1,
              SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 0, 0),
          "Enable OFF blocks initial acquisition");
    CHECK(!smoothaf_vlog_af_should_acquire_continuous(
              &af, SMOOTHAF_MONITOR_REF_PROVISIONAL, 1,
              SMOOTHAF_VLOG_AF_ACTIVE, 1, 0),
          "initial acquisition is specific to ACTIVE CONTINUOUS");
    CHECK(!smoothaf_vlog_af_should_acquire_continuous(
              &af, SMOOTHAF_MONITOR_REF_VALID, 1,
              SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 0),
          "a qualified reference does not trigger initial acquisition");
    af.acquisition_epoch = 1;
    af.acquisition_attempts = SMOOTHAF_VLOG_AF_MAX_ACQUISITION_ATTEMPTS;
    CHECK(!smoothaf_vlog_af_should_acquire_continuous(
              &af, SMOOTHAF_MONITOR_REF_PROVISIONAL, 1,
              SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 0),
          "an exhausted provisional epoch cannot repeat acquisition");
    CHECK(smoothaf_vlog_af_should_acquire_continuous(
              &af, SMOOTHAF_MONITOR_REF_PROVISIONAL, 2,
              SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 0),
          "a new scene epoch authorizes a new bounded acquisition");
    af.acquisition_epoch = 1;
    af.acquisition_attempts = 1;
    CHECK(smoothaf_vlog_af_next_episode_block_reason_for(
              &af, SMOOTHAF_MONITOR_STABLE, SMOOTHAF_MONITOR_REF_PROVISIONAL,
              1, SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 0) ==
              SMOOTHAF_VLOG_AF_NEXT_BLOCK_NONE,
          "an intermediate acquisition attempt does not report exhaustion");
    af.acquisition_attempts = SMOOTHAF_VLOG_AF_MAX_ACQUISITION_ATTEMPTS;
    CHECK(smoothaf_vlog_af_next_episode_block_reason_for(
              &af, SMOOTHAF_MONITOR_STABLE, SMOOTHAF_MONITOR_REF_PROVISIONAL,
              1, SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 0) ==
              SMOOTHAF_VLOG_AF_NEXT_BLOCK_ACQUIRE_EXHAUSTED,
          "next-episode diagnostics expose exhausted acquisition attempts");
    af.acquisition_epoch = -1;
    af.safety_paused = 1;
    CHECK(!smoothaf_vlog_af_should_acquire_continuous(
              &af, SMOOTHAF_MONITOR_REF_PROVISIONAL, 1,
              SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 0),
          "SAFETY_PAUSED blocks initial acquisition");
    af.safety_paused = 0;
    af.acquisition_attempts = 0;
    af.cooldown_next_episode = 1;
    af.cooldown_until_ms = 1000;
    CHECK(!smoothaf_vlog_af_should_acquire_continuous(
              &af, SMOOTHAF_MONITOR_REF_PROVISIONAL, 1,
              SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 500) &&
          smoothaf_vlog_af_should_acquire_continuous(
              &af, SMOOTHAF_MONITOR_REF_PROVISIONAL, 1,
              SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 1000),
          "cooldown bounds initial acquisition timing");
    smoothaf_vlog_af_begin_acquisition(&af, 1);
    CHECK(af.acquisition_attempts == 1 && af.session_acquisitions == 1,
          "initial acquisition records a bounded attempt");
    smoothaf_vlog_af_note_acquisition_failure(&af, 1000);
    CHECK(!smoothaf_vlog_af_should_acquire_continuous(
              &af, SMOOTHAF_MONITOR_REF_PROVISIONAL, 1,
              SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 2500),
          "acquisition backoff blocks an immediate retry");
    af.cooldown_next_episode = 0;
    af.wait_for_blur_clear = 0;
    CHECK(smoothaf_vlog_af_should_acquire_continuous(
              &af, SMOOTHAF_MONITOR_REF_PROVISIONAL, 1,
              SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 3000),
          "a failed acquisition can retry after backoff");
    af.acquisition_attempts = SMOOTHAF_VLOG_AF_MAX_ACQUISITION_ATTEMPTS;
    CHECK(smoothaf_vlog_af_acquisition_exhausted(
              &af, SMOOTHAF_MONITOR_REF_PROVISIONAL, 1),
          "acquisition attempts are explicitly exhausted");
    CHECK(smoothaf_vlog_af_next_episode_block_reason_for(
              &af, SMOOTHAF_MONITOR_STABLE, SMOOTHAF_MONITOR_REF_PROVISIONAL,
              1, SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 3000) ==
              SMOOTHAF_VLOG_AF_NEXT_BLOCK_ACQUIRE_EXHAUSTED,
          "telemetry distinguishes acquisition exhaustion");
    af.cooldown_next_episode = 0;
    af.acquisition_attempts = 0;
    CHECK(smoothaf_vlog_af_next_episode_block_reason_for(
              &af, SMOOTHAF_MONITOR_STABLE, SMOOTHAF_MONITOR_REF_RECALIBRATE,
              1, SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 0) ==
              SMOOTHAF_VLOG_AF_NEXT_BLOCK_REFERENCE,
          "a missing reference is reported distinctly");
    CHECK(smoothaf_vlog_af_next_episode_block_reason_for(
              &af, SMOOTHAF_MONITOR_STABLE, SMOOTHAF_MONITOR_REF_VALID,
              1, SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 0) ==
              SMOOTHAF_VLOG_AF_NEXT_BLOCK_MONITOR,
          "a qualified reference still needs confirmed blur");
}

static void test_exhausted_provisional_epoch_rearms_only_after_measurement(void)
{
    struct smoothaf_vlog_af af;
    struct smoothaf_monitor monitor;
    struct smoothaf_monitor_sample sample = {1000, 0, 120, 100, 1, 1,
                                             SMOOTHAF_MONITOR_METRIC_SAD, 0};
    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_arm_continuous(&af, 1, 1000);
    af.acquisition_epoch = 4;
    af.acquisition_attempts = SMOOTHAF_VLOG_AF_MAX_ACQUISITION_ATTEMPTS;
    af.session_acquisitions = 3;
    smoothaf_monitor_init(&monitor, SMOOTHAF_MONITOR_METRIC_SAD, 1);
    smoothaf_monitor_set_reference(&monitor, &sample,
                                   SMOOTHAF_MONITOR_REF_PROVISIONAL, 0, 100);
    monitor.state = SMOOTHAF_MONITOR_STABLE;
    monitor.reference_epoch = 4;

    CHECK(smoothaf_vlog_af_should_recalibrate_provisional(
              &af, monitor.state, monitor.reference_state,
              monitor.reference_epoch, sample.valid, sample.confident),
          "exhausted provisional AUTO waits for a fresh valid stable observation");
    smoothaf_monitor_invalidate_reference(&monitor);
    smoothaf_monitor_accept(&monitor, &sample, 200);
    CHECK(monitor.reference_state == SMOOTHAF_MONITOR_REF_PROVISIONAL &&
          monitor.reference_epoch == 5,
          "fresh observation opens a new provisional reference epoch");
    CHECK(smoothaf_vlog_af_should_acquire_continuous(
              &af, monitor.reference_state, monitor.reference_epoch,
              SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 3000),
          "new reference epoch admits another bounded acquisition");

    af.session_acquisitions = SMOOTHAF_VLOG_AF_MAX_SESSION_ACQUISITIONS;
    CHECK(smoothaf_vlog_af_should_recalibrate_provisional(
              &af, monitor.state, monitor.reference_state,
              monitor.reference_epoch, sample.valid, sample.confident),
          "fresh valid evidence can reopen a capped provisional session");
    smoothaf_vlog_af_rearm_after_valid_observation(&af);
    CHECK(af.session_acquisitions == 0 &&
          smoothaf_vlog_af_should_acquire_continuous(
              &af, monitor.reference_state, monitor.reference_epoch,
              SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 3000),
          "reopened provisional epoch admits a bounded acquisition");
}

static void test_environmental_abort_is_not_af_failure(void)
{
    struct smoothaf_vlog_af af;
    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_arm_continuous(&af, 1, 1000);
    af.armed = 1;
    af.awaiting_result = 1;
    af.state = SMOOTHAF_VLOG_AF_PROBING;
    af.commands = 2;
    smoothaf_vlog_af_abort_environmental(&af, 1000);
    CHECK(!af.armed && af.continuous_armed &&
          af.episode_result == SMOOTHAF_VLOG_AF_RESULT_UNCERTAIN,
          "environmental abort finishes the episode without disarming continuous");
    CHECK(af.consecutive_failures == 0 && !af.safety_paused,
          "a lighting change is not counted as an AF failure");
    CHECK(af.cooldown_next_episode && af.wait_for_blur_clear &&
          af.commands == 2,
          "environmental abort preserves command accounting and safety timing");
}

static void test_reference_qualification_criteria(void)
{
    struct smoothaf_vlog_af af;
    smoothaf_vlog_af_init(&af);
    CHECK(smoothaf_vlog_af_result_qualifies_reference(
              SMOOTHAF_VLOG_AF_RESULT_CONVERGED, 0, SMOOTHAF_AUTO_INVALID,
              2, 1300, 1000, 1300, 1, 1),
          "a converged bounded search with a representative final score qualifies");
    CHECK(smoothaf_vlog_af_result_qualifies_reference(
              SMOOTHAF_VLOG_AF_RESULT_BEST_RECOVERED, 0, SMOOTHAF_AUTO_INVALID,
              2, 1300, 1000, 1300, 1, 1),
          "a photometrically recovered best position qualifies");
    CHECK(!smoothaf_vlog_af_result_qualifies_reference(
              SMOOTHAF_VLOG_AF_RESULT_NO_IMPROVEMENT, 1,
              SMOOTHAF_AUTO_UNCERTAIN, 1, 1000, 1000, 1000, 1, 1),
          "AUTO uncertainty never qualifies a provisional reference");
    CHECK(!smoothaf_vlog_af_result_qualifies_reference(
              SMOOTHAF_VLOG_AF_RESULT_NO_IMPROVEMENT, 1,
              SMOOTHAF_AUTO_FIRST_IMPROVED, 1, 1010, 1000, 1010, 1, 1),
          "small improvement does not qualify a flat response");
    CHECK(smoothaf_vlog_af_result_qualifies_reference(
              SMOOTHAF_VLOG_AF_RESULT_NO_IMPROVEMENT, 1,
              SMOOTHAF_AUTO_FIRST_IMPROVED, 1, 1300, 1000, 1300, 1, 1),
          "NO_IMPROVEMENT with full AUTO, meaningful best, and valid post-move qualifies");
    CHECK(!smoothaf_vlog_af_result_qualifies_reference(
              SMOOTHAF_VLOG_AF_RESULT_NO_IMPROVEMENT, 1,
              SMOOTHAF_AUTO_FIRST_IMPROVED, 1, 1300, 1000, 1000, 1, 1),
          "a final score far below the best does not qualify");
    CHECK(!smoothaf_vlog_af_result_qualifies_reference(
              SMOOTHAF_VLOG_AF_RESULT_NO_IMPROVEMENT, 1,
              SMOOTHAF_AUTO_FIRST_IMPROVED, 1, 1300, 1000, 1300, 0, 1),
          "an invalid post-move result does not qualify");
    CHECK(!smoothaf_vlog_af_result_qualifies_reference(
              SMOOTHAF_VLOG_AF_RESULT_NO_IMPROVEMENT, 1,
              SMOOTHAF_AUTO_FIRST_IMPROVED, 1, 1300, 1000, 1300, 1, 0),
          "environmentally unstable AUTO samples do not qualify");
    CHECK(!smoothaf_vlog_af_result_qualifies_reference(
              SMOOTHAF_VLOG_AF_RESULT_IMPROVED, 1,
              SMOOTHAF_AUTO_FIRST_IMPROVED, 1, 1300, 1000, 1300, 1, 1),
          "partial improvement alone is not treated as focus confirmation");
    CHECK(smoothaf_vlog_af_result_qualifies_reference(
              SMOOTHAF_VLOG_AF_RESULT_CONVERGED, 0, SMOOTHAF_AUTO_INVALID,
              2, 1300, 1000, 1300, 1, 1),
          "a confirmed convergence promotes a valid reference");
    CHECK(!smoothaf_vlog_af_result_qualifies_reference(
              SMOOTHAF_VLOG_AF_RESULT_CONVERGED, 0, SMOOTHAF_AUTO_INVALID,
              2, 1300, 1000, 1000, 1, 1),
          "a converged result with a poor final score does not promote");
    smoothaf_vlog_af_auto_begin_measurement(&af, 100);
    smoothaf_vlog_af_auto_observe_mean(&af, 120);
    smoothaf_vlog_af_auto_observe_mean(&af, 140);
    CHECK(!af.auto_probe_lighting_valid &&
          af.auto_probe_max_mean - af.auto_probe_min_mean >=
          SMOOTHAF_MONITOR_LIGHT_DELTA,
          "gradual AUTO lighting drift invalidates score comparison");
}

static void test_manual_provisional_probe_is_bounded(void)
{
    struct smoothaf_vlog_af af;
    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
    CHECK(smoothaf_vlog_af_should_probe_reference(
              &af, SMOOTHAF_MONITOR_STABLE,
              SMOOTHAF_MONITOR_REF_PROVISIONAL, SMOOTHAF_VLOG_AF_ACTIVE),
          "manual arming authorizes one provisional acquisition");
    CHECK(smoothaf_vlog_af_should_probe_reference(
              &af, SMOOTHAF_MONITOR_POSSIBLE_BLUR,
              SMOOTHAF_MONITOR_REF_VALID, SMOOTHAF_VLOG_AF_ACTIVE),
          "confirmed blur still promotes a manual episode");
    af.state = SMOOTHAF_VLOG_AF_PROBING;
    CHECK(!smoothaf_vlog_af_should_probe_reference(
              &af, SMOOTHAF_MONITOR_STABLE,
              SMOOTHAF_MONITOR_REF_PROVISIONAL, SMOOTHAF_VLOG_AF_ACTIVE),
          "a probing episode is not restarted by the acquisition gate");
    af.state = SMOOTHAF_VLOG_AF_WAITING;
    af.armed = 0;
    CHECK(!smoothaf_vlog_af_should_probe_reference(
              &af, SMOOTHAF_MONITOR_STABLE,
              SMOOTHAF_MONITOR_REF_PROVISIONAL, SMOOTHAF_VLOG_AF_ACTIVE),
          "a disarmed episode cannot acquire");
}

/* Helper to run a complete AUTO probe sequence */
static void run_auto_probe(struct smoothaf_vlog_af *af, int first_move_score,
                           int first_return_score, int opposite_move_score,
                           int opposite_return_score, int mean_base)
{
    int dir, step;
    /* Start probe - get first move direction */
    smoothaf_vlog_af_auto_needs_move(af, SMOOTHAF_VLOG_DIRECTION_AUTO, 1, &dir, &step);
    smoothaf_vlog_af_auto_observe_mean(af, mean_base);
    smoothaf_vlog_af_auto_commit_move(af);
    smoothaf_vlog_af_auto_on_score(af, first_move_score);

    /* First return */
    smoothaf_vlog_af_auto_needs_move(af, SMOOTHAF_VLOG_DIRECTION_AUTO, 1, &dir, &step);
    smoothaf_vlog_af_auto_observe_mean(af, mean_base);
    smoothaf_vlog_af_auto_commit_move(af);
    smoothaf_vlog_af_auto_on_score(af, first_return_score);

    /* Opposite move */
    smoothaf_vlog_af_auto_needs_move(af, SMOOTHAF_VLOG_DIRECTION_AUTO, 1, &dir, &step);
    smoothaf_vlog_af_auto_observe_mean(af, mean_base);
    smoothaf_vlog_af_auto_commit_move(af);
    smoothaf_vlog_af_auto_on_score(af, opposite_move_score);

    /* Opposite return */
    smoothaf_vlog_af_auto_needs_move(af, SMOOTHAF_VLOG_DIRECTION_AUTO, 1, &dir, &step);
    smoothaf_vlog_af_auto_observe_mean(af, mean_base);
    smoothaf_vlog_af_auto_commit_move(af);
    smoothaf_vlog_af_auto_on_score(af, opposite_return_score);
}

/* 1. AUTO UNCERTAIN with flat curve */
static void test_auto_uncertain_flat_curve(void)
{
    struct smoothaf_vlog_af af;
    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
    af.auto_probe_enabled = 1;
    af.state = SMOOTHAF_VLOG_AF_PROBING;

    /* Simulate AUTO probe with flat response (both sides within deadband) */
    run_auto_probe(&af, 1010, 1000, 1010, 1000, 100);

    CHECK(af.auto_probe_done && af.auto_probe_result == SMOOTHAF_AUTO_UNCERTAIN,
          "AUTO returns UNCERTAIN for flat curve");
    CHECK(!smoothaf_vlog_af_result_qualifies_reference(
              SMOOTHAF_VLOG_AF_RESULT_NO_IMPROVEMENT, af.auto_probe_done,
              af.auto_probe_result, 1, 1010, 1000, 1010, 1, 1),
          "AUTO UNCERTAIN never qualifies provisional reference");
}

/* 2. AUTO without significant improvement */
static void test_auto_no_significant_improvement(void)
{
    struct smoothaf_vlog_af af;
    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
    af.auto_probe_enabled = 1;
    af.state = SMOOTHAF_VLOG_AF_PROBING;

    /* Small improvement within deadband */
    run_auto_probe(&af, 1015, 1000, 1010, 1000, 100);

    CHECK(af.auto_probe_done && af.auto_probe_result == SMOOTHAF_AUTO_UNCERTAIN,
          "AUTO returns UNCERTAIN for sub-deadband improvement");
    CHECK(!smoothaf_vlog_af_result_qualifies_reference(
              SMOOTHAF_VLOG_AF_RESULT_NO_IMPROVEMENT, af.auto_probe_done,
              af.auto_probe_result, 1, 1015, 1000, 1015, 1, 1),
          "sub-deadband best does not qualify");
}

/* 3. AUTO finds real improvement */
static void test_auto_finds_real_improvement(void)
{
    struct smoothaf_vlog_af af;
    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
    af.auto_probe_enabled = 1;
    af.state = SMOOTHAF_VLOG_AF_PROBING;

    /* Clear improvement on first side */
    run_auto_probe(&af, 1300, 1000, 1100, 1000, 100);

    CHECK(af.auto_probe_done && af.auto_probe_result == SMOOTHAF_AUTO_FIRST_IMPROVED,
          "AUTO selects first side for clear improvement");
    CHECK(smoothaf_vlog_af_result_qualifies_reference(
              SMOOTHAF_VLOG_AF_RESULT_NO_IMPROVEMENT, af.auto_probe_done,
              af.auto_probe_result, 1, 1300, 1000, 1300, 1, 1),
          "AUTO with real improvement and controller commands qualifies");
}

/* 4. NO_IMPROVEMENT after complete AUTO probe */
static void test_no_improvement_after_complete_auto(void)
{
    struct smoothaf_vlog_af af;
    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
    af.auto_probe_enabled = 1;
    af.state = SMOOTHAF_VLOG_AF_PROBING;

    /* AUTO completes, controller runs but finds no further improvement */
    run_auto_probe(&af, 1300, 1000, 1100, 1000, 100);

    /* Controller makes one move but final score == best (NO_IMPROVEMENT) */
    CHECK(smoothaf_vlog_af_result_qualifies_reference(
              SMOOTHAF_VLOG_AF_RESULT_NO_IMPROVEMENT, af.auto_probe_done,
              af.auto_probe_result, 1, 1300, 1000, 1300, 1, 1),
          "NO_IMPROVEMENT with full AUTO, meaningful best, valid post-move qualifies");

    /* But without controller commands, it should not qualify */
    CHECK(!smoothaf_vlog_af_result_qualifies_reference(
              SMOOTHAF_VLOG_AF_RESULT_NO_IMPROVEMENT, af.auto_probe_done,
              af.auto_probe_result, 0, 1300, 1000, 1300, 1, 1),
          "NO_IMPROVEMENT without algorithm commands does not qualify");
}

/* 5. High best score but low final score */
static void test_high_best_low_final_score(void)
{
    struct smoothaf_vlog_af af;
    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
    af.auto_probe_enabled = 1;
    af.state = SMOOTHAF_VLOG_AF_PROBING;

    run_auto_probe(&af, 1300, 1000, 1100, 1000, 100);

    /* Best is 1300 but final score is 1000 (far below best) */
    CHECK(!smoothaf_vlog_af_result_qualifies_reference(
              SMOOTHAF_VLOG_AF_RESULT_NO_IMPROVEMENT, af.auto_probe_done,
              af.auto_probe_result, 1, 1300, 1000, 1000, 1, 1),
          "final score far below best does not qualify");
    CHECK(!smoothaf_vlog_af_result_qualifies_reference(
              SMOOTHAF_VLOG_AF_RESULT_CONVERGED, 0, SMOOTHAF_AUTO_INVALID,
              2, 1300, 1000, 1000, 1, 1),
          "CONVERGED with poor final score does not promote");
}

/* 6. BEST_RECOVERED with photometrically bad return */
static void test_best_recovered_bad_return(void)
{
    struct smoothaf_recovery recovery;
    smoothaf_recovery_init(&recovery);
    smoothaf_recovery_begin(&recovery, 100, 1);

    /* COARSE: move to +3, but best stays at initial position (score 500) */
    smoothaf_recovery_next(&recovery, NULL, NULL);
    smoothaf_recovery_commit_move(&recovery);
    smoothaf_recovery_on_score(&recovery, 50);  /* low score at +3, best remains at 0 */

    /* BRACKET 1: move to 0 (initial position has best score) */
    smoothaf_recovery_next(&recovery, NULL, NULL);
    smoothaf_recovery_commit_move(&recovery);
    smoothaf_recovery_on_score(&recovery, 500);  /* best = 500 at position 0 */

    /* BRACKET 2: move to -3 */
    smoothaf_recovery_next(&recovery, NULL, NULL);
    smoothaf_recovery_commit_move(&recovery);
    smoothaf_recovery_on_score(&recovery, 400);

    /* FINE: extend the opposite bracket by two units. */
    smoothaf_recovery_next(&recovery, NULL, NULL);
    smoothaf_recovery_commit_move(&recovery);
    smoothaf_recovery_on_score(&recovery, 400);

    /* Return from -5 via -2. One physical command cannot span five. */
    CHECK(smoothaf_recovery_next(&recovery, NULL, NULL) && recovery.next_step == 3,
          "return begins with a coarse step");
    smoothaf_recovery_commit_move(&recovery);
    smoothaf_recovery_on_score(&recovery, 400);

    /* RETURN: move to best_position (0) */
    smoothaf_recovery_next(&recovery, NULL, NULL);
    smoothaf_recovery_commit_move(&recovery);
    smoothaf_recovery_on_score(&recovery, 400);  /* last_score = 400 at best_position */

    /* RETURN: complete evaluation */
    smoothaf_recovery_next(&recovery, NULL, NULL);  /* returns 0, completes */

    CHECK(recovery.phase == SMOOTHAF_RECOVERY_COMPLETE,
          "recovery completes");
    CHECK(recovery.result == SMOOTHAF_RECOVERY_BEST_NOT_RECOVERED,
          "photometrically bad return yields BEST_NOT_RECOVERED");
}

/* 7. BEST_RECOVERED with confirmed return */
static void test_best_recovered_confirmed_return(void)
{
    struct smoothaf_recovery recovery;
    smoothaf_recovery_init(&recovery);
    smoothaf_recovery_begin(&recovery, 100, 1);

    smoothaf_recovery_next(&recovery, NULL, NULL);
    smoothaf_recovery_commit_move(&recovery);
    smoothaf_recovery_on_score(&recovery, 50);

    smoothaf_recovery_next(&recovery, NULL, NULL);
    smoothaf_recovery_commit_move(&recovery);
    smoothaf_recovery_on_score(&recovery, 500);

    smoothaf_recovery_next(&recovery, NULL, NULL);
    smoothaf_recovery_commit_move(&recovery);
    smoothaf_recovery_on_score(&recovery, 400);

    /* FINE: extend the opposite bracket by two units. */
    smoothaf_recovery_next(&recovery, NULL, NULL);
    smoothaf_recovery_commit_move(&recovery);
    smoothaf_recovery_on_score(&recovery, 400);

    /* Return from -5 via -2. One physical command cannot span five. */
    CHECK(smoothaf_recovery_next(&recovery, NULL, NULL) && recovery.next_step == 3,
          "return begins with a coarse step");
    smoothaf_recovery_commit_move(&recovery);
    smoothaf_recovery_on_score(&recovery, 400);

    /* RETURN: move to best_position with good return score */
    smoothaf_recovery_next(&recovery, NULL, NULL);
    smoothaf_recovery_commit_move(&recovery);
    smoothaf_recovery_on_score(&recovery, 490);  /* last_score = 490 at best_position */

    smoothaf_recovery_next(&recovery, NULL, NULL);  /* completes */

    CHECK(recovery.phase == SMOOTHAF_RECOVERY_COMPLETE,
          "recovery completes");
    CHECK(recovery.result == SMOOTHAF_RECOVERY_BEST_RECOVERED,
          "photometrically confirmed return yields BEST_RECOVERED");
}

/* 8. Initial acquisition failure */
static void test_initial_acquisition_failure(void)
{
    struct smoothaf_vlog_af af;
    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 100);
    af.armed = 0;  /* continuous mode starts disarmed */
    af.continuous_armed = 1;

    uint32_t now = 1000;
    CHECK(smoothaf_vlog_af_should_acquire_continuous(&af,
              SMOOTHAF_MONITOR_REF_PROVISIONAL, 1, SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, now),
          "initial acquisition allowed for provisional reference");

    smoothaf_vlog_af_begin_acquisition(&af, 1);
    CHECK(af.acquisition_attempts == 1 && af.session_acquisitions == 1 &&
          af.acquisition_attempt_active,
          "acquisition counters incremented");

    /* Simulate failure */
    smoothaf_vlog_af_note_acquisition_failure(&af, now + 100);
    CHECK(!af.acquisition_attempt_active && af.cooldown_next_episode,
          "failure clears active attempt and sets cooldown");
}

/* 9. Retry after cooldown */
static void test_retry_after_cooldown(void)
{
    struct smoothaf_vlog_af af;
    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 100);
    af.armed = 0;
    af.continuous_armed = 1;

    uint32_t now = 1000;
    smoothaf_vlog_af_begin_acquisition(&af, 1);
    smoothaf_vlog_af_note_acquisition_failure(&af, now + 100);

    /* Before cooldown expires - should not allow */
    CHECK(!smoothaf_vlog_af_should_acquire_continuous(&af,
              SMOOTHAF_MONITOR_REF_PROVISIONAL, 1, SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, now + 500),
          "acquisition blocked during cooldown");

    /* After cooldown expires - should allow */
    CHECK(smoothaf_vlog_af_should_acquire_continuous(&af,
              SMOOTHAF_MONITOR_REF_PROVISIONAL, 1, SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, now + 3000),
          "acquisition allowed after cooldown");

    CHECK(af.acquisition_attempts == 1, "attempt counter persists across cooldown");
}

/* 10. Attempts exhausted */
static void test_acquisition_attempts_exhausted(void)
{
    struct smoothaf_vlog_af af;
    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 100);
    af.armed = 0;
    af.continuous_armed = 1;

    uint32_t now = 1000;
    int reference_epoch = 1;

    /* Exhaust all attempts for this epoch */
    for (int i = 0; i < SMOOTHAF_VLOG_AF_MAX_ACQUISITION_ATTEMPTS; i++) {
        CHECK(smoothaf_vlog_af_should_acquire_continuous(&af,
                  SMOOTHAF_MONITOR_REF_PROVISIONAL, reference_epoch,
                  SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, now),
              "acquisition allowed until max attempts");
        smoothaf_vlog_af_begin_acquisition(&af, reference_epoch);
        smoothaf_vlog_af_note_acquisition_failure(&af, now + 100);
        now += 3000;  /* wait for cooldown */
    }

    /* Next attempt should be blocked */
    CHECK(!smoothaf_vlog_af_should_acquire_continuous(&af,
              SMOOTHAF_MONITOR_REF_PROVISIONAL, reference_epoch,
              SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, now + 3000),
          "acquisition blocked after max attempts per epoch");

    CHECK(smoothaf_vlog_af_acquisition_exhausted(&af,
              SMOOTHAF_MONITOR_REF_PROVISIONAL, reference_epoch),
          "acquisition_exhausted reports true");

    CHECK(smoothaf_vlog_af_next_episode_block_reason_for(&af,
              SMOOTHAF_MONITOR_POSSIBLE_BLUR, SMOOTHAF_MONITOR_REF_PROVISIONAL,
              reference_epoch, SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, now + 3000)
              == SMOOTHAF_VLOG_AF_NEXT_BLOCK_ACQUIRE_EXHAUSTED,
          "block reason is ACQUIRE_EXHAUSTED");
}

/* 11. STOP/PANIC during retry */
static void test_stop_panic_during_retry(void)
{
    struct smoothaf_vlog_af af;
    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 100);
    af.continuous_armed = 1;
    af.safety_paused = 1;  /* STOP/PANIC */

    uint32_t now = 1000;
    CHECK(!smoothaf_vlog_af_should_acquire_continuous(&af,
              SMOOTHAF_MONITOR_REF_PROVISIONAL, 1,
              SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, now),
          "acquisition blocked by safety pause");

    CHECK(smoothaf_vlog_af_next_episode_block_reason_for(&af,
              SMOOTHAF_MONITOR_POSSIBLE_BLUR, SMOOTHAF_MONITOR_REF_PROVISIONAL,
              1, SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, now)
              == SMOOTHAF_VLOG_AF_NEXT_BLOCK_SAFETY_PAUSED,
          "block reason is SAFETY_PAUSED");
}

/* 12. Lighting change during AUTO probe */
static void test_lighting_change_during_auto(void)
{
    struct smoothaf_vlog_af af;
    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
    af.auto_probe_enabled = 1;
    af.state = SMOOTHAF_VLOG_AF_PROBING;

    /* First measurements with stable lighting */
    int dir, step;
    smoothaf_vlog_af_auto_needs_move(&af, SMOOTHAF_VLOG_DIRECTION_AUTO, 1, &dir, &step);
    smoothaf_vlog_af_auto_observe_mean(&af, 100);
    smoothaf_vlog_af_auto_commit_move(&af);
    smoothaf_vlog_af_auto_on_score(&af, 1300);

    smoothaf_vlog_af_auto_needs_move(&af, SMOOTHAF_VLOG_DIRECTION_AUTO, 1, &dir, &step);
    smoothaf_vlog_af_auto_observe_mean(&af, 100);
    smoothaf_vlog_af_auto_commit_move(&af);
    smoothaf_vlog_af_auto_on_score(&af, 1000);

    /* Sudden lighting change on opposite move */
    smoothaf_vlog_af_auto_needs_move(&af, SMOOTHAF_VLOG_DIRECTION_AUTO, 1, &dir, &step);
    smoothaf_vlog_af_auto_observe_mean(&af, 200);  /* lighting shift > LIGHT_DELTA */
    smoothaf_vlog_af_auto_commit_move(&af);
    smoothaf_vlog_af_auto_on_score(&af, 1400);

    smoothaf_vlog_af_auto_needs_move(&af, SMOOTHAF_VLOG_DIRECTION_AUTO, 1, &dir, &step);
    smoothaf_vlog_af_auto_observe_mean(&af, 200);
    smoothaf_vlog_af_auto_commit_move(&af);
    smoothaf_vlog_af_auto_on_score(&af, 1000);

    CHECK(!af.auto_probe_lighting_valid,
          "lighting change invalidates AUTO probe");
    CHECK(!smoothaf_vlog_af_result_qualifies_reference(
              SMOOTHAF_VLOG_AF_RESULT_NO_IMPROVEMENT, af.auto_probe_done,
              af.auto_probe_result, 1, 1300, 1000, 1300, 1, af.auto_probe_lighting_valid),
          "lighting-invalid AUTO probe does not qualify reference");
}

/* 13. Gradual lighting drift */
static void test_gradual_lighting_drift(void)
{
    struct smoothaf_vlog_af af;
    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
    af.auto_probe_enabled = 1;
    af.state = SMOOTHAF_VLOG_AF_PROBING;

    int dir, step;
    smoothaf_vlog_af_auto_needs_move(&af, SMOOTHAF_VLOG_DIRECTION_AUTO, 1, &dir, &step);
    smoothaf_vlog_af_auto_observe_mean(&af, 100);
    smoothaf_vlog_af_auto_commit_move(&af);
    smoothaf_vlog_af_auto_on_score(&af, 1300);

    smoothaf_vlog_af_auto_needs_move(&af, SMOOTHAF_VLOG_DIRECTION_AUTO, 1, &dir, &step);
    smoothaf_vlog_af_auto_observe_mean(&af, 100);
    smoothaf_vlog_af_auto_commit_move(&af);
    smoothaf_vlog_af_auto_on_score(&af, 1000);

    /* Gradual drift across multiple samples - exceeds LIGHT_DELTA (32) */
    smoothaf_vlog_af_auto_needs_move(&af, SMOOTHAF_VLOG_DIRECTION_AUTO, 1, &dir, &step);
    smoothaf_vlog_af_auto_observe_mean(&af, 115);
    smoothaf_vlog_af_auto_commit_move(&af);
    smoothaf_vlog_af_auto_on_score(&af, 1400);

    smoothaf_vlog_af_auto_needs_move(&af, SMOOTHAF_VLOG_DIRECTION_AUTO, 1, &dir, &step);
    smoothaf_vlog_af_auto_observe_mean(&af, 135);
    smoothaf_vlog_af_auto_commit_move(&af);
    smoothaf_vlog_af_auto_on_score(&af, 1000);

    CHECK(!af.auto_probe_lighting_valid,
          "gradual lighting drift exceeding LIGHT_DELTA invalidates probe");
    CHECK(af.auto_probe_max_mean - af.auto_probe_min_mean >= SMOOTHAF_MONITOR_LIGHT_DELTA,
          "min/max mean tracks drift magnitude");
}

/* 14. PROVISIONAL reference not qualified */
static void test_provisional_not_qualified(void)
{
    struct smoothaf_vlog_af af;
    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
    af.auto_probe_enabled = 1;
    af.state = SMOOTHAF_VLOG_AF_PROBING;

    /* AUTO completes but controller doesn't run (no algorithm commands) */
    smoothaf_vlog_af_auto_begin_measurement(&af, 100);
    smoothaf_vlog_af_auto_observe_mean(&af, 100);
    smoothaf_vlog_af_auto_on_score(&af, 1300);
    smoothaf_vlog_af_auto_on_score(&af, 1000);
    smoothaf_vlog_af_auto_on_score(&af, 1100);
    smoothaf_vlog_af_auto_on_score(&af, 1000);

    /* NO_IMPROVEMENT without algorithm commands should not qualify */
    CHECK(!smoothaf_vlog_af_result_qualifies_reference(
              SMOOTHAF_VLOG_AF_RESULT_NO_IMPROVEMENT, af.auto_probe_done,
              af.auto_probe_result, 0, 1300, 1000, 1300, 1, 1),
          "PROVISIONAL not qualified without controller confirmation");
}

/* 15. VALID reference after confirmed convergence */
static void test_valid_after_confirmed_convergence(void)
{
    struct smoothaf_vlog_af af;
    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
    af.auto_probe_enabled = 1;
    af.state = SMOOTHAF_VLOG_AF_PROBING;

    smoothaf_vlog_af_auto_begin_measurement(&af, 100);
    smoothaf_vlog_af_auto_observe_mean(&af, 100);
    smoothaf_vlog_af_auto_on_score(&af, 1300);
    smoothaf_vlog_af_auto_on_score(&af, 1000);
    smoothaf_vlog_af_auto_on_score(&af, 1100);
    smoothaf_vlog_af_auto_on_score(&af, 1000);

    /* CONVERGED with meaningful best and valid final score */
    CHECK(smoothaf_vlog_af_result_qualifies_reference(
              SMOOTHAF_VLOG_AF_RESULT_CONVERGED, af.auto_probe_done,
              af.auto_probe_result, 2, 1300, 1000, 1280, 1, 1),
          "CONVERGED with meaningful best and representative final score qualifies");
}

/* 16. ACTIVE CONTINUOUS with consecutive episodes */
static void test_active_continuous_consecutive_episodes(void)
{
    struct smoothaf_vlog_af af;
    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 1000);
    af.armed = 0;  /* continuous mode starts disarmed */
    af.continuous_armed = 1;

    uint32_t now = 1000;
    int episode = 0;

    /* Simulate multiple consecutive episodes */
    for (episode = 0; episode < 3; episode++) {
        int ref_epoch = episode + 1;
        af.acquisition_epoch = -1;  /* reset for new episode */

        CHECK(smoothaf_vlog_af_should_acquire_continuous(&af,
                  SMOOTHAF_MONITOR_REF_PROVISIONAL, ref_epoch,
                  SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, now),
              "episode acquisition allowed");

        smoothaf_vlog_af_begin_acquisition(&af, ref_epoch);
        smoothaf_vlog_af_note_acquisition_failure(&af, now + 100);
        now += 3000;  /* cooldown */

        CHECK(af.session_acquisitions == episode + 1,
              "session_acquisitions increments per episode");
    }

    CHECK(af.session_acquisitions == 3,
          "three episodes recorded in session_acquisitions");
}

/* 17. Four controller regression */
static void test_four_controller_regression(void)
{
    struct smoothaf_vlog_af af;
    int algorithms[] = {
        SMOOTHAF_ALGORITHM_LEGACY_HC,
        SMOOTHAF_ALGORITHM_ADAPTIVE_HC,
        SMOOTHAF_ALGORITHM_CURRENT_VLOG,
        SMOOTHAF_ALGORITHM_NORMAL_AF
    };

    for (int i = 0; i < 4; i++) {
        smoothaf_vlog_af_init(&af);
        smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
        af.algorithm = algorithms[i];

        /* Each algorithm should initialize without error */
        CHECK(af.algorithm == smoothaf_algorithm_normalize(algorithms[i]),
              "algorithm normalizes correctly");

        /* Focus Test support check */
        if (algorithms[i] == SMOOTHAF_ALGORITHM_LEGACY_HC) {
            CHECK(smoothaf_algorithm_focus_test_supported(algorithms[i]),
                  "Legacy HC supports Focus Test");
        } else if (algorithms[i] == SMOOTHAF_ALGORITHM_CURRENT_VLOG) {
            CHECK(!smoothaf_algorithm_focus_test_supported(algorithms[i]),
                  "Current Vlog does not support Focus Test");
        }
    }
}

/* 18. Focus Test unchanged (Legacy HC + AUTO) */
static void test_focus_test_legacy_hc_auto(void)
{
    CHECK(smoothaf_algorithm_focus_test_supported(SMOOTHAF_ALGORITHM_LEGACY_HC),
          "Focus Test retains Legacy HC");
    CHECK(smoothaf_algorithm_normalize(SMOOTHAF_ALGORITHM_LEGACY_HC) == SMOOTHAF_ALGORITHM_LEGACY_HC,
          "Legacy HC normalizes to itself");
    CHECK(smoothaf_vlog_direction_normalize(SMOOTHAF_VLOG_DIRECTION_AUTO) == SMOOTHAF_VLOG_DIRECTION_AUTO,
          "Focus Test AUTO direction preserved");
}

/* 19. Far Focus Recovery preserved */
static void test_far_focus_recovery_preserved(void)
{
    struct smoothaf_recovery recovery;
    smoothaf_recovery_init(&recovery);

    CHECK(!smoothaf_recovery_should_start(0, 100),
          "recovery disabled by default");
    CHECK(smoothaf_recovery_should_start(1, 50),
          "recovery enabled for low score with explicit opt-in");

    smoothaf_recovery_begin(&recovery, 50, 1);
    CHECK(recovery.phase == SMOOTHAF_RECOVERY_COARSE,
          "recovery begins in COARSE phase");
    CHECK(recovery.initial_score == 50 && recovery.best_score == 50,
          "initial and best scores recorded");

    {
        struct smoothaf_vlog_af af;
        smoothaf_vlog_af_init(&af);
        smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 50);
        smoothaf_vlog_af_reserve_recovery(&af, 1);
        CHECK(af.recovery_reserved_commands == 1,
              "recovery reserves its bounded command allowance");
        smoothaf_vlog_af_stop(&af);
        CHECK(af.recovery.phase == SMOOTHAF_RECOVERY_IDLE &&
              af.recovery_reserved_commands == 0,
              "stopping recovery clears phase and reserved allowance");
    }
}

/* 20. No concurrent commands */
static void test_no_concurrent_commands(void)
{
    struct smoothaf_vlog_af af;
    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
    af.state = SMOOTHAF_VLOG_AF_PROBING;
    af.awaiting_result = 1;

    CHECK(smoothaf_vlog_af_command_block_reason(&af, 1, 1000) == SMOOTHAF_VLOG_AF_BLOCK_WAITING_RESULT,
          "concurrent command blocked while awaiting result");

    af.awaiting_result = 0;
    CHECK(smoothaf_vlog_af_command_block_reason(&af, 1, 1000) != SMOOTHAF_VLOG_AF_BLOCK_WAITING_RESULT,
          "command allowed after result received");
}

static void test_controller_lock_is_convergence(void)
{
    struct smoothaf_vlog_af af;
    smoothaf_vlog_af_init(&af);

    CHECK(smoothaf_vlog_af_controller_result(SMOOTHAF_HC_LOCKED, 1, 1) ==
              SMOOTHAF_VLOG_AF_RESULT_CONVERGED,
          "Legacy HC LOCKED with a valid confirmation is CONVERGED");
    CHECK(smoothaf_vlog_af_controller_result(SMOOTHAF_ADAPTIVE_LOCKED, 1, 1) ==
              SMOOTHAF_VLOG_AF_RESULT_CONVERGED,
          "Adaptive HC LOCKED with a valid confirmation is CONVERGED");
    CHECK(smoothaf_vlog_af_controller_result(SMOOTHAF_NORMAL_LOCKED, 1, 1) ==
              SMOOTHAF_VLOG_AF_RESULT_CONVERGED,
          "Normal AF LOCKED with a valid confirmation is CONVERGED");
    CHECK(smoothaf_vlog_af_controller_result(SMOOTHAF_HC_LOCKED, 1, 0) ==
              SMOOTHAF_VLOG_AF_RESULT_UNCERTAIN,
          "LOCKED without confidence cannot qualify as convergence");

    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 1000);
    af.armed = 0;
    af.continuous_armed = 1;
    af.consecutive_failures = 1;
    af.neutral_limit_streak = 2;
    af.safety_paused = 1;
    smoothaf_vlog_af_note_confirmed_success(&af);
    CHECK(af.consecutive_failures == 0 && af.neutral_limit_streak == 0 &&
          af.safety_paused,
          "confirmed convergence resets counters but preserves SAFETY_PAUSED");
}

static void test_command_budgets_and_deadline(void)
{
    struct smoothaf_vlog_af af;
    int limits[] = { 1, 4, 8, 12, 16 };
    size_t i;

    for (i = 0; i < sizeof(limits) / sizeof(limits[0]); i++)
    {
        smoothaf_vlog_af_init(&af);
        smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
        smoothaf_vlog_af_set_auto_probe(&af, 1);
        smoothaf_vlog_af_set_episode_limit(&af, limits[i]);
        CHECK(smoothaf_vlog_af_algorithm_command_limit(&af) == (uint32_t)limits[i],
              "configured algorithm command budget is preserved across the 1..16 range");
        CHECK(smoothaf_vlog_af_episode_command_limit(&af) ==
                  (uint32_t)(limits[i] + SMOOTHAF_AUTO_MAX_COMMANDS),
              "AUTO allowance is added to the physical episode budget");
        smoothaf_vlog_af_reserve_recovery(&af, 1);
        CHECK(smoothaf_vlog_af_episode_command_limit(&af) ==
                  (uint32_t)(limits[i] + SMOOTHAF_AUTO_MAX_COMMANDS +
                             SMOOTHAF_RECOVERY_MAX_COMMANDS),
              "reserved recovery allowance is counted in the physical budget");
    }

    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
    af.state = SMOOTHAF_VLOG_AF_PROBING;
    smoothaf_vlog_af_record_command(&af, 100);
    CHECK(af.deadline_ms == 100 + SMOOTHAF_VLOG_AF_TIMEOUT_MS,
          "episode deadline is fixed at the first command");
    smoothaf_vlog_af_record_command(&af, 500);
    CHECK(af.deadline_ms == 100 + SMOOTHAF_VLOG_AF_TIMEOUT_MS,
          "later commands cannot extend the episode deadline");
}

static void test_operation_mode_policy(void)
{
    CHECK(SMOOTHAF_OPERATION_AUTO == 0 && SMOOTHAF_OPERATION_EPISODE == 1,
          "operation mode values are stable persisted policy values");
    CHECK(smoothaf_operation_mode_normalize(SMOOTHAF_OPERATION_AUTO) ==
              SMOOTHAF_OPERATION_AUTO &&
          smoothaf_operation_mode_normalize(SMOOTHAF_OPERATION_EPISODE) ==
              SMOOTHAF_OPERATION_EPISODE,
          "operation mode normalization preserves AUTO and EPISODE");
    CHECK(smoothaf_operation_mode_normalize(-1) == SMOOTHAF_OPERATION_AUTO &&
          smoothaf_operation_mode_normalize(99) == SMOOTHAF_OPERATION_AUTO,
          "unknown operation modes safely default to AUTO");
    CHECK(smoothaf_operation_allows_automatic_episode(SMOOTHAF_OPERATION_AUTO) &&
          !smoothaf_operation_allows_automatic_episode(SMOOTHAF_OPERATION_EPISODE),
          "only AUTO permits automatic episode creation");
}

static void test_automatic_rearm_terminal_policy(void)
{
    const int retryable[] = {
        SMOOTHAF_VLOG_AF_RESULT_NO_IMPROVEMENT,
        SMOOTHAF_VLOG_AF_RESULT_SEARCH_LIMIT,
        SMOOTHAF_VLOG_AF_RESULT_WORSE,
        SMOOTHAF_VLOG_AF_RESULT_UNCERTAIN,
        SMOOTHAF_VLOG_AF_RESULT_TIMEOUT,
        SMOOTHAF_VLOG_AF_RESULT_CONVERGED
    };
    const int fatal[] = {
        SMOOTHAF_VLOG_AF_RESULT_FAILED,
        SMOOTHAF_VLOG_AF_RESULT_BLOCKED,
        SMOOTHAF_VLOG_AF_RESULT_CANCELLED
    };
    struct smoothaf_vlog_af af;
    size_t i;

    for (i = 0; i < sizeof(retryable) / sizeof(retryable[0]); i++)
    {
        smoothaf_vlog_af_init(&af);
        smoothaf_vlog_af_arm_continuous(&af, 1, 1000);
        smoothaf_vlog_af_start_automatic_episode(
            &af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
        smoothaf_vlog_af_pause_automatic(&af, retryable[i], 100);
        CHECK(af.automatic_rearm_armed && af.continuous_armed,
              "bounded terminal result preserves automatic consent");
    }
    for (i = 0; i < sizeof(fatal) / sizeof(fatal[0]); i++)
    {
        smoothaf_vlog_af_init(&af);
        smoothaf_vlog_af_arm_continuous(&af, 1, 1000);
        smoothaf_vlog_af_start_automatic_episode(
            &af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
        smoothaf_vlog_af_pause_automatic(&af, fatal[i], 100);
        CHECK(!af.automatic_rearm_armed && !af.continuous_armed,
              "fatal terminal result revokes automatic consent");
    }

    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_arm_continuous(&af, 1, 1000);
    smoothaf_vlog_af_start_automatic_episode(
        &af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
    smoothaf_vlog_af_pause_automatic_with_block(
        &af, SMOOTHAF_VLOG_AF_RESULT_BLOCKED,
        SMOOTHAF_VLOG_AF_BLOCK_SAFETY_GATE, 100);
    CHECK(!af.automatic_rearm_armed && !af.continuous_armed,
          "technical safety BLOCKED result revokes automatic consent");

    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_arm_continuous(&af, 1, 1000);
    smoothaf_vlog_af_start_automatic_episode(
        &af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
    smoothaf_vlog_af_pause_automatic_with_block(
        &af, SMOOTHAF_VLOG_AF_RESULT_BLOCKED,
        SMOOTHAF_VLOG_AF_BLOCK_EPISODE_LIMIT, 100);
    CHECK(af.automatic_rearm_armed && af.continuous_armed,
          "episodic limit BLOCKED result preserves automatic consent");
}

static void test_active_continuous_ten_minute_endurance(void)
{
    const int terminal_results[] = {
        SMOOTHAF_VLOG_AF_RESULT_IMPROVED,
        SMOOTHAF_VLOG_AF_RESULT_WORSE,
        SMOOTHAF_VLOG_AF_RESULT_UNCERTAIN,
        SMOOTHAF_VLOG_AF_RESULT_TIMEOUT,
        SMOOTHAF_VLOG_AF_RESULT_SEARCH_LIMIT,
        SMOOTHAF_VLOG_AF_RESULT_CONVERGED
    };
    struct smoothaf_vlog_af af;
    size_t i;

    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_set_algorithm(&af, SMOOTHAF_ALGORITHM_LEGACY_HC);
    smoothaf_vlog_af_set_episode_limit(&af, 1);
    smoothaf_vlog_af_arm_continuous(&af, 1, 1000);

    /* 120 measured episodes represent ten minutes at a five-second cadence.
     * Every iteration admits one command only after the simulated post-move
     * measurement boundary; no movement-only retry loop is permitted. */
    for (i = 0; i < 120; i++)
    {
        uint32_t now = 1000u + (uint32_t)i * 5000u;
        int result = terminal_results[i % (sizeof(terminal_results) /
                                           sizeof(terminal_results[0]))];
        smoothaf_vlog_af_update_continuous_latch(&af,
                                                  SMOOTHAF_MONITOR_STABLE,
                                                  now);
        CHECK(smoothaf_vlog_af_should_resume_continuous(
                  &af, SMOOTHAF_MONITOR_POSSIBLE_BLUR,
                  SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, now),
              "continuous AUTO admits the next measured episode during ten minutes");
        smoothaf_vlog_af_start_continuous_episode(&af, 1, 1000);
        af.state = SMOOTHAF_VLOG_AF_PROBING;
        CHECK(smoothaf_vlog_af_can_command(&af, 1, now),
              "each endurance episode retains its one-command budget");
        smoothaf_vlog_af_record_command(&af, now);
        af.awaiting_result = 0;
        af.state = SMOOTHAF_VLOG_AF_PROBING;
        af.post_move_score = 1000 + (int)i;
        af.last_result_ms = now + 100;
        af.episode_result = result;
        smoothaf_vlog_af_complete_continuous_episode(&af, now + 100);
        CHECK(!af.armed && af.continuous_armed &&
              af.automatic_rearm_armed && af.commands == 1,
              "terminal publication preserves consent and bounds movement per episode");
    }

    af.safety_paused = 1;
    CHECK(!smoothaf_vlog_af_should_resume_continuous(
              &af, SMOOTHAF_MONITOR_POSSIBLE_BLUR,
              SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 700000),
          "SAFETY_PAUSED blocks continuation after endurance");
    CHECK(smoothaf_vlog_af_next_episode_block_reason_for(
              &af, SMOOTHAF_MONITOR_POSSIBLE_BLUR,
              SMOOTHAF_MONITOR_REF_VALID, 0,
              SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 700000) ==
              SMOOTHAF_VLOG_AF_NEXT_BLOCK_SAFETY_PAUSED,
          "endurance diagnostics retain SAFETY_PAUSED provenance");
    af.safety_paused = 0;
    CHECK(!smoothaf_vlog_af_should_resume_continuous(
              &af, SMOOTHAF_MONITOR_POSSIBLE_BLUR,
              SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 0, 700000),
          "Enable OFF blocks continuation after endurance");
    smoothaf_vlog_af_set_algorithm(&af, SMOOTHAF_ALGORITHM_CURRENT_VLOG);
    CHECK(af.algorithm == SMOOTHAF_ALGORITHM_CURRENT_VLOG,
          "controller selection remains replaceable at an episode boundary");
    smoothaf_vlog_af_stop(&af);
    CHECK(!smoothaf_vlog_af_should_resume_continuous(
              &af, SMOOTHAF_MONITOR_POSSIBLE_BLUR,
              SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 700000),
          "STOP revokes continuation after endurance");
}

static void test_failure_policy_does_not_reset_on_valid_sample(void)
{
    struct smoothaf_vlog_af af;
    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_arm_continuous(&af, 1, 1000);
    smoothaf_vlog_af_start_continuous_episode(&af, 1, 1000);
    af.state = SMOOTHAF_VLOG_AF_PROBING;
    af.consecutive_failures = 1;
    af.awaiting_result = 1;
    smoothaf_vlog_af_record_result(&af, 1100, 50);
    CHECK(af.consecutive_failures == 1,
          "a valid measurement does not erase an existing failure streak");
    smoothaf_vlog_af_pause_continuous(&af, SMOOTHAF_VLOG_AF_RESULT_UNCERTAIN, 100);
    CHECK(af.consecutive_failures == 2 && af.safety_paused,
          "absence of progress increments the failure streak");
    smoothaf_vlog_af_start_continuous_episode(&af, 1, 1000);
    af.state = SMOOTHAF_VLOG_AF_PROBING;
    smoothaf_vlog_af_pause_continuous(&af, SMOOTHAF_VLOG_AF_RESULT_UNCERTAIN, 200);
    CHECK(af.consecutive_failures == 3 && af.safety_paused,
          "repeated real failure preserves SAFETY_PAUSED");
}

static void test_adaptive_no_progress_terminal_at_limit(void)
{
    struct smoothaf_vlog_af af;
    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_set_algorithm(&af, SMOOTHAF_ALGORITHM_CURRENT_VLOG);
    smoothaf_vlog_af_arm_continuous(&af, 1, 1000);
    smoothaf_vlog_af_set_episode_limit(&af, 1);
    smoothaf_vlog_af_start_automatic_episode(
        &af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
    af.adaptive_enabled = 1;
    af.adaptive_budget_snapshot = 1;
    af.initial_score = 1000;
    af.best = 1100;
    af.previous_score = 1100;
    af.state = SMOOTHAF_VLOG_AF_PROBING;
    smoothaf_vlog_af_record_command(&af, 0);
    af.awaiting_result = 0;
    CHECK(smoothaf_vlog_af_record_result(&af, 1100, 120) == 0 &&
          !af.armed && af.state == SMOOTHAF_VLOG_AF_COMPLETE &&
          af.episode_result == SMOOTHAF_VLOG_AF_RESULT_SEARCH_LIMIT,
          "Adaptive no-progress at the final command is terminal");
}

static void test_session_command_history_does_not_block_new_episodes(void)
{
    const int terminal_results[] = {
        SMOOTHAF_VLOG_AF_RESULT_SEARCH_LIMIT,
        SMOOTHAF_VLOG_AF_RESULT_WORSE,
        SMOOTHAF_VLOG_AF_RESULT_UNCERTAIN,
        SMOOTHAF_VLOG_AF_RESULT_TIMEOUT
    };
    struct smoothaf_vlog_af af;
    size_t i;

    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_set_episode_limit(&af, 1);
    for (i = 0; i < sizeof(terminal_results) / sizeof(terminal_results[0]); i++)
    {
        smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
        af.state = SMOOTHAF_VLOG_AF_COMPLETE;
        af.armed = 0;
        af.episode_result = terminal_results[i];
        af.session_commands = smoothaf_vlog_af_session_command_limit(&af);
        smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
        af.state = SMOOTHAF_VLOG_AF_PROBING;
        CHECK(af.commands == 0 &&
              smoothaf_vlog_af_command_block_reason(&af, 1, 1000) ==
                  SMOOTHAF_VLOG_AF_BLOCK_NONE &&
              smoothaf_vlog_af_can_command(&af, 1, 1000),
              "a terminal episode gets a fresh command authorization despite prior session history");
    }

    /* Conventional recording endurance: one completed AUTO episode every five
     * simulated seconds for ten minutes.  AUTO has already selected its side;
     * this loop exercises the real per-episode command gate without allowing
     * old session telemetry to become a permanent authorization. */
    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_set_algorithm(&af, SMOOTHAF_ALGORITHM_LEGACY_HC);
    smoothaf_vlog_af_set_episode_limit(&af, 1);
    for (i = 0; i < 120; i++)
    {
        uint32_t now = 1000u + (uint32_t)i * 5000u;
        smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
        af.auto_probe_enabled = 1;
        af.auto_probe_done = 1;
        af.auto_probe_result = SMOOTHAF_AUTO_FIRST_IMPROVED;
        af.state = SMOOTHAF_VLOG_AF_PROBING;
        CHECK(smoothaf_vlog_af_can_command(&af, 1, now),
              "AUTO remains commandable during a long conventional recording");
        smoothaf_vlog_af_record_command(&af, now);
        af.awaiting_result = 0;
        af.state = SMOOTHAF_VLOG_AF_PROBING;
        smoothaf_vlog_af_record_result(&af, 1000, now + 120);
        CHECK(!af.armed && af.episode_result == SMOOTHAF_VLOG_AF_RESULT_NO_IMPROVEMENT,
              "each AUTO recording attempt publishes a terminal result");
    }
    CHECK(af.session_commands == 120,
          "session command history remains telemetry after ten simulated minutes");

    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
    af.state = SMOOTHAF_VLOG_AF_PROBING;
    CHECK(smoothaf_vlog_af_command_block_reason_for(
              &af, SMOOTHAF_VLOG_AF_ACTIVE, 0, 601000) ==
              SMOOTHAF_VLOG_AF_BLOCK_DISABLED,
          "Enable OFF still blocks a fresh episode");
    smoothaf_vlog_af_stop(&af);
    CHECK(!smoothaf_vlog_af_can_command(&af, 1, 601000),
          "STOP still prevents new commands after continuity recovery");
    smoothaf_vlog_af_arm_continuous(&af, 1, 1000);
    smoothaf_vlog_af_start_continuous_episode(&af, 1, 1000);
    CHECK(smoothaf_vlog_af_environment_cancel_requested(
              &af, SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 0),
          "LiveView OFF cancels an armed continuous episode");
    CHECK(!smoothaf_vlog_af_environment_cancel_requested(
              &af, SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 1, 1),
          "LiveView ON does not cancel an armed episode");
    CHECK(smoothaf_vlog_af_environment_cancel_requested(
              &af, SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS, 0, 1),
          "Enable OFF cancels an armed continuous episode");
}

static void test_continuous_tuning(void)
{
    struct smoothaf_vlog_af af;
    struct smoothaf_monitor m;
    struct smoothaf_monitor_sample s = {0};
    CHECK(smoothaf_peak_band(4000, 1) == 40 && smoothaf_peak_band(4000, 10) == 400 &&
          smoothaf_peak_band(4000, 0) == 200 && smoothaf_peak_band(80, 1) == 24,
          "peak tolerance follows percentage, fallback and noise floor");
    smoothaf_vlog_af_init(&af);
    af.continuous_armed = 1;
    smoothaf_monitor_init(&m, 0, 0);
    m.state = SMOOTHAF_MONITOR_STABLE;
    m.reference_state = SMOOTHAF_MONITOR_REF_VALID;
    m.reference = 4000;
    s.valid = s.confident = 1;
    m.smoothed = s.score = 3200;
    m.loss_pct = 30;
    for (int i = 0; i < 6; i++) smoothaf_monitor_tracking_update(&m, &af, &s, 0);
    CHECK(!m.possible_blur, "20 percent drop stays in a 30 percent HOLD");
    m.loss_pct = 15;
    for (int i = 0; i < 3; i++) smoothaf_monitor_tracking_update(&m, &af, &s, 0);
    CHECK(!m.possible_blur, "drop needs consecutive confirmations");
    smoothaf_monitor_tracking_update(&m, &af, &s, 0);
    CHECK(m.possible_blur, "20 percent drop releases a 15 percent HOLD");
    af.mode = SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS;
    af.armed = af.awaiting_result = af.fast_tracking = 1;
    af.previous_score = 4000;
    CHECK(!smoothaf_retry_spike(&af, 5000, 100) && smoothaf_retry_spike(&af, 7000, 100) &&
          !smoothaf_retry_spike(&af, 7000, 150) && af.settle_until_ms == 150,
          "a large gain costs at most one extra stationary reading");
}

int main(void)
{
    test_continuous_tuning();
    struct smoothaf_monitor m;
    struct smoothaf_monitor_sample s;
    int from;
    int to;
    struct smoothaf_vlog_af af;

    test_passive_classic_after_limit_is_not_physical_authorization();
    test_monitor_task_state_tracks_lifecycle();
    test_vlog_af_lifecycle();
    test_movie_recording_policy();
    test_continuous_active();
    test_vlog_auto_probe_and_forced_directions();
    test_vlog_auto_probe_reserves_algorithm_budget();
    test_direction_is_physical_and_independent();
    test_monitor_session_preserves_mode();
    test_reference_provisional_blocks_blur();
    test_recalibration_requires_af_evidence();
    test_lighting_change_suppresses_defocus_decision();
    test_blur_confirmation_is_consecutive();
    test_low_texture_does_not_touch_reference();
    test_low_confidence_breaks_blur_consecutiveness();
    test_single_lighting_oscillation_preserves_reference();
    test_post_move_lighting_is_observable();
    test_initial_acquisition_policy();
    test_exhausted_provisional_epoch_rearms_only_after_measurement();
    test_active_continuous_ten_minute_endurance();
    test_environmental_abort_is_not_af_failure();
    test_reference_qualification_criteria();
    test_manual_provisional_probe_is_bounded();
    test_auto_uncertain_flat_curve();
    test_auto_no_significant_improvement();
    test_auto_finds_real_improvement();
    test_no_improvement_after_complete_auto();
    test_high_best_low_final_score();
    test_best_recovered_bad_return();
    test_best_recovered_confirmed_return();
    test_initial_acquisition_failure();
    test_retry_after_cooldown();
    test_acquisition_attempts_exhausted();
    test_stop_panic_during_retry();
    test_lighting_change_during_auto();
    test_gradual_lighting_drift();
    test_provisional_not_qualified();
    test_valid_after_confirmed_convergence();
    test_active_continuous_consecutive_episodes();
    test_four_controller_regression();
    test_focus_test_legacy_hc_auto();
    test_far_focus_recovery_preserved();
    test_no_concurrent_commands();
    test_controller_lock_is_convergence();
    test_command_budgets_and_deadline();
    test_operation_mode_policy();
    test_failure_policy_does_not_reset_on_valid_sample();
    test_automatic_rearm_terminal_policy();
    test_adaptive_no_progress_terminal_at_limit();
    test_session_command_history_does_not_block_new_episodes();

    smoothaf_vlog_af_init(&af);
    CHECK(af.mode == SMOOTHAF_VLOG_AF_OFF && !af.armed,
          "Vlog AF initializes OFF and disarmed");
    CHECK(smoothaf_vlog_af_can_arm(SMOOTHAF_VLOG_AF_DRY_RUN, 1, 1, 1, 0),
          "monitor task itself does not block manual arming");
    CHECK(!smoothaf_vlog_af_can_arm(SMOOTHAF_VLOG_AF_DRY_RUN, 0, 0, 0, 0),
          "arming needs an enabled monitor");
    CHECK(!smoothaf_vlog_af_can_arm(SMOOTHAF_VLOG_AF_ACTIVE, 1, 1, 0, 0),
          "another focus task blocks arming");
    CHECK(!smoothaf_vlog_af_can_arm(SMOOTHAF_VLOG_AF_OFF, 1, 0, 0, 0),
          "OFF mode cannot be armed");
    CHECK(!smoothaf_vlog_af_can_arm(SMOOTHAF_VLOG_AF_DRY_RUN, 1, 1, 1, 1),
          "an already armed episode blocks a second arming");
    CHECK(smoothaf_vlog_af_command_block_reason(&af, 1, 0) ==
          SMOOTHAF_VLOG_AF_BLOCK_DISARMED &&
          smoothaf_vlog_af_command_block_reason_for(&af, SMOOTHAF_VLOG_AF_OFF, 1, 0) ==
          SMOOTHAF_VLOG_AF_BLOCK_DISARMED,
          "command diagnostics identify a disarmed episode");

    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
    smoothaf_vlog_af_set_episode_limit(&af, SMOOTHAF_VLOG_AF_MAX_COMMANDS);
    af.state = SMOOTHAF_VLOG_AF_PROBING;
    while (af.commands < smoothaf_vlog_af_algorithm_command_limit(&af))
    {
        CHECK(smoothaf_vlog_af_can_command(&af, 1, af.commands + 100),
              "configured episode accepts commands within its budget");
        smoothaf_vlog_af_record_command(&af, af.commands + 100);
        af.awaiting_result = 0;
        af.state = SMOOTHAF_VLOG_AF_PROBING;
    }
    CHECK(smoothaf_vlog_af_commands_available(&af) == 0,
          "no commands remain after the episode limit");
    af.auto_probe_enabled = 1;
    af.auto_probe_done = 1;
    af.recovery_reserved_commands = 1;
    CHECK(smoothaf_vlog_af_commands_available(&af) ==
              SMOOTHAF_AUTO_MAX_COMMANDS + SMOOTHAF_RECOVERY_MAX_COMMANDS,
          "AUTO completion retains the composed recovery allowance");
    af.recovery_reserved_commands = 0;
    af.auto_probe_enabled = 0;
    CHECK(smoothaf_vlog_af_command_block_reason(&af, 1, 1000) ==
          SMOOTHAF_VLOG_AF_BLOCK_EPISODE_LIMIT,
          "command diagnostics identify the episode limit");
    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
    af.state = SMOOTHAF_VLOG_AF_PROBING;
    CHECK(af.commands == 0 &&
          af.session_commands == smoothaf_vlog_af_session_command_limit(&af) &&
          af.session_commands_at_episode_start == af.session_commands,
          "new episode keeps session telemetry but snapshots its own budget origin");
    CHECK(smoothaf_vlog_af_commands_available(&af) ==
              smoothaf_vlog_af_episode_command_limit(&af) &&
          smoothaf_vlog_af_command_block_reason(&af, 1, 1000) ==
          SMOOTHAF_VLOG_AF_BLOCK_NONE,
          "second episode receives a fresh command budget");
    CHECK(strcmp(smoothaf_vlog_af_block_name(SMOOTHAF_VLOG_AF_BLOCK_SESSION_LIMIT),
                 "SESSION_LIMIT") == 0,
          "command-block reason has a diagnostic name");
    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
    af.state = SMOOTHAF_VLOG_AF_PROBING;
    CHECK(smoothaf_vlog_af_commands_available(&af) ==
              smoothaf_vlog_af_algorithm_command_limit(&af) &&
          smoothaf_vlog_af_can_command(&af, 1, 1000),
          "a fresh monitor session also starts with a fresh episode budget");

    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
    af.state = SMOOTHAF_VLOG_AF_PROBING;
    af.awaiting_result = 1;
    CHECK(smoothaf_vlog_af_command_block_reason(&af, 1, 1000) ==
          SMOOTHAF_VLOG_AF_BLOCK_WAITING_RESULT,
          "command diagnostics identify a pending post-move result");
    af.awaiting_result = 0;
    CHECK(smoothaf_vlog_af_command_block_reason_for(&af,
          SMOOTHAF_VLOG_AF_ACTIVE, 0, 1000) ==
          SMOOTHAF_VLOG_AF_BLOCK_DISABLED,
          "command diagnostics identify the ACTIVE Enable gate");
    af.cooldown_until_ms = 2000;
    CHECK(smoothaf_vlog_af_command_block_reason(&af, 1, 1000) ==
          SMOOTHAF_VLOG_AF_BLOCK_COOLDOWN,
          "command diagnostics identify cooldown");

    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_DRY_RUN, 1, 1000);
    CHECK(af.armed && af.state == SMOOTHAF_VLOG_AF_WAITING,
          "new episode is manually armed and waiting");
    CHECK(!smoothaf_vlog_af_should_probe(&af, SMOOTHAF_MONITOR_STABLE,
                                         SMOOTHAF_VLOG_AF_DRY_RUN),
          "stable monitor leaves the episode waiting");
    CHECK(smoothaf_vlog_af_should_probe(&af, SMOOTHAF_MONITOR_POSSIBLE_BLUR,
                                        SMOOTHAF_VLOG_AF_DRY_RUN),
          "confirmed blur promotes the episode to probing");
    af.state = SMOOTHAF_VLOG_AF_PROBING;
    CHECK(smoothaf_vlog_af_dry_run_request(&af, 0, 100) &&
          af.commands == 1 && af.dry_run_requests == 1 &&
          af.state == SMOOTHAF_VLOG_AF_SETTLING,
          "DRY RUN records an intent without physical adapter");
    CHECK(af.awaiting_result && af.settle_until_ms == 220,
          "DRY RUN uses settle deadline");
    CHECK(!smoothaf_vlog_af_result_due(&af, 219) &&
          smoothaf_vlog_af_result_due(&af, 220),
          "results wait until settle deadline");
    smoothaf_vlog_af_record_result(&af, 1100, 300);
    CHECK(af.state == SMOOTHAF_VLOG_AF_COOLDOWN && af.armed,
          "improved result enters cooldown while budget remains");
    CHECK(af.episode_result == SMOOTHAF_VLOG_AF_RESULT_IMPROVED,
          "improvement is distinct from physical movement confirmation");
    CHECK(SMOOTHAF_VLOG_AF_MAX_COMMANDS == 16 &&
          SMOOTHAF_VLOG_AF_MAX_EPISODE_COMMANDS ==
              (16 + SMOOTHAF_AUTO_MAX_COMMANDS + SMOOTHAF_RECOVERY_MAX_COMMANDS) &&
          SMOOTHAF_VLOG_AF_MAX_EPISODE_COMMANDS == 28 &&
          SMOOTHAF_VLOG_AF_MAX_REVERSALS == 1,
          "local search supports bounded one-to-sixteen command budgets plus AUTO/recovery reservations");
    CHECK(af.post_move_score == 1100 && af.score_delta == 100,
          "post-move score and delta are recorded");
    CHECK(strcmp(smoothaf_vlog_af_result_name(SMOOTHAF_VLOG_AF_RESULT_IMPROVED),
                 "IMPROVED") == 0,
          "episode result names are available to the menu");
    smoothaf_vlog_af_init(&af);
    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_ACTIVE, 1, 1000);
    af.state = SMOOTHAF_VLOG_AF_PROBING;
    CHECK(!smoothaf_vlog_af_can_command(&af, 0, 0),
          "ACTIVE requires Enable");
    CHECK(smoothaf_vlog_af_can_command(&af, 1, 0),
          "ACTIVE permits command only when enabled");
    smoothaf_vlog_af_set_post_move_settle(&af, 50);
    smoothaf_vlog_af_record_command(&af, 0);
    CHECK(af.settle_until_ms == 50 && af.wait_ms == 50 &&
          !smoothaf_vlog_af_result_due(&af, 49) &&
          smoothaf_vlog_af_result_due(&af, 50),
          "configured settle controls the post-command validity window");
    smoothaf_vlog_af_stop(&af);
    CHECK(!af.armed && af.state == SMOOTHAF_VLOG_AF_COMPLETE,
          "Stop ends an armed episode");

    CHECK(smoothaf_monitor_interval_ms(SMOOTHAF_MONITOR_INTERVAL_1000) == 1000,
          "1000 ms interval");
    CHECK(smoothaf_monitor_interval_ms(SMOOTHAF_MONITOR_INTERVAL_DEFAULT) == 500,
          "500 ms default interval");
    CHECK(smoothaf_monitor_interval_ms(SMOOTHAF_MONITOR_INTERVAL_100) == 100,
          "historical 100 ms interval remains stable");
    CHECK(smoothaf_monitor_interval_ms(SMOOTHAF_MONITOR_INTERVAL_75) == 75,
          "75 ms interval");
    CHECK(smoothaf_monitor_interval_ms(SMOOTHAF_MONITOR_INTERVAL_50) == 50,
          "50 ms minimum interval");
    CHECK(smoothaf_monitor_normalize_interval(99) == SMOOTHAF_MONITOR_INTERVAL_DEFAULT,
          "invalid interval uses default");
    CHECK(smoothaf_monitor_normalize_interval(SMOOTHAF_MONITOR_INTERVAL_1000) ==
              SMOOTHAF_MONITOR_INTERVAL_1000,
          "historical persisted index remains unchanged");
    CHECK(smoothaf_post_move_settle_ms(SMOOTHAF_POST_MOVE_SETTLE_50) == 50 &&
          smoothaf_post_move_settle_ms(SMOOTHAF_POST_MOVE_SETTLE_80) == 80 &&
          smoothaf_post_move_settle_ms(SMOOTHAF_POST_MOVE_SETTLE_120) == 120,
          "post-move settle choices");
    CHECK(smoothaf_post_move_settle_normalize(99) ==
              SMOOTHAF_POST_MOVE_SETTLE_DEFAULT,
          "invalid settle uses historical default");
    CHECK(smoothaf_monitor_due(0, UINT32_MAX), "deadline wrap-around");

    smoothaf_monitor_init(&m, SMOOTHAF_MONITOR_METRIC_SAD,
                          SMOOTHAF_MONITOR_INTERVAL_DEFAULT);
    smoothaf_monitor_start(&m, SMOOTHAF_MONITOR_METRIC_SAD, 100);
    CHECK(m.enabled && m.metrics.next_due_ms == 100, "start schedules immediate sample");
    CHECK(smoothaf_monitor_take_transition(&m, &from, &to) &&
          to == SMOOTHAF_MONITOR_MONITORING, "start transition is visible");

    s = sample(1000, 120, 1, 1);
    smoothaf_monitor_accept(&m, &s, 110);
    CHECK(m.have_reference && m.reference == 1000 &&
          m.reference_state == SMOOTHAF_MONITOR_REF_PROVISIONAL,
          "first confident sample creates a provisional reference, not focus evidence");
    CHECK(m.metrics.valid == 1, "valid sample counted");
    CHECK(m.metrics.duration_last == 12 && m.metrics.duration_max == 12,
          "sample duration tracked");
    smoothaf_monitor_record_start(&m, 120);
    smoothaf_monitor_record_start(&m, 620);
    CHECK(m.metrics.have_interval && m.metrics.actual_interval_ms == 500,
          "actual interval uses start-to-start");

    s = sample(100, 120, 1, 1);
    smoothaf_monitor_accept(&m, &s, 600);
    smoothaf_monitor_accept(&m, &s, 1100);
    CHECK(m.state != SMOOTHAF_MONITOR_POSSIBLE_BLUR &&
          m.reference_state == SMOOTHAF_MONITOR_REF_PROVISIONAL,
          "a provisional reference never declares blur on its own");
    smoothaf_monitor_qualify_reference(&m, 1000, 120,
                                       SMOOTHAF_MONITOR_METRIC_SAD, 115);
    CHECK(m.reference_state == SMOOTHAF_MONITOR_REF_VALID,
          "only bounded AF evidence promotes the reference to VALID");
    s = sample(100, 120, 1, 1);
    smoothaf_monitor_accept(&m, &s, 1600);
    smoothaf_monitor_accept(&m, &s, 2100);
    smoothaf_monitor_accept(&m, &s, 2600);
    CHECK(m.state == SMOOTHAF_MONITOR_POSSIBLE_BLUR,
          "persistent loss enters possible blur after qualification");
    CHECK(m.reference == 1000, "blur does not lower reference");
    smoothaf_vlog_af_new_episode(&af, SMOOTHAF_VLOG_AF_DRY_RUN, 1, m.score);
    CHECK(smoothaf_vlog_af_should_probe(&af, m.state, SMOOTHAF_VLOG_AF_DRY_RUN),
          "episode arms from the monitor's real blur state");

    s = sample(1000, 120, 1, 1);
    smoothaf_monitor_accept(&m, &s, 3100);
    smoothaf_monitor_accept(&m, &s, 3600);
    smoothaf_monitor_accept(&m, &s, 4100);
    smoothaf_monitor_accept(&m, &s, 4600);
    smoothaf_monitor_accept(&m, &s, 5100);
    smoothaf_monitor_accept(&m, &s, 5600);
    smoothaf_monitor_accept(&m, &s, 6100);
    smoothaf_monitor_accept(&m, &s, 6600);
    smoothaf_monitor_accept(&m, &s, 7100);
    smoothaf_monitor_accept(&m, &s, 7600);
    CHECK(m.state == SMOOTHAF_MONITOR_STABLE, "persistent recovery is stable");

    s = sample(1000, 200, 1, 1);
    smoothaf_monitor_accept(&m, &s, 8100);
    CHECK(m.state == SMOOTHAF_MONITOR_UNCERTAIN &&
          m.reference_state == SMOOTHAF_MONITOR_REF_VALID &&
          m.lighting_count == 1,
          "one lighting excursion pauses decisions without invalidating the reference");
    smoothaf_monitor_accept(&m, &s, 8200);
    CHECK(m.reference_state == SMOOTHAF_MONITOR_REF_OBSOLETE &&
          m.lighting_count == 2,
          "a confirmed lighting change marks the reference obsolete");
    smoothaf_monitor_accept(&m, &s, 8300);
    CHECK(m.reference_state == SMOOTHAF_MONITOR_REF_RECALIBRATE &&
          !m.have_reference && !m.possible_blur && m.lighting_count == 0,
          "persistent environment change enters safe recalibration without declaring focus");
    s = sample(900, 200, 1, 1);
    smoothaf_monitor_accept(&m, &s, 8400);
    CHECK(m.have_reference && m.reference == 900 &&
          m.reference_state == SMOOTHAF_MONITOR_REF_PROVISIONAL,
          "a new scene starts provisional instead of declaring a focused reference");
    smoothaf_monitor_qualify_reference(&m, 900, 200,
                                       SMOOTHAF_MONITOR_METRIC_SAD, 8450);
    CHECK(m.reference_state == SMOOTHAF_MONITOR_REF_VALID,
          "AF evidence qualifies the recalibrated reference");

    /* A separated excursion must not inherit the previous lighting count and
     * a single oscillation must not force another recalibration. */
    s = sample(1000, 120, 1, 1);
    smoothaf_monitor_accept(&m, &s, 8500);
    CHECK(m.reference_state == SMOOTHAF_MONITOR_REF_VALID &&
          m.lighting_count == 1,
          "a separated lighting excursion starts a fresh consecutive count");
    s = sample(900, 200, 1, 1);
    smoothaf_monitor_accept(&m, &s, 8600);
    CHECK(m.reference_state == SMOOTHAF_MONITOR_REF_VALID &&
          m.have_reference && m.lighting_count == 0,
          "returning from an excursion preserves the reference without churn");
    s = sample(900, 200, 1, 1);
    smoothaf_monitor_accept(&m, &s, 8700);
    CHECK(m.reference_state == SMOOTHAF_MONITOR_REF_VALID &&
          m.have_reference,
          "the qualified reference remains usable after flicker");

    s = sample(-1, 0, 0, 0);
    smoothaf_monitor_accept(&m, &s, 8800);
    CHECK(m.metrics.invalid == 1, "invalid sample counted separately");
    CHECK(m.reference == 900, "invalid sample does not alter reference");

    smoothaf_monitor_stop(&m);
    CHECK(!m.enabled && m.state == SMOOTHAF_MONITOR_IDLE, "stop freezes session");

    if (failures) {
        printf("%d monitor test(s) FAILED\n", failures);
        return 1;
    }
    printf("SmoothAF monitor tests passed\n");
    return 0;
}
