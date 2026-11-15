# HVAC data review for the dashboard

2026-11-15. Analysis and dashboard proposal only; no firmware decoder, MQTT,
Android application or UDS scheduler behavior is changed by this review.

## Available system description

The earlier thermal-system work is in
`C:/work/bev/ecorsa_doc/chlazeni-topeni/MODEL_SYSTEMU.md` and `DID_MAP.md`.
The accompanying `mapa_cidel.svg` and original reference diagram document the
hydraulic layout. The earlier dashboard proposal is
`C:/work/bev/android_dash/design/THERMAL_CIRCUIT_MOCKUP.md`.

The functional cabin-heating recirculation path is:

`heater pump -> water condenser -> HV coolant heater -> cabin heater core -> check valve -> heater pump`

The two-way water valve connects this loop to the surrounding coolant network
before the heater pump. The battery branch has a separate pump, chiller and
three-way valve. The water condenser and battery chiller are different heat
exchangers. The refrigerant circuit includes the compressor and evaporators;
its path must not be confused with the water circuit. Exact vehicle equipment
and the three-way valve port-state mapping remain unverified.

Heat-pump operation does not exclude simultaneous HV-heater operation. Neither
one coolant temperature nor total pack current identifies separate HVAC power.

## Capture evidence

`logs/hscan_topeni_chlazeni.csv`: 136,948 frames, bus 3, 85.379223 seconds from
first to last timestamp. Values below were decoded from all matching frames
with the current HSCAN1 DBC, using its Motorola bit order and scaling.

| Frame / field | Samples | Observation | Dashboard decision |
| --- | ---: | --- | --- |
| `0x56E`, electric compressor current, `8|9`, 0.1 A/raw | 854 | Raw current 0 in every frame; entire payload always `6D 00 00 00 00 00` | Exclude as a usable compressor measurement for this vehicle pending a positive controlled test. Do not display zero as proof the compressor is off. |
| `0x5A2`, battery coolant, byte 0 minus 40 | 85 | Raw `28` throughout, 0.0 C | Exclude from the proposed measured temperatures. Raw 40 is also the source-defined default, though not its explicit invalid code. |
| `0x5A2`, short-loop coolant target, byte 1 minus 40 | 85 | Raw `3C` throughout, 20.0 C | This is a requested temperature, not a measured sensor. Exclude from measured temperatures; it may later be presented explicitly as a target. Constancy does not establish that the target itself is invalid. |
| `0x3CE`, heater-core outlet water | 85 | 23.0-50.0 C, 32 distinct values | Retain as reported heater-core outlet water. |
| `0x3CE`, heater-water target | 85 | 0.0-60.0 C, 7 distinct values | Retain as a target, separately from measured water temperature. |
| `0x3CE`, evaporator probe | 85 | 6.8-9.4 C, 27 distinct values | Retain; this is not cabin temperature. |
| `0x3CE`, evaporator target | 85 | 0.0-12.0 C, 17 distinct values | Retain as a target. Zero is not automatically invalid. |
| `0x3CE`, upstream air | 85 | Constant 14.5 C, raw `6D` | Retain provisionally with its upstream-air label. Constancy over 85 seconds alone is insufficient to reject a plausible temperature. |
| `0x3CE`, airflow | 85 | 33.5-43.5 g/s, 5 distinct values | Retain as reported airflow; physical calibration remains unverified. |
| `0x5C1`, traction inverter / stator | 85 | Inverter 12.0-20.0 C; stator 12.0 C | Powertrain temperatures, not heater or compressor measurements. Do not reject the inverter's real changing 20 C value. |
| `0x5C1`, REM inverter / stator | 85 | Raw zero throughout, decoding to -40 C | Do not introduce these unused additional-drive fields into the dashboard. They are not currently published by the OBD decoder. |
| `0x522`, battery average / DC-DC | 85 | Constant 3.0 / 27.0 C | Separate existing measurements; the constancy test alone does not reject them. |

