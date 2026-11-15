# Phone BLE connection and dashboard integration

Design agreed on **2026-11-13**. The ELM snapshot feature and phone BLE transport
are implemented. Automatic phone-to-GW discovery and connection were confirmed
on hardware on **2026-11-13**; combined phone/ELM operation still needs validation.
See [phone setup, framing and transport selection](ble-phone-transport.md).
Transport selection was revised on **2026-11-14** to prefer Wi-Fi/UDP, with BLE
as fallback and background network recovery checks.
The app now has configurable dashboard pages and a private AA renderer. App/AA leases retain ELM for live passive acquisition. The general UDS wire service remains planned; its four-slot queue backend is prepared. See [live sessions](obd-live.md).

## Connection topology

```mermaid
flowchart LR
    App["Phone · eCMPilot / dashboard"] <-->|"Wi-Fi / UDP - preferred"| GW["Waveshare gateway"]
    App <-->|"BLE GATT - fallback"| GW
    GW <-->|"Wired · 125 kbit/s"| INFO["INFO CAN"]
    GW <-->|"BLE FFF0 · implemented"| ELM["ELM327 OBD adapter"]
    ELM <-->|"OBD pins 6/14 · 500 kbit/s"| HS["HSCAN"]
    GW <-->|"MQTT telemetry / refresh"| HA["Home Assistant"]
```

Away from the home network, the phone connects directly to GW over BLE.
This does not require joining the gateway's Wi-Fi AP and leaves the phone's
mobile internet connection available. Wi-Fi/UDP remains a supported transport
on a reachable local network and takes priority there. The app starts BLE only
after UDP fails, checks UDP in parallel every five seconds while on BLE, and
releases its BLE link after a successful return to UDP. ELM connects to the gateway for sampling, with GW
serializing its commands.

The BLE service carries application requests and data. Gateway web/OTA access
continues over Wi-Fi, and MQTT still needs an IP connection from GW to its broker.
The phone's mobile internet is not automatically shared with the gateway.

| Function | Current status |
| --- | --- |
| Phone-to-GW Wi-Fi/UDP | Implemented |
| GW-to-ELM BLE discovery and saved selection | Implemented; configured through the web or phone |
| Refresh-triggered passive HSCAN snapshots | Implemented; ten exact CAN IDs, 27 observations |
| One-shot battery-temperature UDS test | Implemented as a limited web diagnostic test |
| Phone-to-GW BLE GATT transport | Implemented; automatic discovery/connection confirmed on hardware on 2026-11-13; fallback when UDP is unreachable |
| General UDS service for the integrated dashboard | Planned |

The one-shot UDS test does not establish general ECU availability in all vehicle
power states. Vehicle replies, throughput and connection stability still need
validation for the dashboard workload.

## Application and gateway responsibilities

The app calls **gateway services**, including UDS reads. For a diagnostic read it
selects the ECU/addressing and DID, submits the request and receives response
data or a typed failure such as an ECU negative response, timeout or unavailable
adapter. Dashboard scheduling, metric definitions, value decoding and display can
remain in the app. The final UDS API schema is not specified here.

GW owns the complete adapter connection: BLE discovery/connect, GATT handles,
ELM initialization, AT commands, CAN filters/addressing, ISO-TP exchange through
the adapter, response matching, timeouts and cleanup. The phone does not manage
ELM commands or connect to the OBD adapter. The existing Android Dash direct
Classic/SPP adapter link is not the target transport for this integration.

Existing HSCAN observations continue through varstore to the app and HA. Their
units, validity and source ages remain independent of whether the phone uses
Wi-Fi or BLE. A general UDS result is a request-scoped response; its arrival
must not renew unrelated cached measurements.

## Shared BLE stack

The intended topology needs two simultaneous gateway connections:

- GW is a BLE **peripheral / GATT server** for the phone.
- GW is a BLE **central / GATT client** for ELM.

Both use one NimBLE host/controller. ESP-IDF 5.3.2 exposes concurrent connection
limits and both roles in its [Bluetooth configuration](https://docs.espressif.com/projects/esp-idf/en/v5.3.2/esp32s3/api-reference/kconfig.html#config-bt-nimble-max-connections).
Firmware now enables two connections and both roles, with four controller
activities for advertising, scanning and the links. Combined operation still
requires hardware validation.

A shared BLE manager controls stack lifetime. Completing an ELM snapshot releases
only that adapter operation/connection while preserving the phone link. The
host/controller stays initialized for advertising and both roles. Connection
lifetime and an individual diagnostic operation remain separate states.

Additional connection state, GATT services and buffers need a measured RAM
budget on the no-PSRAM board. Application queues and reassembly buffers should
be bounded and static or allocated once during initialization. Wi-Fi/MQTT stays
in its own task. Wi-Fi and BLE share the radio, so the combined workload needs
measurement under [ESP32-S3 coexistence](https://docs.espressif.com/projects/esp-idf/en/v5.3/esp32s3/api-guides/coexist.html).

## Serializing ELM operations

The ELM interpreter has one active command/filter configuration. Passive
snapshots and dashboard UDS operations therefore share one exclusive owner.
An app/AA lease now retains the OBD connection for repeated passive samples. Future UDS reads will share that owner with the samples. They must not
change CAN filters in the middle of a diagnostic exchange.

Session loss or inactivity releases ownership with a timeout, closes any
incomplete exchange and allows pending normal snapshots to resume. An ambiguous
vehicle action is queried by its existing correlation identity rather than
blindly replayed after a transport reconnect. BLE and UDP must share the same
gateway command dispatch, result tracking and duplicate suppression.

Connecting the phone starts passive live acquisition but does not wake the vehicle or start UDS polling. Existing explicit refresh/wake behavior stays separate
from transport connection. Phone framing, notifications and discovery by gateway
identity are implemented separately from ELM selection. Security pairing/bonding
and the general UDS API remain future work.
