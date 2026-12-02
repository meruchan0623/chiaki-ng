"""Offline tests; these never contact a running Chiaki instance."""

import argparse
import contextlib
import importlib.util
import io
import json
from pathlib import Path
import socket
import tempfile
import threading
import unittest
from unittest.mock import patch

SCRIPT = Path(__file__).resolve().parents[3] / "scripts" / "runtime-sweep.py"
SPEC = importlib.util.spec_from_file_location("runtime_sweep", SCRIPT)
sweep = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(sweep)


class Clock:
    value = 0

    def monotonic(self):
        return self.value

    def sleep(self, duration):
        self.value += duration


class FakeClient:
    def __init__(self, log_file, bitrate=50000, fail=False, pid_change=False, timeout=False,
                 generation_change=False):
        self.log_file, self.bitrate = log_file, bitrate
        self.calls = []
        self.generation = 1
        self.tick = 0
        self.fail, self.pid_change, self.timeout = fail, pid_change, timeout
        self.generation_change = generation_change

    def request(self, command, **fields):
        self.calls.append((command, fields))
        if command in ("apply", "reconnect"):
            self.generation += 1
            self.bitrate = fields.get("params", {}).get("bitrate_kbps", self.bitrate)
        if command != "status":
            return {"ok": True}
        self.tick += 1
        if self.fail and self.tick == 4:
            raise RuntimeError("simulated disconnect")
        if self.generation_change and self.tick == 4:
            self.generation += 1
        return {"ok": True, "pid": 43 if self.pid_change and self.tick >= 4 else 42,
                "connected": not (self.timeout and self.generation > 1), "reconnecting": False,
                "session_generation": self.generation,
                "configured_bitrate_kbps": self.bitrate,
                "active_request": {"bitrate_kbps": self.bitrate},
                "log_file": self.log_file if self.generation > 1 else self.log_file + ".old",
                "metrics": {"received_video_mbps": None if self.tick == 2 else 39.0,
                            "frames_lost": self.tick, "pipeline_dropped_frames": self.tick * 2}}


