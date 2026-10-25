#!/usr/bin/env python3
"""Self-test of scripts/session_replay.py: the mapping and comparison, `--dry-run`, and (when the
simulator is built) a replay that passes and one that must fail. Run via `make script-test`."""

from __future__ import annotations

import contextlib
import importlib.util
import io
import json
import sys
import tempfile
import unittest
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "scripts"))
_spec = importlib.util.spec_from_file_location("session_replay", ROOT / "scripts" / "session_replay.py")
replay = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(replay)

SESSIONS = ROOT / "tests" / "corpus" / "sessions"
GFSK = {"radio": 0, "profiles": {"gfsk_raw": True}}
DUAL = [{"radio": 0, "profiles": {"ieee802154_oqpsk_250k": True}}, {"radio": 1, "profiles": {"gfsk_raw": True}}]


class Mapping(unittest.TestCase):
    def test_a_recorded_gfsk_radio_0_is_the_simulators_radio_1(self):
        self.assertEqual(replay.radio_map([GFSK], DUAL), {0: 1})

    def test_a_dual_band_recording_maps_to_itself(self):
        self.assertEqual(replay.radio_map(DUAL, DUAL), {0: 0, 1: 1})

    def test_a_profile_the_simulator_lacks_is_refused(self):
        with self.assertRaises(ValueError):
            replay.radio_map([GFSK], DUAL[:1])

    def test_remapping_leaves_the_device_scope_alone(self):
        command = {"fields": {"radio": 255, "params": []}}
        self.assertEqual(replay.remapped(command, {0: 1})["radio"], 255)
        self.assertEqual(replay.remapped({"fields": {"radio": 0}}, {0: 1})["radio"], 1)


class VersionRule(unittest.TestCase):
    def test_a_recording_of_the_hosts_version_plays(self):
        self.assertIsNone(replay.refused_by_version({"protocol": replay.bridle.PROTO_VERSION}))

    def test_a_recording_of_another_version_is_refused_with_both_versions_named(self):
        reason = replay.refused_by_version({"protocol": "0.1"})
        self.assertIn("0.1", reason)
        self.assertIn(replay.bridle.PROTO_VERSION, reason)

    def test_every_committed_recording_plays(self):
        for path in replay.DEFAULT_SESSIONS:
            self.assertIsNone(replay.refused_by_version(yaml.safe_load(path.read_text())), path.name)

    def test_a_refused_recording_is_skipped_by_name_and_counted(self):
        with tempfile.TemporaryDirectory() as tmp:
            old = Path(tmp) / "old.yaml"
            old.write_text(yaml.safe_dump({"protocol": "0.1", "header": {}, "messages": []}))
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                code = replay.main(["session_replay.py", str(old)])
            self.assertEqual(code, 0)
            self.assertIn("old.yaml: SKIPPED", out.getvalue())
            self.assertIn("skipped: 1 (old.yaml)", out.getvalue())


class Comparison(unittest.TestCase):
    command = {"msg_type": "tx", "seq": 3}

    def _msg(self, name, **fields):
        return replay.conformance.Message(name, 3, {"cmd_seq": 3, **fields}, 0.0)

    def test_the_same_kind_of_answer_matches(self):
        self.assertEqual(replay.compare(self.command, [{"msg_type": "tx_done"}], [self._msg("tx_done")]), [])

    def test_an_error_where_the_recording_has_tx_done_is_reported(self):
        problems = replay.compare(self.command, [{"msg_type": "tx_done"}], [self._msg("error")])
        self.assertEqual(len(problems), 1)
        self.assertIn("answered ['error'], recorded ['tx_done']", problems[0])

    def test_different_applied_values_are_reported(self):
        recorded = {"msg_type": "params_ack", "fields": {"applied": [{"id": "rx_bw_hz", "value": 117300}]}}
        ours = self._msg("params_ack", applied=[{"id": "rx_bw_hz", "value": 156200}])
        problems = replay.compare({"msg_type": "set_params", "seq": 3}, [recorded], [ours])
        self.assertEqual(len(problems), 1)
        self.assertIn("applied", problems[0])


class Corpus(unittest.TestCase):
    def test_the_corpus_holds_the_four_868_sessions(self):
        self.assertEqual(sorted(p.stem for p in SESSIONS.glob("*.yaml")),
                         ["bridle_868_boot_configure_dual_band", "bridle_868_exchange_execute_challenge",
                          "bridle_868_exchange_long_preamble", "bridle_868_hardware_phantom_exchanges"])

    def test_dry_run_lists_every_host_command_and_opens_nothing(self):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            self.assertEqual(replay.main(["session_replay.py", "--dry-run"]), 0)
        lines = [json.loads(line) for line in out.getvalue().splitlines()]
        self.assertTrue(lines)
        self.assertEqual({line["file"] for line in lines}, {p.name for p in SESSIONS.glob("*.yaml")})
        self.assertIn("tx", {line["msg"] for line in lines})

    def test_a_session_replays_into_the_simulator_and_a_changed_one_does_not(self):
        if not replay.DEFAULT_SIM.exists():
            self.skipTest("the simulator is not built (make sim)")
        sim = [str(replay.DEFAULT_SIM)]
        path = SESSIONS / "bridle_868_exchange_long_preamble.yaml"
        self.assertEqual(replay.replay(path, sim), [])
        recording = yaml.safe_load(path.read_text())
        for message in recording["messages"]:  # the recording says the first tx was refused
            if message["msg_type"] == "tx_done":
                message["msg_type"], message["fields"] = "error", {"cmd_seq": message["fields"]["cmd_seq"]}
                break
        with tempfile.TemporaryDirectory() as tmp:
            changed = Path(tmp) / "changed.yaml"
            changed.write_text(yaml.safe_dump(recording))
            self.assertTrue(replay.replay(changed, sim))


if __name__ == "__main__":
    unittest.main()
