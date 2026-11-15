# Phone BLE transport

Automatic phone-to-GW BLE discovery and connection were confirmed with a physical
Android phone and gateway on **2026-11-13**. Install both the updated firmware and
Android APK. General UDS services and dashboard integration remain planned.

## Setup and selection

Turn on the phone's Bluetooth. In **Settings / Connection**, select **Local
gateway**, tap **Allow Bluetooth & local network**, grant the requested
permissions and **Save & connect**. Discovery is automatic inside eCMPilot;
there is no separate GW scan button or system pairing step. Keep the saved
gateway identity and UDP address. No system Bluetooth PIN or bonding is used in this initial lab
transport; it carries unencrypted application requests like the existing protocol.

The app tries Wi-Fi/UDP first. While GW answers over the network, phone BLE
discovery and its connection stay stopped. If UDP is unavailable, the phone
starts BLE discovery, subscribes and checks the gateway identity with `info.get`.
Without a saved identity, first Bluetooth setup requires exactly one advertising
gateway during a five-second scan. With a saved identity, only that gateway matches.

While using BLE, the app probes Wi-Fi/UDP in parallel, waiting five seconds
between attempts. Each attempt uses a separate socket, the existing network
discovery/read timeouts and a passive `info.get`; no wake, refresh or vehicle
control is sent. Only a valid reply from the expected gateway qualifies the
network path for reuse. Failed or slow probes do not block BLE requests.
After recovery, the next application request uses UDP and, after its reply, stops
BLE discovery and releases the phone connection. An in-flight BLE exchange is
allowed to finish. The app stops probes and connections when its foreground
connection closes.

Polling and vehicle operations retain the existing protocol and models. Home shows
**Gateway connected via Bluetooth** while that transport is active. Opening a
connection does not wake the vehicle or start OBD sampling. Leaving the app releases
the link after the existing five-second foreground grace period.

If a UDP exchange fails, the exact original request, including its message and
correlation IDs, is retried through BLE. A failed BLE exchange can also use an
already recovered UDP connection with the same request. Both paths share duplicate suppression and retained
action receipts. An admitted sequence continues independently of its transport.
Other UDP and MQTT clients remain available. Bluetooth being off or permission
being denied does not prevent UDP use.

BLE works without joining the gateway AP and leaves phone mobile internet available.
Web/OTA still requires Wi-Fi; MQTT needs the gateway's own IP connection. The BLE
phone link does not provide internet tethering.

## Wire format

| Item | Value |
| --- | --- |
| Primary service | `8b17e6b0-7d63-4e5a-9b6f-30c6ec004b00` |
| Request characteristic | `8b17e6b0-7d63-4e5a-9b6f-30c6ec004b01`, write with response |
| Response characteristic | `8b17e6b0-7d63-4e5a-9b6f-30c6ec004b02`, notify; CCCD `2902` |
| Advertisement | Service UUID and manufacturer `FFFF` data containing six Wi-Fi STA MAC bytes |
| Scan-response name | `eCMPilot GW <last three Wi-Fi MAC bytes>` |
| Preferred ATT MTU | 185; MTU 23 is supported |
| JSON limit | 1024 bytes, unchanged from UDP |
| Fragment limit | 180 bytes including the 8-byte header |

Each packet starts with `version:u8=1`, `flags:u8` (START=1, END=2), `token:u16`,
`total:u16`, `offset:u16`, then message bytes. Integers are little endian. The
response echoes the token. Transport tokens do not replace JSON correlation IDs.

Fragments must be contiguous with matching token/length and correct boundary flags.
An incomplete frame expires after three seconds; a fresh START can replace it.
One exchange is admitted at a time per phone connection. Response notifications
are paced; fixed-pool backpressure retries the same fragment. An unsent response
expires after five seconds. Missing or malformed responses cause fallback using
the original request and never confirm an action themselves.

## Shared stack and memory

`gateway_io` serializes BLE, UDP and MQTT through the existing protocol/receipt
cache. NimBLE callbacks only assemble bounded frames. Application receive/transmit
buffers, framing state and task stacks are static. The SDK retains its own startup
allocations and bounded packet pools.

One NimBLE host/controller stays initialized: peripheral/GATT server for one phone,
central/GATT client for ELM. An ELM scan or snapshot releases only the adapter
connection. `elm.stack_active` describes an active ELM operation, not shared host
lifetime. Advertising continues without Wi-Fi while no phone is connected.

Connection capacity is two and controller activity capacity is four. Advertising
stops after the phone connects, reserving the other connection for ELM. Continuous
advertising changes idle RAM and power compared with the earlier on-demand stack.
Combined phone/ELM operation, heap headroom and current consumption still require
hardware validation. See the pinned
[ESP-IDF configuration](https://docs.espressif.com/projects/esp-idf/en/v5.3.2/esp32s3/api-reference/kconfig.html#config-bt-nimble-max-connections)
and [radio coexistence](https://docs.espressif.com/projects/esp-idf/en/v5.3/esp32s3/api-guides/coexist.html).

The general UDS API and diagnostic session arbitration are future work described
in [dashboard integration](ble-gateway-design.md).

## Validation

### Partial-request timeout race

On 2026-11-14, the phone reported intermittent GATT write error `14` after
successful discovery and data exchange. This is an ATT rejection; the phone
then closes its connection. It does not by itself indicate a radio-range issue.

The gateway contained an unsigned-time race: `gateway_io` captures its tick
before the BLE host can receive a newer fragment. Subtracting that fragment's
timestamp from the older tick wrapped and incorrectly expired the partial
request. The next fragment was then rejected. Expiry now ignores older ticks
and only discards incomplete messages after more than three elapsed seconds.
Host regression tests cover that interleaving, successful continuation, real
timeouts, and preservation of complete requests. Rejected writes now log their
admission/framing reason. The firmware is built; validating the effect on
intermittent disconnects requires installing it on the gateway.

The companion app also needs the live-OBD status parser fix: ELM operation `5`
must be accepted. That separate schema error previously caused reconnects
immediately after successful identification.

Host tests cover maximum-sized messages at MTU 23, framing errors/timeouts and
transaction-preserving transport selection. Firmware and Android builds pass.
Automatic discovery and phone-to-GW connection were confirmed on hardware on
2026-11-13. This confirmation does not establish vehicle action delivery, combined
phone/ELM operation or BLE/UDP failover. Remaining hardware checks:

1. With Wi-Fi unavailable on the phone, verify BLE connection and passive data
   polling while mobile internet remains available.
2. With local Wi-Fi available, verify UDP remains selected and phone BLE discovery
   stays stopped. Make UDP unavailable, verify BLE fallback, then restore UDP and
   verify background recovery and phone BLE release. Repeat a network failure to
   check that BLE discovery restarts.
3. Explicitly refresh the vehicle and verify that ELM sampling does not disconnect
   the phone. Record free heap while both links and MQTT are active.
4. Interrupt a connection during a vehicle request, then check that its existing
   correlation identity retrieves one action result without a second CAN sequence.

Connecting or reconnecting alone must not produce a vehicle wake/refresh frame.
