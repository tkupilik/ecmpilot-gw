# Spot-price charging plan with a 06:00 deadline

This is a design for a future stage, not a deployed scheduler. The first implemented part is [explicit HA-to-GW refresh](commands.md). Node-RED with a [JavaScript Function node](https://nodered.org/docs/user-guide/writing-functions) is a suitable way to handle price arrays and asynchronous results. The same logic can also be implemented with HA automations and templates.

## Planner

Inputs: valid SOC and observation age, target SOC, usable battery capacity, actual charging power/estimated efficiency, available prices, an algorithm enable switch, cable connection and a 06:00 deadline in Europe/Prague. Changes to the target, prices, power, SOC or available time recalculate the future plan.

```text
required_energy = capacity * max(0, target_SOC - SOC) / 100
required_time = required_energy / (grid_power * efficiency) + time_margin
```

For complete hourly slots, round required time up and select the cheapest X hours. Count only the remaining part of the current hour, and the appropriate fraction of a shorter final slot. Slots have actual start/end timestamps; an hour number alone is ambiguous across daylight-saving transitions. If the price source supplies shorter intervals, an hourly plan needs their appropriate average under the assumption of constant power within that hour.

The deadline is the next future 06:00. If prices are not yet available for the whole remaining window, extend the plan as prices arrive using a previously selected fallback strategy. When the remaining window equals required time plus margin, completion takes precedence over price: enable the charger even outside the originally selected cheap slots. Insufficient physical power, a disconnected car or a fault must report an unattainable target; software cannot guarantee a full charge under those conditions.

## Plan executor

1. Inside an enabled, selected slot: enable the AC charger and verify acceptance.
2. If charging is not actually running, send a new `vehicle.refresh` and process both acceptance and outcome. Keep at most one refresh in flight.
3. Still not charging: another intended attempt after five minutes gets a new ID. A transport duplicate of the same attempt keeps its ID and executes nothing again.
4. Outside a selected slot: disable the AC charger and verify charging has stopped. If it has not, retry through the charger interface after two minutes.
5. Once target SOC is reached, stop charging. Manually disabling the algorithm cancels its pending retry/plan. Charger behaviour on disable must follow an explicit setting rather than a hidden policy.

Charger enable state is not the same as power flowing into the car. The design must account for startup time, margin and power changes at high SOC. If measured values are available, calibrate the time estimate against actual delivered energy.

Implementation still needs price entities (including tomorrow's prices), AC charger control and power/state entities, target SOC and capacity/rate parameters. This proposal does not activate a price scheduler or any automatic five-minute retry.
