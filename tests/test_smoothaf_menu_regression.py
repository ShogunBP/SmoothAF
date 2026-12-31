import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "src" / "smoothaf.c"
EPISODE_SOURCE = ROOT / "src" / "smoothaf_episode.h"
STAGE_SOURCE = ROOT / "src" / "smoothaf_stage.h"
MEASUREMENT_SOURCE = ROOT / "src" / "smoothaf_measurement.h"
MEASURE_TASK_SOURCE = ROOT / "src" / "smoothaf_measure_task.h"


def test_menu_shape_and_lifecycle():
    source = SOURCE.read_text(encoding="utf-8")
    episode_source = EPISODE_SOURCE.read_text(encoding="utf-8")
    stage_source = STAGE_SOURCE.read_text(encoding="utf-8")
    measurement_source = MEASUREMENT_SOURCE.read_text(encoding="utf-8")
    measure_task_source = MEASURE_TASK_SOURCE.read_text(encoding="utf-8")
    implementation = source + "\n" + episode_source + "\n" + stage_source + "\n" + measurement_source + "\n" + measure_task_source
    menu = source.split("static struct menu_entry smoothaf_menu[] =", 1)[1]
    menu = menu.split("static unsigned int smoothaf_init", 1)[0]
    assert "MENU_EOL" in menu

    # The registered root is deliberately flat and has exactly eleven entries.
    top_names = [
        "Enable", "AF Controller", "AF Operation", "Menu Mode", "Preset", "AF Profile", "Lighting", "Monitoring", "Settings", "Export Pending Log", "STOP",
        "Smart AF", "Classic AF", "Timing", "Focus Tests", "Logs",
        "Diagnostics",
    ]
    direct_names = re.findall(r'^    \{ \.name = "([^"]+)"', menu, re.MULTILINE)
    assert direct_names == top_names
    simple_only = {"Preset", "AF Profile", "Lighting", "Settings", "Export Pending Log", "STOP"}
    shared = {"Enable", "Menu Mode", "Monitoring"}
    assert [n for n in direct_names if n in simple_only | shared] == [
        "Enable", "Menu Mode", "Preset", "AF Profile", "Lighting", "Monitoring", "Settings", "Export Pending Log", "STOP"]
    assert len([n for n in direct_names if n not in simple_only]) == 11
    assert '"Tracking Preset"' not in menu and '"Start AF"' not in menu
    for pref in ("smoothaf_movie_active_experimental", "smoothaf_debug_logging", "smoothaf_fio_preference",
                 "smoothaf_menu_mode", "smoothaf_scenario", "smoothaf_profile", "smoothaf_lighting"):
        assert f"MODULE_CONFIG({pref})" in source
    assert "smoothaf_menu[i].shidden" in source
    top_positions = [menu.index('{ .name = "' + name + '"') for name in top_names]
    assert top_positions == sorted(top_positions)
    assert '"STOP"' in menu and menu.rindex('{ .name = "STOP"') > menu.index('{ .name = "Diagnostics"')
    assert 'CHOICES("Smart AF", "Classic AF")' in menu
    assert 'CHOICES("Legacy HC", "Adaptive HC", "Normal AF")' in menu
    assert 'static int smoothaf_controller_selection;' in source
    assert 'static int smoothaf_controller_root_selection;' in source
    assert 'CHOICES("OFF", "DRY RUN", "ACTIVE", "ACTIVE CONTINUOUS")' in menu
    assert 'static CONFIG_INT("smoothaf.vlog_af_mode"' in source
    assert 'static CONFIG_INT("smoothaf.operation_mode"' in source
    assert 'SMOOTHAF_OPERATION_AUTO' in source and 'SMOOTHAF_OPERATION_EPISODE' in source
    assert 'static CONFIG_INT("smoothaf.vlog_algorithm"' in source
    assert 'static CONFIG_INT("smoothaf.vlog_algorithm_pending"' in source
    assert 'static CONFIG_INT("smoothaf.adaptive_stages"' in source
    assert '"Adaptive Stages", .priv' not in menu
    assert 'smoothaf_controller_from_config' in source
    assert 'smoothaf_controller_for_state' in source
    assert 'smoothaf_adaptive_stages_pending_flag' in source
    assert source.count('CONFIG_INT(') == source.count('MODULE_CONFIG(')
    assert 'static CONFIG_INT("smoothaf.overlay_enabled", smoothaf_overlay_enabled, 0);' in source
    assert source.count('CONFIG_INT(') == 55
    assert source.count('MODULE_CONFIG(') == 55
    assert 'smoothaf_overlay_enabled = smoothaf_overlay_enabled ? 1 : 0;' in source
    assert 'smoothaf_overlay_deinitializing = 1;' in source

    operation = menu.split('{ .name = "AF Operation"', 1)[1].split('    { .name = "Monitoring"', 1)[0]
    for name in ('"Mode"', '"AF Mode"', '"Operation Status"', '"Episode Status"'):
        assert name in operation
    assert 'smoothaf_monitor_toggle_select' in source
    assert 'smoothaf_start_af_select' in source

    smart = menu.split('{ .name = "Smart AF"', 1)[1].split('    { .name = "Classic AF"', 1)[0]
    classic = menu.split('{ .name = "Classic AF"', 1)[1].split('    { .name = "Timing"', 1)[0]
    for name in ('"AF Direction"', '"AF Metric"', '"Adaptive Budget"', '"Extreme Travel"',
                 '"Medium Step"', '"Fine Step"', '"Far Focus Recovery"',
                 '"Far Budget"', '"Far Flat Retry"',
                 '"Current Block"', '"Last EP Reason"'):
        assert name in smart
    for name in ('"Classic Controller"', '"AF Direction"', '"AF Metric"', '"Vlog Step"', '"AF CMD Limit"',
                 '"Far Focus Recovery"', '"Far Budget"', '"Far Flat Retry"',
                 '"Classic Status"', '"CMDs Used / Left"',
                 '"Current Block"', '"Last EP Reason"'):
        assert name in classic

    for prefix, group in (("smart", smart), ("classic", classic)):
        for suffix in ("peak", "loss"):
            assert f".priv = &smoothaf_{prefix}_{suffix}" in group
    assert '"Smart Preset"' not in smart and '&smoothaf_smart_far' in smart
    assert '&smoothaf_far_focus_recovery' in classic
    assert 'CONFIG_INT("smoothaf.logger_enabled", smoothaf_logger_enabled, 1)' in source
    timing = menu.split('{ .name = "Timing"', 1)[1].split('    { .name = "Focus Tests"', 1)[0]
    for name in ('"Monitor Interval"', '"Configured Interval"', '"Post-Move Settle"',
                 '"Episode Cooldown"',
                 '"Actual Interval"', '"Processing Duration"', '"Average Duration"',
                 '"Maximum Duration"'):
        assert name in timing
    assert '"Sample Int"' not in timing

    focus_tests = menu.split('{ .name = "Focus Tests"', 1)[1].split('    { .name = "Logs"', 1)[0]
    for name in ('"Measure"', '"Measure Result"', '"D1 Collect"', '"D1 Cadence"',
                 '"D1 Status"', '"Focus Step"', '"Manual Direction"', '"Focus Test"',
                 '"Test Controller"', '"AUTO Result"', '"AUTO Commands"',
                 '"Best Logical Position"'):
        assert name in focus_tests
    assert '"AF Algorithm"' not in focus_tests

    logger = menu.split('{ .name = "Logs"', 1)[1].split('    { .name = "Diagnostics"', 1)[0]
    for name in ('"AF Logging"', '"Capture AF Events"', '"Auto Write to SD"', '"Debug Logging"',
                 '"Max File KB"', '"Max Files"', '"Log Status"',
                 '"RAM Log Viewer"', '"Episode History"', '"SMTH000.LOG'):
        if name == '"SMTH000.LOG':
            assert 'SMTH000.LOG' in logger
        else:
            assert name in logger

    diagnostics = menu.split('{ .name = "Diagnostics"', 1)[1]
    for name in ('"Status"', '"LiveView Overlay"', '"STOP"', '"Build Info"', '"AF Performance"',
                 '"Monitor Performance"', '"Algorithm Performance"',
                 '"Runtime Diagnostics"'):
        assert name in diagnostics
    assert 'smoothaf_runtime_menu' in diagnostics
    overlay = diagnostics.split('"LiveView Overlay"', 1)[1].split('"STOP"', 1)[0]
    assert '"Overlay Enable"' in overlay and '"Overlay Status"' in overlay
    assert 'smoothaf_overlay_enable_select' in source
    assert 'smoothaf_overlay_status_update' in source
    assert 'get_yuv422_vram' not in overlay
    assert 'smoothaf_enabled = 0' not in overlay
    assert 'smoothaf_request_episode_stop' not in overlay
    assert 'smoothaf_overlay_enabled' in overlay
    assert 'redraw()' in source
    assert 'BMP_LOCK' in source
    assert 'liveview_display_idle' in source
    assert 'menu_active_and_not_hidden' in source

    assert 'menu_add("SmoothAF Runtime", smoothaf_runtime_init_menu, COUNT(smoothaf_runtime_init_menu));' in source
    assert 'menu_add("SmoothAF", smoothaf_menu, COUNT(smoothaf_menu));' in source
    assert 'menu_remove("SmoothAF Runtime", smoothaf_runtime_init_menu, COUNT(smoothaf_runtime_init_menu));' in source
    assert 'menu_remove("SmoothAF", smoothaf_menu, COUNT(smoothaf_menu));' in source
    assert 'static struct menu_entry smoothaf_runtime_init_menu[] =' in source
    runtime_init_menu = source.split(
        "static struct menu_entry smoothaf_runtime_init_menu[] =", 1
    )[1].split("static struct menu_entry smoothaf_menu[] =", 1)[0]
    runtime_init_body = runtime_init_menu.rsplit("};", 1)[0]
    assert "MENU_EOL" not in runtime_init_body
    assert runtime_init_menu.count('{ .name = "') == 12
    operational_menu = source.split(
        "static struct menu_entry smoothaf_menu[] =", 1
    )[1].split("static unsigned int smoothaf_init(void)", 1)[0]
    assert operational_menu.split('static void smoothaf_menu_visibility',1)[0].rstrip().endswith('};')
    init = source.rsplit("static unsigned int smoothaf_init(void)", 1)[1]
    runtime_add = init.index('menu_add("SmoothAF Runtime", smoothaf_runtime_init_menu, COUNT(smoothaf_runtime_init_menu));')
    sem_create = init.index('smoothaf_sem = create_named_semaphore("smoothaf_sem", 1);')
    operational_add = init.index('menu_add("SmoothAF", smoothaf_menu, COUNT(smoothaf_menu));')
    assert runtime_add < sem_create < operational_add
    assert 'smoothaf_can_start(smoothaf_enabled' in source
    assert 'smoothaf_disable_runtime();' in source
    assert 'smoothaf_request_episode_stop();' in source
    assert 'smoothaf_authorization_invalidate(&smoothaf_authorization);' in source
    assert 'smoothaf_authorization_expired(&smoothaf_authorization)' in source
    assert 'smoothaf_monitor_toggle_update' in source
    assert 'smoothaf_af_episode_lifecycle_update' in source
    assert 'smoothaf_af_no_episode_cancellations_update' in source
    assert 'smoothaf_monitor_configured_interval_update' in source
    assert 'smoothaf_monitor_task_state_name_for(' in source
    assert 'MODULE_CONFIG(smoothaf_movie_active_experimental)' in source
    assert 'MODULE_CONFIG(smoothaf_logger_fio_enabled)' not in source
    assert 'smoothaf_panic_latch' not in source
    assert 'smoothaf_panic_rearm' not in source
    for callback in (
        'smoothaf_logger_fill_update', 'smoothaf_logger_dropped_update',
        'smoothaf_episode_summary_update', 'smoothaf_diag_page_update',
        'smoothaf_d1_status_update', 'smoothaf_build_info_update',
    ):
        assert callback in source
    for forbidden in (
        '"Canon AF Assist"', '"Trigger Canon AF"', '"lens_autofocus"',
        '"PTP_AF_START"', '"lens_setup_af"', '"module_send_keypress"',
        '"Export AF Log"', '"Test SD Write"', '"Test Root Create"',
        'FIO_CreateFile(', 'FIO_WriteFile(', 'FIO_CloseFile(',
    ):
        assert forbidden not in source
    assert 'lens_focus(direction, step, 1, 0)' in source
    assert 'SMOOTHAF_BUILD_ID' in source
    assert 'smoothaf_vlog_af_can_arm(' in source
    assert 'smoothaf_vlog_af_command_block_reason' in source
    assert 'smoothaf_vlog_af_commands_available' in source
    assert 'smoothaf_vlog_af_should_probe_reference(' in source
    assert 'smoothaf_vlog_af_advance_cooldown(' in source
    assert 'smoothaf_vlog_af_timeout_due(' in source
    assert 'smoothaf_vlog_af_should_cancel(' in source
    assert 'smoothaf_vlog_af_uses_dry_run(' in source
    assert 'smoothaf_persist_log_adaptive_state' in source
    assert 'smoothaf_measure_task_run(&io, smoothaf_active_metric())' in source
    assert 'smoothaf_stage_effective_budget' in stage_source
    assert 'SMOOTHAF_STAGE_EXTREME_TRAVEL_MAX 5' in stage_source
    assert 'SMOOTHAF_STAGE_BUDGET_MIN 1' in stage_source
    assert 'SMOOTHAF_STAGE_BUDGET_DEFAULT 8' in stage_source
    assert '"Current Block"' in diagnostics
    assert '"Last EP Reason"' in diagnostics
    assert 'SMOOTHAF_STAGE_BUDGET_EXTENDED 16' in stage_source
    assert re.search(r"struct smoothaf_telemetry\s*\{", (ROOT / "src" / "smoothaf_diagnostics.h").read_text())

