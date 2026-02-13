#include "wol.h"
#include "esp_log.h"
#include "lwip/sockets.h"
#include <string.h>

static const char *TAG = "wol";

void wol_build_packet(uint8_t *buf, const uint8_t mac[6])
{
    /* 6 bytes of 0xFF */
    memset(buf, 0xFF, 6);
    /* 16 repetitions of the target MAC */
    for (int i = 0; i < 16; i++) {
        memcpy(buf + 6 + i * 6, mac, 6);
    }
}

esp_err_t wol_send(const uint8_t mac[6])
{
    uint8_t packet[WOL_PACKET_LEN];
    wol_build_packet(packet, mac);

    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        ESP_LOGE(TAG, "Failed to create socket: errno %d", errno);
        return ESP_FAIL;
    }

    int broadcast = 1;
    setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &broadcast, sizeof(broadcast));

    struct sockaddr_in dest = {
        .sin_family = AF_INET,
        .sin_port = htons(9),
        .sin_addr.s_addr = htonl(INADDR_BROADCAST),
    };

    int sent = sendto(sock, packet, WOL_PACKET_LEN, 0,
                      (struct sockaddr *)&dest, sizeof(dest));
    close(sock);

    if (sent != WOL_PACKET_LEN) {
        ESP_LOGE(TAG, "Failed to send WoL packet: sent %d, errno %d", sent, errno);
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "WoL packet sent to %02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return ESP_OK;
}
