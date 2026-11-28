#include <inttypes.h>
#include "djlink_transport.h"
#include "djlink_protocol.h"
#include "djlink_time.h"
#include "djlink_time_link.h"
#include "djlink_beat_link.h"
#include "djlink_sync.h"
#include "djlink_deck.h"
#include "djlink_deck_link.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

static const char *tag = "djlink_ble";
static const ble_uuid128_t service_uuid = BLE_UUID128_INIT(
    0x01, 0x00, 0x00, 0x00, 0xa1, 0x4d, 0x88, 0xa5, 0xc1, 0x4b, 0x72, 0x6e, 0x21, 0x4a, 0x6f, 0xb8);
static const ble_uuid128_t handshake_uuid = BLE_UUID128_INIT(
    0x02, 0x00, 0x00, 0x00, 0xa1, 0x4d, 0x88, 0xa5, 0xc1, 0x4b, 0x72, 0x6e, 0x21, 0x4a, 0x6f, 0xb8);
static const ble_uuid128_t request_uuid = BLE_UUID128_INIT(
    0x03, 0x00, 0x00, 0x00, 0xa1, 0x4d, 0x88, 0xa5, 0xc1, 0x4b, 0x72, 0x6e, 0x21, 0x4a, 0x6f, 0xb8);
static const ble_uuid128_t response_uuid = BLE_UUID128_INIT(
    0x04, 0x00, 0x00, 0x00, 0xa1, 0x4d, 0x88, 0xa5, 0xc1, 0x4b, 0x72, 0x6e, 0x21, 0x4a, 0x6f, 0xb8);
static const ble_uuid128_t beat_uuid = BLE_UUID128_INIT(
    0x05, 0x00, 0x00, 0x00, 0xa1, 0x4d, 0x88, 0xa5, 0xc1, 0x4b, 0x72, 0x6e, 0x21, 0x4a, 0x6f, 0xb8);
static const ble_uuid128_t deck_uuid = BLE_UUID128_INIT(
    0x06, 0x00, 0x00, 0x00, 0xa1, 0x4d, 0x88, 0xa5, 0xc1, 0x4b, 0x72, 0x6e, 0x21, 0x4a, 0x6f, 0xb8);
static uint16_t deck_handle, deck_end, deck_cccd, server_deck_handle;
static bool subscribing_deck, time_subscribed, deck_subscribed;
static bool is_central;
static bool session_ready;
static uint8_t own_address_type;
static uint16_t connection = BLE_HS_CONN_HANDLE_NONE;
static uint16_t service_start;
static uint16_t service_end;
static uint16_t handshake_handle;
static uint16_t request_handle;
static uint16_t response_handle;
static uint16_t response_end;
static uint16_t cccd_handle;
static uint16_t server_request_handle;
static uint16_t server_response_handle;
static uint16_t beat_handle;
static uint16_t server_beat_handle;
static uint32_t generation;
static bool expect_session_read;
static bool clock_ready;
static bool closing;
static uint32_t session_id;
static struct ble_npl_callout retry_callout;
static struct ble_npl_callout timeout_callout;
static struct ble_npl_callout status_callout;
static const char *link_state = "starting";
static uint32_t connect_count;
static uint32_t disconnect_count;

static int gap_event(struct ble_gap_event *event, void *argument);
static void begin_link(struct ble_npl_event *event);
static int on_descriptor(uint16_t conn_handle, const struct ble_gatt_error *error,
                         uint16_t chr_handle, const struct ble_gatt_dsc *descriptor, void *argument);

static void *callback_context(void) { return (void *)(uintptr_t)generation; }

static bool current_callback(uint16_t conn_handle, void *argument)
{
    return !closing && conn_handle == connection && (uintptr_t)argument == generation;
}

static void clock_link_ready(void)
{
    if (closing || clock_ready || !session_ready || !time_subscribed || !deck_subscribed ||
        !djlink_deck_mtu_supported(ble_att_mtu(connection))) { return; }
    clock_ready = true;
    link_state = "clock_ready";
    ble_npl_callout_stop(&timeout_callout);
    djlink_beat_link_ready(connection, is_central ? beat_handle : server_beat_handle, session_id, generation);
    djlink_time_link_ready(connection, session_id, generation,
                          is_central ? request_handle : server_request_handle,
                          is_central ? response_handle : server_response_handle);
    djlink_deck_link_ready(connection, is_central ? deck_handle : server_deck_handle, session_id, generation);
}

