# Sentinel for QNX

On-device security & deadline watchdog agent for QNX 8.0 — QNX Global Hackathon
(Devpost, BlackBerry), category **Developer Tooling & Host Tools**.

## What it is

A small agent that runs **on** QNX 8.0 (QEMU for the demo) and watches the system
the way QNX itself is structured:

1. **Heartbeat watchdog via native IPC** — monitored processes register with the
   agent and must send heartbeat **pulses / messages** within their deadline.
   A missed deadline (hang, crash-loop, priority starvation) raises an alert
   with the offender's scheduling data.
2. **Integrity monitor** — periodic hashing of critical binaries/config; a
   tampered file is flagged with before/after hashes.
3. **`/dev/sentinel` resource manager** — status and alerts exposed as a QNX
   device file any local tool can read; a CLI client queries live state.
4. **Host companion (Python, `host/`)** — the agent streams JSON events
   over TCP to a small host service that renders a web dashboard + alert log,
   so judges see the product without touching QNX. Events are plain JSON
   (unsigned — see `qnx/DESIGN.md` open gap); the stream survives companion
   restarts via FIN-probe reconnect + ring replay.

## Why it scores

- **Technological Implementation / Best Use of QNX-specific Technologies
  ($3,500 bonus):** real resource manager, native message passing + pulses,
  real-time priorities/deadline semantics, `qcc` cross-build, custom IFS
  image packaging (`mkifs`).
- **Design:** complete product — on-target agent + CLI client + host dashboard.
- **Potential Impact:** ECU / medical / robotics fleets need exactly this:
  a watchdog that speaks the RTOS's own IPC language.
- **Innovation & AI Creativity:** deadline-miss diagnosis tied to scheduling
  state, not just "process died".
- **Best Codelab / Tutorial ($3,500 bonus):** the codelab doubles as a second
  entry — "Build your first QNX resource manager in an afternoon".

## Layout

```text
sentinel-qnx/
  README.md            this file
  LICENSE              MIT (required: public repo + detectable OSS license)
  host/                host companion — runs on Linux/macOS/Windows, no QNX needed
    sentinel_dashboard.py   TCP event receiver + web dashboard (stdlib only)
    event_schema.json       JSON event schema (agent <-> host contract)
  qnx/                 on-target QNX 8.0 code (built with SDP 8.0)
    DESIGN.md          design + build notes for the QNX-native half
    sentinel.c         agent: resource manager /dev/sentinel, watchdog, integrity
    sentinel-client.c  CLI client for live status/alerts
    demo-worker.c      demo process that pulses on time
    demo-crasher.c     demo process that stops pulsing (triggers alert)
    sentinel.conf      watched-file list for the integrity monitor
    sentinel.build     mkifs build file (the frozen D6 image definition)
    sentinel.ifs       frozen bootable QEMU image (22.8 MB, sha256 in FREEZE note)
    bin/               cross-built QNX binaries (sentinel, clients, demos)
  codelab/             tutorial (added during D7)
```

## Status (3 Dec 2026, 13:50 WIB — D1–D5 verified live, D6 frozen)

- Gate re-verified fresh 3 Dec: rules, prizes ($50,000), deadline
  **15 Dec 2026 14:00 ET = 16 Dec 2026 02:00 WIB**, QEMU allowed, Indonesia
  eligible — all unchanged from recon 27 Nov 2026.
- myQNX account + QNX Everywhere license (serial 911285-10507483) active;
  SDP 8.0 installed (`~/qnx800`, baseline 8.0.0.00141T202311271501L).
- **D1 resource manager + D2 pulse watchdog + D3 event stream + D4 integrity
  monitor + D5 dashboard — all verified live in QEMU** (guest pid 14036,
  companion serving 2 real events: 1 missed-deadline alert + 1 integrity
  mismatch). Boot gate: TCG, 512 MB, vtnet0 10.0.2.15.
- **D6 IFS final frozen 3 Dec 13:5x WIB** — `qnx/sentinel.ifs` sha256
  `d1dddd97fd2befe4ccf473b4e27cfef37dc919403ef5bb051f0e13f812b148f4`
  (the image the live guest is booted from). Build intermediates archived
  to `../archive-d6/`.
- **Repo publik tertahan identitas GitHub:** akun GitHub yang terhubung ke
  Muse saat ini hanya FindPump (identitas lama); repo wajib terbit atas nama
  @xthethemit (akun GitHub xthethemit sudah ada). Menunggu imam menautkan
  akun GitHub @xthethemit — sesudah itu repo didorong + submisi Devpost
  (akun Devpost @xthethemit juga belum dibuat).
- Build window: video demo <3 min + codelab (D7) berjalan; submisi final
  sebelum 16 Des 02:00 WIB. Detail per langkah: `../CHECKPOINT-2026-12-03.md`.

## Demo script (video < 3 min, all inside QEMU)

Boot → agent + two demo processes start → kill/hang one process → pulse
deadline fires → alert appears in `/dev/sentinel` output and on the host
dashboard → modify a watched binary → integrity alert with hashes.
Every beat visible without hardware.
