# HSCAN energy meter

The ELM owner processes DLC6 `0x3A8` frames and extends three seven-bit counters
into static 64-bit totals. No new task, per-frame allocation or flash write is
introduced. Totals last until GW restart. The phone stores distance history.

| Source | Raw extraction | Accepted difference | Scale |
| --- | --- | --- | --- |
| Net battery energy (`balance_wh`) | byte 1 >> 1 | signed centered modulo 128 | 2 Wh |
| Gross consumed energy (`used_wh`) | byte 2 >> 1 | `(new - old) mod 128` | 2 Wh |
| Recovered | byte 3 >> 1 | `(old - new) mod 128` | 2 Wh |
| Byte 4 | byte 4 | logged, not integrated | raw |
| Relative SOC | `(byte 5 << 2) OR (byte 6 >> 6)` | logged, not integrated | 0.125% |

The November 20 road capture shows that the first counter decreases during
regeneration. Only this counter uses a signed half-cycle delta (-64..63 counts).
The second increases with consumption; the third decreases with regeneration.
Both monotonic counters use the full 128-count range (0..127 counts per sample).
Net feeds trip energy, consumption history and estimated range. Gross minus
recovered closely matches net; it is a cross-check, not another component-energy
measurement. The dashboard does not display an Untracked residual.

## Continuity

A first usable sample after GW initialization establishes the baseline. Every
subsequent usable sample adds its modulo difference from the previous sample.
Elapsed time, inferred power and frame age do not limit acceptance. Repeated
values add zero; frames with the same receive timestamp are still processed.
Invalid frames are skipped without discarding the previous usable sample.
ELM disconnects, reconnects and the end of one-shot acquisition also preserve it.
Only GW initialization clears the meter; publication sequence wrap changes epoch.

This is best-effort modulo accumulation: complete unseen counter cycles cannot
be reconstructed. Net keeps its signed half-cycle difference. There is no
heuristic that distinguishes a source-counter reset from a rollover.

The ELM round has six [receive windows](obd-sampling-plan.md), including a shared
window for seven slow IDs and two separate `0x3A8` windows. Each requested ID
completes on its first frame; a window waits at most 2,000 ms for missing IDs,
with additional stop/filter/prompt overhead. Both live and one-shot reads
extend from the previous usable sample, regardless of how long the round took.

## Varstore and wire format

`obd.energy.sequence` is odd during publication and even when committed.
`obd.energy.epoch` and `.continuous` describe the latest interval. Accumulated
Wh are split into low/high 32-bit words: `.used_lo/hi`, `.recovered_lo/hi`,
and signed two's-complement `.balance_lo/hi` (net, first counter). Raw observations are
`.raw_used`, `.raw_balance`, `.raw_recovered`, `.raw_byte4`,
and `.raw_relative_soe` (the legacy SOE label now carries percent semantics).
All fields preserve their actual observation timestamp.
Raw field names retain their original wire order: `.raw_used` is byte 1 (net),
and `.raw_balance` is byte 2 (gross). They are not the semantic order of totals.

`info.fields` advertises `energy_meter`. `energy.get` with empty arguments uses
the common UDP/BLE read dispatcher and returns an `energy` object:

```json
{"sequence":4,"epoch":1,"age_ms":100,"continuous":true,
 "used_wh":1000,"recovered_wh":200,"balance_wh":798,
 "raw":[127,0,126,63,506],"odometer_km":60298.1,"odometer_age_ms":200}
```

No sample or a concurrent publication yields an empty object. Odometer is
optional and independently aged. The phone must difference only within one boot
and epoch. Cached polls and observation age do not clear its previous sample;
only a new publication sequence supplies another difference. Network retries
do not create additional energy. The response remains within the 1,024-byte
transport limit. Phone exports contain polled snapshots, not every CAN frame.

## Capture evidence

On November 20, after trimming about five kilometres before the vehicle trip
reset, 72.4 km contained 17.498 kWh gross and 1.600 kWh recovered: 15.898 kWh net,
or 21.96 kWh/100 km, versus approximately 21.9 shown by the vehicle. This supports
the battery-energy interpretation, including auxiliary loads; it does not
establish a separate motor/HVAC split. The original byte-1 unsigned accumulator
incorrectly counted a one-step decrease as +254 Wh and must not be used.

In the 2026-11-16 stationary HVAC capture, 1,550.125 seconds of matched coverage
gave 745.184 Wh from `0x3A8` versus 744.637 Wh from UDS voltage/current integration
(0.07% difference). This is supporting evidence, not a general accuracy claim;
a lower-load comparison was dominated by quantization and incomplete coverage.
A raw 72-to-0 transition is interpreted as a modulo increment of 112 Wh; source
reset detection is deliberately not inferred from timing or estimated power.

Across 2,917 matched observations in the reviewed November 16 captures, byte 4
equalled the integer part of relative SOC. Relative SOC also closely followed
`0x5C3` SOC. These fields are logged for further analysis and are not Wh counters.
Remaining battery energy stays sourced from `0x543` at 43 Wh/raw, independently
of the high-resolution difference meter.
