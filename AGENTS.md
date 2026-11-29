# Agent guide: eCMPilot Gateway

## Scope and starting work

This file applies to this repository. Read `README.md`, inspect `git status --short`,
and consult the current feature guide before editing. Preserve uncommitted work
and original captures. Follow the user's requested scope, especially analysis-only
work. Ordinary inspection/builds are distinct from flashing, resets, changing
settings, waking the car or transmitting CAN requests; do not perform those live
actions unless included in the authorized task.

Use Czech with the user when they do; source comments, UI and documentation are
English. Keep current behavior in feature docs and `CHANGELOG.md`; research/evidence
belongs in `docs/research/`. Avoid experiment diaries in the main guides. Distinguish
source-defined mappings, hypotheses, host-tested code and vehicle validation.
Companion app is `../ecmpilot` (commonly `C:/work/bev/ecmpilot`). Check both sides
when changing units, wire fields or behavior. Preserve third-party licenses.

## Hardware and ownership

- ESP-IDF 5.3.2, ESP32-S3, Waveshare ESP32-S3-RS485-CAN single-CAN board.
  Installed profile is INFO CAN, 125 kbit/s; optional HSCAN profile is separate.
  Check `sdkconfig.defaults`, active build configuration and `main/can_config.h`.
  Do not confuse this with the older powertrain inline-GW project or other boards.
- GPIO15 TX / GPIO16 RX. Wiring/electrical facts are in
  `docs/hardware/vehicle-wiring.md`; never infer CAN H/L from connector colour alone.
- PSRAM is disabled. Internal RAM and largest free blocks are important constraints.
- CPU1 `TaskCan` owns the CAN driver. RX decoders publish observations to varstore;
  serialized vehicle-control protothreads submit requests through its mailbox.
  Web, phone, HA and ELM code must not create independent CAN-driver paths.
- `main/process_data.*` defines variables; `components/varstore` provides values,
  validity, timestamps and independent Force overlays. Raw physical observations
  must be used for automatic vehicle decisions; Force is not physical evidence.
- `main/vehicle_control.c` owns wake/refresh/charge/preconditioning sequences;
  `charge_schedule.c`, `auto_refresh.c`, `low_power.c` implement GW-owned policies.
- `main/udp_protocol.c` is shared by phone UDP/BLE and relevant HA operations;
  `ble_gateway.cpp` is the phone transport. `elm327.cpp` is the sole ELM owner,
  `elm327.c` its settings/status API, `elm_protocol.c` the bounded parser,
  `obd_snapshot.c` passive acquisition/decoding, `obd_energy.c` counter extension.
- `ha_bridge.c`, `ha_telemetry.c`, `json_writer.c`, `mqtt_fixed_outbox.c` own MQTT;
  `web.c` / `web/index.html` the web interface; `gvret.*` diagnostic streaming.

## Memory, concurrency and failure isolation

Prefer static/fixed-capacity buffers and bounded queues. Heap allocations during
initialization, retained for component lifetime, are acceptable. Avoid recurring
allocation/free cycles and large cJSON trees in telemetry/diagnostics; stream or
serialize into caller-owned storage. SDK BLE/network internals may still allocate;
do not claim the firmware is entirely heap-free. Keep MQTT and ELM independent.
Read `docs/mqtt-memory.md`, `docs/network-sockets.md`, `docs/testing.md` and actual
stack high-water marks before changing memory budgets. Keep the console REPL and
optional CAN alert worker source available without casually re-enabling tasks.

ELM is an optional source, not a dependency of INFO controls, automation, MQTT or
phone-GW connectivity. Bound operations/retries and back off on failure. Preserve
old observations with their original ages. Release the adapter connection without
resetting the shared GW BLE host or dropping the phone link. OTA has priority over
ELM activity; adapter state must not block a firmware upload. Report stage/command,
write completion, response length and timeout separately from a quiet CAN bus;
avoid per-frame/BLE/Wi-Fi info log spam. Phone OBD fault notices are separate from
vehicle command receipts. No blind reset loop or new recovery policy by assumption.

## CAN, protocol and automation invariants

- Opening/reading the app is passive. App/AA leases start passive ELM acquisition,
  not vehicle wake. Explicit Refresh or enabled GW automation owns wake behavior.
- Driver submission (`ESP_OK`) and GVRET TX echo are not vehicle acceptance.
  Complete actions from the appropriate fresh raw readback. Preserve correlation,
  idempotency, bounded timeouts and transport-independent receipt handling.
- Invalid source values invalidate only their signal. Keep other packet fields
  usable; cache reads must not renew timestamps. Preserve units through varstore,
  JSON, app and HA; change DBC/generator/decoder/tests together when applicable.
