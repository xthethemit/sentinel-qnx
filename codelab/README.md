# Codelab — Build your first QNX resource manager in an afternoon

> Companion to **Sentinel for QNX** (QNX Global Hackathon, Devpost).
> Everything below was done for real while building Sentinel — the commands,
> the boot log lines and the failure modes are from the actual build on
> 3 Dec 2026, not from the docs alone. The finished project is at
> <https://github.com/xthethemit/sentinel-qnx>.
>
> Time: about one afternoon. You will end with a resource manager at
> `/dev/sentinel` that watches processes via QNX-native pulses, flags a
> missed deadline, hashes watched files, and streams JSON events to a host
> dashboard — all running on QNX 8.0 under QEMU, no hardware needed.

## What you will learn

- `resmgr_attach()` — exposing a device file (`/dev/sentinel`) any local
  tool can read.
- `ChannelCreate()` + `MsgSendPulse()` — native QNX message passing and
  pulses as heartbeats with deadlines.
- `devctl()` — a control channel for the alert list.
- `mkifs` — packaging a bootable QNX image (IFS) for QEMU.
- The two traps that cost this build the most time (see §7).

## Prerequisites

- A Linux host (this build used Ubuntu 24.04, x86_64).
- **QNX SDP 8.0**, free via QNX Everywhere: create a myQNX account,
  accept the Development License Agreement, and install the SDP 8.0
  baseline with QNX Software Center. No other download works — the SDP
  is only distributed through Software Center once the license is on
  your account. (Allow up to an hour for the license to land; ours took
  minutes.)
- **QEMU** (`qemu-system-x86_64`, 8.x) on the host.
- Python 3 on the host (the companion is stdlib-only).
- This repo cloned: `git clone https://github.com/xthethemit/sentinel-qnx`

## 0. Set up the toolchain

```sh
source ~/qnx800/qnxsdp-env.sh   # adjust to your SDP install path
qcc -V gcc_ntox86_64 --version  # sanity check: the cross-compiler answers
```

`qnxsdp-env.sh` sets `QNX_HOST`, `QNX_TARGET` and the include path.
Everything below assumes it is sourced in your shell.

## 1. The agent: a resource manager at `/dev/sentinel`

Open `qnx/sentinel.c`. The skeleton you need is three calls:

```c
/* 1. A channel for messages and pulses from watched processes. */
int chid = ChannelCreate(0);

/* 2. Attach as a resource manager so /dev/sentinel exists. */
resmgr_attr_t attr;
memset(&attr, 0, sizeof(attr));
resmgr_attach(dpp, &attr, "/dev/sentinel", _FTYPE_ANY, 0, ...);
```

Watched processes register with `MsgSend()` (pid, deadline in ms,
priority) and then heartbeat with `MsgSendPulse()`. The agent arms one
timer per registrant; when a timer fires before the next pulse, the agent
raises an `alert` event carrying the pid, the configured deadline, how
long it was missed by, and the priority. The offender's last thread state
is read from `/proc/<pid>`.

Two more threads complete the agent:

- **Integrity monitor** — every 30 s it SHA-256-hashes the watched file
  list (`qnx/sentinel.conf`): the agent binary itself, the config, and
  the runtime tamper target `/dev/shmem/sentinel-test.conf`. It emits
  ONE `integrity` event per hash *change* (transition-only), so a steady
  state stays silent. A file absent at boot baselines as `"unreadable"`,
  so creating it later counts as a change.
- **Event stream** — every event is newline-delimited JSON (schema:
  `host/event_schema.json`) sent over TCP to the host companion
  (default port 8765, host `10.0.2.2` under QEMU user networking,
  overridable with `SENTINEL_HOST`). Delivery is resilient: the agent
  probes the socket for a peer FIN before each emit and reconnects when
  the companion restarts, retries a failed send once after reconnect,
  and buffers to a ring file (`/dev/shmem/sentinel-ring.log`) while the
  host is unreachable — the ring is flushed over TCP on the next
  (re)connect, so no event is lost to a late host.

> Honest gap: the events are **plain JSON, unsigned**. HMAC-SHA256
> signing was designed (see `qnx/DESIGN.md`) but is not implemented
> in this build.

## 2. The client: `sentinel-client`

`qnx/sentinel-client.c` is the CLI that talks to the device file:

```sh
sentinel-client status               # live table from /dev/sentinel
sentinel-client watch <pid> <deadline_ms>
sentinel-client alerts               # open alerts via devctl(), as JSON
```

## 3. Build it

```sh
cd qnx
qcc -V gcc_ntox86_64 -o bin/sentinel sentinel.c -lsocket
qcc -V gcc_ntox86_64 -o bin/sentinel-client sentinel-client.c
qcc -V gcc_ntox86_64 -o bin/demo-worker demo-worker.c
qcc -V gcc_ntox86_64 -o bin/demo-crasher demo-crasher.c
```

Notes from the real build:

- `sentinel` needs **`-lsocket`** — without it the link fails with
  undefined references to `socket`, `connect`, `setsockopt`. The other
  three binaries link without it. (Verified 3 Dec 2026: the four
  commands above link cleanly against SDP 8.0 baseline
  8.0.0.00141T202311271501L.)
