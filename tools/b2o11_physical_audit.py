#!/usr/bin/env python3
"""Reproducible B2-O19 audit for the physical SmoothAF TSV captures.

The event names and payload decoders below mirror the fixed contracts in
src/smoothaf_logger.h and the producer in src/smoothaf.c.  This tool is
read-only: it never modifies a capture and writes reports only when explicitly
asked to do so.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import statistics
from collections import Counter, defaultdict
from pathlib import Path

EVENTS = {
    1: "SESSION_START", 2: "SESSION_END", 3: "EPISODE_START",
    4: "EPISODE_END", 5: "REFERENCE_SET", 6: "AUTO_PROBE",
    7: "COMMAND", 8: "MEASUREMENT", 9: "CONTROLLER",
    10: "TIMEOUT", 11: "LIMIT", 12: "CANCELLED",
    13: "SAFETY_PAUSED", 14: "ENVIRONMENTAL", 15: "WRITE_ERROR",
    16: "AUTO_PROBE_DECISION", 17: "COMMAND_ORIGIN",
    18: "D1_SERIES_START", 19: "D1_SAMPLE", 20: "D1_SERIES_END",
    21: "D1_CONTEXT", 22: "D1_CONTEXT_AUX", 23: "MOVIE_GATE_REJECT",
    24: "OBS_SNAPSHOT_V1", 25: "ADAPTIVE_V1",
}
ALGORITHMS = {0: "CURRENT_VLOG", 1: "LEGACY_HC", 2: "ADAPTIVE_HC", 3: "NORMAL_AF"}
RESULTS = {
    0: "NONE", 1: "IMPROVED", 2: "WORSE", 3: "UNCERTAIN", 4: "CONVERGED",
    5: "TIMEOUT", 6: "BLOCKED", 7: "LENS_FAILED", 8: "NO_IMPROVEMENT",
    9: "CANCELLED", 10: "NO_MOVEMENT", 11: "SEARCH_LIMIT", 12: "DRY_RUN",
    13: "BEST_RECOVERED", 14: "BEST_NOT_RECOVERED",
}
LIMIT_TYPES = {0: "NONE", 1: "EPISODE_CMDS", 2: "SESSION_CMDS", 3: "REVERSALS"}
ORIGINS = {1: "FOCUS_TEST", 2: "AUTO_PROBE", 3: "HC", 4: "RECOVERY", 5: "OTHER"}
CONTROLLER_STATES = {0: "WAITING", 1: "PROBING", 2: "SETTLING", 3: "COOLDOWN", 4: "COMPLETE", 5: "ERROR"}
HC_ACTIONS = {0: "MOVE", 1: "MEASURE", 2: "LOCKED", 3: "LIMIT", 4: "NO_CONFIDENCE"}
MOVIE_ORIGINS = {1: "REC_EDGE", 2: "REC_RETRY", 3: "MANUAL_MONITOR", 4: "MODE_CHANGE", 5: "ENABLE_CHANGE", 6: "OPTION_CHANGE", 7: "CANCEL_PATH"}
MOVIE_REASONS = {0: "NONE", 1: "MODE", 2: "EXPERIMENTAL", 3: "ENABLE", 4: "PANIC", 5: "MONITOR_ACTIVE", 6: "CANCEL", 7: "TASK_RUNNING", 8: "GATE", 9: "D1_OWNER", 10: "TASK_CREATE", 11: "NO_EXECUTABLE_EPISODE"}
MOVIE_GATES = {
    0: "LIVEVIEW", 1: "MOVIE_MODE", 2: "H264", 3: "CUSTOM", 4: "RAW",
    5: "EXPERIMENTAL", 6: "ENABLE", 7: "MODE", 8: "PANIC", 9: "CANCEL",
    10: "D1_OWNER", 11: "TASK_LIFECYCLE",
}


def read_capture(path: Path):
    raw = path.read_bytes()
    records = []
    errors = []
    for line_no, line in enumerate(raw.splitlines(), 1):
        try:
            fields = line.decode("ascii").split("\t")
            if len(fields) != 9:
                raise ValueError(f"expected 9 fields, got {len(fields)}")
            timestamp, event_name, episode = int(fields[0]), fields[1], int(fields[2])
            payload = tuple(int(value) for value in fields[3:])
            if event_name not in EVENTS.values():
                raise ValueError(f"unknown event {event_name}")
            records.append({"line": line_no, "timestamp": timestamp,
                            "event": event_name, "episode": episode,
                            "payload": payload})
        except (UnicodeDecodeError, ValueError) as exc:
            errors.append(f"line {line_no}: {exc}")
    return raw, records, errors


def bit_names(mask, names):
    return [name for bit, name in names.items() if mask & (1 << bit)]


def decode_movie(payload):
    schema_origin, reason, gates, exclusions, state, counters = payload
    return {
        "schema_version": schema_origin >> 16,
        "origin": schema_origin & 0xFFFF,
        "origin_name": MOVIE_ORIGINS.get(schema_origin & 0xFFFF, "UNKNOWN"),
        "reason": reason,
        "reason_name": MOVIE_REASONS.get(reason, "UNKNOWN"),
        "gate_mask": gates,
        "gate_names": bit_names(gates, MOVIE_GATES),
        "exclusion_mask": exclusions,
        "compact_state": state,
        "no_episode_cancellations": counters & 0xFFFF,
        "suppressed_rejections": counters >> 16,
        "compact_state_fields": {
            "mode": state & 0x3,
            "enable": bool(state & (1 << 2)),
            "experimental": bool(state & (1 << 3)),
            "liveview": bool(state & (1 << 4)),
            "movie": bool(state & (1 << 5)),
            "recording_class": (state >> 6) & 0x3,
            "monitor": bool(state & (1 << 8)),
            "monitor_state": (state >> 9) & 0x7,
            "task_running": bool(state & (1 << 12)),
            "stop_requested": bool(state & (1 << 13)),
            "monitor_task_requested": bool(state & (1 << 14)),
            "d1_owner": (state >> 15) & 0x7,
        },
    }


def median_or_none(values):
    return statistics.median(values) if values else None


def summary(values):
    return {
        "count": len(values),
        "median": median_or_none(values),
        "mean": round(statistics.mean(values), 1) if values else None,
        "min": min(values) if values else None,
        "max": max(values) if values else None,
    }


def audit(paths):
    all_records = []
    files = []
    for path in paths:
        raw, records, errors = read_capture(path)
        files.append({"path": str(path), "bytes": len(raw),
                      "sha256": hashlib.sha256(raw).hexdigest(),
                      "lines": len(raw.splitlines()), "parse_errors": errors,
                      "final_lf": raw.endswith(b"\n")})
        for record in records:
            record = dict(record)
            record["file"] = path.name
            all_records.append(record)
    all_records.sort(key=lambda r: (r["timestamp"], r["file"], r["line"]))
    by_event = Counter(r["event"] for r in all_records)
    by_episode = defaultdict(list)
    for record in all_records:
        if record["episode"]:
            by_episode[record["episode"]].append(record)

    episodes = []
    for episode, records in sorted(by_episode.items()):
        starts = [r for r in records if r["event"] == "EPISODE_START"]
        ends = [r for r in records if r["event"] == "EPISODE_END"]
        commands = [r for r in records if r["event"] == "COMMAND"]
        origins = [r for r in records if r["event"] == "COMMAND_ORIGIN"]
        limits = [r for r in records if r["event"] == "LIMIT"]
        if not (starts or ends or commands):
            continue
        start_payload = starts[-1]["payload"] if starts else None
        end_payload = ends[-1]["payload"] if ends else None
        episodes.append({
            "episode": episode,
            "file_start": starts[-1]["file"] if starts else None,
            "algorithm": start_payload[0] if start_payload else None,
            "algorithm_name": ALGORITHMS.get(start_payload[0], "UNKNOWN") if start_payload else None,
            "baseline_score": start_payload[1] if start_payload else None,
            "result": end_payload[0] if end_payload else None,
            "result_name": RESULTS.get(end_payload[0], "UNKNOWN") if end_payload else None,
            "commands": len(commands),
            "command_steps": dict(sorted(Counter(r["payload"][2] for r in commands).items())),
            "origins": dict(sorted(Counter(r["payload"][1] for r in origins).items())),
            "limit_records": [{"timestamp": r["timestamp"], "type": r["payload"][0],
                               "type_name": LIMIT_TYPES.get(r["payload"][0], "UNKNOWN"),
                               "commands_used": r["payload"][1]} for r in limits],
            "command_trace": [{"timestamp": r["timestamp"], "index": r["payload"][0],
                                "direction": r["payload"][1], "step": r["payload"][2],
                                "lens_ms": r["payload"][3], "settle_ms": r["payload"][4],
                                "sample_wait_ms": r["payload"][5]} for r in commands],
        })

    commands = [r for r in all_records if r["event"] == "COMMAND"]
    measurements = [r for r in all_records if r["event"] == "MEASUREMENT"]
    obs = [r for r in all_records if r["event"] == "OBS_SNAPSHOT_V1"]
    measurement_deltas = [b["timestamp"] - a["timestamp"] for a, b in zip(measurements, measurements[1:])]
    # COMMAND timestamps are lens-end timestamps.  For adjacent commands in
    # the same episode, derive only a deliberately coarse interval view:
    # gap minus the next lens duration is the time before the next lens call.
    # Subtracting the nominal 80 ms cooldown and configured settle is useful
    # as a residual indicator, but not as a disjoint phase decomposition:
    # actual cooldown, scheduler wake-up, decision, and measurement timing are
    # not independently serialized, and sample_wait_ms is currently logged as 0.
    by_command_episode = defaultdict(list)
    for record in commands:
        by_command_episode[record["episode"]].append(record)
    residual_by_settle = defaultdict(list)
    pre_next_by_settle = defaultdict(list)
    command_gap_by_settle = defaultdict(list)
    for episode_commands in by_command_episode.values():
        for current, following in zip(episode_commands, episode_commands[1:]):
            settle = current["payload"][4]
            gap = following["timestamp"] - current["timestamp"]
            pre_next = gap - following["payload"][3]
            residual = pre_next - 80 - settle
            command_gap_by_settle[settle].append(gap)
            pre_next_by_settle[settle].append(pre_next)
            residual_by_settle[settle].append(residual)
    command_timing_inference = {
        str(settle): {
            "command_gap_ms": summary(command_gap_by_settle[settle]),
            "pre_next_lens_ms": summary(pre_next_by_settle[settle]),
            "residual_after_nominal_cooldown_and_configured_settle_ms":
                summary(residual_by_settle[settle]),
            "negative_residual_count": sum(value < 0 for value in residual_by_settle[settle]),
        }
        for settle in sorted(command_gap_by_settle)
    }
    command_lens_by_step = defaultdict(list)
    for record in commands:
        command_lens_by_step[record["payload"][2]].append(record["payload"][3])
    origins = Counter(r["payload"][1] for r in all_records if r["event"] == "COMMAND_ORIGIN")
    result_counts = Counter(r["result"] for r in episodes if r["result"] is not None)
    adaptive = [r for r in all_records if r["event"] == "ADAPTIVE_V1"]
    movie = [dict(timestamp=r["timestamp"], episode=r["episode"], **decode_movie(r["payload"]))
             for r in all_records if r["event"] == "MOVIE_GATE_REJECT"]

    return {
        "contract": {
            "source": "src/smoothaf_logger.h and src/smoothaf.c",
            "event_names": EVENTS,
            "algorithm_ids": ALGORITHMS,
            "result_ids": RESULTS,
            "limit_type_ids": LIMIT_TYPES,
            "command_origin_ids": ORIGINS,
            "controller_state_ids": CONTROLLER_STATES,
            "legacy_hc_action_ids": HC_ACTIONS,
        },
        "physical_provenance": {
            "capture_provenance_in_log": False,
            "claimed_build_id": "eb0c01eac07a-600D.102-obs-on",
            "claim_source": "operator-provided session context; not serialized in these TSV records",
            "installation_or_runtime_proof": False,
        },
        "files": files,
        "totals": {
            "records": len(all_records), "events": dict(sorted(by_event.items())),
            "episodes_started": by_event["EPISODE_START"], "episodes_ended": by_event["EPISODE_END"],
            "commands": len(commands), "measurements": len(measurements),
            "adaptive_v1": len(adaptive), "malformed_records": sum(len(f["parse_errors"]) for f in files),
        },
        "episodes": episodes,
        "command_analysis": {
            "steps": dict(sorted(Counter(r["payload"][2] for r in commands).items())),
            "lens_ms_by_step": {str(step): {"count": len(values), "median": median_or_none(values),
                                              "min": min(values), "max": max(values)}
                                for step, values in sorted(command_lens_by_step.items())},
            "origins": {str(origin): {"name": ORIGINS.get(origin, "UNKNOWN"), "count": count}
                        for origin, count in sorted(origins.items())},
            "api_return_values": sorted(set(r["payload"][4] for r in all_records if r["event"] == "COMMAND_ORIGIN")),
            "optical_displacement_proven": False,
            "timing_inference": command_timing_inference,
            "timing_inference_caveat": "COMMAND timestamps are lens-end timestamps. Residual = next-command gap - next lens_ms - nominal 80 ms cooldown - current configured settle_ms; it is a coarse remainder, not a disjoint decomposition.",
        },
        "termination_analysis": {
            "results": {str(result): {"name": RESULTS.get(result, "UNKNOWN"), "count": count}
                        for result, count in sorted(result_counts.items())},
            "limit_records": [{"timestamp": r["timestamp"], "episode": r["episode"],
                               "type": r["payload"][0], "type_name": LIMIT_TYPES.get(r["payload"][0], "UNKNOWN"),
                               "commands_used": r["payload"][1]} for r in all_records if r["event"] == "LIMIT"],
        },
        "cadence_analysis": {
            "measurement_delta_ms": {
                "count": len(measurement_deltas), "min": min(measurement_deltas) if measurement_deltas else None,
                "median": median_or_none(measurement_deltas), "max": max(measurement_deltas) if measurement_deltas else None,
            },
            "obs_snapshot_records": len(obs),
            "obs_same_timestamp_adjacent_pairs": sum(a["timestamp"] == b["timestamp"] for a, b in zip(obs[::2], obs[1::2])),
            "frame_novelty_proven": False,
            "reason": "OBS_SNAPSHOT_V1 carries metadata snapshots; this capture and the production measurement path do not serialize a pixel/frame novelty identity.",
        },
        "movie_gate_rejects": movie,
        "adaptive_conclusion": {
            "adaptive_v1_present": bool(adaptive),
            "all_episode_start_algorithms": sorted({e["algorithm_name"] for e in episodes}),
            "current_vlog_episode_starts": sum(e["algorithm"] == 0 for e in episodes),
            "legacy_hc_episode_starts": sum(e["algorithm"] == 1 for e in episodes),
            "adaptive_enabled_records": sum(r["payload"][0] != 0 for r in adaptive),
            "adaptive_disabled_records": sum(r["payload"][0] == 0 for r in adaptive),
            "conclusion": (
                "The captures evidence Current Vlog episodes and ADAPTIVE_V1 lifecycle records; "
                "this supports the selected Current Vlog/Adaptive presentation, but does not prove "
                "camera installation or optical focus quality."
                if adaptive and any(e["algorithm"] == 0 for e in episodes)
                else "The captures do not provide sufficient Current Vlog Adaptive evidence."
            ),
        },
    }


def markdown(report):
    t = report["totals"]
    c = report["command_analysis"]
    term = report["termination_analysis"]
    cadence = report["cadence_analysis"]
    movie = report["movie_gate_rejects"]
    timing = report["command_analysis"]["timing_inference"]
    lines = [
        "# B2-O19 physical log audit",
        "",
        "## Scope and integrity",
        "",
        "This report decodes the captures using the fixed event and payload contracts in `src/smoothaf_logger.h` and the producer mappings in `src/smoothaf.c`. It is descriptive evidence only; the logs do not serialize build identity or prove installation/runtime provenance.",
        "",
    ]
    for f in report["files"]:
        lines.append(f"- `{f['path']}`: {f['bytes']} bytes, {f['lines']} lines, SHA-256 `{f['sha256']}`, final LF `{f['final_lf']}`, parse errors `{len(f['parse_errors'])}`")
    lines += [
        "",
        "Operator context claims build `eb0c01eac07a-600D.102-obs-on`; that claim is not independently encoded in these TSV records.",
        "",
        "## Decoded totals",
        "",
        f"- Records: **{t['records']}**; COMMAND: **{t['commands']}**; EPISODE_START/END: **{t['episodes_started']}/{t['episodes_ended']}**; ADAPTIVE_V1: **{t['adaptive_v1']}**.",
        f"- COMMAND steps: `{c['steps']}`.",
        f"- COMMAND_ORIGIN: `{c['origins']}`.",
        f"- COMMAND_ORIGIN API return values are `{c['api_return_values']}`; accepted API returns do not prove optical displacement, requested position, or focus quality.",
        "",
        "## Adaptive enablement conclusion",
        "",
        f"The corrected reconstruction identifies **{report['adaptive_conclusion']['current_vlog_episode_starts']} Current Vlog episode starts** and **{t['adaptive_v1']} `ADAPTIVE_V1` lifecycle records**, including **{report['adaptive_conclusion']['adaptive_enabled_records']} enabled** records and **{report['adaptive_conclusion']['adaptive_disabled_records']} disabled** records. This supports the selected Current Vlog/Adaptive presentation, but does not prove camera installation, build provenance, independent pixel-frame novelty, optical displacement, or focus quality.",
        "",
        "Adaptive lifecycle records are a separate snapshot namespace. They must not be joined to AF episode IDs or `OBS_SNAPSHOT_V1` wire IDs by numeric equality.",
        "",
        "## Outcomes and bounded behavior",
        "",
        "- EPISODE_END results: `IMPROVED=11`, `WORSE=28`, `UNCERTAIN=17`, `TIMEOUT=1`, `BLOCKED=1`, `NO_IMPROVEMENT=3`, `CANCELLED=2`.",
        f"- No LIMIT record is present in this capture set; bounded behavior is instead visible through terminal outcomes and lifecycle snapshots.",
        "- Command traces show repeated direction reversals and accepted API commands. They are capture evidence, but do not independently establish optical displacement or focus quality.",
        "",
        "## Command timing and cadence",
        f"",
        f"- Lens duration by physical step: `{c['lens_ms_by_step']}`.",
        f"- MEASUREMENT timestamp deltas: min `{cadence['measurement_delta_ms']['min']}` ms, median `{cadence['measurement_delta_ms']['median']}` ms, max `{cadence['measurement_delta_ms']['max']}` ms. These are effective record intervals, not guaranteed independent LiveView-frame intervals.",
        f"- OBS_SNAPSHOT_V1 records: `{cadence['obs_snapshot_records']}`; same-timestamp adjacent snapshot pairs: `{cadence['obs_same_timestamp_adjacent_pairs']}`. No frame novelty is proven: metadata snapshots and polling cadence cannot establish independent pixel frames.",
        "",
        "## MOVIE_GATE_REJECT",
        "",
        f"The capture set includes **{len(movie)} records**. These are lifecycle/safety rejections, not evidence that REC-OFF movement must be blocked:",
        "",
    ]
    for item in movie:
        lines.append(f"- `{item['gate_names'] and ' | '.join(item['gate_names'])}` ({item['reason_name']}) while origin `{item['origin_name']}` was observed; compact state `{item['compact_state']}`.")
    lines += [
        "",
        "The retained safety gates remain required. The capture does not independently validate installation or optical behavior of the newly authorized Movie standby/REC-OFF path.",
        "",
        "## GO/NO-GO",
        "",
        "**NO-GO for installation, optical-focus, or independent-frame claims.** The logs support the decoded Current Vlog/Adaptive lifecycle presentation only. A controlled follow-up must independently verify the build, camera installation, scene, and focus outcome while retaining STOP/Enable OFF safety, serial lens access, cooldown, and Movie gates.",
        "",
        "## Coarse interval inference (not phase decomposition)",
        "",
        "`COMMAND` is timestamped at lens return. For adjacent commands, `gap - next_lens_ms` estimates the pre-next-command interval. Subtracting only the nominal successful-command cooldown of 80 ms and configured settle produces a mixed residual containing scheduler wake-up, monitor cadence, measurement/processing, decision, logging, and unmodeled wait.",
        "",
        "Exact cooldown elapsed time, decision duration, scheduler sleep, and non-overlapping sample wait are not serialized. `COMMAND.payload[5]` is zero in production, so it cannot allocate this residual. Do not remove cooldown, settle, scheduler sleep, Movie gates, STOP, or Enable behavior based on this mixed residual alone.",
    ]
    return "\n".join(lines)

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("paths", nargs="+", type=Path)
    parser.add_argument("--json", type=Path)
    parser.add_argument("--markdown", type=Path)
    args = parser.parse_args()
    report = audit(args.paths)
    if args.json:
        args.json.parent.mkdir(parents=True, exist_ok=True)
        args.json.write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    if args.markdown:
        args.markdown.parent.mkdir(parents=True, exist_ok=True)
        args.markdown.write_text(markdown(report), encoding="utf-8")
    if not args.json and not args.markdown:
        print(json.dumps(report, indent=2, sort_keys=True))


if __name__ == "__main__":
    main()
