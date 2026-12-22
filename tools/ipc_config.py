#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Embedded SDV Lab
"""Validate an ipc configuration and resolve the operation mode of each receiver.

Checks, in order:
  1. JSON Schema (ipc/config/schema/ipc_config.schema.yaml).
  2. Cross references: cores, tasks, receivers, channel ids, cross-core only.
  3. Timing and capacity estimates per receiver and mode:
       polling   latency = polling.period_us + 2 * context_switch_us
       interrupt latency = isr_latency_us + context_switch_us
       interrupt rate    = sum of 1 / interval over doorbell channels (upper bound,
                           coalescing only lowers it)
       backlog           = floor(latency / interval) + 1 elements (>= burst_size)
  4. Mode resolution. A fixed mode must satisfy its channels; "auto" picks the
     mode that satisfies every channel with latency_margin_percent headroom and,
     for interrupt mode, stays within max_rate_hz. If both fit, auto_policy.prefer
     decides (polling by default: deterministic load, no inter-core interrupts).

Usage:
  ipc_config.py CONFIG.yaml [CONFIG.yaml ...] [--schema FILE] [--resolved-out FILE]
                [--strict] [--quiet]

Exit code: 0 if every file is valid (and, with --strict, has no warnings).
"""

from __future__ import annotations

import argparse
import json
import math
import sys
from dataclasses import asdict, dataclass, field
from pathlib import Path

import yaml
from jsonschema import Draft7Validator

DEFAULT_SCHEMA = Path(__file__).resolve().parent.parent / "config" / "schema" / "ipc_config.schema.yaml"

POLLING = "polling"
INTERRUPT = "interrupt"
AUTO = "auto"


@dataclass
class ChannelResult:
    name: str
    id: int
    requirement_us: int
    latency_us: int
    backlog: int
    capacity: int
    ok: bool


@dataclass
class ModeAssessment:
    mode: str
    feasible: bool
    reasons: list[str] = field(default_factory=list)
    channels: list[ChannelResult] = field(default_factory=list)
    interrupt_rate_hz: int = 0


@dataclass
class ReceiverResult:
    core: str
    requested_mode: str
    resolved_mode: str | None
    decision: str
    assessments: dict[str, ModeAssessment] = field(default_factory=dict)


@dataclass
class Report:
    path: str
    errors: list[str] = field(default_factory=list)
    warnings: list[str] = field(default_factory=list)
    receivers: list[ReceiverResult] = field(default_factory=list)

    @property
    def valid(self) -> bool:
        return not self.errors


# --------------------------------------------------------------------------- #
# Loading and schema validation
# --------------------------------------------------------------------------- #


def load_yaml(path: Path) -> dict:
    with open(path, "r", encoding="utf-8") as fh:
        return yaml.safe_load(fh)


def schema_errors(config: dict, schema: dict) -> list[str]:
    validator = Draft7Validator(schema)
    errors = []
    for err in sorted(validator.iter_errors(config), key=lambda e: list(e.absolute_path)):
        location = "/".join(str(p) for p in err.absolute_path) or "<root>"
        errors.append(f"schema: {location}: {err.message}")
    return errors


# --------------------------------------------------------------------------- #
# Estimates
# --------------------------------------------------------------------------- #


def channel_interval_us(channel: dict) -> int:
    traffic = channel["traffic"]
    if traffic["pattern"] == "periodic":
        return traffic["period_us"]
    return traffic["min_interarrival_us"]


def estimated_latency_us(mode: str, receiver: dict, platform: dict) -> int:
    if mode == POLLING:
        return receiver["polling"]["period_us"] + 2 * platform["context_switch_us"]
    return platform["isr_latency_us"] + platform["context_switch_us"]


def estimated_backlog(channel: dict, latency_us: int) -> int:
    count = latency_us // channel_interval_us(channel) + 1
    if channel["traffic"]["pattern"] == "burst":
        count = max(count, channel["traffic"].get("burst_size", 1))
    return count