def test_controller_translation_and_pending_contract():
    source = SOURCE.read_text(encoding="utf-8")
    mapping = (source.split("static int smoothaf_controller_for_state", 1)[1].split(
        "static int smoothaf_controller_from_config", 1
    )[0] + (ROOT / "src" / "smoothaf_controller.h").read_text(encoding="utf-8"))
    assert "SMOOTHAF_CONTROLLER_CLASSIC_VLOG" in mapping
    assert "SMOOTHAF_ALGORITHM_CURRENT_VLOG" in mapping
    assert "SMOOTHAF_CONTROLLER_LEGACY_HC" in mapping
    assert "SMOOTHAF_ALGORITHM_LEGACY_HC" in mapping
    assert "SMOOTHAF_CONTROLLER_ADAPTIVE_HC" in mapping
    assert "SMOOTHAF_ALGORITHM_ADAPTIVE_HC" in mapping
    assert "SMOOTHAF_CONTROLLER_NORMAL_AF" in mapping
    assert "SMOOTHAF_ALGORITHM_NORMAL_AF" in mapping
    reverse = (source.split("static int smoothaf_controller_from_config", 1)[1].split(
        "static const char *smoothaf_controller_name_for", 1
    )[0] + (ROOT / "src" / "smoothaf_controller.h").read_text(encoding="utf-8"))
    assert "SMOOTHAF_CONTROLLER_ADAPTIVE" in reverse
    assert "SMOOTHAF_CONTROLLER_CLASSIC_VLOG" in reverse
    boundary = source.split("static void smoothaf_vlog_algorithm_apply_at_episode_boundary", 1)[1].split(
        "static void smoothaf_vlog_algorithm_start_episode", 1
    )[0]
    assert "smoothaf_adaptive_stages_pending_flag" in boundary
    assert "smoothaf_vlog_af.armed || smoothaf_vlog_af.awaiting_result" in boundary or \
        "smoothaf_vlog_af.armed || smoothaf_vlog_af.awaiting_result ||" in boundary
    assert "smoothaf_adaptive_stages_active = selected_adaptive" in boundary
    summary = source.split("static void smoothaf_episode_summary_publish", 1)[1].split(
        "static void smoothaf_episode_begin", 1
    )[0]
    assert "smoothaf_authorization_end_episode(&smoothaf_authorization);" in summary
    assert "smoothaf_vlog_algorithm_apply_at_episode_boundary();" in summary
    assert summary.index("smoothaf_authorization_end_episode") < summary.index(
        "smoothaf_vlog_algorithm_apply_at_episode_boundary"
    )
    assert 'CONFIG_INT("smoothaf.controller' not in source


