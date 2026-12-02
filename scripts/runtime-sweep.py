#!/usr/bin/env python3
"""Measure local runtime bitrate rounds without restarting Chiaki.

Example: python3 scripts/runtime-sweep.py --socket /tmp/chiaki-control.sock \
    --bitrates 50000,40000,30000 --warmup 20 --seconds 120 --output /tmp/sweep
Output contains numeric status samples and log counts, never log contents.
"""

import argparse
import datetime
import json
import math
from pathlib import Path
import re
import socket
import statistics
import subprocess
import sys
import time

METRICS = ("received_video_mbps", "received_video_fps", "target_video_mbps",
           "input_submit_ms", "frames_lost", "pipeline_dropped_frames",
           "local_frame_wait_ms", "frame_arrival_fps", "content_fps", "pending_video_frames")
COUNTERS = ("frames_lost", "pipeline_dropped_frames")
LOG_PATTERNS = {
    "errors": re.compile(r"\] \[E\] "),
    "fec_attempts": re.compile(r"Frame Processor received .*attempting FEC"),
    "fec_failed": re.compile(r"\] \[E\] FEC failed\s*$"),
    "fec_successful": re.compile(r"FEC successful"),
    "incomplete_frames": re.compile(r"Failed to complete frame \d+"),
    "decoder_drops": re.compile(r"AVCodec internal buffer is full, dropping a decoded frame to push new packet"),
    "late_av_drops": re.compile(r"Takion dropping AV packet with index"),
    "reorder_timeouts": re.compile(r"Takion AV reorder timeout: skipping \d+ missing packet"),
}


def finite(value):
    return isinstance(value, (int, float)) and not isinstance(value, bool) and math.isfinite(value)


def aggregates(values):
    values = sorted(value for value in values if finite(value))
    if not values:
        return {"count": 0, "mean": None, "min": None, "p95": None, "max": None}
    return {"count": len(values), "mean": statistics.mean(values), "min": values[0],
            "p95": values[max(0, math.ceil(len(values) * .95) - 1)], "max": values[-1]}


def counter_delta(samples, key):
    values = [(sample["status"].get("session_generation"), sample["status"].get("metrics", {}).get(key))
              for sample in samples]
    values = [(generation, value) for generation, value in values if finite(value)]
    if len(values) < 2 or len({generation for generation, _ in values}) != 1:
        return None
    if any(b[1] < a[1] for a, b in zip(values, values[1:])):
        return None
    return values[-1][1] - values[0][1]


class Client:
    def __init__(self, path, timeout):
        self.path, self.timeout = path, timeout

    def request(self, command, **fields):
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as connection:
            connection.settimeout(self.timeout)
            connection.connect(self.path)
            connection.sendall(json.dumps(dict(command=command, **fields)).encode() + b"\n")
            with connection.makefile("rb") as stream:
                data = stream.readline(1024 * 1024 + 1)
        if len(data) > 1024 * 1024 or not data.endswith(b"\n"):
            raise RuntimeError("Missing or oversized runtime response")
        response = json.loads(data)
        if not isinstance(response, dict) or response.get("ok") is not True:
            # Server error strings can contain environment details; do not persist them.
            raise RuntimeError("Runtime command rejected: " + command)
        return response


def resolve_log(value):
    if not value:
        return None
    path = Path(value)
    # SessionLog opens filename directly; CreateLogFilename returns an absolute
    # AppDataLocation/log path. Never guess a relative path using this CLI's cwd.
    if not path.is_absolute():
        raise RuntimeError("Expected absolute SessionLog path")
    return path


class LogCounts:
    def __init__(self, path):
        self.path, self.offset, self.partial = path, 0, b""
        self.counts = dict.fromkeys(LOG_PATTERNS, 0)
        self.counts["reorder_skipped_packets"] = 0
        self.available = False
        self.truncated = False

    def poll(self):
        if self.path is None:
            return dict(self.counts)
        try:
            with self.path.open("rb") as stream:
                stream.seek(self.offset)
                data = stream.read(4 * 1024 * 1024)
                self.offset = stream.tell()
                self.available = True
        except OSError:
            self.available = False
            return dict(self.counts)
        lines = (self.partial + data).split(b"\n")
        self.partial = lines.pop()
        if len(self.partial) > 65536:
            self.partial = b""
            self.truncated = True
        for line in lines:
            text = line.decode("utf-8", errors="replace")
            for key, pattern in LOG_PATTERNS.items():
                if pattern.search(text):
                    self.counts[key] += 1
            skipped = re.search(r"Takion AV reorder timeout: skipping (\d+) missing packet", text)
            if skipped:
                self.counts["reorder_skipped_packets"] += int(skipped.group(1))
        return dict(self.counts)