def uses_doorbell(channel: dict) -> bool:
    return channel["detection"] in ("doorbell", "both")


def assess_mode(mode: str, receiver: dict, channels: list[dict], config: dict) -> ModeAssessment:
    platform = config["platform"]
    cores = {c["name"]: c for c in config["cores"]}
    margin = receiver.get("auto_policy", {}).get("latency_margin_percent", 20)
    result = ModeAssessment(mode=mode, feasible=True)

    block = receiver.get(mode)
    if block is None:
        result.feasible = False
        result.reasons.append(f"no '{mode}' block configured")
        return result

    if mode == POLLING:
        period = block["period_us"]
        if period < platform["tick_us"]:
            result.feasible = False
            result.reasons.append(
                f"polling period {period} us is below the timer tick {platform['tick_us']} us")
    else:
        if platform["interrupt_mechanism"] == "none":
            result.feasible = False
            result.reasons.append("platform has no inter-core interrupt (interrupt_mechanism: none)")
        core = cores.get(receiver["core"])
        if core is not None and not core["sgi_capable"]:
            result.feasible = False
            result.reasons.append(f"core '{receiver['core']}' cannot receive the inter-core interrupt")
        for ch in channels:
            if not uses_doorbell(ch):
                result.feasible = False
                result.reasons.append(
                    f"channel '{ch['name']}' uses pending_source only and never raises an interrupt")
        rate = 0.0
        for ch in channels:
            if uses_doorbell(ch):
                rate += 1_000_000.0 / channel_interval_us(ch)
        result.interrupt_rate_hz = int(math.ceil(rate))
        if result.interrupt_rate_hz > block["max_rate_hz"]:
            result.feasible = False
            result.reasons.append(
                f"interrupt rate up to {result.interrupt_rate_hz} Hz exceeds budget {block['max_rate_hz']} Hz")

    latency = estimated_latency_us(mode, receiver, platform)
    for ch in channels:
        with_margin = latency * (100 + margin) / 100.0
        latency_ok = with_margin <= ch["max_latency_us"]
        backlog = estimated_backlog(ch, latency)
        capacity = ch["buffer"]["capacity"]
        overwrite = ch["buffer"]["kind"] == "data_unit"
        buffer_ok = overwrite or backlog <= capacity
        if not latency_ok:
            result.feasible = False
            result.reasons.append(
                f"channel '{ch['name']}': latency {latency} us (+{margin}% margin) exceeds "
                f"requirement {ch['max_latency_us']} us")
        if not buffer_ok:
            result.feasible = False
            result.reasons.append(
                f"channel '{ch['name']}': up to {backlog} elements arrive within {latency} us, "
                f"buffer holds {capacity}")
        result.channels.append(
            ChannelResult(ch["name"], ch["id"], ch["max_latency_us"], latency, backlog, capacity,
                          latency_ok and buffer_ok))
    return result


# --------------------------------------------------------------------------- #
# Cross-reference checks
# --------------------------------------------------------------------------- #


def more_urgent(a: int, b: int, order: str) -> bool:
    return a > b if order == "higher_is_more_urgent" else a < b


