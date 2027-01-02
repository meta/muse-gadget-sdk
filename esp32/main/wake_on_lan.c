/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 * SPDX-License-Identifier: Apache-2.0
 */

#include "wake_on_lan.h"

#include <unistd.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "wifi_mgr.h"

wake_on_lan_status_t wake_on_lan_send(const uint8_t packet[WAKE_ON_LAN_PACKET_SIZE],
                                     unsigned *sent) {
    *sent = 0;
    esp_netif_t *station = wifi_mgr_get_netif();
    const int64_t connected_at = wifi_mgr_connected_at_us();
    esp_netif_ip_info_t info;
    struct ifreq iface = {0};
    if (!station || !connected_at || !esp_netif_is_netif_up(station)
        || esp_netif_get_ip_info(station, &info) != ESP_OK || !info.ip.addr
        || !info.netmask.addr || ntohl(info.netmask.addr) >= 0xfffffffeU
        || esp_netif_get_netif_impl_name(station, iface.ifr_name) != ESP_OK
        || !iface.ifr_name[0]) {
        return WAKE_ON_LAN_NOT_CONNECTED;
    }

    const int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) return WAKE_ON_LAN_SEND_FAILED;
    const int enable = 1;
    if (setsockopt(sock, SOL_SOCKET, SO_BINDTODEVICE, &iface, sizeof(iface)) != 0
        || setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &enable, sizeof(enable)) != 0) {
        close(sock);
        return WAKE_ON_LAN_SEND_FAILED;
    }

    const struct sockaddr_in dest = {
        .sin_family = AF_INET,
        .sin_port = htons(9),
        .sin_addr.s_addr = info.ip.addr | ~info.netmask.addr,
    };
    for (unsigned i = 0; i < 3; ++i) {
        esp_netif_ip_info_t current;
        if (wifi_mgr_connected_at_us() != connected_at || !esp_netif_is_netif_up(station)
            || esp_netif_get_ip_info(station, &current) != ESP_OK
            || current.ip.addr != info.ip.addr || current.netmask.addr != info.netmask.addr) {
            break;
        }
        if (sendto(sock, packet, WAKE_ON_LAN_PACKET_SIZE, MSG_DONTWAIT,
                   (const struct sockaddr *)&dest, sizeof(dest)) == WAKE_ON_LAN_PACKET_SIZE) {
            ++*sent;
        }
        if (i < 2) vTaskDelay(pdMS_TO_TICKS(100));
    }
    close(sock);
    return *sent ? WAKE_ON_LAN_SENT : WAKE_ON_LAN_SEND_FAILED;
}
