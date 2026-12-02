"""Offline CLI protocol, failure, and timeout tests (no running GUI needed)."""

import json
import argparse
import contextlib
import importlib.util
import io
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import threading
import unittest
from unittest.mock import patch

CLI = Path(__file__).resolve().parents[3] / "scripts" / "runtime-control.py"
SPEC = importlib.util.spec_from_file_location("runtime_control", CLI)
control = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(control)


class CliTest(unittest.TestCase):
    def request(self, arguments, response):
        with tempfile.TemporaryDirectory() as directory:
            path = str(Path(directory) / "control.sock")
            with socket.socket(socket.AF_UNIX) as listener:
                listener.bind(path)
                listener.listen(1)
                received = []

                def serve():
                    with listener.accept()[0] as client:
                        with client.makefile("rb") as stream:
                            received.append(json.loads(stream.readline()))
                        client.sendall(response)

                worker = threading.Thread(target=serve)
                worker.start()
                result = subprocess.run(
                    [sys.executable, str(CLI), "--socket", path] + arguments,
                    capture_output=True, text=True, timeout=5,
                )
                worker.join(timeout=2)
                self.assertFalse(worker.is_alive())
                return result, received[0]

    def test_commands(self):
        for arguments, expected in [
            (["status"], {"command": "status"}),
            (["reconnect"], {"command": "reconnect"}),
            (["stop"], {"command": "stop"}),
            (["mark", "both-click/start-shop"], {"command": "mark", "label": "both-click/start-shop"}),
            (["diagnostics", "--seconds", "60"], {"command": "diagnostics", "seconds": 60}),
            (["connect", "2"], {"command": "connect", "index": 2}),
            (["apply", '{"bitrate_kbps":40000,"video_preset":2,"audio_volume":100}'],
             {"command": "apply", "params": {"bitrate_kbps": 40000, "video_preset": 2, "audio_volume": 100}}),
            (["controller", '{"right_x":16000,"right_y":0,"duration_ms":1500}'],
             {"command": "controller", "params": {"right_x": 16000, "right_y": 0, "duration_ms": 1500}}),
        ]:
            result, request = self.request(arguments, b'{"ok":true}\n')
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(request, expected)

    def test_failed_and_invalid_responses(self):
        for response in [b'{"ok":false,"error":"rejected"}\n', b'bad\n', b'[]\n', b'']:
            result, _ = self.request(["status"], response)
            self.assertNotEqual(result.returncode, 0)

    def test_invalid_params_and_missing_socket(self):
        for arguments in [["apply", "[]"], ["status"], ["apply", '{"large":"' + "x" * 16384 + '"}']]:
            result = subprocess.run(
                [sys.executable, str(CLI), "--socket", "/nonexistent/chiaki-control.sock"] + arguments,
                capture_output=True, text=True, timeout=5,
            )
            self.assertNotEqual(result.returncode, 0)

    def test_timeout(self):
        with tempfile.TemporaryDirectory() as directory:
            path = str(Path(directory) / "control.sock")
            with socket.socket(socket.AF_UNIX) as listener:
                listener.bind(path)
                listener.listen(1)
                result = subprocess.run(
                    [sys.executable, str(CLI), "--socket", path, "--timeout", "0.05", "status"],
                    capture_output=True, text=True, timeout=3,
                )
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("timed out", result.stderr)

    def test_invalid_timeout(self):
        for timeout in ["nan", "inf", "-inf", "0", "-1"]:
            with self.subTest(timeout=timeout):
                result = subprocess.run(
                    [sys.executable, str(CLI), "--socket", "/nonexistent/chiaki-control.sock",
                     "--timeout=" + timeout, "status"],
                    capture_output=True, text=True, timeout=3,
                )
                self.assertEqual(result.returncode, 2)
                self.assertIn("finite and positive", result.stderr)

    def test_logs_request_and_empty_cursor_metadata(self):
        response = {"ok": True, "pid": 42, "entries": [], "next_cursor": 12,
                    "gap": False, "reset": False, "truncated": False}
        result, request = self.request(
            ["logs", "--topic", "haptics", "--cursor", "8", "--limit", "20", "--min-level", "info"],
            json.dumps(response).encode() + b"\n")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(request, {"command": "logs", "topic": "haptics", "cursor": 8,
                                   "limit": 20, "min_level": "info"})
        metadata = json.loads(result.stdout)
        self.assertEqual(metadata["type"], "runtime_log_cursor")
        self.assertEqual(metadata["next_cursor"], 12)

    def test_follow_preserves_cursor_and_resets_process_epoch(self):
        clock = [0.0]
        requests = []
        responses = [
            {"ok": True, "pid": 42, "entries": [{"seq": 8}], "next_cursor": 8},
            {"ok": True, "pid": 43, "entries": [], "next_cursor": 3, "reset": True},
            {"ok": True, "pid": 43, "entries": [{"seq": 3}], "next_cursor": 3},
        ]

        def request(path, timeout, data):
            requests.append(data)
            return responses.pop(0)

        def sleep(seconds):
            clock[0] += seconds

        args = argparse.Namespace(socket="unused", timeout=1, cursor=7, follow=True,
                                  topic="all", limit=100, min_level="debug", seconds=1)
        output = io.StringIO()
        with patch.object(control, "send_request", request), \
                patch.object(control.time, "monotonic", lambda: clock[0]), \
                patch.object(control.time, "sleep", sleep), contextlib.redirect_stdout(output):
            self.assertEqual(control.read_logs(args), 0)
        self.assertEqual(requests[0]["cursor"], 7)
        self.assertEqual(requests[1]["cursor"], 8)
        self.assertNotIn("cursor", requests[2])
        rows = [json.loads(line) for line in output.getvalue().splitlines()]
        self.assertEqual(rows[0], {"seq": 8, "pid": 42})
        self.assertTrue(rows[1]["reset"])
        self.assertEqual(rows[2], {"seq": 3, "pid": 43})

    def test_invalid_log_options(self):
        for arguments in [["logs", "--cursor", "-1"], ["logs", "--limit", "201"],
                          ["logs", "--follow", "--seconds", "nan"], ["logs", "--seconds", "1"],
                          ["diagnostics", "--seconds", "121"], ["diagnostics", "--seconds", "-1"]]:
            with self.subTest(arguments=arguments), contextlib.redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit) as raised:
                    control.main(["--socket", "unused"] + arguments)
                self.assertEqual(raised.exception.code, 2)

    def test_invalid_logs_response(self):
        result, _ = self.request(["logs"], b'{"ok":true,"pid":42,"entries":[],"next_cursor":true}\n')
        self.assertNotEqual(result.returncode, 0)


if __name__ == "__main__":
    unittest.main()