static void retry_link(void)
{
    link_state = "retrying";
    ble_npl_callout_reset(&retry_callout, ble_npl_time_ms_to_ticks32(1000));
}

static void drop_link(const char *operation, int status)
{
    closing = true;
    session_ready = false;
    link_state = "closing";
    clock_ready = false;
    djlink_time_link_reset();
    ESP_LOGW(tag, "%s failed status=%d", operation, status);
    if (connection != BLE_HS_CONN_HANDLE_NONE) {
        int result = ble_gap_terminate(connection, BLE_ERR_REM_USER_CONN_TERM);
        if (result != 0) { ESP_LOGW(tag, "terminate status=%d", result); }
    }
}

static void handshake_timeout(struct ble_npl_event *event)
{
    (void)event;
    if (!clock_ready) { drop_link("clock setup timeout", BLE_HS_ETIMEOUT); }
}

static void ready(void)
{
    link_state = "ready";
    session_ready = true;
    ESP_LOGI(tag, "session_ready local_id=%d peer_id=%d session=%08" PRIx32 " master_id=1",
             is_central ? 1 : 2, is_central ? 2 : 1, session_id);
}

static bool decode_mbuf(struct os_mbuf *buffer, djlink_frame_t *frame)
{
    uint8_t bytes[DJLINK_FRAME_SIZE];
    return OS_MBUF_PKTLEN(buffer) == sizeof(bytes) &&
        os_mbuf_copydata(buffer, 0, sizeof(bytes), bytes) == 0 && djlink_decode(bytes, sizeof(bytes), frame);
}

