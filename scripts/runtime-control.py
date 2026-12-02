#!/usr/bin/env python3
"""Send one local runtime-control request; JSON responses are printed unchanged."""

import argparse
import json
import math
import socket
import sys
import time

MAX_BYTES = 16 * 1024


def send_request(path, timeout, request):
    data = json.dumps(request, separators=(",", ":")).encode("utf-8") + b"\n"
    if len(data) > MAX_BYTES:
        raise ValueError("request exceeds 16 KiB")
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as connection:
        connection.settimeout(timeout)
        connection.connect(path)
        connection.sendall(data)
        with connection.makefile("rb") as stream:
            response_data = stream.readline(1024 * 1024 + 1)
        if not response_data.endswith(b"\n") or len(response_data) > 1024 * 1024:
            raise ValueError("missing or oversized response")
        response = json.loads(response_data)
        if not isinstance(response, dict):
            raise ValueError("response must be a JSON object")
    return response


def print_json(value):
    print(json.dumps(value, ensure_ascii=False), flush=True)


def read_logs(args):
    cursor = args.cursor
    pid = None
    deadline = time.monotonic() + args.seconds if args.seconds is not None else None
    while True:
        request = {"command": "logs", "topic": args.topic, "limit": args.limit,
                   "min_level": args.min_level}
        if cursor is not None:
            request["cursor"] = cursor
        response = send_request(args.socket, args.timeout, request)
        if response.get("ok") is not True:
            print_json(response)
            return 1
        entries, next_cursor, next_pid = response.get("entries"), response.get("next_cursor"), response.get("pid")
        if (not isinstance(entries, list) or any(not isinstance(entry, dict) for entry in entries)
                or type(next_cursor) is not int or next_cursor < 0 or type(next_pid) is not int or next_pid <= 0):
            raise ValueError("invalid logs response")
        if pid is not None and next_pid != pid:
            # A new process has its own sequence epoch. Re-read its tail without
            # applying the old process's cursor, even when that number is small.
            print_json({"type": "runtime_log_cursor", "pid": next_pid, "reset": True})
            pid, cursor = next_pid, None
            continue
        if not args.follow or response.get("gap") or response.get("reset") or response.get("truncated"):
            print_json({"type": "runtime_log_cursor", "pid": next_pid, "next_cursor": next_cursor,
                        "gap": bool(response.get("gap")), "reset": bool(response.get("reset")),
                        "truncated": bool(response.get("truncated"))})
        for entry in entries:
            print_json(dict(entry, pid=next_pid))
        pid, cursor = next_pid, next_cursor
        if not args.follow:
            return 0
        remaining = deadline - time.monotonic() if deadline is not None else None
        if remaining is not None and remaining <= 0:
            return 0
        time.sleep(min(.5, remaining) if remaining is not None else .5)
        if deadline is not None and time.monotonic() >= deadline:
            return 0


def json_object(value):
    try:
        result = json.loads(value)
    except ValueError as error:
        raise argparse.ArgumentTypeError(str(error)) from error
    if not isinstance(result, dict):
        raise argparse.ArgumentTypeError("expected a JSON object")
    return result


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--socket", required=True, help="absolute Unix socket path")
    parser.add_argument("--timeout", type=float, default=5.0, help="timeout in seconds")
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("status")
    commands.add_parser("reconnect")
    commands.add_parser("stop")
    commands.add_parser("apply").add_argument("params", type=json_object)
    commands.add_parser("connect").add_argument("index", type=int)
    commands.add_parser("controller").add_argument("params", type=json_object)
    commands.add_parser("mark").add_argument("label")
    diagnostics = commands.add_parser("diagnostics")
    diagnostics.add_argument("--seconds", type=int, default=60, help="detail lease, 0..120 seconds")
    logs = commands.add_parser("logs")
    logs.add_argument("--follow", action="store_true")
    logs.add_argument("--topic", choices=("all", "haptics", "network", "session", "video"), default="all")
    logs.add_argument("--cursor", type=int)
    logs.add_argument("--limit", type=int, default=100)
    logs.add_argument("--min-level", choices=("debug", "info", "warning", "error"), default="debug")
    logs.add_argument("--seconds", type=float, help="stop following after this duration")
    args = parser.parse_args(argv)
    if not math.isfinite(args.timeout) or args.timeout <= 0:
        parser.error("--timeout must be finite and positive")
    if args.command == "logs":
        if args.cursor is not None and not 0 <= args.cursor <= 9007199254740991:
            parser.error("--cursor must be a nonnegative safe integer")
        if not 1 <= args.limit <= 200:
            parser.error("--limit must be in 1..200")
        if args.seconds is not None and (not math.isfinite(args.seconds) or args.seconds <= 0 or not args.follow):
            parser.error("logs --seconds requires --follow and a finite positive duration")
    elif args.command == "diagnostics" and not 0 <= args.seconds <= 120:
        parser.error("diagnostics --seconds must be in 0..120")
    request = {"command": args.command}
    if args.command in ("apply", "controller"):
        request["params"] = args.params
    elif args.command == "connect":
        request["index"] = args.index
    elif args.command == "mark":
        request["label"] = args.label
    elif args.command == "diagnostics":
        request["seconds"] = args.seconds
    try:
        if args.command == "logs":
            return read_logs(args)
        response = send_request(args.socket, args.timeout, request)
        print_json(response)
        return 0 if response.get("ok") is True else 1
    except KeyboardInterrupt:
        return 130
    except (OSError, ValueError) as error:
        print("runtime-control: " + str(error), file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