def test_removed_integration_files_are_not_present():
    for relative in ("src/smoothaf_af_assist.h", "src/smoothaf_log_export.h", "src/smoothaf_fio_test.h"):
        assert not (ROOT / relative).exists(), relative


def test_production_runtime_diagnostics_invariants():
    source = SOURCE.read_text(encoding="utf-8")
    lock = source.split("static int smoothaf_lock(void)", 1)[1].split(
        "static void smoothaf_unlock(void)", 1
    )[0]
    note_error = source.split("static void smoothaf_runtime_note_error", 1)[1].split(
        "static void smoothaf_runtime_increment", 1
    )[0]

    # Every production semaphore operation must remain behind the instrumented
    # wrappers, including the no-handle failure path.
    assert source.count("take_semaphore(") == 1
    assert source.count("give_semaphore(") == 1
    assert "if (!smoothaf_sem)" in lock
    assert "smoothaf_runtime_sem_first_no_handle_value = (uintptr_t)smoothaf_sem;" in lock
    assert "smoothaf_runtime_sem_first_no_handle_valid = 1;" in lock
    assert "smoothaf_runtime_increment(&smoothaf_runtime_take_count);" in lock
    assert "smoothaf_runtime_increment(&smoothaf_runtime_take_failures);" in lock
    assert "smoothaf_runtime_last_take_caller = (uintptr_t)current_task;" in lock
    assert "smoothaf_runtime_last_take_duration = 0;" in lock
    assert "SMOOTHAF_RUNTIME_RESULT_NO_HANDLE" in lock
    assert "smoothaf_runtime_note_error(SMOOTHAF_RUNTIME_ERROR_SEM_TAKE" in lock

    # Initialization publishes the semaphore result before READY; a later
    # change must not make an unverified handle look ready.
    init = source.rsplit("static unsigned int smoothaf_init(void)", 1)[1]
    create_publish = init.index("smoothaf_runtime_sem_create_result = smoothaf_sem ? 1 : 0;")
    ready_guard = init.index("if (smoothaf_runtime_sem_create_result != 1 || !smoothaf_runtime_sem_handle)")
    ready_publish = init.index("smoothaf_runtime_stage = SMOOTHAF_RUNTIME_STAGE_READY;")
    assert create_publish < ready_guard < ready_publish
    assert "smoothaf_runtime_init_failure(SMOOTHAF_RUNTIME_ERROR_READY" in init
    assert "smoothaf_runtime_note_error(error, result, runtime_stage);" in source
    assert "READY INVARIANT" in source
    assert 'menu_add("SmoothAF Runtime", smoothaf_runtime_init_menu, COUNT(smoothaf_runtime_init_menu));' in init
    assert 'menu_add("SmoothAF", smoothaf_menu, COUNT(smoothaf_menu));' in init
    assert '"Code Identity"' not in source
    assert '"Data Identity"' not in source
    for callback in (
        "smoothaf_runtime_code_identity_update",
        "smoothaf_runtime_data_identity_update",
        "smoothaf_build_code_identity_update",
        "smoothaf_build_data_identity_update",
    ):
        assert callback not in source

    # The first runtime error is a latch: menu refreshes and later errors must
    # not clear or replace it.
    assert "if (!smoothaf_runtime_first_error)" in note_error
    assert "smoothaf_runtime_first_error = error;" in note_error
    assert "smoothaf_runtime_last_error = error;" in note_error

    # Canon's Legacy formatter path has demonstrated compatibility with %d,
    # not the newly introduced %u. Keep runtime counters/durations on %d.
    assert 'MENU_SET_VALUE("T=%d F=%d"' in source
    assert 'MENU_SET_VALUE("G=%d F=%d"' in source
    assert 'smoothaf_persist_log_get_published(&smoothaf_persist_log)' in source
    assert 'smoothaf_persist_log_get_flushed(&smoothaf_persist_log)' in source
    assert 'smoothaf_persist_fio.file_open_attempts' in source
    assert 'smoothaf_persist_fio.bytes_written' in source
    assert 'smoothaf_persist_fio.current_filename' in source
    assert 'smoothaf_persist_fio.last_error' in source
    assert 'smoothaf_persist_fio.max_files_reached' in source
    assert 'smoothaf_fio_task_exited' in source
    assert 'MENU_SET_VALUE("T=%u F=%u"' not in source
    assert 'MENU_SET_VALUE("G=%u F=%u"' not in source

    # Init lifecycle and pointer snapshots are independent of the last-event
    # runtime stage and use uintptr_t for all pointer evidence.
    assert "smoothaf_runtime_increment(&smoothaf_runtime_init_started);" in init
    assert "smoothaf_runtime_increment(&smoothaf_runtime_init_finished);" in init
    assert "smoothaf_runtime_increment(&smoothaf_runtime_init_failed);" in source
    assert "smoothaf_runtime_increment(&smoothaf_runtime_init_duplicates);" in init
    assert source.count("smoothaf_runtime_increment(&smoothaf_runtime_init_duplicates);") == 1
    assert "SMOOTHAF_INIT_STAGE_DUPLICATE" not in source
    assert "smoothaf_runtime_init_lifecycle = SMOOTHAF_INIT_LIFECYCLE_RUNNING;" in init
    assert "smoothaf_runtime_init_lifecycle = SMOOTHAF_INIT_LIFECYCLE_SUCCESS;" in init
    assert "smoothaf_runtime_init_lifecycle = SMOOTHAF_INIT_LIFECYCLE_FAILURE;" in source
    assert "smoothaf_runtime_init_first_error = 0;" not in init
    assert "smoothaf_runtime_init_duplicate_failure();" in init
    assert "int duplicate_init = smoothaf_runtime_init_lifecycle != SMOOTHAF_INIT_LIFECYCLE_NONE;" in init
    assert source.count("smoothaf_runtime_increment(&smoothaf_runtime_init_duplicates);") == 1
    assert "return 1;" in init[init.index("smoothaf_runtime_init_duplicate_failure();"):]
    for field in (
        "smoothaf_runtime_sem_storage_address",
        "smoothaf_runtime_sem_created_value",
        "smoothaf_runtime_sem_copied_value",
        "smoothaf_runtime_sem_post_create_value",
        "smoothaf_runtime_sem_end_init_value",
        "smoothaf_runtime_sem_first_no_handle_value",
    ):
        assert "uintptr_t " + field in source
    assert "(uintptr_t)&smoothaf_sem" in init
    assert "(uintptr_t)smoothaf_sem" in source