def check_references(config: dict, report: Report) -> None:
    errors, warnings = report.errors, report.warnings

    core_names = [c["name"] for c in config["cores"]]
    core_ids = [c["id"] for c in config["cores"]]
    for dup in sorted({n for n in core_names if core_names.count(n) > 1}):
        errors.append(f"core name '{dup}' is not unique")
    for dup in sorted({i for i in core_ids if core_ids.count(i) > 1}):
        errors.append(f"core id {dup} is not unique")
    cores = set(core_names)

    if config["shared_memory"]["owner_core"] not in cores:
        errors.append(f"shared_memory.owner_core '{config['shared_memory']['owner_core']}' is not a core")

    tasks = {}
    for task in config["tasks"]:
        if task["name"] in tasks:
            errors.append(f"task name '{task['name']}' is not unique")
        tasks[task["name"]] = task
        if task["core"] not in cores:
            errors.append(f"task '{task['name']}' is on unknown core '{task['core']}'")

    receivers = {}
    for rx in config["receivers"]:
        if rx["core"] not in cores:
            errors.append(f"receiver on unknown core '{rx['core']}'")
        if rx["core"] in receivers:
            errors.append(f"core '{rx['core']}' has more than one receiver (one doorbell per core)")
        receivers[rx["core"]] = rx
        notifier = rx["notifier_task"]["name"]
        if notifier in tasks:
            errors.append(f"notifier task '{notifier}' is also declared as consumer task")

    channel_names = set()
    ids_per_receiver: dict[str, set[int]] = {}
    for ch in config["channels"]:
        name = ch["name"]
        if name in channel_names:
            errors.append(f"channel name '{name}' is not unique")
        channel_names.add(name)

        if ch["receiver"] not in receivers:
            errors.append(f"channel '{name}': core '{ch['receiver']}' has no receiver entry")
        used = ids_per_receiver.setdefault(ch["receiver"], set())
        if ch["id"] in used:
            errors.append(f"channel '{name}': id {ch['id']} already used on core '{ch['receiver']}'")
        used.add(ch["id"])

        for sender in ch["senders"]:
            if sender not in cores:
                errors.append(f"channel '{name}': unknown sender core '{sender}'")
            if sender == ch["receiver"]:
                errors.append(
                    f"channel '{name}': sender '{sender}' is the receiving core (ipc is cross-core only)")

        task = tasks.get(ch["consumer_task"])
        if task is None:
            errors.append(f"channel '{name}': unknown consumer task '{ch['consumer_task']}'")
        else:
            if task["core"] != ch["receiver"]:
                errors.append(
                    f"channel '{name}': consumer task '{task['name']}' runs on '{task['core']}', "
                    f"not on the receiving core '{ch['receiver']}'")
            rx = receivers.get(ch["receiver"])
            if rx is not None and not more_urgent(
                    rx["notifier_task"]["priority"], task["priority"], config["platform"]["priority_order"]):
                warnings.append(
                    f"channel '{name}': notifier task '{rx['notifier_task']['name']}' is not more urgent "
                    f"than consumer task '{task['name']}'")

        if ch["buffer"]["kind"] == "data_unit" and ch["buffer"]["capacity"] != 1:
            warnings.append(f"channel '{name}': a data_unit holds one value, capacity should be 1")

    for core in receivers:
        if core not in ids_per_receiver:
            warnings.append(f"receiver on core '{core}' has no channel")


# --------------------------------------------------------------------------- #
# Mode resolution
# --------------------------------------------------------------------------- #


def resolve_receivers(config: dict, report: Report) -> None:
    platform = config["platform"]
    for rx in config["receivers"]:
        channels = [ch for ch in config["channels"] if ch["receiver"] == rx["core"]]
        requested = rx["mode"]
        candidates = [POLLING, INTERRUPT] if requested == AUTO else [requested]
        result = ReceiverResult(core=rx["core"], requested_mode=requested, resolved_mode=None, decision="")
        for mode in candidates:
            result.assessments[mode] = assess_mode(mode, rx, channels, config)

        if requested != AUTO:
            assessment = result.assessments[requested]
            hard = [r for r in assessment.reasons if "interrupt rate" not in r]
            soft = [r for r in assessment.reasons if "interrupt rate" in r]
            for reason in hard:
                report.errors.append(f"receiver '{rx['core']}' ({requested}): {reason}")
            for reason in soft:
                report.warnings.append(f"receiver '{rx['core']}' ({requested}): {reason}")
            result.resolved_mode = requested if not hard else None
            result.decision = "fixed by configuration"
        else:
            prefer = rx.get("auto_policy", {}).get("prefer", POLLING)
            order = [prefer] + [m for m in (POLLING, INTERRUPT) if m != prefer]
            feasible = [m for m in order if result.assessments[m].feasible]
            if feasible:
                result.resolved_mode = feasible[0]
                if len(feasible) == 2:
                    result.decision = f"both modes fit, preferred {prefer}"
                else:
                    other = INTERRUPT if feasible[0] == POLLING else POLLING
                    result.decision = (f"{other} rejected: "
                                       + "; ".join(result.assessments[other].reasons))
            else:
                result.decision = "no mode satisfies the requirements"
                for mode in (POLLING, INTERRUPT):
                    for reason in result.assessments[mode].reasons:
                        report.errors.append(f"receiver '{rx['core']}' (auto, {mode}): {reason}")

        if result.resolved_mode == POLLING:
            period = rx["polling"]["period_us"]
            if period % platform["tick_us"] != 0:
                report.warnings.append(
                    f"receiver '{rx['core']}': polling period {period} us is not a multiple of the "
                    f"tick {platform['tick_us']} us")
        report.receivers.append(result)


