# Off-peak charging

Gateway-owned weekly **high-tariff periods**, configured in Android **Charging →
Schedules** or web **Home → Off-peak charging**. Initially disabled.
Up to eight periods have an enable switch, weekdays, and From/To times.
The phone can be disconnected after saving. Disabled periods stay stored.
Android edits use explicit Apply/Reload. Its Charge limit section is directly
above Schedules; the independent native delayed-mode/time controls save automatically.

## Behavior

- On entry to a blocked period, require actual charging (`charge.state = 2` and
  raw BSI charging HMI = 1), an immediate native mode, and a known connected cable.
  Charging and native mode samples must be at most five seconds old. Unknown,
  stale, waiting, already delayed, complete or fault states skip the period
  without waking the vehicle. Force cannot supply physical evidence.
- Once admitted, the existing bounded wake/refresh/`35B`/`160` controller changes
  mode. It **preserves the car's stored start minute and reserved bits**.
  Recheck charging and immediate mode after refresh and before the first mode
  transmission. Only then persist the scheduler's own pause intent. Repeating
  an already active delayed mode never creates ownership.
- At the end of a pause made by GW, request immediate charging, including when
  the cable has since been unplugged, SOC changed or BSI is asleep. There is no
  cable/SOC admission condition on this undo. Shared transport/readback checks
  and parked-vehicle checks still apply.
- No pause request means no end-of-period request. There is no continuous mode
  enforcement: if native delayed charging starts at the stored time during a
  blocked period, the schedule does not keep stopping it. Interaction with the
  vehicle's native start time remains the user's responsibility.
- Intervals are half-open `[from,to)`. From later than To crosses midnight;
  selected weekdays identify the start day. Overlapping/touching periods form
  one uninterrupted pause. Equal times and empty weekday masks are rejected.
- Enabling/editing the feature or obtaining the first clock sample reconciles
  the current interval once. Inserting a cable later into an already skipped
  interval does not itself trigger a new request. Missed historical periods are
  not replayed.
- Disabling the feature or removing the active interval undoes its own pause.
  It does not change a delayed mode that was never requested by this scheduler.
- An explicit charge mode/time request through GW releases pause ownership,
  including a request for the same mode/time. A changed native mode/time observed
  on CAN also releases it. Refresh and climate requests do not transfer ownership.
  Recheck the owned mode/time after the resume refresh so an intervening manual
  edit is not overwritten. An identical external command with no observable CAN
  state change cannot be distinguished from the existing vehicle state.

Each mode operation keeps the existing controller's timeouts and TX retry
budgets. An edge has at most three operations, with 60 seconds between failed
operations. After exhaustion, `retry` remains visible until a new interval or
configuration change; there is no unlimited wake loop. A fresh native `160`
readback confirms the requested mode, not physical power flow. Charging
telemetry continues to report the actual vehicle state separately.

## Vehicle clock

INFO **`0x276 BSI_VsmSlowData`** supplies year (`2000 + (byte0 & 0x7f)`), month
(`byte1 & 0x0f`), day (`byte2 & 0x3f`), hour (`byte3 & 0x1f`), minute
(`byte4 & 0x3f`). Calendar and unavailable values are checked. The installed
capture `9A 6B 86 17 01 3F FE 84` decodes as **2026-11-06 23:01**.
The source layout is from the pinned PSA-RE definition already attributed in
the INFO DBC. Compare the displayed time against the car during installation.

Treat these fields as a **floating GMT clock**: no NTP, phone timezone,
Europe/Prague conversion or automatic DST adjustment. Weekdays and date rollover
are calculated from this same vehicle date. Between CAN updates, the GW uses
its monotonic timer to advance the clock; repeated samples within a minute do
not restart the minute anchor. Source age still describes the last CAN receipt.
Android shows the date and time on Home, below connection and observation age,
as **Vehicle time · dd.MM.yyyy · HH:mm**. It advances the received GW clock
between passive replies; it does not set the vehicle clock.
CAN has minute resolution, so the first sample's second within that minute is
unknown; observed minute transitions improve alignment. Do not interpret the
display as an externally synchronized timestamp.

