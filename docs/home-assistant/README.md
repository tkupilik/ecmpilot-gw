# Home Assistant vehicle card

[`vehicle-card.yaml`](vehicle-card.yaml) contains **one card** for the dashboard editor. It shows SOC, estimated range, average battery temperature above ambient temperature, 12 V battery SOC, preconditioning, charging and locks. Temperatures use one decimal place. The header shows gateway availability, the reported BSI state and SOC observation age. The card is read-only, with no links or tap actions.

## Installation

1. Open the dashboard, then Edit > Add card > Manual.
2. Remove the default `type: ''` and paste the **entire contents** of `vehicle-card.yaml`.
3. Check the preview and save the card.

The card can be added to an existing dashboard section. This YAML configures one card, not a whole section or dashboard. No changes to `configuration.yaml`, HA restart or HACS installation are needed for the card itself.

It uses the built-in [Markdown card](https://www.home-assistant.io/dashboards/markdown/), Jinja templates, supported HTML tables and HA icons. Its layout follows the phone app; SOC is numeric, without a progress bar. The fan is a static icon. The card does not require card-mod. Background and normal text follow the HA theme without forced value colours. The BSI/age line and inactive functions are grey. Green highlights active charging/preconditioning and the small GW online indicator; unlocked status and charging faults are amber.

## Entities

The SOC entity `sensor.ecmpilot_gateway_battery_state_of_charge` was validated in the test installation. Other IDs are derived from the same prefix and the current discovery names in `main/ha_telemetry.c`. If HA renamed them or added an `_2` suffix, update the corresponding entry in `set e = dict(...)` at the start of `content`. Missing entities show a dash or "Unavailable".

| Reading | Expected entity_id |
| --- | --- |
| SOC | `sensor.ecmpilot_gateway_battery_state_of_charge` |
| Estimated range | `sensor.ecmpilot_gateway_estimated_range` |
| Average battery temperature | `sensor.ecmpilot_gateway_battery_average_temperature` |
| Ambient temperature | `sensor.ecmpilot_gateway_outside_temperature` |
| 12 V SOC | `sensor.ecmpilot_gateway_12v_battery_state_of_charge` |
| BSI | `sensor.ecmpilot_gateway_bsi_state` |
| Preconditioning | `sensor.ecmpilot_gateway_reported_preconditioning_state` |
| Charging | `sensor.ecmpilot_gateway_charging_state` |
| Charging mode | `sensor.ecmpilot_gateway_charging_mode` |
| Cable | `binary_sensor.ecmpilot_gateway_charging_cable` |
| Charging start time | `sensor.ecmpilot_gateway_delayed_charging_start` |
| Locks | `sensor.ecmpilot_gateway_vehicle_locking_state` |
| Observation-age diagnostic | `sensor.ecmpilot_gateway_battery_data_age` |
| Gateway availability (local setting) | `binary_sensor.ecmpilot_gateway_charge_limit_enabled` |

## Observation ages and colours

The battery row uses `obd_battery_average_c` and its own age, independently of
ambient temperature and SOC. The template also accepts the original
`sensor.ecmpilot_gateway_battery_average_temperature_candidate` entity ID, so an
existing installation can keep that ID after the discovery label is updated.

Each reading uses its own age from the **`age_s` map on the single Battery data age diagnostic sensor**, rather than the time of the last value change in HA. GW publishes a snapshot every second if it received BSI message 036 within the last two seconds, or once per minute while the bus is silent. Actual reception determines this cadence, regardless of the power-mode value, value changes or Force. HA creates `received_at` when it receives the snapshot; the card adds elapsed time locally. Fresh BSI data does not renew SOC or other readings. No synchronized GW clock is needed. Values older than five minutes remain visible in grey. An unavailable MQTT entity shows a dash; the card does not maintain its own persistent cache for a disconnected gateway.

Charging is green for a fresh `charging` state and blue for `delayed`. A fresh disconnected-cable report suppresses delayed-mode presentation. Preconditioning and locks use their own ages from the diagnostic map. Missing age or receipt time means freshness is unverified and the value is grey. When BSI reception resumes, diagnostics switch to the faster cadence immediately, without waiting for the previous minute deadline. Values themselves update at the GW publishing interval.

## Diagnostics without history

[`recorder-exclude.yaml`](recorder-exclude.yaml) excludes `sensor.ecmpilot_gateway_battery_data_age`. Merge it into `configuration.yaml`; if a `recorder` section already exists, merge `exclude.entities` instead of creating another section. Check the actual diagnostic entity ID, especially if it was renamed, then restart HA. Remove the sensor from `recorder.include.entities` if explicitly listed there, because an explicit include takes precedence.

The `diagnostic` category alone does not disable history. The Recorder exclusion keeps live state and attributes available to the card but stops recording further changes and statistics. It does not delete existing history. Other entities remain recorded when their value or availability changes; they do not carry continuously changing age attributes.

After updating firmware, let GW reconnect to MQTT, then reload the MQTT integration once to remove old `age_s`/`stale` attributes from regular entities. Replace the old card with this YAML too; earlier versions read attributes directly from individual entities.

"GW online" uses availability of the gateway-local **Charge limit enabled** setting, which requires no CAN data. Both `on` and `off` indicate an available gateway; the feature itself need not be enabled. This entity has MQTT availability and expiry like the others. Available vehicle readings provide additional evidence of connectivity. GW can therefore be online before SOC/BSI or other vehicle readings are available. If the setting entity was renamed, update `gateway` in the card's initial block. This is neither a ping nor confirmation that the car is awake. BSI state comes directly from its entity, while data age comes from SOC. Opening the dashboard does not wake the vehicle.

The card does not store historical data. Open individual entity details and history from the normal HA entity list.
