// SPDX-License-Identifier: BSD-2-Clause
#include "discovery.h"
#include "gateway.h"
#include "udp_protocol.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "mdns.h"
#include <stdio.h>

static bool started;

esp_err_t gw_discovery_update_hostname(void)
{
    if (!started) return ESP_OK;
    char hostname[GW_HOSTNAME_SIZE];
    gw_hostname_get(hostname);
    return mdns_hostname_set(hostname);
}

esp_err_t gw_discovery_start(void)
{
    if (started) return ESP_ERR_INVALID_STATE;
    uint8_t mac[6];
    esp_err_t error = esp_read_mac(mac, ESP_MAC_WIFI_STA);
    if (error != ESP_OK) return error;
    error = mdns_init();
    if (error != ESP_OK) return error;
    started = true;
    error = gw_discovery_update_hostname();
    char identity[32], instance[32];
    // Same stable identity as udp.c, independent of AP/STA addressing.
    snprintf(identity, sizeof(identity), "ecmpilot-%02x%02x%02x%02x%02x%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    snprintf(instance, sizeof(instance), "eCMPilot-%02X%02X%02X", mac[3], mac[4], mac[5]);
    mdns_txt_item_t txt[] = {{"id", identity}, {"proto", "0"}};
    if (error == ESP_OK)
        error = mdns_service_add(instance, "_ecmpilot", "_udp", GW_UDP_PORT, txt, 2);
    if (error != ESP_OK) {
        mdns_free();
        started = false;
        return error;
    }
    ESP_LOGI("discovery", "mDNS %s: _ecmpilot._udp port %d, id=%s (STA/AP)",
             instance, GW_UDP_PORT, identity);
    return ESP_OK;
}
