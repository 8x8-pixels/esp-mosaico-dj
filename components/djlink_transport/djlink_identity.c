#include "djlink_identity.h"
#include "esp_mac.h"
#include <string.h>

esp_err_t djlink_identity_read(uint8_t identity[6])
{
    if (!identity) return ESP_ERR_INVALID_ARG;
    if (esp_mac_addr_len_get(ESP_MAC_EFUSE_FACTORY) != 6) return ESP_ERR_INVALID_STATE;
    uint8_t factory[6];
    esp_err_t rc = esp_read_mac(factory, ESP_MAC_EFUSE_FACTORY);
    if (rc != ESP_OK) return rc;
    memcpy(identity, factory, sizeof(factory));
    return ESP_OK;
}