- Phone prefers Wi-Fi/UDP, falls back to BLE, and probes UDP while on BLE.
  Do not alter this priority as part of an unrelated gateway/ELM change.
- Schedules use the car's floating calendar/time from INFO CAN, extrapolated with
  monotonic time. No NTP, phone timezone or automatic DST adjustment.
- Charging scheduler may claim only actual charging in immediate native mode.
  Recheck after refresh and before the first mode TX. Already manually delayed
  charging must never become a scheduler-owned pause. Resume only its own pause;
  explicit charge mode/time edits relinquish ownership, as do observed external
  changes. A matching mode acknowledgement alone is not proof charging was paused.
  Preserve disabled-slot filtering and the ownership-journal migration described
  in `docs/off-peak-charging.md`; no legacy record may create an unsolicited resume.
- SOC limiter and native delayed charging are distinct features. Preserve native
  time/reserved bits. `docs/can-requests.md` is the main CAN action reference.
  Refresh updated local data but did not update cloud in the tested scenario;
  changing native start time did. Do not invent a cloud-ready/acknowledgement flag.

## Optional HSCAN and energy

Read `docs/obd-sampling-plan.md`, `docs/obd-live.md` and `docs/energy-meter.md`.
One-shot refresh acquisition and live app/AA leases share one ELM owner. Stop
`ATMA` with a space and wait for the prompt before configuring the next window.
A window completes when its requested frames arrive, even if a frame contains
unavailable values; decoder rejection must not force the whole timeout. Preserve
selective grouped masks and the two ordinary `0x3A8` samples per round. `0x3F4`
is deliberately excluded. Do not restore unrestricted traffic or special long
energy-monitor windows without a new requirement.

`0x3A8`: first counter is signed bidirectional Net; second/third are monotonic
Used/Recovered with full modulo range. Extend every usable sample from the prior
usable sample, without age/inferred-power cutoffs. Retain baselines across ELM
reconnects and invalid frames; unseen complete cycles cannot be reconstructed.
Raw byte 4 and relative SOC are research observations, not extra Wh counters.
Remaining energy `0x543` uses 43 Wh/raw; `0x5C3` current is signed 11-bit, 0.4 A/raw,
negative while charging. Do not infer heater/motor power from unvalidated fields.
GW keeps extended counters in RAM; deep distance history is phone-owned. Do not
introduce flash history writes. General queued UDS proxy execution remains planned.

## Build and verification

Run from this repository in an ESP-IDF environment:

```powershell
.\dev.ps1 build
.\dev.ps1 size
.\tests\run-varstore.ps1
.\tests\run-udp.ps1 -PythonPath python
# Focused native regression (run-udp also rebuilds the host libraries):
.\tests\run-udp.ps1 -PythonPath python -Modules test_charge_schedule,test_vehicle_control
node tests/web-ui.test.cjs
```

Consult `docs/testing.md` for feature-specific web/host checks and Python dependencies
in `tools/requirements-can.txt`. Host fixtures exercise production code without
opening CAN. Use relevant tests/builds for changes; hardware validation is separate.
Windows restricted-process fallback: activate IDF with `.\dev.ps1 -EnvironmentOnly`,
then `python tools/build_sequential.py`. It configures/rebuilds project units using
existing SDK objects; SDK/config changes require appropriate full rebuilding.

OTA artifact is `build/ecmpilot_gw.bin`. Check build profile, size/OTA partition fit
and current timestamps before handing it over. First installation/partition changes
require more than the app image. The user normally uploads GW firmware manually;
building does not authorize deployment. Report build/test/deployment status exactly.
Keep credentials, NVS dumps, generated builds and signing material out of Git.

## Local handoff checkpoint: 2026-11-29

Recheck current code/status before relying on these dated facts:
- The schedule ownership repair and version-2 journal migration were built and
  passed 126 focused host tests; no vehicle deployment/validation was performed
  as part of that repair. Intervals are retained; unsafe version-1 ownership is
  discarded. See `docs/off-peak-charging.md` and the new regression cases.
- Optional ELM fault reporting was added across GW and app; Play AA build 14 was
  prepared separately. Neither a local build nor a prepared AAB proves deployment.
- Known test ELM: public address `00:10:CC:4F:36:03`, service FFF0, notify FFF1,
  write FFF2; `ATI` -> ELM327 v1.5, `AT@1` -> ICSolution. ATZ and ATWS worked on a
  healthy adapter while BLE stayed connected. ATZ emitted an initial non-ASCII
  0xFC; ATWS did not. No BT-module reset command or cure for the multi-day hang
  is established. A prior notebook connection timed out and saw no live advert.
  Do not claim a PIC/BT-chip model from the identity string or UUIDs alone.
- Both repositories have pending uncommitted feature work; preserve it.