def test_production_menu_and_task_start_paths():
    source = SOURCE.read_text(encoding="utf-8")
    logger_select = source.split(
        "static MENU_SELECT_FUNC(smoothaf_persist_logger_config_select)", 1
    )[1].split("static MENU_SELECT_FUNC(smoothaf_measure_select)", 1)[0]
    monitor_select = source.split(
        "static MENU_SELECT_FUNC(smoothaf_monitor_toggle_select)", 1
    )[1].split("static const char *smoothaf_monitor_task_state_name", 1)[0]
    movie_start = source.split(
        "static void smoothaf_movie_start_automatic(void)", 1
    )[1].split("static void smoothaf_movie_stop_automatic(void)\n{", 1)[0]
    start_task = source.split(
        "static int smoothaf_start_task(int task_id, int requires_enable)\n{", 1
    )[1].split("/* A queued Measure", 1)[0]

    # Legacy calls a custom .select instead of applying the default .priv
    # toggle, so this production callback must perform the toggle explicitly.
    assert "smoothaf_logger_config_toggle(priv, delta, menu_numeric_toggle)" in logger_select
    assert '#include "smoothaf_menu_toggle.h"' in source
    assert logger_select.index("smoothaf_logger_config_toggle") < logger_select.index(
        "smoothaf_logging_changed();"
    )
    assert source.count(".select = smoothaf_persist_logger_config_select") == 2
    assert source.count(".select = smoothaf_logging_select") == 2
    assert source.count(".priv = &smoothaf_logger_enabled") == 1
    assert source.count(".priv = &smoothaf_fio_preference") == 1

    # Monitoring leaves task_exited to the common starter;
    # a failed semaphore acquisition therefore cannot leave a false 'active'
    # state behind before a task exists.
    assert "smoothaf_task_exited = 0;" not in monitor_select
    assert "smoothaf_task_exited = 0;" not in movie_start
    assert "if (!smoothaf_start_task(SMOOTHAF_TASK_MONITOR, 0))" in monitor_select
    assert "if (!smoothaf_start_task(SMOOTHAF_TASK_MONITOR, 0))" in movie_start
    assert '#include "smoothaf_task_lifecycle.h"' in source
    assert "if (!smoothaf_lock())" in start_task
    lock_failure = start_task.split("if (!smoothaf_lock())", 1)[1].split(
        "    if ((", 1
    )[0]
    assert "smoothaf_task_running = 1;" not in lock_failure
    assert "smoothaf_task_exited = 0;" not in lock_failure
    assert "return 0;" in lock_failure
    assert "smoothaf_task_create_failed(&smoothaf_task_running" in start_task
    measure_task = source.split(
        "static void smoothaf_measure_task(void)\n{", 1
    )[1].split("static uint32_t smoothaf_d1_cadence_value", 1)[0]
    assert "smoothaf_measure_task_block_reason" in measure_task
    measure_task_adapter = source.split(
        "static int smoothaf_measure_task_block_reason(void *context)", 1
    )[1].split("static void smoothaf_measure_task(void)", 1)[0]
    assert "smoothaf_measure_block_reason(1)" in measure_task_adapter
    assert "smoothaf_measure_block_reason(0)" not in measure_task_adapter
    assert "smoothaf_task_running = 0;" not in start_task
    assert "smoothaf_task_exited = 1;" not in start_task
    assert start_task.index("smoothaf_task_reserve(") < start_task.index(
        "task = task_create("
    )
    assert start_task.index("task = task_create(") < start_task.index(
        "smoothaf_task_create_failed("
    )


