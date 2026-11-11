# Home Assistant to GW: vehicle commands

The first implemented operation is **`vehicle.refresh`**, using the same sequence as Refresh in the phone app: bounded wake/394 and confirmation by a new valid 3E0 SOC reply. Refresh does not set charging mode or control the AC charger. Success means the data was refreshed; charging must be checked separately using vehicle state or charger power/current.

## HA button

After OTA and MQTT discovery, the device exposes **Refresh vehicle**, usually `button.ecmpilot_gateway_refresh_vehicle`. Press it in HA or call:

```yaml
action: button.press
target:
  entity_id: button.ecmpilot_gateway_refresh_vehicle
```

A complete single-script example is in [opel-refresh-script.yaml](opel-refresh-script.yaml). Adjust the entity ID if it was renamed. The button does not require an available SOC: obtaining it is the purpose of refresh. Disabled MQTT, test mode, suspended CAN or an unsupported profile cannot provide a physical refresh. Pressing the button alone does not confirm completion or charging. The button automatically supplies a new ID and the current boot value. Its ID combines a microsecond timestamp with two random 16-bit parts; each `range(0, 65536)` fits the HA Jinja sandbox limit.

## Envelope and topics for Node-RED / mqtt.publish

The build-time prefix is `ecmpilot`. For an installation with serial `288485b41554`, `<node>` is **`ecmpilot_gw_288485b41554`**. Use the corresponding MAC/node for another device.

| Topic | Contents | QoS / retain |
| --- | --- | --- |
| `ecmpilot/<node>/command/info` | `v`, current `boot`, operation list and `request_topic` | 1 / yes |
| `ecmpilot/<node>/command/request` | HA/Node-RED request | 1 / **no** |
| `ecmpilot/<node>/command/response` | Acceptance, rejection, result or query reply | 1 / no |

Read `boot` from the info topic; it changes after a new GW boot. New commands must use the current value. The info topic itself performs no action. The GW broker account must be allowed to read the request topic and publish its state, discovery and response topics.

Request example (replace the example boot with the actual value):

```json
{"v":1,"id":"00000000000000000000000000000001","boot":"0123456789abcdef0123456789abcdef","op":"vehicle.refresh","args":{}}
```

IDs contain 32 lowercase hexadecimal characters. **A new intended action needs a new ID.** Transport retries of the same action must preserve both ID and content. GW retains refresh results in RAM for ten minutes after completion; duplicate delivery within that window does not repeat physical work. Busy rejections are cached too: another intended attempt five minutes later needs a new ID. The cache shares 256 entries with the phone and rejects new actions when full. Reboot clears the cache; an old `boot` no longer authorizes a command.

The maximum request size is 512 bytes. Unknown/duplicate JSON keys, wrong types, invalid nested messages and unsupported operations are rejected or discarded. Messages delivered by the broker with the retained flag are discarded without execution. Use a clean session and `retain=false`; GW uses a clean MQTT session. Messages waiting in the local queue for more than five seconds or across a reconnect are not executed.

## Results and queries

A response contains `v:1`, `type:status`, `boot`, `reply_to`, `op` and `command`:

```json
{"v":1,"type":"status","boot":"0123456789abcdef0123456789abcdef","reply_to":"00000000000000000000000000000001","op":"vehicle.refresh","command":{"id":"00000000000000000000000000000001","revision":1,"domain_rev":1,"phase":"accepted","error":null}}
```

`accepted` means admission to the controller. A later message with the same `reply_to` reports:

- `succeeded`: refresh confirmed by a new valid CAN reply.
- `failed`: an explicit error from the existing controller.
- `unknown`: unconfirmed outcome, for example `bsi_wake_timeout`, `vehicle_reply_timeout`, `can_tx_failed` or `unconfirmed`.
- `rejected`: not admitted, for example `busy`, `boot_changed`, `unsupported_operation` or `invalid_argument`.

QoS 1 can deliver a response more than once. Process results by `command.id` and `command.revision`. `succeeded` **does not confirm charging**. The controller limits a refresh/charge operation to 25 seconds; the shared envelope allows 35 seconds. Callers should allow about 40 seconds. If transport fails, query the cache:

```json
{"v":1,"id":"00000000000000000000000000000002","boot":"0123456789abcdef0123456789abcdef","op":"command.get","args":{"command_id":"00000000000000000000000000000001"}}
```

`reply_to` is the query ID; `command.id` identifies the original action. A query never wakes the car. `result_unknown` means a missing/lost result, not proof that the action was never executed. MQTT queries cannot retrieve phone-client receipts.

## Task ownership and future operations

```text
MQTT callback -> bounded request queue -> UDP command task/cache
                                      -> CPU1 vehicle controller -> TaskCan
MQTT publisher <- bounded response queue <- admission / terminal receipt
```

MQTT and phone actions cannot overwrite each other: concurrent explicit actions return Busy. Automatic refresh and Charge limit retain their existing priorities and rules. Discovery, reconnect, telemetry and result queries do not trigger refresh.

Envelope versioning, explicit `op` and separate `args` allow operations to be added individually. The following operations are **not yet enabled over MQTT**:

| Future operation | Existing controller sequence |
| --- | --- |
| `climate.set` | Preconditioning Start/Stop with response validation |
| `charge.mode.set` | Immediate/delayed mode and local time, including revision conflicts |
| `climate.programs.set` | Native weekly programs with compare-and-set |

Extensions must add argument validation, conflict/revision rules and tests, not another CAN transmitter. The AC charger remains separately controlled by HA.

## Verification

`tests/test_ha_commands.py` exercises the actual MQTT adapter, shared cache, controller and simulated CAN readbacks. `tests/test_lcd_telemetry.py` checks discovery and separation of the button from telemetry. The ESP build verifies queues and fragmented MQTT reception against the actual ESP-IDF API. A live broker, the HA button and vehicle response still require installation checks; offline tests do not establish that refresh physically starts charging.