class SweepTest(unittest.TestCase):
    def test_statistics_and_counter_reset(self):
        self.assertEqual(sweep.aggregates([None, float("nan"), 1, 2, 3, 4])["mean"], 2.5)
        self.assertEqual(sweep.aggregates([None])["mean"], None)
        self.assertEqual(sweep.aggregates(range(1, 21))["p95"], 19)
        samples = [{"status": {"session_generation": 2, "metrics": {"frames_lost": value}}}
                   for value in (5, None, 8)]
        self.assertEqual(sweep.counter_delta(samples, "frames_lost"), 3)
        samples[-1]["status"]["session_generation"] = 3
        self.assertIsNone(sweep.counter_delta(samples, "frames_lost"))
        samples[-1]["status"]["session_generation"] = 2
        samples[-1]["status"]["metrics"]["frames_lost"] = 1
        self.assertIsNone(sweep.counter_delta(samples, "frames_lost"))

    def test_logs_are_counted_without_duplicate_fec_or_raw_text(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "session.log"
            path.write_text("[time] [E] FEC failed\n[time] [I] FEC failed, waiting for IDR frame\n"
                            "[time] [W] Video FEC failure, already waiting for requested IDR\n"
                            "[time] [W] Takion AV reorder timeout: skipping 3 missing packet(s)\n"
                            "[time] [W] Takion AV reorder timeout: skipping 2 missing packet(s)\n"
                            "[time] [I] FEC successful\nsecret account_id=private\n")
            counts = sweep.LogCounts(path)
            first = counts.poll()
            self.assertEqual(first["fec_failed"], 1)
            self.assertEqual(first["errors"], 1)
            self.assertEqual(first["fec_successful"], 1)
            self.assertEqual(first["reorder_timeouts"], 2)
            self.assertEqual(first["reorder_skipped_packets"], 5)
            self.assertEqual(counts.poll(), first)
            with path.open("a") as output:
                output.write("[time] [E] Failed to complete frame 42\n")
            self.assertEqual(counts.poll()["incomplete_frames"], 1)
            self.assertNotIn("private", json.dumps(counts.counts))
            with self.assertRaises(RuntimeError):
                sweep.resolve_log("basename.log")

    def run_fake_round(self, directory, **options):
        path = Path(directory) / "session.log"
        path.write_text("[time] [E] FEC failed\n")
        slow = options.pop("slow", False)
        client = FakeClient(str(path), **options)
        args = argparse.Namespace(output=Path(directory), warmup=1, seconds=2,
                                  reconnect_timeout=2, right_x=16000)
        process = unittest.mock.Mock()
        process.sample.return_value = {"cpu_percent": 20, "rss_bytes": 1024}
        clock = Clock()
        if slow:
            def delayed_sample():
                clock.value += 1.6
                return {"cpu_percent": 20, "rss_bytes": 1024}
            process.sample.side_effect = delayed_sample
        with patch.object(sweep.time, "monotonic", clock.monotonic), \
                patch.object(sweep.time, "sleep", clock.sleep), \
                contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            try:
                result = sweep.run_round(client, args, 50000, 1, 42, process)
            except RuntimeError as error:
                result = error
        return result, client, Path(directory) / "01_50000"

    def test_round_reconnects_and_preserves_null(self):
        with tempfile.TemporaryDirectory() as directory:
            result, client, output = self.run_fake_round(directory)
            self.assertTrue(result["complete"])
            self.assertIn(("reconnect", {}), client.calls)
            self.assertFalse(any(command == "apply" for command, _ in client.calls))
            self.assertEqual(result["stable"]["counter_delta"]["frames_lost"], 2)
            self.assertEqual(result["startup_log_counts"]["fec_failed"], 1)
            self.assertEqual(result["stable_log_delta"]["fec_failed"], 0)
            self.assertEqual(result["parameters"]["right_x"], 16000)
            self.assertEqual(result["lease_gap_count"], 0)
            self.assertEqual(result["controller_lease_intervals_seconds"]["max"], 1)
            rows = [json.loads(line) for line in (output / "samples.jsonl").read_text().splitlines()]
            self.assertIsNone(rows[0]["status"]["metrics"]["received_video_mbps"])
            self.assertTrue(all("timestamp" in row and "monotonic" in row for row in rows))
            self.assertEqual(client.calls[-1], ("controller", {"params": {
                "right_x": 0, "right_y": 0, "duration_ms": 1}}))

    def test_changed_bitrate_applies(self):
        with tempfile.TemporaryDirectory() as directory:
            result, client, _ = self.run_fake_round(directory, bitrate=40000)
            self.assertTrue(result["complete"])
            self.assertIn(("apply", {"params": {"bitrate_kbps": 50000}}), client.calls)

    def test_failure_resets_input_and_writes_partial_summary(self):
        with tempfile.TemporaryDirectory() as directory:
            result, client, output = self.run_fake_round(directory, fail=True)
            self.assertIsInstance(result, RuntimeError)
            self.assertFalse(json.loads((output / "summary.json").read_text())["complete"])
            self.assertEqual(client.calls[-1][1]["params"]["right_x"], 0)

    def test_pid_change_stops_without_controlling_replacement(self):
        with tempfile.TemporaryDirectory() as directory:
            result, client, _ = self.run_fake_round(directory, pid_change=True)
            self.assertIsInstance(result, RuntimeError)
            self.assertEqual(client.calls[-1][0], "status")

    def test_unexpected_second_reconnect_stops(self):
        with tempfile.TemporaryDirectory() as directory:
            result, _, _ = self.run_fake_round(directory, generation_change=True)
            self.assertIsInstance(result, RuntimeError)
            self.assertIn("session changed", str(result))

    def test_slow_sampling_marks_lease_gap(self):
        with tempfile.TemporaryDirectory() as directory:
            result, _, _ = self.run_fake_round(directory, slow=True)
            self.assertTrue(result["complete"])
            self.assertGreater(result["lease_gap_count"], 0)
            self.assertGreater(result["sample_intervals_seconds"]["max"], 1.5)

    def test_reconnect_timeout(self):
        with tempfile.TemporaryDirectory() as directory:
            result, _, output = self.run_fake_round(directory, timeout=True)
            self.assertIsInstance(result, RuntimeError)
            self.assertIn("timed out", str(result))
            self.assertFalse(json.loads((output / "summary.json").read_text())["complete"])

    def test_cli_rejects_invalid_durations_before_connecting(self):
        for name, value in [("warmup", "nan"), ("warmup", "-1"), ("seconds", "0"),
                            ("seconds", "inf"), ("reconnect-timeout", "0")]:
            with self.subTest(name=name, value=value), contextlib.redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit) as raised:
                    sweep.main(["--socket", "/unused", "--output", "/unused", "--" + name + "=" + value])
                self.assertEqual(raised.exception.code, 2)
        self.assertEqual(sweep.duration("0"), 0)

    def test_cpu_time_parser(self):
        self.assertAlmostEqual(sweep.cpu_seconds("1-02:03:04.5"), 93784.5)
        self.assertAlmostEqual(sweep.cpu_seconds("03:04.5"), 184.5)

    def test_unix_socket_protocol(self):
        with tempfile.TemporaryDirectory() as directory:
            path = str(Path(directory) / "control.sock")
            with socket.socket(socket.AF_UNIX) as listener:
                listener.bind(path)
                listener.listen(1)
                received = []

                def serve():
                    with listener.accept()[0] as connection:
                        with connection.makefile("rb") as stream:
                            received.append(json.loads(stream.readline()))
                        connection.sendall(b'{"ok":true,"pid":42}\n')

                worker = threading.Thread(target=serve)
                worker.start()
                result = sweep.Client(path, 1).request("status")
                worker.join(timeout=2)
                self.assertFalse(worker.is_alive())
                self.assertEqual(result["pid"], 42)
                self.assertEqual(received, [{"command": "status"}])


if __name__ == "__main__":
    unittest.main()