def test_production_d1_lifecycle_synchronization():
    source = SOURCE.read_text(encoding="utf-8")
    assert '#include "smoothaf_d1.h"' in source
    assert source.count("smoothaf_d1_gate_start_monitor(&smoothaf_d1_gate") == 1
    assert source.count("smoothaf_d1_gate_start_focus_test(&smoothaf_d1_gate") == 1
    assert source.count("smoothaf_d1_gate_start_measurement(") == 1
    assert source.count("smoothaf_d1_end_task_owner(task_id)") >= 3
    assert source.count("smoothaf_d1_gate_signal_stop_urgent") >= 3
    assert "smoothaf_d1_gate_signal_stop_urgent(&smoothaf_d1_gate);" in source
    assert "smoothaf_d1_sync_stop_state();" in source
    assert "smoothaf_d1_gate_set_episode(&smoothaf_d1_gate, 1);" in source
    assert "smoothaf_d1_gate_set_episode(&smoothaf_d1_gate, 0);" in source

    task_entry = source.split("static void smoothaf_task_entry(void *arg)", 1)[1].split(
        "static void smoothaf_fio_task(void *arg)", 1
    )[0]
    assert "smoothaf_d1_end_task_owner(task_id);" in task_entry
    assert "smoothaf_task_stop_requested = 0;" in task_entry
    assert task_entry.index("smoothaf_d1_end_task_owner(task_id)") < task_entry.index(
        "smoothaf_task_stop_requested = 0;"
    )

    # Monitor ownership is acquired before monitor_start in both production
    # entry paths and is rolled back if the common task cannot be created.
    movie_start = source.split(
        "static void smoothaf_movie_start_automatic(void)", 1
    )[1].split("static void smoothaf_movie_stop_automatic(void)\n{", 1)[0]
    monitor_select = source.split(
        "static MENU_SELECT_FUNC(smoothaf_monitor_toggle_select)", 1
    )[1].split("static const char *smoothaf_monitor_task_state_name", 1)[0]
    assert movie_start.index("smoothaf_d1_start_monitor_owner()") < movie_start.index(
        "smoothaf_monitor_start"
    )
    assert monitor_select.index("smoothaf_d1_start_monitor_owner()") < monitor_select.index(
        "smoothaf_monitor_start"
    )
    assert "smoothaf_d1_gate_end(&smoothaf_d1_gate, SMOOTHAF_D1_OWNER_MONITOR)" in movie_start
    assert "smoothaf_d1_gate_end(&smoothaf_d1_gate, SMOOTHAF_D1_OWNER_MONITOR)" in monitor_select


if __name__ == "__main__":
    test_production_runtime_diagnostics_invariants()
    test_production_menu_and_task_start_paths()
    test_production_d1_lifecycle_synchronization()

    test_menu_shape_and_lifecycle()
    test_controller_translation_and_pending_contract()
    test_removed_integration_files_are_not_present()
    print("SmoothAF menu regression tests passed")