No valid sample after reboot means `waiting_clock` and no new pause. A saved
pause waits for clock recovery before its timed undo; explicitly disabling the
feature can undo it without a clock. Invalid new calendar samples suspend timed
evaluation. Vehicle clock edits are followed without timezone correction.

## Persistence and low power

NVS `gateway/charge_plan` holds versioned settings and revision. Separate
`gateway/charge_pause` is a small version-2 operation journal containing the
owned delayed mode/time: write intent after the charging/immediate checks,
just before the first mode TX, mark it confirmed after matching readback, and
clear it after a confirmed immediate request or a manual override.
Legacy version-1 ownership is discarded on upgrade because it could have been
acquired from an already manually delayed vehicle. Configured periods and the
vehicle's mode/time are preserved; no resume is sent for that legacy record.
A reset after TX but before ACK still leaves an undo obligation. A failed attempt with no mode submitted clears the intent;
an ambiguous submitted pause is undone at its end only if the refreshed native
mode/time still matches its owned target. Journal failure before a pause prevents
CAN admission. A journal-clear failure retries
storage without repeatedly sending a successful immediate request.

Automatic deep sleep is inhibited while the feature is enabled with a known
connected cable, or an undo obligation remains. This keeps the monotonic clock
and future boundary alive; the current deep sleep has only CAN wake. Otherwise
the existing inactivity policy applies. Manual deep sleep remains explicit.

## API and varstore

`info.fields` advertises `charge_schedule`. Passive `charge.schedule.get`
returns `status.charge_schedule`. `charge.schedule.set` uses gateway/boot binding
and compare-and-set settings, like `auto_refresh.set`. Identical desired retries
are idempotent; a different stale revision returns `settings_conflict`.

```json
{"rev":1,"enabled":true,"blocked_intervals":[{"enabled":true,"days":127,"from":"07:00","to":"09:00"},{"enabled":true,"days":127,"from":"17:00","to":"20:00"}]}
```

Weekdays use Monday bit6 through Sunday bit0, matching preconditioning plans.
GET adds `state`, `active` (confirmed own pause), `next_local` (or null),
`last_result` (controller enum), and `clock`:

```json
{"local":"2026-11-11T07:35","second":12,"age_ms":1000}
```

The clock's `local` is null until valid. These strings have no timezone suffix
or implicit phone conversion. Replies with eight periods fit the 1024-byte UDP
budget. HTTP exposes equivalent same-origin GET/POST `/api/charge-schedule`.

Varstore: `bsi.clock.minute` (anchor minutes since 2000-01-01),
`bsi.clock.rx_generation` (last actual receipt), `charge_plan.*` configuration,
slot fields, pending journal, next boundary/countdown and last result. The
parallel PT has its own `tmr` and retry countdown; child mode sequences keep
using `c.tmr` in the serialized controller. Logs use `source=charge_schedule`,
`control.source=4`, and a boot-scoped background correlation.
Completion reloads an enabled automatic-refresh interval, like the SOC limiter,
so its own fresh-data preamble is not immediately followed by a redundant refresh.

Host checks exercise the real controller/mailboxes/NVS with no CAN interface:
overnight/weekdays, overlap, charging/immediate admission, unconditional cable/SOC undo admission,
manual delay rejection, manual override, disabled intervals, legacy ownership migration,
preserved native time, clock loss, restart before/after acknowledgement, bounded
wake failure, failed journal writes, CAS and maximum packets. Browser and Android
tests cover drafts, validation, GMT semantics and demo configuration. Physical
phone demo UI checks and the screenshot gallery were refreshed on 2026-11-11;
they include Home date/time and saved interval edits, without CAN transmission.
Timed switching on the vehicle remains a separate installation check.
