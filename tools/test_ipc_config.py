# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Embedded SDV Lab
"""Unit tests of ipc_config.py: schema, cross references and mode resolution."""

from __future__ import annotations

import copy
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import ipc_config  # noqa: E402

IPC_DIR = Path(__file__).resolve().parent.parent
EXAMPLES = IPC_DIR / "config" / "examples"
SCHEMA = ipc_config.load_yaml(ipc_config.DEFAULT_SCHEMA)

BASE = {
    "version": 1,
    "platform": {
        "name": "test",
        "interrupt_mechanism": "gic_sgi",
        "tick_us": 1000,
        "isr_latency_us": 20,
        "context_switch_us": 10,
        "priority_order": "higher_is_more_urgent",
    },
    "shared_memory": {"section": ".ipc_shared", "owner_core": "c0", "cache_policy": "non_cached"},
    "cores": [
        {"name": "c0", "id": 0, "sgi_capable": True},
        {"name": "c1", "id": 1, "sgi_capable": True},
    ],
    "tasks": [{"name": "consumer", "core": "c0", "priority": 2}],
    "receivers": [
        {
            "core": "c0",
            "mode": "auto",
            "notifier_task": {"name": "notifier", "priority": 5},
            "polling": {"period_us": 1000},
            "interrupt": {"line": 3, "priority": 1, "max_rate_hz": 5000},
        }
    ],
    "channels": [
        {
            "name": "speed",
            "id": 0,
            "receiver": "c0",
            "senders": ["c1"],
            "consumer_task": "consumer",
            "detection": "doorbell",
            "traffic": {"pattern": "periodic", "period_us": 10000},
            "max_latency_us": 5000,
            "buffer": {"kind": "queue", "capacity": 4},
        }
    ],
}


def check(cfg: dict) -> ipc_config.Report:
    return ipc_config.check_config(cfg, SCHEMA)


def base() -> dict:
    return copy.deepcopy(BASE)


def resolved(report: ipc_config.Report, core: str = "c0") -> str | None:
    return next(rx.resolved_mode for rx in report.receivers if rx.core == core)


class SampleConfigTest(unittest.TestCase):
    EXPECTED = {
        "ipc_demo_polling.yaml": "polling",
        "ipc_demo_polling_source.yaml": "polling",
        "ipc_demo_interrupt.yaml": "interrupt",
        "ipc_demo_auto.yaml": "interrupt",
    }

    def test_samples_are_valid_and_resolve_as_documented(self):
        found = sorted(p.name for p in EXAMPLES.glob("*.yaml"))
        self.assertEqual(sorted(self.EXPECTED), found)
        for name, mode in self.EXPECTED.items():
            with self.subTest(sample=name):
                cfg = ipc_config.load_yaml(EXAMPLES / name)
                report = ipc_config.check_config(cfg, SCHEMA, name)
                self.assertEqual([], report.errors)
                self.assertEqual([], report.warnings)
                self.assertEqual(mode, resolved(report, cfg["receivers"][0]["core"]))


class SchemaTest(unittest.TestCase):
    def test_base_is_valid(self):
        self.assertTrue(check(base()).valid)

    def test_polling_mode_requires_polling_block(self):
        cfg = base()
        cfg["receivers"][0]["mode"] = "polling"
        del cfg["receivers"][0]["polling"]
        self.assertTrue(any("schema" in e and "polling" in e for e in check(cfg).errors))

    def test_channel_id_range(self):
        cfg = base()
        cfg["channels"][0]["id"] = 32
        self.assertTrue(any(e.startswith("schema: channels/0/id") for e in check(cfg).errors))

    def test_pending_source_detection_requires_function(self):
        cfg = base()
        cfg["channels"][0]["detection"] = "pending_source"
        self.assertTrue(any("pending_source" in e for e in check(cfg).errors))

    def test_unknown_key_is_rejected(self):
        cfg = base()
        cfg["platform"]["speed"] = 1
        self.assertFalse(check(cfg).valid)


class ReferenceTest(unittest.TestCase):
    def test_sender_on_receiving_core_is_rejected(self):
        cfg = base()
        cfg["channels"][0]["senders"] = ["c0"]
        self.assertTrue(any("cross-core only" in e for e in check(cfg).errors))

    def test_consumer_task_must_run_on_receiving_core(self):
        cfg = base()
        cfg["tasks"][0]["core"] = "c1"
        self.assertTrue(any("not on the receiving core" in e for e in check(cfg).errors))

    def test_duplicate_channel_id_on_one_core(self):
        cfg = base()
        extra = copy.deepcopy(cfg["channels"][0])
        extra["name"] = "torque"
        cfg["channels"].append(extra)
        self.assertTrue(any("already used" in e for e in check(cfg).errors))

    def test_channel_without_receiver_entry(self):
        cfg = base()
        cfg["channels"][0]["receiver"] = "c1"
        cfg["channels"][0]["senders"] = ["c0"]
        cfg["tasks"][0]["core"] = "c1"
        self.assertTrue(any("has no receiver entry" in e for e in check(cfg).errors))

    def test_notifier_less_urgent_than_consumer_warns(self):
        cfg = base()
        cfg["receivers"][0]["notifier_task"]["priority"] = 1
        report = check(cfg)
        self.assertTrue(report.valid)
        self.assertTrue(any("not more urgent" in w for w in report.warnings))

    def test_priority_order_is_respected(self):
        cfg = base()
        cfg["platform"]["priority_order"] = "lower_is_more_urgent"
        cfg["receivers"][0]["notifier_task"]["priority"] = 1
        self.assertEqual([], check(cfg).warnings)