# --------------------------------------------------------------------------- #
# Entry points
# --------------------------------------------------------------------------- #


def check_config(config: dict, schema: dict, path: str = "<memory>") -> Report:
    report = Report(path=path)
    report.errors.extend(schema_errors(config, schema))
    if report.errors:
        return report  # later checks rely on the schema
    check_references(config, report)
    if report.errors:
        return report
    resolve_receivers(config, report)
    return report


def print_report(report: Report, quiet: bool) -> None:
    status = "VALID" if report.valid else "INVALID"
    print(f"{report.path}: {status} ({len(report.errors)} errors, {len(report.warnings)} warnings)")
    for err in report.errors:
        print(f"  error:   {err}")
    for warn in report.warnings:
        print(f"  warning: {warn}")
    if quiet:
        return
    for rx in report.receivers:
        print(f"  receiver {rx.core}: requested {rx.requested_mode} -> "
              f"{rx.resolved_mode or 'unresolved'} ({rx.decision})")
        for mode, assessment in rx.assessments.items():
            rate = f", interrupt rate <= {assessment.interrupt_rate_hz} Hz" if mode == INTERRUPT else ""
            print(f"    {mode:<9} {'fits' if assessment.feasible else 'does not fit'}{rate}")
            for ch in assessment.channels:
                print(f"      {ch.name} (id {ch.id}): latency {ch.latency_us} us / requirement "
                      f"{ch.requirement_us} us, backlog {ch.backlog} / capacity {ch.capacity}"
                      f"{'' if ch.ok else '  <-- violated'}")


def resolved_summary(config: dict, report: Report) -> dict:
    modes = {rx.core: rx.resolved_mode for rx in report.receivers}
    return {
        "source": report.path,
        "receivers": [
            {"core": rx["core"], "mode": modes.get(rx["core"])} for rx in config["receivers"]
        ],
        "reports": [asdict(rx) for rx in report.receivers],
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("configs", nargs="+", type=Path, help="configuration files")
    parser.add_argument("--schema", type=Path, default=DEFAULT_SCHEMA, help="schema file")
    parser.add_argument("--resolved-out", type=Path, help="write resolved modes as JSON (single config)")
    parser.add_argument("--strict", action="store_true", help="treat warnings as errors")
    parser.add_argument("--quiet", action="store_true", help="only print errors and warnings")
    args = parser.parse_args(argv)

    if args.resolved_out and len(args.configs) != 1:
        parser.error("--resolved-out needs exactly one configuration")

    schema = load_yaml(args.schema)
    all_ok = True
    for path in args.configs:
        config = load_yaml(path)
        report = check_config(config, schema, str(path))
        print_report(report, args.quiet)
        ok = report.valid and not (args.strict and report.warnings)
        all_ok = all_ok and ok
        if args.resolved_out and report.valid:
            args.resolved_out.write_text(json.dumps(resolved_summary(config, report), indent=2), encoding="utf-8")
    return 0 if all_ok else 1


if __name__ == "__main__":
    sys.exit(main())