- `demo-worker` registers with a 500 ms deadline and pulses every
  250 ms; it stops pulsing on `SIGUSR1` (simulated hang).
  `demo-crasher` registers, then exits without deregistering
  (simulated crash-loop). Both are started automatically by the boot
  script — you do not need to launch them by hand.

## 4. Package the boot image

```sh
mkifs -v sentinel.build sentinel.ifs
```

`qnx/sentinel.build` is the whole image definition: multiboot layout,
`startup-x86`, `pci-server` + `io-sock` for networking, the agent, and
the two demo processes. The build takes seconds and produces a ~22.8 MB
`sentinel.ifs`. A rebuild produces a functionally identical image; the
sha256 differs per build because the linker embeds a fresh BuildID each
time — that is expected, not a failure.

## 5. Boot it in QEMU

```sh
qemu-system-x86_64 -cpu max -m 512 -smp 1 -kernel sentinel.ifs \
  -netdev user,id=net0 -device virtio-net-pci,netdev=net0 \
  -display none -vga std \
  -monitor unix:qemu-mon.sock,server,nowait \
  -serial unix:qemu-ser.sock,server,nowait
```

Then attach to the serial console (the guest shell lives there).
You should see, verbatim from the real boot:

```text
Sentinel for QNX — booting (x86_64 QEMU, TCG)
sentinel up — /dev/sentinel readable
```

Notes:

- **`-cpu max` is mandatory.** The multiboot stub needs a CPU with
  XSAVE; the default `qemu64` CPU hangs the boot. (Found the hard way.)
- **512 MB, 1 vCPU, TCG** — the host here had no `/dev/kvm`, so QEMU
  runs in TCG. Keep the guest small; guest size discipline is mandatory.
- The guest gets `10.0.2.15` (static) and reaches the host companion
  at `10.0.2.2` through QEMU user networking.

## 6. Run the host companion and watch the demo

On the host, from the repo root:

```sh
python3 host/sentinel_dashboard.py
# TCP event receiver on :8765, dashboard on http://127.0.0.1:8080
```

Back on the guest serial console:

```sh
sentinel-client status
```

Expected (real output from the 3 Dec 2026 run):

```text
pid=8202 deadline_ms=500 priority=5 last_pulse_ms_ago=188 ok
pid=8203 deadline_ms=1000 priority=3 last_pulse_ms_ago=100829 ALERT
watch files: 3
```

- `demo-worker` (pid 8202) is healthy — pulsing on time.
- `demo-crasher` (pid 8203) registered and exited without deregistering,
  so its deadline fired and it sits in **ALERT**.

Now trigger the integrity monitor on the guest:

```sh
echo "tampered-v1" > /dev/shmem/sentinel-test.conf
```

Within one 30 s cycle the dashboard shows an `integrity` event with
the path, the expected hash (`"unreadable"` — the file did not exist at
boot) and the actual SHA-256 — exactly one event, not one per cycle.

Check the dashboard (`http://127.0.0.1:8080`): **Alerts: 1,
Integrity mismatches: 1**. Open `sentinel-client alerts` on the guest
for the same alert as JSON.

## 7. The two traps (read before you debug)

**Trap 1 — `pci-server` exits 164 (`PCI_ERR_NO_MODULE`), no network.**
`pci-server` `dlopen()`s its hardware module by **bare name**
(`pci_hw-Intel_x86.so`), so the directory holding the modules must be
on the loader path. Our image had every module present and `ldd` clean,
yet `pci-server` died silently — because `/lib/dll/pci` was not in
`LD_LIBRARY_PATH`. The fix is one line in the `procnto` bootstrap of
`sentinel.build`:

```text
LD_LIBRARY_PATH=/proc/boot:/lib:/usr/lib:/lib/dll:/lib/dll/pci
```

The mkqnximage reference image never hits this because its modules land
flat in `/proc/boot`, which is already on the loader path. If you
restructure the image layout, keep the loader path in mind first.

**Trap 2 — `io-sock` needs `/dev/random` first.**
Start the `random` service and `waitfor /dev/random` before `io-sock`,
or networking fails with `Cannot open /dev/random`. The `sentinel.build`
boot script already orders this correctly — do not reorder it.

## 8. Where to go next

- Read `qnx/DESIGN.md` for the full design (pulse protocol, integrity
  transitions, the ring-file replay scheme).
- Read `qnx/sentinel.c` with the design beside it — the code is small
  enough to read in one sitting, and every mechanism above maps to one
  function.
- Extend it: register a process of your own with `sentinel-client
  watch`, add a file to `sentinel.conf`, or point `SENTINEL_HOST` at a
  companion on another machine.
- The demo video (`video/` in the project folder, 150 s) shows the
  whole flow — boot, missed deadline, integrity tamper, dashboard —
  if you want to see the end state before you build it.

## Provenance

Built and verified live 3 Dec 2026 (QEMU TCG, 512 MB, guest pid 14036):
D1 resource manager + D2 pulse watchdog + D3 event stream + D4 integrity
monitor + D5 dashboard all demonstrated end-to-end; D6 IFS frozen
(`qnx/sentinel.ifs`, sha256
`d1dddd97fd2befe4ccf473b4e27cfef37dc919403ef5bb051f0e13f812b148f4`).
Video demo 150 s (< 180 s limit). The codelab's build commands were
re-verified by a clean rebuild the same day.