def cpu_seconds(value):
    days, _, clock = value.rpartition("-")
    parts = [float(part) for part in clock.split(":")]
    if len(parts) not in (2, 3):
        raise ValueError("Unexpected process CPU time")
    result = sum(part * 60 ** index for index, part in enumerate(reversed(parts)))
    return result + (int(days) * 86400 if days else 0)


class ProcessStats:
    def __init__(self, pid):
        self.pid, self.previous = pid, None

    def sample(self):
        try:
            result = subprocess.run(["ps", "-p", str(self.pid), "-o", "time=", "-o", "rss="],
                                    capture_output=True, text=True, timeout=2, check=True)
            cpu, rss = result.stdout.split()
            current = (time.monotonic(), cpu_seconds(cpu))
            percent = None
            if self.previous and current[0] > self.previous[0]:
                percent = max(0, 100 * (current[1] - self.previous[1]) / (current[0] - self.previous[0]))
            self.previous = current
            return {"cpu_percent": percent, "rss_bytes": int(rss) * 1024}
        except (OSError, ValueError, subprocess.SubprocessError):
            return {"cpu_percent": None, "rss_bytes": None}


def safe_status(status):
    out = {key: status.get(key) for key in ("pid", "connected", "reconnecting", "session_generation",
           "configured_bitrate_kbps", "video_preset", "audio_volume", "vulkan_deferred_swap", "window_exposed", "window_visible")}
    out["active_request"] = {key: status.get("active_request", {}).get(key)
                             for key in ("bitrate_kbps", "width", "height", "fps", "codec")}
    out["metrics"] = {key: value if finite(value) else None
                      for key in METRICS for value in [status.get("metrics", {}).get(key)]}
    return out


def validate_pid(status, pid):
    if status.get("pid") != pid:
        raise RuntimeError("Application PID changed; sweep stopped")


def summarize(samples):
    return {"samples": len(samples), "metrics": {
        key: aggregates(sample["status"]["metrics"].get(key) for sample in samples)
        for key in METRICS if key not in COUNTERS},
        "process": {key: aggregates(sample["process"].get(key) for sample in samples)
                    for key in ("cpu_percent", "rss_bytes")},
        "counter_delta": {key: counter_delta(samples, key) for key in COUNTERS}}