class ModeResolutionTest(unittest.TestCase):
    def test_auto_prefers_polling_when_both_fit(self):
        report = check(base())
        self.assertEqual("polling", resolved(report))
        self.assertIn("both modes fit", report.receivers[0].decision)

    def test_auto_prefer_interrupt(self):
        cfg = base()
        cfg["receivers"][0]["auto_policy"] = {"prefer": "interrupt"}
        self.assertEqual("interrupt", resolved(check(cfg)))

    def test_auto_selects_interrupt_for_tight_latency(self):
        cfg = base()
        cfg["channels"][0]["max_latency_us"] = 500
        self.assertEqual("interrupt", resolved(check(cfg)))

    def test_auto_selects_polling_without_interrupt_hardware(self):
        cfg = base()
        cfg["platform"]["interrupt_mechanism"] = "none"
        cfg["receivers"][0]["auto_policy"] = {"prefer": "interrupt"}
        self.assertEqual("polling", resolved(check(cfg)))

    def test_auto_selects_polling_when_interrupt_rate_exceeds_budget(self):
        cfg = base()
        cfg["channels"][0]["traffic"] = {"pattern": "periodic", "period_us": 100}  # 10 kHz
        cfg["channels"][0]["buffer"]["capacity"] = 32
        cfg["receivers"][0]["auto_policy"] = {"prefer": "interrupt"}
        report = check(cfg)
        self.assertEqual("polling", resolved(report))
        self.assertIn("exceeds budget", report.receivers[0].decision)

    def test_auto_fails_when_no_mode_fits(self):
        cfg = base()
        cfg["channels"][0]["traffic"] = {"pattern": "periodic", "period_us": 100}
        cfg["channels"][0]["max_latency_us"] = 500
        cfg["channels"][0]["buffer"]["capacity"] = 32
        report = check(cfg)
        self.assertFalse(report.valid)
        self.assertIsNone(resolved(report))

    def test_pending_source_channel_excludes_interrupt(self):
        cfg = base()
        cfg["channels"][0]["detection"] = "pending_source"
        cfg["channels"][0]["pending_source"] = {"function": "queue_has_data"}
        cfg["receivers"][0]["auto_policy"] = {"prefer": "interrupt"}
        self.assertEqual("polling", resolved(check(cfg)))

        cfg["receivers"][0]["mode"] = "interrupt"
        self.assertTrue(any("never raises an interrupt" in e for e in check(cfg).errors))

    def test_fixed_polling_latency_violation_is_error(self):
        cfg = base()
        cfg["receivers"][0]["mode"] = "polling"
        cfg["channels"][0]["max_latency_us"] = 1000
        self.assertTrue(any("exceeds requirement" in e for e in check(cfg).errors))

    def test_fixed_interrupt_rate_over_budget_is_warning(self):
        cfg = base()
        cfg["receivers"][0]["mode"] = "interrupt"
        cfg["channels"][0]["traffic"] = {"pattern": "periodic", "period_us": 100}
        report = check(cfg)
        self.assertTrue(report.valid)
        self.assertTrue(any("exceeds budget" in w for w in report.warnings))

    def test_fixed_interrupt_needs_capable_core(self):
        cfg = base()
        cfg["receivers"][0]["mode"] = "interrupt"
        cfg["cores"][0]["sgi_capable"] = False
        self.assertTrue(any("cannot receive" in e for e in check(cfg).errors))

    def test_polling_period_below_tick_is_error(self):
        cfg = base()
        cfg["receivers"][0]["mode"] = "polling"
        cfg["receivers"][0]["polling"]["period_us"] = 500
        self.assertTrue(any("below the timer tick" in e for e in check(cfg).errors))

    def test_polling_period_not_multiple_of_tick_warns(self):
        cfg = base()
        cfg["receivers"][0]["mode"] = "polling"
        cfg["receivers"][0]["polling"]["period_us"] = 1500
        report = check(cfg)
        self.assertTrue(report.valid)
        self.assertTrue(any("not a multiple" in w for w in report.warnings))

    def test_buffer_overflow_is_detected(self):
        cfg = base()
        cfg["receivers"][0]["mode"] = "polling"
        cfg["channels"][0]["traffic"] = {"pattern": "burst", "min_interarrival_us": 50, "burst_size": 8}
        cfg["channels"][0]["buffer"]["capacity"] = 4
        self.assertTrue(any("buffer holds 4" in e for e in check(cfg).errors))

    def test_data_unit_overwrite_is_not_overflow(self):
        cfg = base()
        cfg["receivers"][0]["mode"] = "polling"
        cfg["channels"][0]["traffic"] = {"pattern": "periodic", "period_us": 100}
        cfg["channels"][0]["buffer"] = {"kind": "data_unit", "capacity": 1}
        self.assertTrue(check(cfg).valid)


class CommandLineTest(unittest.TestCase):
    def test_exit_codes(self):
        self.assertEqual(0, ipc_config.main([str(EXAMPLES / "ipc_demo_auto.yaml"), "--quiet"]))


if __name__ == "__main__":
    unittest.main()
