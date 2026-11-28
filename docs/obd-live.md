# App-owned live OBD session

The optional saved BLE ELM327 can remain connected while eCMPilot is open or an
Android Auto projection is active. The existing ELM process owns connection,
initialization and repeated passive acquisition. No extra firmware task is
created. MQTT and the phone BLE server retain their separate workers.

## Session protocol

`info.fields` advertises `obd_session`. Operation `obd.session` works over UDP
and the framed phone BLE transport through the existing request dispatcher.
Use the normal envelope, gateway/boot identities and correlation rules in
[UDP protocol](udp.md), with these arguments:

```json
{"session":"0123456789abcdef0123456789abcdef","sequence":1,"active":true}
```

Successful replies include `obd_session: true`. The phone renews every five
seconds with an increasing sequence; the lease lasts 30 seconds. `active:false`
closes it. A duplicate sequence with the same intent is idempotent and **does
not extend expiry**. Older sequences are rejected. Conflicting intent at the same
sequence returns `id_conflict`. Another client/session receives `session_busy`
while the current lease is live. This is ownership, not security authentication.

Boot identity rejects old traffic. Start a new session before the 32-bit sequence
wraps. Uptime/expiry use 64 bits. The app background grace allows a close request;
expiry covers process death or lost communication. `elm.live.requested` and
`elm.live.remaining_ms` expose lease status in varstore. Forcing these
observations cannot initiate a session. Leases do not survive reboot.

## ELM behavior

Connection and AT initialization are separate child protothreads. The live
operation uses the same [six receive windows](obd-sampling-plan.md) as one-shot
acquisition. Seven slow battery/thermal IDs share the selective `500/71C` mask;
`3A8`, `454`, `3CE`, `56E`, `3A8` follow as exact-ID windows. Each window ends
after the first frame of every requested ID or a two-second receive timeout.
Unavailable values do not prolong reception or refresh cached source ages.
`0x3A8` retains two independent samples per round. Diagnostic masks and received
counts retain the twelve logical slot bits, including both energy slots.
ELM command time is additional; energy differences have no age cutoff.
Stop/prompt handling
finishes before changing the filter. Data publishes into existing `obd.*`
varstore/HA observations as it arrives, retaining independent source ages.

The [energy meter](energy-meter.md) publishes extended totals through varstore
and `energy.get`. The previous usable energy sample is retained across pauses
and ELM reconnects. Every new sample adds the modulo difference regardless of age.

An inactive/expired lease is noticed during acquisition. Bounded cleanup stops
monitoring and disconnects ELM; the phone BLE host/link stays available. OTA,
network and power hand-offs block admission. Failed live operations use
exponential reconnect delays of 2 to 30 seconds while the lease remains active.
Unavailable ELM does not change a vehicle command result.

Refresh events during live acquisition coalesce into the running stream.
Without a session, the original one-shot refresh snapshot continues. The app
closes its lease and waits for cleanup before adapter scanning/saving. Independent
web requests still receive busy while ELM is owned.

Passive sampling does not wake the car or perform UDS reads. Sleeping producers
may yield no samples. Acquisition is sequential, not an atomic snapshot.
Combined phone BLE, ELM, Wi-Fi/MQTT and a full AA drive require device validation;
host tests do not establish radio throughput or measured RAM margin.

## Prepared diagnostic queue

`main/diagnostic_queue.*` is a pure-C, fixed-capacity backend with **four slots**.
It is tested but has no production queue instance, wire operation or ELM executor
yet. No automatic diagnostic request is introduced in this phase.

Requests carry a monotonic request ID, plan ID, TX/RX CAN IDs, 1–7 payload bytes
and timeout. Exactly one request can run. Results retain up to 64 bytes until
acknowledged; oversized replies are refused rather than truncated. Full queues
reject new work without evicting a response. Identical IDs deduplicate; changed
content conflicts. Cumulative ACK accepts only completed entries. Plan
cancellation completes queued work and lets a running exchange finish.
Counters start fresh per queue session before wrapping. Caller serialization
is required. All backend storage is fixed; there is no per-request allocation.

A later app scheduler can fill this queue without waiting one observation-poll
cycle between requests. A 100–200 ms result poll and interleaving one diagnostic
exchange with one passive sample are next-phase integration, not active behavior.

## Validation (2026-11-14)

The 408-test host suite passed, including expiry/renewal, duplicate and stale
session traffic, boot/ownership checks, passive admission, four-slot saturation,
retained responses, acknowledgment and cancellation. ESP32-S3 firmware compiled;
the image is 1,570,480 bytes, with 23% of the smallest OTA app partition free.
Firmware was not deployed by this validation run. Physical live sampling and
AA/phone/ELM/MQTT coexistence remain device checks.
