// SPDX-License-Identifier: BSD-2-Clause
// Use the actual SDK packet generator and production fixed outbox together.
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "mqtt_msg.h"
#include "mqtt_outbox.h"
#include "mqtt_fixed_outbox.h"

int platform_random(int max) { (void)max; return 1; }

// Mirrors mqtt_client_enqueue_publish's fragment branch: IDF 5.3 clears the
// fragment length only after successful enqueue. On full outbox it returns
// immediately, leaving that length in the packet encoder's connection state.
static bool publish(mqtt_connection_t *connection, outbox_handle_t box,
                    const char *payload, int length)
{
    uint16_t id;
    mqtt_message_t *packet = mqtt_msg_publish(connection,"gw/state",payload,length,1,1,&id);
    outbox_message_t message = {.data=packet->data,.len=(int)packet->length,
        .msg_id=id,.msg_type=3,.msg_qos=1};
    if (packet->fragmented_msg_total_length) {
        size_t first = packet->length-packet->fragmented_msg_data_offset;
        message.remaining_data=(const uint8_t *)payload+first;
        message.remaining_len=length-(int)first;
        if (!outbox_enqueue(box,&message,0)) return false;
        packet->fragmented_msg_total_length=0;
        return true;
    }
    return outbox_enqueue(box,&message,0) != NULL;
}

unsigned mqtt_wire_backpressure(unsigned capacity)
{
    static uint8_t bytes[GW_MQTT_OUTPUT_BYTES];
    static char payload[2343];
    if (capacity > sizeof(bytes)) return 0;
    memset(payload,'x',sizeof(payload));
    mqtt_connection_t connection={.buffer=bytes,.buffer_length=capacity};
    outbox_handle_t box=outbox_init();
    if (!box) return 0;
    unsigned result=0;
    if (publish(&connection,box,payload,sizeof(payload))) result|=1;
    if (publish(&connection,box,payload,sizeof(payload))) result|=2;
    if (!publish(&connection,box,payload,sizeof(payload))) result|=4;
    if (connection.outbound_message.fragmented_msg_total_length) result|=32;
    mqtt_connect_info_t info={.client_id="gw-test",.keepalive=120,.clean_session=1,
        .protocol_ver=MQTT_PROTOCOL_V_3_1_1};
    mqtt_message_t *packet=mqtt_msg_connect(&connection,&info);
    int header;
    if (mqtt_get_total_length(packet->data,packet->length,&header)==packet->length) result|=8;
    packet=mqtt_msg_pingreq(&connection);
    if (mqtt_get_total_length(packet->data,packet->length,&header)==packet->length) result|=16;
    outbox_destroy(box);
    return result;
}