static int handshake_access(uint16_t conn_handle, uint16_t attr_handle,
                            struct ble_gatt_access_ctxt *context, void *argument)
{
    (void)attr_handle;
    (void)argument;
    if (closing || conn_handle != connection) { return BLE_ATT_ERR_UNLIKELY; }
    if (context->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        const djlink_frame_t frame = {
            .kind = session_ready ? DJLINK_SESSION : DJLINK_HELLO,
            .device = DJLINK_DEVICE_COREBOARD, .session = session_id,
            .sequence = session_ready ? 1 : 0,
            .capabilities = DJLINK_CAPABILITIES,
        };
        uint8_t bytes[DJLINK_FRAME_SIZE];
        djlink_encode(bytes, &frame);
        return os_mbuf_append(context->om, bytes, sizeof(bytes)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    if (context->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        djlink_frame_t frame;
        if (!decode_mbuf(context->om, &frame) || frame.kind != DJLINK_HELLO ||
            frame.device != DJLINK_DEVICE_MOSAICO || frame.session != session_id ||
            frame.sequence != 0 || session_ready) {
            ESP_LOGW(tag, "rejected HELLO");
            return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
        }
        ready();
        return 0;
    }
    return BLE_ATT_ERR_REQ_NOT_SUPPORTED;
}

static int time_access(uint16_t conn_handle, uint16_t attr_handle,
                       struct ble_gatt_access_ctxt *context, void *argument)
{
    int64_t received_us = esp_timer_get_time();
    (void)argument;
    if (context->op != BLE_GATT_ACCESS_OP_WRITE_CHR || attr_handle != server_request_handle) {
        return BLE_ATT_ERR_REQ_NOT_SUPPORTED;
    }
    return djlink_time_link_request(conn_handle, context->om, received_us);
}

static int beat_access(uint16_t conn_handle, uint16_t attr_handle,
                       struct ble_gatt_access_ctxt *context, void *argument)
{
    uint64_t received_us = (uint64_t)esp_timer_get_time();
    (void)argument;
    if (closing || context->op != BLE_GATT_ACCESS_OP_WRITE_CHR || attr_handle != server_beat_handle) {
        return BLE_ATT_ERR_REQ_NOT_SUPPORTED;
    }
    return djlink_beat_link_receive(conn_handle, context->om, received_us);
}

static int deck_access(uint16_t conn_handle, uint16_t attr_handle,
                       struct ble_gatt_access_ctxt *context, void *argument)
{
    (void)argument;
    if (closing || context->op != BLE_GATT_ACCESS_OP_WRITE_CHR || attr_handle != server_deck_handle) {
        return BLE_ATT_ERR_REQ_NOT_SUPPORTED;
    }
    return djlink_deck_link_receive(conn_handle, context->om);
}

static const struct ble_gatt_svc_def services[] = {
    {.type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &service_uuid.u,
     .characteristics = (const struct ble_gatt_chr_def[]) {
         {.uuid = &handshake_uuid.u, .access_cb = handshake_access,
          .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE},
         {.uuid = &request_uuid.u, .access_cb = time_access, .val_handle = &server_request_handle,
          .flags = BLE_GATT_CHR_F_WRITE_NO_RSP},
         {.uuid = &response_uuid.u, .access_cb = time_access, .val_handle = &server_response_handle,
          .flags = BLE_GATT_CHR_F_NOTIFY},
         {.uuid = &beat_uuid.u, .access_cb = beat_access, .val_handle = &server_beat_handle,
          .flags = BLE_GATT_CHR_F_WRITE_NO_RSP},
         {.uuid = &deck_uuid.u, .access_cb = deck_access, .val_handle = &server_deck_handle,
          .flags = BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_NOTIFY}, {0}}},
    {0}
};

static int on_read(uint16_t conn_handle, const struct ble_gatt_error *error,
                   struct ble_gatt_attr *attribute, void *argument);

static int on_write(uint16_t conn_handle, const struct ble_gatt_error *error,
                    struct ble_gatt_attr *attribute, void *argument)
{
    (void)attribute;
    if (!current_callback(conn_handle, argument)) { return 0; }
    if (error->status != 0) { drop_link("HELLO write", error->status); return 0; }
    expect_session_read = true;
    int result = ble_gattc_read(conn_handle, handshake_handle, on_read, callback_context());
    if (result != 0) { drop_link("SESSION read start", result); }
    return 0;
}

static int on_read(uint16_t conn_handle, const struct ble_gatt_error *error,
                   struct ble_gatt_attr *attribute, void *argument)
{
    if (!current_callback(conn_handle, argument)) { return 0; }
    djlink_frame_t frame;
    bool expect_session = expect_session_read;
    if (error->status != 0 || attribute == NULL || !decode_mbuf(attribute->om, &frame) ||
        frame.device != DJLINK_DEVICE_COREBOARD || frame.kind != (expect_session ? DJLINK_SESSION : DJLINK_HELLO) ||
        frame.sequence != (expect_session ? 1 : 0) || (expect_session && frame.session != session_id)) {
        drop_link("peer handshake (requires v4/capabilities=7)", error->status != 0 ? error->status : BLE_HS_EINVAL);
        return 0;
    }
    if (expect_session) {
        ready();
        int result = ble_gattc_disc_all_dscs(conn_handle, response_handle, response_end, on_descriptor, callback_context());
        if (result != 0) { drop_link("CCCD discovery start", result); }
        return 0;
    }
    session_id = frame.session;
    frame.device = DJLINK_DEVICE_MOSAICO;
    uint8_t bytes[DJLINK_FRAME_SIZE];
    djlink_encode(bytes, &frame);
    int result = ble_gattc_write_flat(conn_handle, handshake_handle, bytes, sizeof(bytes), on_write, callback_context());
    if (result != 0) { drop_link("HELLO write start", result); }
    return 0;
}

static int on_characteristic(uint16_t conn_handle, const struct ble_gatt_error *error,
                             const struct ble_gatt_chr *characteristic, void *argument)
{
    if (!current_callback(conn_handle, argument)) { return 0; }
    if (error->status == 0) {
        if (response_handle && characteristic->def_handle > response_handle && response_end == service_end) {
            response_end = characteristic->def_handle - 1;
        }
        if (deck_handle && characteristic->def_handle > deck_handle && deck_end == service_end) {
            deck_end = characteristic->def_handle - 1;
        }
        uint16_t *handle = NULL;
        uint8_t required = 0;
        if (ble_uuid_cmp(&characteristic->uuid.u, &handshake_uuid.u) == 0) {
            handle = &handshake_handle; required = BLE_GATT_CHR_PROP_READ | BLE_GATT_CHR_PROP_WRITE;
        } else if (ble_uuid_cmp(&characteristic->uuid.u, &request_uuid.u) == 0) {
            handle = &request_handle; required = BLE_GATT_CHR_PROP_WRITE_NO_RSP;
        } else if (ble_uuid_cmp(&characteristic->uuid.u, &response_uuid.u) == 0) {
            handle = &response_handle; required = BLE_GATT_CHR_PROP_NOTIFY;
        } else if (ble_uuid_cmp(&characteristic->uuid.u, &beat_uuid.u) == 0) {
            handle = &beat_handle; required = BLE_GATT_CHR_PROP_WRITE_NO_RSP;
        } else if (ble_uuid_cmp(&characteristic->uuid.u, &deck_uuid.u) == 0) {
            handle = &deck_handle; required = BLE_GATT_CHR_PROP_WRITE_NO_RSP | BLE_GATT_CHR_PROP_NOTIFY;
        }
        if (handle) {
            if (*handle || (characteristic->properties & required) != required) { drop_link("characteristic properties/duplicate", BLE_HS_EINVAL); }
            else { *handle = characteristic->val_handle; }
        }
    } else if (error->status == BLE_HS_EDONE && handshake_handle && request_handle && response_handle && beat_handle && deck_handle) {
        expect_session_read = false;
        int result = ble_gattc_read(conn_handle, handshake_handle, on_read, callback_context());
        if (result != 0) { drop_link("HELLO read start", result); }
    } else { drop_link("characteristic discovery", error->status); }
    return 0;
}

static int on_subscribe(uint16_t conn_handle, const struct ble_gatt_error *error,
                        struct ble_gatt_attr *attribute, void *argument)
{
    (void)attribute;
    if (!current_callback(conn_handle, argument)) { return 0; }
    if (error->status != 0) { drop_link("CCCD write", error->status); }
    else if (!subscribing_deck) {
        time_subscribed = true; subscribing_deck = true;
        int result = ble_gattc_disc_all_dscs(conn_handle, deck_handle, deck_end, on_descriptor, callback_context());
        if (result != 0) { drop_link("deck CCCD discovery start", result); }
    } else { deck_subscribed = true; clock_link_ready(); }
    return 0;
}

static int on_descriptor(uint16_t conn_handle, const struct ble_gatt_error *error,
                         uint16_t chr_handle, const struct ble_gatt_dsc *descriptor, void *argument)
{
    if (!current_callback(conn_handle, argument)) { return 0; }
    if (error->status == 0) {
        if (chr_handle == (subscribing_deck ? deck_handle : response_handle) && ble_uuid_u16(&descriptor->uuid.u) == BLE_GATT_DSC_CLT_CFG_UUID16) {
            uint16_t *target = subscribing_deck ? &deck_cccd : &cccd_handle;
            if (*target) { drop_link("duplicate CCCD", BLE_HS_EINVAL); }
            else { *target = descriptor->handle; }
        }
    } else if (error->status == BLE_HS_EDONE && (subscribing_deck ? deck_cccd : cccd_handle)) {
        const uint8_t enable[2] = {1, 0};
        int status = ble_gattc_write_flat(conn_handle, subscribing_deck ? deck_cccd : cccd_handle,
                                        enable, sizeof(enable), on_subscribe, callback_context());
        if (status != 0) { drop_link("CCCD write start", status); }
    } else { drop_link("CCCD discovery", error->status); }
    return 0;
}

static int on_service(uint16_t conn_handle, const struct ble_gatt_error *error,
                      const struct ble_gatt_svc *service, void *argument)
{
    if (!current_callback(conn_handle, argument)) { return 0; }
    if (error->status == 0) {
        if (service_start != 0) { drop_link("ambiguous service", BLE_HS_EINVAL); }
        else { service_start = service->start_handle; deck_end = response_end = service_end = service->end_handle; }
    } else if (error->status == BLE_HS_EDONE && service_start != 0) {
        int result = ble_gattc_disc_all_chrs(conn_handle, service_start, service_end, on_characteristic, callback_context());
        if (result != 0) { drop_link("characteristic discovery start", result); }
    } else { drop_link("service discovery", error->status); }
    return 0;
}

static int on_mtu(uint16_t conn_handle, const struct ble_gatt_error *error, uint16_t mtu, void *argument)
{
    if (!current_callback(conn_handle, argument)) { return 0; }
    ESP_LOGI(tag, "MTU negotiated=%u status=%d", mtu, error->status);
    if (error->status || !djlink_deck_mtu_supported(mtu)) { drop_link("MTU (requires >=123)", error->status ? error->status : BLE_HS_EINVAL); }
    else {
        int status = ble_gattc_disc_svc_by_uuid(conn_handle, &service_uuid.u, on_service, callback_context());
        if (status != 0) { drop_link("service discovery start", status); }
    }
    return 0;
}

static void log_connection(void)
{
    struct ble_gap_conn_desc descriptor;
    if (ble_gap_conn_find(connection, &descriptor) == 0) {
        ESP_LOGI(tag, "connected ci_units=%u ci_us=%u latency=%u supervision_ms=%u mtu=%u protocol=4",
                 descriptor.conn_itvl, descriptor.conn_itvl * 1250,
                 descriptor.conn_latency, descriptor.supervision_timeout * 10, ble_att_mtu(connection));
    }
}

static void report_status(struct ble_npl_event *event)
{
    (void)event;
    ESP_LOGI(tag, "status role=%s state=%s connected=%d ready=%d session=%08" PRIx32
             " connects=%" PRIu32 " disconnects=%" PRIu32,
             is_central ? "central" : "peripheral", link_state,
             connection != BLE_HS_CONN_HANDLE_NONE, session_ready, session_id,
             connect_count, disconnect_count);
    if (connection != BLE_HS_CONN_HANDLE_NONE) { log_connection(); }
    ble_npl_callout_reset(&status_callout, ble_npl_time_ms_to_ticks32(5000));
}

static void begin_link(struct ble_npl_event *event)
{
    (void)event;
    if (connection != BLE_HS_CONN_HANDLE_NONE) { return; }
    int result;
    if (is_central) {
        const struct ble_gap_disc_params parameters = {.passive = 1, .filter_duplicates = 1};
        result = ble_gap_disc(own_address_type, BLE_HS_FOREVER, &parameters, gap_event, NULL);
    } else {
        struct ble_hs_adv_fields fields = {
            .flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP,
            .uuids128 = (ble_uuid128_t *)&service_uuid, .num_uuids128 = 1, .uuids128_is_complete = 1,
        };
        result = ble_gap_adv_set_fields(&fields);
        if (result == 0) {
            const struct ble_gap_adv_params parameters = {.conn_mode = BLE_GAP_CONN_MODE_UND,
                                                         .disc_mode = BLE_GAP_DISC_MODE_GEN};
            result = ble_gap_adv_start(own_address_type, NULL, BLE_HS_FOREVER, &parameters, gap_event, NULL);
        }
    }
    ESP_LOGI(tag, "%s status=%d", is_central ? "scan" : "advertise", result);
    link_state = is_central ? "scanning" : "advertising";
    if (result != 0) { retry_link(); }
}

static int gap_event(struct ble_gap_event *event, void *argument)
{
    (void)argument;
    switch (event->type) {
    case BLE_GAP_EVENT_NOTIFY_RX: {
        int64_t received_us = esp_timer_get_time();
        if (!event->notify_rx.indication) {
            if (event->notify_rx.attr_handle == deck_handle) {
                djlink_deck_link_receive(event->notify_rx.conn_handle, event->notify_rx.om);
            } else {
                djlink_time_link_response(event->notify_rx.conn_handle, event->notify_rx.attr_handle,
                                          event->notify_rx.om, received_us);
            }
        }
        break;
    }
    case BLE_GAP_EVENT_SUBSCRIBE:
        if (!is_central && event->subscribe.conn_handle == connection &&
            (event->subscribe.attr_handle == server_response_handle || event->subscribe.attr_handle == server_deck_handle)) {
            if (event->subscribe.attr_handle == server_deck_handle) { deck_subscribed = event->subscribe.cur_notify; }
            else { time_subscribed = event->subscribe.cur_notify; }
            if (event->subscribe.cur_notify && session_ready) { clock_link_ready(); }
            else if (clock_ready) { drop_link("notify unsubscribed", BLE_HS_EINVAL); }
        }
        break;
    case BLE_GAP_EVENT_MTU:
        ESP_LOGI(tag, "MTU event value=%u", event->mtu.value);
        break;
    case BLE_GAP_EVENT_DISC: {
        struct ble_hs_adv_fields fields;
        if (ble_hs_adv_parse_fields(&fields, event->disc.data, event->disc.length_data) != 0) { break; }
        for (uint8_t index = 0; index < fields.num_uuids128; ++index) {
            if (ble_uuid_cmp(&fields.uuids128[index].u, &service_uuid.u) != 0) { continue; }
            if (ble_gap_disc_cancel() != 0) { break; }
            struct ble_gap_conn_params parameters = {
                .scan_itvl = 16, .scan_window = 16, .itvl_min = 6, .itvl_max = 6,
                .latency = 0, .supervision_timeout = 400,
            };
            int result = ble_gap_connect(own_address_type, &event->disc.addr, 10000, &parameters, gap_event, NULL);
            ESP_LOGI(tag, "connect requested ci_units=6 latency=0 status=%d", result);
            link_state = "connecting";
            if (result != 0) { retry_link(); }
            break;
        }
        break;
    }
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status != 0) {
            ESP_LOGW(tag, "connect status=%d", event->connect.status);
            retry_link();
            break;
        }
        connection = event->connect.conn_handle;
        if (generation == UINT32_MAX) { drop_link("connection generation exhausted", BLE_HS_EINVAL); break; }
        ++generation;
        closing = false;
        clock_ready = false;
        djlink_time_link_reset();
        ++connect_count;
        link_state = "handshaking";
        session_ready = false;
        service_start = service_end = handshake_handle = 0;
        request_handle = response_handle = response_end = cccd_handle = beat_handle = 0;
        deck_handle = deck_cccd = deck_end = 0;
        subscribing_deck = time_subscribed = deck_subscribed = false;
        log_connection();
        ble_npl_callout_reset(&timeout_callout, ble_npl_time_ms_to_ticks32(10000));
        if (is_central) {
            int result = ble_gattc_exchange_mtu(connection, on_mtu, callback_context());
            if (result != 0) { drop_link("MTU exchange start", result); }
        } else {
            do { session_id = esp_random(); } while (session_id == 0);
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        clock_ready = false;
        djlink_time_link_reset();
        ++disconnect_count;
        ESP_LOGW(tag, "disconnected reason=%d", event->disconnect.reason);
        connection = BLE_HS_CONN_HANDLE_NONE;
        session_id = 0;
        session_ready = false;
        ble_npl_callout_stop(&timeout_callout);
        retry_link();
        break;
    case BLE_GAP_EVENT_CONN_UPDATE:
        ESP_LOGI(tag, "connection update status=%d", event->conn_update.status);
        log_connection();
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        retry_link();
        break;
    default:
        break;
    }
    return 0;
}

static void on_sync(void)
{
    int result = ble_hs_util_ensure_addr(0);
    if (result == 0) { result = ble_hs_id_infer_auto(0, &own_address_type); }
    if (result != 0) { link_state = "address_error"; ESP_LOGE(tag, "address initialization status=%d", result); return; }
    begin_link(NULL);
}

static void on_reset(int reason)
{
    clock_ready = false;
    djlink_time_link_reset();
    link_state = "host_reset";
    ESP_LOGW(tag, "host reset reason=%d", reason);
    connection = BLE_HS_CONN_HANDLE_NONE;
    session_id = 0;
    session_ready = false;
    ble_npl_callout_stop(&retry_callout);
    ble_npl_callout_stop(&timeout_callout);
}

static void host_task(void *argument)
{
    (void)argument;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

esp_err_t djlink_transport_start(bool central)
{
    is_central = central;
    esp_err_t result = nvs_flash_init();
    if (result != ESP_OK) { return result; }
    result = nimble_port_init();
    if (result != ESP_OK) { return result; }
    result = djlink_time_link_init(central, drop_link);
    if (result != ESP_OK) { return result; }
    result = djlink_beat_link_init(central, drop_link);
    if (result != ESP_OK) { return result; }
    result = djlink_deck_link_init(central, drop_link);
    if (result != ESP_OK) { return result; }
    if (ble_att_set_preferred_mtu(128) != 0) { return ESP_FAIL; }
    esp_log_level_set("NimBLE", ESP_LOG_WARN);
    ble_svc_gap_init();
    ble_svc_gatt_init();
    if (!central) {
        int status = ble_gatts_count_cfg(services);
        if (status == 0) { status = ble_gatts_add_svcs(services); }
        if (status != 0) { return ESP_FAIL; }
    }
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_npl_callout_init(&retry_callout, nimble_port_get_dflt_eventq(), begin_link, NULL);
    ble_npl_callout_init(&timeout_callout, nimble_port_get_dflt_eventq(), handshake_timeout, NULL);
    ble_npl_callout_init(&status_callout, nimble_port_get_dflt_eventq(), report_status, NULL);
    ble_npl_callout_reset(&status_callout, ble_npl_time_ms_to_ticks32(5000));
    ESP_LOGI(tag, "start role=%s protocol=4 device_id=%d authentication=none",
             central ? "central" : "peripheral", central ? 1 : 2);
    nimble_port_freertos_init(host_task);
    return ESP_OK;
}
