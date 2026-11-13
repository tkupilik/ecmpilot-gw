# MQTT memory budget

The gateway keeps MQTT and BLE in separate tasks. Application buffers have fixed
capacities; repeated telemetry/discovery publication does not allocate JSON trees,
output strings or outbox records from the heap. One-time SDK/task initialization
allocations remain acceptable and live for the client/task lifetime.

## Permanent application storage

| Storage | Capacity |
| --- | ---: |
| Publisher JSON scratch buffer | 3,072 bytes |
| Last successfully queued state | 2,048 bytes |
| SDK input buffer (initialization allocation) | 1,024 bytes |
| SDK output buffer (initialization allocation) | 3,077 bytes |
| Outbox large packet slots | 2 x 3,072 bytes |
| Outbox small packet slots | 8 x 256 bytes |

Outbox descriptors, pointers and counters add a small fixed overhead. The startup
log prints the actual outbox reservation including descriptors for this target.
The existing 6,144-byte HA publisher stack, MQTT client stack, request/reply queues
and SDK buffers are separate from this table. Queues and task stacks are created
once at startup. The USB `console_repl` startup call is disabled, avoiding its
6,144-byte stack and associated command/line/driver allocations; its source stays
available in `main/console.cpp`. Ordinary logging is preserved.

The serializer writes directly into caller-owned storage, escapes strings and
formats fixed-point integer units without floating-point JSON conversion. An
undersized buffer returns zero and clears its output; partial JSON is not queued.
There is no shared serializer scratch state. `haPub` owns its two permanent buffers.

`CONFIG_MQTT_CUSTOM_OUTBOX=y` selects `main/mqtt_fixed_outbox.c`, implementing the
ESP-IDF 5.3.x ESP-MQTT outbox interface. The two slot classes cannot fragment and
small packets do not consume the large JSON slots. Slots contain complete MQTT
packets (headers and topic included), not just JSON payloads. Their pointers stay
stable until acknowledgment, successful QoS0 transmission, expiry or client
destruction releases the slot. Released slots are marked reusable; no memory is
returned to the heap. Full slot classes return failure and the existing publisher
retries later, without evicting unacknowledged packets. The 8,192-byte logical
outbox limit remains, but slot exhaustion can occur below that byte count.

Only one MQTT client is supported. A second outbox initialization fails closed.
ESP-MQTT serializes mutations with its existing client API mutex; unlocked byte
count/diagnostic reads are atomic. Topics, discovery IDs, QoS, retain flags, expiry,
correlated command behavior and publication cadence are unchanged.

## Remaining dynamic allocation

This does not make Wi-Fi/TCP or ESP-MQTT entirely heap-free. Client construction
allocates its SDK buffers/configuration; a deliberate broker-settings change
destroys/recreates that client. TCP buffers can still change during network
operation. The existing shared UDP/MQTT incoming command codec and HTTP settings
use bounded cJSON parsing; they are not part of periodic telemetry serialization.
BLE SDK initialization/discovery still uses transient heap. The BLE owner now
keeps its 4,096-byte host stack and task descriptor in static storage across
sessions. New varstore source slots also have permanent storage. MQTT capacities
above remain unchanged with all 27 OBD entities; maximum-value/age host tests
verify packet and cache bounds. The reconnect placeholder keeps legacy null
attributes and omits new OBD keys, avoiding a larger duplicate-key payload.

## On-device validation

Static reservation reduces the displayed free heap even when idle. Compare
runtime headroom rather than expecting the idle free-heap value to increase.
Use the web **Tasks** tab to record internal free RAM and the largest free block:

1. Let MQTT discovery finish, then record the idle values.
2. Run the passive BLE HSCAN test while state/diagnostic publication is active.
3. Repeat with the broker slow/unavailable, then restore it to exercise the full
   fixed outbox, retransmission, discovery and normal recovery.
4. Include ordinary web/UDP use and compare the settled baseline after BLE stops.

Watch for failed-allocation logs, stalled discovery, missing command replies and
loss of connectivity. The SDK minimum-free counter is a sum of per-region low
watermarks, not necessarily one simultaneous minimum; current samples and largest
block remain relevant. Runtime RAM sufficiency still requires the installed-board
test; a successful build/host suite does not establish its worst-case headroom.

Host tests cover the HA payload contracts, maximum field/metadata sizes, escaping,
short-buffer canaries, fixed-slot exhaustion without eviction, fragmented message
copies, stable pending storage, FIFO order, ACK deletion, expiry and slot reuse.

## ESP-IDF 5.3 enqueue/backpressure constraint

The SDK publication encoder can split a message across its output buffer and
caller data. In `mqtt_client_enqueue_publish`, a rejected fragmented enqueue
returns before clearing `fragmented_msg_total_length`. The same encoder then
uses that stale length in control packets such as CONNECT and PINGREQ. A broker
waits for advertised bytes that never arrive; reconnect repeatedly logs
`esp_mqtt_connect: mqtt_message_receive() returned 0`. Recreating the MQTT client
clears the condition but is not the normal recovery mechanism.

The gateway prevents fragmentation: the permanent SDK output buffer is sized to
the fixed outbox packet limit plus the encoder's five-byte header reservation
(3,077 bytes). All queued publications pass a conservative packet-size guard
before entering the SDK. Full queues still return backpressure and retry later,
without leaving fragment state behind. This adds 2,053 bytes compared with the
previous 1,024-byte output buffer, allocated once with the client. Input buffer,
outbox and JSON capacities remain unchanged; no per-publication heap is added.

The host regression compiles the actual pinned `mqtt_msg.c` and the production
fixed outbox. With a 1,024-byte output buffer it reproduces malformed CONNECT and
PINGREQ after filling both large slots and rejecting a third publication. With
the production buffer both packets advertise their actual lengths. SDK sources
are read from the installed IDF and are not vendored into this repository.