The older `logs/obd_hscan1.csv` repeats the questionable pattern: 469/469
`0x56E` frames report zero current, and 47/47 `0x5A2` frames report coolant
0 C and coolant target 20 C.

`0x4F8` has 854 frames with DLC 5, while its source definition has DLC 8.
The proposed AC electrical power-limit field is at zero in the available
payload. A permitted power limit is not actual HVAC power and is not a
replacement compressor/HVH consumption measurement.

## Why the present GW accepts these values

`main/obd_snapshot.c` currently accepts compressor current from 0 through
50,000 mA. It accepts `0x5A2` temperature bytes within broad numeric ranges.
Consequently these default-like or misclassified values are published as fresh,
in-range observations. This is not evidence of a missing packet or a BLE error.

Any subsequent production change should exclude an unsupported source field or
classify it correctly. Do not introduce a global rule that rejects 0 or 20 C:
both can be real temperatures, and zero can also be a valid target. Preserve raw
research data and per-source age independently from display eligibility.

## UDS work to resume

The earlier VCU route is TX `0x6A2`, RX `0x682`, service `0x22`. Existing
observations support the following investigation list; no new requests were sent
for this review.

| DID | Existing meaning / next comparison |
| --- | --- |
| `D8FB` | Strong functional association with hot coolant after HVH and before the cabin heater core. Earlier heating tests reached 40.0-50.8 C. Do not equate its sensor location with CAN `0x3CE` heater-core **outlet** without evidence. |
| `D8F7`, `D8F9` | Other drive-circuit coolant readings. Exact sensor locations and a battery inlet/outlet pairing remain unproven. |
| `D8BC` | Candidate heater-pump sensor; it previously stayed near 12.4 C while D8FB exceeded 40 C. Treat separately. |
| `D8D6` | Source-labelled traction-motor coolant inlet temperature; vehicle availability needs testing. |
| `D8F3`, `D8F4` | Two-way / three-way valve control readbacks. These are not mechanical position measurements; a binary value does not identify three-way port connections. |
| `D8CA`, `D8CB`, `D8C7` | Previously responsive compressor speed, supply voltage and operating request. Reconfirm synchronized behavior before representing an active compressor state. |
| `D8CC` | Disputed current interpretation. The 2026-10-26 correction withdrew compressor-current validation after it reportedly followed traction. The subsequent stationary test saw correlation with compressor operation, but did not resolve that contradiction. Do not use it for validated compressor power or energy. |

The old direct-HVH route `0x731/0x711` did not yield usable D700/D710/D720/D730
responses. Direct measured HVH power remains unresolved. Capturing the Diagbox
parameter name, ECU route, DID, complete raw response and operating condition is
the preferred next step. Actual measured cabin temperature also remains unknown.

## Proposal changes

The dashboard proposal removes compressor current and the two misleading coolant
measurements. It retains separate measured temperatures and targets and adds
airflow. Its readings remain illustrative.

The current proposal prioritizes operating state and air treatment rather than
the hydraulic plumbing. Its main path runs left to right:

`upstream intake air -> evaporator (actual probe / target) -> heater (actual outlet water / target water) -> to cabin`

Upstream means air before the evaporator; it does not establish an outside-air
temperature or a fresh-air/recirculation setting. The heater actual value is a
water measurement, not measured cabin supply-air temperature. Cabin left/right
setpoints are deliberately omitted by request.

Airflow remains visible in the header. A separate lower row reserves reported
compressor/HVH states and two-way/three-way water-valve controls. These valves
are not depicted as air-blend doors. Unavailable states and operating mode stay
as dashes. Temperature differences alone do not establish whether the system is
using the heat pump, HV heater, both, or dehumidification/reheating. An explicit
mode classifier needs validated equipment/control inputs from the later UDS
work. Stage colors identify evaporator/heater functions, not confirmed activity.

Preview: `C:/work/bev/ecmpilot/artifacts/design/dashboard-history.html`, HVAC tab.
This remains a proposal, not an Android or firmware implementation, and does not
add UDS requests. The hydraulic reference remains the source for interpreting
future valve and coolant observations.
