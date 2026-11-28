# Passive OBD acquisition

Two lifetimes use the same acquisition path: one round after a refresh, or
repeated rounds during an [app/Android Auto session](obd-live.md). A live session
holds ELM initialized; one-shot mode releases it afterward.

Implemented by the independent BLE/ELM process. Each completed phone, HA or
automatic `vehicle.refresh` sequence that actually submitted 0x394 generates one
snapshot event. CAN retries and duplicate network requests do not generate extra
snapshots. An INFO response timeout still permits passive sampling; a failed wake
or unsubmitted CAN request does not. Charge-mode preambles and preconditioning
commands are not separate snapshot triggers.

The owner connects directly to the saved BLE address, without scanning. For each
receive window it sets a filter, starts `ATMA`, collects the first frame of each
requested ID, stops with a space and waits for the prompt. The receive window
ends when all requested IDs have arrived or after at most two seconds. Receiving
an unavailable/default value completes that ID without renewing its cached
observations; decoder acceptance never extends the wait.

The round now has six receive windows for the existing twelve logical slots:

| Window | Filter / mask | Requested IDs |
| --- | --- | --- |
| Slow battery/thermal group | `ATCF500`, `ATCM71C` | `543`, `583`, `522`, `5C3`, `5A3`, `5A2`, `5C1` |
| Energy | `ATCRA3A8` | `3A8` |
| Battery health | `ATCRA454` | `454` |
| Cabin thermal data | `ATCRA3CE` | `3CE` |
| Compressor-labelled data | `ATCRA56E` | `56E` |
| Energy again | `ATCRA3A8` | `3A8` |

Both stored HSCAN captures show 1-second periods for the slow group, `454` and
`3CE`, 500 ms for `3A8`, and 100 ms for `56E`. The group mask admits only two
additional observed IDs (`563` and `5E2`), for about 10 frames/second in total.
These extra IDs are ignored by the collector. Actual traffic can differ with
vehicle state; this is not an arbitrary list filter. The adapter must support
the standard `ATCF`/`ATCM` commands; a rejected command is logged explicitly.

Logical slot bits and the `/12` usable count retain their original meanings;
the two `3A8` samples remain independent. `elm.snapshot.index` identifies the
first logical slot of the active receive window, so the group is shown as slot 1.

Transport/protocol errors abort the session. Cleanup releases the ELM connection
while preserving the shared BLE host and phone link. No automatic UDS request or extra vehicle wake
is sent. The web has no separate passive/snapshot test sections; a refresh from the phone
is the normal sampling trigger. The manual snapshot API remains available for
transport diagnostics.

One operation owns the adapter. Refresh events coalesce into one pending event
while it is busy. With no saved adapter the event is consumed without connecting.
BLE failures are not retried indefinitely and cannot alter the INFO command's
result. Previous observations remain latched with their original per-field ages.
The windows are sequential; the group collects concurrently arriving IDs, not
one simultaneous vehicle measurement. Storage remains fixed-size and no capture
history or heap allocation was added.

`OpenSession`, `InitializeElm`, `FilterCan`, `SampleCan` and `StopMonitor` are child
protothreads sharing the operation context countdown. Connection lifetime is separate from sampling. An app/AA lease now holds the connection across rounds; a generic UDS proxy remains future work.
The [phone BLE transport](ble-phone-transport.md) provides a separate phone link.
The [dashboard design](ble-gateway-design.md) leaves general UDS service execution
on GW; those diagnostic services remain future work.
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
heater power is inferred from unrelated fields. `obd.current_ma` from 0x5C3 is a
separate signed current observation (11-bit two's complement, 0.4 A/raw),
negative during charging. The scale is supported by BMS UDS D816 comparisons.

The later HVAC review below withdraws the usable-compressor-current claim and
separates the short-loop target from measured coolant temperatures. These fields
are still decoded by the current firmware; the review changes the dashboard
proposal and evidence classification only.

Source: [HSCAN1 DBC](../dbc/opel_corsa_e_hscan1.dbc),
[capture notes](research/obd-hscan1-2026-10-28.md), `logs/obd_hscan1.csv` and
`logs/hscan_topeni_chlazeni.csv`.

| CAN ID | Selected fields | Evidence / remaining validation |
| --- | --- | --- |
| `0x543` | Remaining and total battery energy | Local vehicle scale 43 Wh/raw, selected from the PSA alternative on 2026-11-14; total raw 1009 becomes 43,387 Wh. Used independently of the extended flag for this DLC4 variant. Simultaneous UDS calibration remains pending. |
| `0x583` | Minimum battery temperature and battery alerts | Manual BLE reception demonstrated. Third-byte-minus-40 temperature validated on the vehicle. |
| `0x522` | Average battery temperature, DC/DC temperature, remaining charge time | Battery average 3/8 C in captures; validate availability and time semantics. |
| `0x5C3` | Battery SOC, HV voltage and current | SOC vehicle-validated; voltage agrees with complete cell sums. Signed `12\|11`, 0.4 A/raw, selected from UDS D816 comparisons; negative during charging. Reject zero-filled startup data. |
| `0x5A3` | Min/max cell voltage, voltage spread, insulation resistance | Strong voltage consistency; candidate cell indexes/physical ordering remain unresolved. |
| `0x454` | Capacity/resistance SOH | Both 91% in captures; constant values alone do not prove meaning. |
| `0x3CE` | Heater outlet water and setpoint, evaporator/upstream temperatures, airflow | Water changes 23-50 C in the heating/cooling capture; useful heating diagnostics, not measured heater power. |
| `0x5A2` | Battery coolant, short-loop coolant target, chiller request | Coolant stays at source-default 0 C; the constant 20 C is a requested target, not another measured temperature. Excluded from measured temperatures in the proposed HVAC dashboard; runtime decoding is unchanged. |
| `0x5C1` | Traction inverter/stator temperatures | Optional diagnostics; these are not heater/compressor temperatures. |
| `0x56E` | Source-labelled compressor current | Validation claim withdrawn for the HVAC proposal: all 854 heating/cooling frames and all 469 older HSCAN frames report zero. A usable compressor-current measurement is not established; runtime decoding is unchanged. |

See the [HVAC review](research/hvac-passive-review-2026-11-15.md) for the capture
counts, source-default distinction and UDS follow-up list.

`0x3F4` is deliberately excluded from the acquisition list by request.
`0x4F8` describes a permitted power limit, not actual consumption. `0x3A8` energy
counters now have a [continuous-session meter](energy-meter.md); sparse refresh
samples still cannot reliably recover multiple rollovers or measure separate
heater consumption. Neither is a confirmed
heater-power source. No direct measured HVH consumption has been established on
this OBD HSCAN pair.

The group uses a selective bit mask; other windows use exact-ID filters. There
is no full-bus monitoring fallback. The clone's standard `ATMA` compatibility path is retained
when only `ATCSM1` is unsupported; no `ATCSM0` is sent.


Rejected first frames produce a warning with ID, DLC and raw bytes. Missing IDs
produce a receive-window warning. Repeated warnings for the same condition are
suppressed within a live session until reception recovers. UART syntax errors,
buffer exhaustion and adapter errors remain separate transport failures.