def run_round(client, args, bitrate, index, pid, process):
    directory = args.output / ("%02d_%d" % (index, bitrate))
    directory.mkdir()  # Refuse to overwrite prior evidence.
    samples = []
    logs = None
    stable_log_baseline = None
    started = time.monotonic()
    summary = {"bitrate_kbps": bitrate, "pid": pid, "complete": False,
               "parameters": {"right_x": args.right_x, "warmup_seconds": args.warmup,
                              "stable_seconds": args.seconds, "reconnect_timeout_seconds": args.reconnect_timeout},
               "log_count_units": "matching log lines except reorder_skipped_packets (sum of skipped N); not unique frames",
               "p95_method": "nearest rank; null values excluded",
               "drop_counter_scope": "pipeline combined upstream loss, decoder and render discard",
               "arrival_fps_scope": "inter-arrival burst rate, not presentation FPS",
               "content_fps_scope": "successful presented source-pixel changes per full wall-clock window; null unavailable"}
    try:
        before = client.request("status")
        validate_pid(before, pid)
        if not before.get("connected") or before.get("reconnecting"):
            raise RuntimeError("Round requires a connected idle session")
        generation = before.get("session_generation")
        old_log = before.get("log_file")
        if before.get("active_request", {}).get("bitrate_kbps") == bitrate:
            client.request("reconnect")
        else:
            client.request("apply", params={"bitrate_kbps": bitrate})
        connected_at = None
        connected_generation = None
        previous_lease = None
        next_tick = time.monotonic()
        with (directory / "samples.jsonl").open("x") as output:
            while True:
                status = client.request("status")
                now = time.monotonic()
                validate_pid(status, pid)
                ready = (status.get("connected") and not status.get("reconnecting") and
                         status.get("active_request", {}).get("bitrate_kbps") == bitrate and
                         status.get("session_generation") != generation)
                if connected_at is None:
                    if ready:
                        connected_at = now
                        connected_generation = status.get("session_generation")
                        log_path = resolve_log(status.get("log_file"))
                        if log_path and str(log_path) == old_log:
                            raise RuntimeError("Reconnect did not create an independent log")
                        logs = LogCounts(log_path)
                    elif now - started > args.reconnect_timeout:
                        raise RuntimeError("Reconnect timed out")
                elif not ready or status.get("session_generation") != connected_generation:
                    raise RuntimeError("Connection or session changed during measurement")
                phase = "connecting" if connected_at is None else (
                    "warmup" if now - connected_at < args.warmup else "stable")
                counts = logs.poll() if logs else None
                if phase == "stable" and stable_log_baseline is None:
                    stable_log_baseline = counts
                    summary["startup_log_counts"] = counts
                lease_interval = None
                if connected_at is not None:
                    lease_time = time.monotonic()
                    if previous_lease is not None:
                        lease_interval = lease_time - previous_lease
                    client.request("controller", params={"right_x": args.right_x, "right_y": 0, "duration_ms": 1500})
                    previous_lease = lease_time
                sample = {"timestamp": datetime.datetime.now(datetime.timezone.utc).isoformat(),
                          "monotonic": now, "elapsed_seconds": now - started, "phase": phase,
                          "controller_lease_interval_seconds": lease_interval,
                          "lease_gap": lease_interval is not None and lease_interval > 1.5,
                          "status": safe_status(status), "process": process.sample(), "log_counts": counts}
                output.write(json.dumps(sample, allow_nan=False) + "\n")
                output.flush()
                samples.append(sample)
                metric = sample["status"]["metrics"]
                print("%dk %s t=%.1fs mbps=%s fps=%s lost=%s drop=%s cpu=%s rss=%s" %
                      (bitrate // 1000, phase, now - started, metric["received_video_mbps"],
                       metric["received_video_fps"], metric["frames_lost"], metric["pipeline_dropped_frames"],
                       sample["process"]["cpu_percent"], sample["process"]["rss_bytes"]), flush=True)
                if connected_at is not None and now - connected_at >= args.warmup + args.seconds:
                    summary["complete"] = True
                    break
                next_tick += 1
                time.sleep(max(0, next_tick - time.monotonic()))
    finally:
        # Never leave leased input intentionally active after an error or Ctrl-C.
        try:
            status = client.request("status")
            validate_pid(status, pid)
            client.request("controller", params={"right_x": 0, "right_y": 0, "duration_ms": 1})
        except Exception:
            print("Input reset unavailable; the 1500 ms lease expires automatically", file=sys.stderr)
        summary["elapsed_seconds"] = time.monotonic() - started
        summary["controller_lease_intervals_seconds"] = aggregates(
            sample["controller_lease_interval_seconds"] for sample in samples)
        summary["lease_gap_count"] = sum(sample["lease_gap"] for sample in samples)
        summary["sample_intervals_seconds"] = aggregates(
            right["monotonic"] - left["monotonic"] for left, right in zip(samples, samples[1:]))
        summary["startup"] = summarize([sample for sample in samples if sample["phase"] != "stable"])
        summary["stable"] = summarize([sample for sample in samples if sample["phase"] == "stable"])
        if logs:
            final_counts = logs.poll()
            summary["log_file"] = str(logs.path) if logs.path else None
            summary["log_available"] = logs.available
            summary["log_truncated_lines"] = logs.truncated
            summary["total_log_counts"] = final_counts
            summary["stable_log_delta"] = ({key: final_counts[key] - stable_log_baseline[key]
                                             for key in final_counts} if stable_log_baseline else None)
        (directory / "summary.json").write_text(json.dumps(summary, indent=2, allow_nan=False) + "\n")
    return summary


def duration(value):
    number = float(value)
    if not math.isfinite(number) or number < 0:
        raise argparse.ArgumentTypeError("expected a finite nonnegative duration")
    return number


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--socket", required=True)
    parser.add_argument("--bitrates", default="50000,40000,30000")
    parser.add_argument("--warmup", type=duration, default=20)
    parser.add_argument("--seconds", type=duration, default=120)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--right-x", type=int, default=16000)
    parser.add_argument("--reconnect-timeout", type=duration, default=45)
    parser.add_argument("--request-timeout", type=duration, default=3)
    args = parser.parse_args(argv)
    try:
        bitrates = [int(value) for value in args.bitrates.split(",")]
    except ValueError:
        parser.error("--bitrates must be comma-separated integers")
    if not bitrates or any(value < 5000 or value > 100000 for value in bitrates):
        parser.error("bitrates must be in 5000..100000")
    if min(args.seconds, args.reconnect_timeout, args.request_timeout) <= 0:
        parser.error("seconds and timeouts must be positive")
    if not -32767 <= args.right_x <= 32767:
        parser.error("--right-x must be in -32767..32767")
    try:
        args.output.mkdir(parents=True, exist_ok=True)
        client = Client(args.socket, args.request_timeout)
        initial = client.request("status")
        pid = initial.get("pid")
        if not isinstance(pid, int) or pid <= 0:
            raise RuntimeError("Missing application PID")
        process = ProcessStats(pid)
        for index, bitrate in enumerate(bitrates, 1):
            run_round(client, args, bitrate, index, pid, process)
        return 0
    except KeyboardInterrupt:
        print("Sweep interrupted", file=sys.stderr)
        return 130
    except (OSError, ValueError, RuntimeError) as error:
        print("Sweep failed: " + str(error), file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
