#include "djlink_pair_store.h"
#include "nvs.h"

esp_err_t djlink_pair_store_load(const uint8_t local[6], djlink_saved_pair_t *pair)
{
    if (!pair || !local) return ESP_ERR_INVALID_ARG;
    *pair=(djlink_saved_pair_t){0};
    nvs_handle_t handle;
    esp_err_t rc=nvs_open("djlink_pair",NVS_READONLY,&handle);
    if (rc==ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (rc!=ESP_OK) return rc;
    uint8_t bytes[DJLINK_SAVED_PAIR_SIZE];size_t size=sizeof(bytes);
    rc=nvs_get_blob(handle,"peer_v1",bytes,&size);
    nvs_close(handle);
    if (rc==ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (rc!=ESP_OK) return rc;
    return djlink_saved_pair_decode(bytes,size,local,pair)?ESP_OK:ESP_ERR_INVALID_RESPONSE;
}

esp_err_t djlink_pair_store_save(const djlink_saved_pair_t *pair)
{
    uint8_t bytes[DJLINK_SAVED_PAIR_SIZE];
    if (!djlink_saved_pair_encode(pair,bytes)) return ESP_ERR_INVALID_ARG;
    nvs_handle_t handle;
    esp_err_t rc=nvs_open("djlink_pair",NVS_READWRITE,&handle);
    if (rc!=ESP_OK) return rc;
    rc=nvs_set_blob(handle,"peer_v1",bytes,sizeof(bytes));
    if (rc==ESP_OK) rc=nvs_commit(handle);
    nvs_close(handle);
    return rc;
}
