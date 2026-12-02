# Runtime control transport

Build and run the independent tests:

```sh
cmake -S test/gui/runtimecontrol -B /tmp/chiaki-runtimecontrol-test -DCMAKE_PREFIX_PATH=/opt/homebrew/opt/qt
cmake --build /tmp/chiaki-runtimecontrol-test
/tmp/chiaki-runtimecontrol-test/runtimecontrol_tests
python3 test/gui/runtimecontrol/test_cli.py
cmake -S test/gui/runtimecontrol/log -B /tmp/chiaki-runtimelog-test -DCMAKE_PREFIX_PATH=/opt/homebrew/opt/qt
cmake --build /tmp/chiaki-runtimelog-test
/tmp/chiaki-runtimelog-test/runtimelog_tests
```

The GUI integration constructs `RuntimeControlServer` on the GUI thread with a
handler returning a JSON object, then calls `start()` with the absolute path from
`CHIAKI_RUNTIME_CONTROL`. Without that variable the integration leaves the server
disabled. On failure, report `errorString()` without deleting the existing path.

```cpp
auto *control = new RuntimeControlServer(this,
    [this](const QJsonObject &request) { return handleRuntimeControl(request); });
if(!control->start(qEnvironmentVariable("CHIAKI_RUNTIME_CONTROL")))
    qWarning() << "Runtime control:" << control->errorString();
```

Example client commands after starting the GUI with the environment variable:

```sh
CHIAKI_RUNTIME_CONTROL=/tmp/chiaki-control.sock /path/to/chiaki
python3 scripts/runtime-control.py --socket /tmp/chiaki-control.sock status
python3 scripts/runtime-control.py --socket /tmp/chiaki-control.sock connect 0
python3 scripts/runtime-control.py --socket /tmp/chiaki-control.sock apply '{"bitrate_kbps":40000}'
python3 scripts/runtime-control.py --socket /tmp/chiaki-control.sock apply '{"video_preset":2,"audio_volume":100}'
python3 scripts/runtime-control.py --socket /tmp/chiaki-control.sock reconnect
python3 scripts/runtime-control.py --socket /tmp/chiaki-control.sock controller '{"right_x":16000,"right_y":0,"duration_ms":1500}'
python3 scripts/runtime-control.py --socket /tmp/chiaki-control.sock stop
python3 scripts/runtime-control.py --socket /tmp/chiaki-control.sock diagnostics --seconds 60
python3 scripts/runtime-control.py --socket /tmp/chiaki-control.sock mark both-click/start-shop
python3 scripts/runtime-control.py --socket /tmp/chiaki-control.sock logs --follow --topic all --min-level info --seconds 60
```

`apply` supports `bitrate_kbps` (5000..100000, local PS5), `video_preset`
(0 Fast, 1 Default, 2 HQ, 3 Spatial, 4 Advanced Spatial, 5 Custom), `audio_volume` (0..128), and `vulkan_deferred_swap` (boolean, live Vulkan swap mode). Changing the requested bitrate during a local PS5 stream
automatically causes a brief stream reconnect; the application PID stays the
same. Setting the bitrate to the current request does not reconnect. Video preset
and audio volume apply live. With no session, configuration is saved for the next
connection. The handler validates every field before changing the configuration.

`reconnect` explicitly reconnects an active local PS5 stream using the saved
configuration. `stop` stops the stream without closing the application.
`controller` applies a temporary right-stick input: `right_x` and `right_y` are
integers in -32767..32767, and `duration_ms` is 1..2000. The override expires
automatically. It requires a connected session.

`status` distinguishes saved configuration (`configured_bitrate_kbps`,
`video_preset`, `audio_volume`), the current stream request (`active_request`),
and observed values (`metrics`). Configured bitrate can already show the new
value while the old request is being replaced. `active_request` is present when
a session exists; it records requested bitrate, resolution, FPS and codec rather
than proving that rate was received. `metrics` is present only while connected;
its unavailable or invalid measurements are `null`, which does not mean zero.
Use `connected`, `reconnecting`, `session_generation`, and `last_error` to follow
the transition; unchanged `pid` confirms that the application did not restart.

