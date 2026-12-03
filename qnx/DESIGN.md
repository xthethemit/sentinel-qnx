# Sentinel for QNX — on-target design (QNX 8.0)

> Status 3 Des 2026 13:50 WIB: IMPLEMENTED + VERIFIED LIVE (QEMU TCG 512 MB).
> D1 resource manager, D2 pulse watchdog, D3 TCP event stream, D4 integrity
> monitor all proven end-to-end (see `../CHECKPOINT-2026-12-03.md`).
> Open gap: events are still plain JSON — the HMAC-SHA256 signing named
> below is NOT implemented yet.

## Components (all C, built with `qcc`)

### 1. `sentinel` — the agent (resource manager + watchdog)

- Attaches as a resource manager at **`/dev/sentinel`** (`resmgr_attach()`).
  Reading it returns a live status snapshot (registered processes, last
  heartbeat, open alerts); a `devctl()` call returns the alert list as JSON.
- Creates a channel (`ChannelCreate`) and a pulse handler: watched processes
  register with `MsgSend` (pid, deadline_ms, priority) and then send
  **pulses** (`MsgSendPulse`) as heartbeats. The agent arms a timer per
  registrant; a missed deadline raises an `alert` event with the offender's
  pid, configured deadline, miss duration, priority and last known thread
  state (read via `/proc/<pid>`).
- Integrity monitor thread: every 30 s SHA-256-hashes the watched file
  list (the agent binary itself, `/etc/sentinel.conf`, and the runtime
  tamper target `/dev/shmem/sentinel-test.conf`), and emits ONE
  `integrity` event per hash change (transition-only: expected = last
  seen hash, actual = new hash). A file absent at boot baselines as
  `"unreadable"`, so creating it later counts as a change. Hashing uses
  the SDP's libcrypto (fallback: bundled tiny-sha256.c if unavailable).
- Event stream: every event is newline-delimited JSON per
  `../host/event_schema.json`, sent over TCP to the host companion
  (default port 8765). HMAC-SHA256 signing is DESIGNED but NOT
  implemented (open gap). Delivery is resilient: the agent probes the
  socket for a peer FIN before each emit and reconnects when the
  companion restarted, retries a failed send once after reconnect, and
  buffers to the ring file (`/dev/shmem/sentinel-ring.log`) when the
  host is unreachable — the ring is flushed over TCP on the next
  (re)connect (at-least-once), so the demo survives a late host.

### 2. `sentinel-client` — CLI

- `sentinel-client status` — reads `/dev/sentinel`, prints the table.
- `sentinel-client watch <pid> <deadline_ms>` — registers a process.
- `sentinel-client alerts` — prints open alerts via `devctl()`.

### 3. Demo processes (for the video)

- `demo-worker` — registers with a 500 ms deadline, pulses on schedule,
  stops pulsing on `SIGUSR1` (simulated hang).
- `demo-crasher` — registers, then exits without deregistering (simulated
  crash-loop).

## Build & packaging

- Toolchain: `qcc -V gcc_ntoaarch64le` (QEMU aarch64 `virt` target,
  matching the SensorHub precedent) or `gcc_ntox86_64` if the x86_64
  quick-start image is used instead — decide at first boot.
- Image: custom IFS via `mkifs` (small build file, ~256 MB guest), or the
  QNX Quick Start Target Image for QEMU scaled down to **1 vCPU / 512 MB
  RAM** — the VM has no `/dev/kvm`, so QEMU runs in TCG; guest size
  discipline is mandatory (recon 27 Nov).
- Boot proof gate (day 1–2 of the build): QEMU guest boots, `sentinel`
  starts, `/dev/sentinel` readable. If TCG proves unusable for an
  interactive demo, pivot to the host-tool half only — do not discover
  this on day 6.

## What "QNX-native or don't submit" means here

The submission must contain a **real** resource manager and pulse /
message-passing design (above). A POSIX-only port is out of scope: it
would clear Stage One and score weakly on criterion 1 + the $3,500
QNX-specific bonus. If the resource manager cannot be made real inside
the window, the entry is parked, not submitted thin.

## Codelab (bonus $3,500)

"Build your first QNX resource manager in an afternoon" — the same
`/dev/sentinel` skeleton, step by step: `resmgr_attach`, `io_read` /
`devctl` handlers, pulses, `mkifs` packaging, QEMU boot. Written from
the real build, not from docs alone.
