# Refresh-triggered OBD snapshots

Implemented by the independent BLE/ELM process. Each completed phone, HA or
automatic `vehicle.refresh` sequence that actually submitted 0x394 generates one
snapshot event. CAN retries and duplicate network requests do not generate extra
snapshots. An INFO response timeout still permits passive sampling; a failed wake
or unsubmitted CAN request does not. Charge-mode preambles and preconditioning
commands are not separate snapshot triggers.

The owner connects directly to the saved BLE address, without scanning. For each
ID below it sets an exact `ATCRA` filter, starts `ATMA`, accepts the first usable
frame or waits at most two seconds, stops with a space and waits for the prompt.
Then it advances to the next ID. A missing/default frame does not abort the list.
Transport/protocol errors abort the session. Cleanup releases the BLE connection
and deinitializes the controller. No automatic UDS request or extra vehicle wake
is sent. The web has no separate passive/snapshot test sections; a refresh from the phone
is the normal sampling trigger. The manual snapshot API remains available for
transport diagnostics.

One operation owns the adapter. Refresh events coalesce into one pending event
while it is busy. With no saved adapter the event is consumed without connecting.
BLE failures are not retried indefinitely and cannot alter the INFO command's
result. Previous observations remain latched with their original per-field ages.
The snapshot is sequential, not one simultaneous vehicle measurement.

`OpenSession`, `InitializeElm`, `SampleCan` and `StopMonitor` are child
protothreads sharing the operation context countdown. Connection lifetime is
separate from sampling, leaving room for a future app lease and exclusive UDS
operations. Persistent leases and a generic UDS proxy are not implemented.
MQTT stays in its own task with fixed JSON/outbox storage. The BLE owner task,
host stack and event queue have static application storage; SDK BLE internals
still allocate during initialization/discovery.

All new source observations are grouped under `obd.*` in varstore. HA publishes
27 separately named `obd_*` observations and their individual ages. The displayed
readings were validated against vehicle observations on 2026-11-13; candidate
labels have been removed from runtime signals, the app and discovery. INFO remains the source of canonical SOC, charging
state and control decisions. On the INFO profile, usable OBD pack voltage also
feeds `battery.voltage_mv`; snapshot minimum temperature feeds `battery.min_mc`,
so the existing phone telemetry can consume these two fields. The separate
manual UDS source remains `elm.battery_min_mc`. No battery maximum temperature,
heater power is inferred from unrelated fields. The unsigned `obd.current_ma`
from 0x5C3 is a separate unsigned current magnitude; no charge/discharge direction is inferred.

Source: [HSCAN1 DBC](../dbc/opel_corsa_e_hscan1.dbc),
[capture notes](research/obd-hscan1-2026-10-28.md), `logs/obd_hscan1.csv` and
`logs/hscan_topeni_chlazeni.csv`.

| CAN ID | Selected fields | Evidence / remaining validation |
| --- | --- | --- |
| `0x543` | Remaining and total battery energy | DBC scale 32 Wh/raw; total 32,288 Wh in both logs. Validate physical scale and freshness; ratio to live SOC is not consistent in every capture. |
| `0x583` | Minimum battery temperature and battery alerts | Manual BLE reception demonstrated. Third-byte-minus-40 temperature validated on the vehicle. |
| `0x522` | Average battery temperature, DC/DC temperature, remaining charge time | Battery average 3/8 C in captures; validate availability and time semantics. |
| `0x5C3` | Battery SOC, HV voltage and current | SOC vehicle-validated; voltage agrees with complete cell sums. Local unsigned current `12|11`, 0.1 A/raw; polarity unverified. Reject zero-filled startup data. |
| `0x5A3` | Min/max cell voltage, voltage spread, insulation resistance | Strong voltage consistency; candidate cell indexes/physical ordering remain unresolved. |
| `0x454` | Capacity/resistance SOH | Both 91% in captures; constant values alone do not prove meaning. |
| `0x3CE` | Heater outlet water and setpoint, evaporator/upstream temperatures, airflow | Water changes 23-50 C in the heating/cooling capture; useful heating diagnostics, not measured heater power. |
| `0x5A2` | Battery coolant/short-loop temperatures, chiller request | Lower confidence: constant/default-like 0/20 C in reviewed captures. |
| `0x5C1` | Traction inverter/stator temperatures | Optional diagnostics; these are not heater/compressor temperatures. |
| `0x56E` | Compressor current | Reported current validated on the vehicle; it is not a measured heating-power value. |

`0x3F4` is deliberately excluded from the acquisition list by request.
`0x4F8` describes a permitted power limit, not actual consumption. `0x3A8` energy
counters remain research material: sparse refresh samples cannot reliably recover
multiple rollovers or measure separate heater consumption. Neither is a confirmed
heater-power source. No direct measured HVH consumption has been established on
this OBD HSCAN pair.

The list uses only exact-ID filters; there is no broad-mask or full-bus
monitoring fallback. The clone's standard `ATMA` compatibility path is retained
when only `ATCSM1` is unsupported; no `ATCSM0` is sent.