Each connection accepts one UTF-8 JSON object ending in LF and emits one compact
JSON response ending in LF. Commands are `status`, `apply` with `params`,
`reconnect`, `stop`, `connect` with zero-based `index`, and `controller` with `params`.
The handler returns `{ "ok": true, ... }` on success or
`{ "ok": false, "error": "..." }` on failure. The client exits nonzero for a
failed request, invalid response, transport error, or timeout. No arbitrary command
or HTTP endpoint is exposed.

The server allows eight active clients, a 16 KiB request including LF, and a
three-second connection lifetime. Its Unix socket grants access only to its
owner. Existing sockets, files, and symlinks are refused; the service does not
remove stale sockets. Use a private directory when choosing a shared-system path.
The service closes and removes its own listener at destruction. This is a local
debugging channel: any process running as the same user can issue its commands.

The optional runtime log ring survives stream reconnects within the same process.
It holds at most 2048 entries and 2 MiB of encoded data; each entry is at most
4096 bytes. It is disabled by default and enabled only after successful control
socket startup. Session messages are redacted for the ring even when file-log
redaction is disabled. Structured haptics events contain bounded numeric fields,
enum labels, or byte arrays of at most 16 integers in 0..255; nested data is refused.
Protocol hexdump rows, raw JSON/array payloads and messages containing sensitive
key labels (including RP-Auth, RP-Did, skey and token) are replaced as whole
records with a fixed redaction notice at every severity. This conservative
filter applies only to the runtime ring; structured trigger-byte events remain
available for diagnostics.

`logs` accepts `--topic all|haptics|network|session|video`, `--min-level
debug|info|warning|error`, `--limit 1..200`, and an optional nonnegative `--cursor`.
Without a cursor it returns the latest matching entries. For resumable reads,
persist the `next_cursor` from its `runtime_log_cursor` JSON output and pass that
value on the next read. A cursor marks the last scanned entry, so it can advance
even when no entries match. `gap` reports evicted history, `truncated` reports
additional matches beyond the page size (or older matches omitted from a tail
read), and `reset` reports a cursor beyond the current sequence. The returned PID
identifies the process epoch. Each entry contains `seq`, UTC `timestamp`,
`monotonic_us`, `level`, `topic`, and a message or structured event.

`logs --follow` polls every 0.5 seconds, preserving its cursor across reconnects.
It emits one JSON object per entry and cursor metadata on gaps, truncation or
process reset. On a changed PID it starts from the new process's tail. The
optional `--seconds` must be finite and positive. A single read always emits
cursor metadata, including when its matching result is empty.

`mark` adds a session-topic marker. Use `--topic all` to correlate it with
haptics, or read `--topic session` separately. Markers accept only short lowercase
ASCII action labels separated by hyphens or slashes, up to 160 characters
(each slash-delimited segment at most 32 characters, at most five segments).
Control characters, numeric IDs, address-like text, long hex strings and pasted
credentials are rejected without reflecting the supplied text in the error.

`diagnostics --seconds 60` enables detailed events for a monotonic-clock lease.
The allowed range is 0..120 seconds; zero disables details immediately. Detailed
events are off by default and expire automatically. Reading logs does not enable
details. The CLI sends `logs`, `mark` with `label`, and `diagnostics` with `seconds`
as top-level request fields.

The corrected `metrics.content_fps` is an adaptive luma-content change estimate
over a full wall-clock second. It suppresses codec residuals using spatial block
features and a learned noise envelope; it replaces the old `presented_fps` swap
counter. Low confidence continues using the most recent trusted noise model or
the measured bootstrap envelope; it does not freeze the rate or fall back to
transport FPS. Startup and unsupported output report null. This is an estimate,
not an exact game-engine or panel-scanout counter. Pure chroma changes and very
small motion near compression noise remain limits.
