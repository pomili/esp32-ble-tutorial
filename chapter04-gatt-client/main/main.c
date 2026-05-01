/*
 * ESP32-S3 BLE GATT Client (Central) Demo
 * NimBLE stack + ESP-IDF v5.x
 *
 * Scans for a device named "ESP32*", connects, discovers all services and
 * characteristics, subscribes to CCCD descriptors, reads readable
 * characteristics, and prints a discovery summary.
 */

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "host/ble_uuid.h"

#define TAG             "GATT_CLIENT"
#define DEV_NAME_FILTER "ESP32"
#define PREFERRED_MTU   256
#define SCAN_DURATION_MS 0   /* 0 = scan indefinitely */

/* --- State ---------------------------------------------------------------- */
static uint16_t           s_conn_handle;
static int                s_pending_ops;
static bool               s_summary_done;

/* Discovered services */
#define MAX_SVCS  8
static struct ble_gatt_svc s_svcs[MAX_SVCS];
static int                 s_svc_count;
static uint16_t            s_cur_svc_end;   /* set before char-disc calls */

/* Discovered characteristics */
#define MAX_CHRS  16
static struct {
    struct ble_gatt_chr chr;
    uint16_t            svc_end;
} s_chrs[MAX_CHRS];
static int s_chr_count;

/* --- Forward declarations ------------------------------------------------- */
static void ble_gap_event_handler(struct ble_gap_event *event, void *arg);

/* --- Helpers ------------------------------------------------------------- */
static void print_uuid(const ble_uuid_t *uuid)
{
    char buf[BLE_UUID_STR_LEN];
    ESP_LOGI(TAG, "  UUID: %s", ble_uuid_to_str(uuid, buf));
}

static void check_discovery_done(void)
{
    if (s_pending_ops <= 0 && !s_summary_done) {
        s_summary_done = true;
        ESP_LOGI(TAG, "========== DISCOVERY COMPLETE ==========");
        ESP_LOGI(TAG, "Services found : %d", s_svc_count);
        for (int i = 0; i < s_svc_count; i++) {
            char ubuf[BLE_UUID_STR_LEN];
            ESP_LOGI(TAG, "  Svc[%d] 0x%04x-0x%04x  %s",
                     i, s_svcs[i].start_handle, s_svcs[i].end_handle,
                     ble_uuid_to_str(&s_svcs[i].uuid.u, ubuf));
        }
        ESP_LOGI(TAG, "Characteristics: %d", s_chr_count);
        for (int i = 0; i < s_chr_count; i++) {
            char ubuf[BLE_UUID_STR_LEN];
            ESP_LOGI(TAG, "  Chr[%d] def=0x%04x val=0x%04x props=0x%02x  %s",
                     i, s_chrs[i].chr.def_handle, s_chrs[i].chr.val_handle,
                     s_chrs[i].chr.properties,
                     ble_uuid_to_str(&s_chrs[i].chr.uuid.u, ubuf));
        }
        ESP_LOGI(TAG, "=========================================");
    }
}

/* Return true if advertising data contains our target device name */
static bool adv_matches_filter(const uint8_t *data, uint8_t len)
{
    int i = 0;
    while (i < len) {
        uint8_t flen = data[i];
        if (flen == 0 || i + flen >= len) break;
        uint8_t type = data[i + 1];
        if (type == BLE_HS_ADV_TYPE_COMP_NAME || type == BLE_HS_ADV_TYPE_INCOMP_NAME) {
            int name_len = flen - 1;
            if (name_len >= (int)strlen(DEV_NAME_FILTER)) {
                char name[32] = {0};
                memcpy(name, &data[i + 2], name_len < 31 ? name_len : 31);
                if (strstr(name, DEV_NAME_FILTER)) return true;
            }
        }
        i += flen + 1;
    }
    return false;
}

/* --- Discovery callbacks -------------------------------------------------- */

/* Write-complete callback (used for CCCD enable) */
static int on_write_cb(uint16_t conn_handle, const struct ble_gatt_error *error,
                       struct ble_gatt_attr *attr, void *arg)
{
    s_pending_ops--;
    ESP_LOGI(TAG, "CCCD write: status=%d", error ? error->status : -1);
    check_discovery_done();
    return 0;
}

/* Read-complete callback */
static int on_read_cb(uint16_t conn_handle, const struct ble_gatt_error *error,
                      struct ble_gatt_attr *attr, void *arg)
{
    if (error->status == 0 && attr && attr->om) {
        uint8_t buf[64];
        int len = ble_hs_mbuf_to_flat(attr->om, buf, sizeof(buf), NULL);
        ESP_LOGI(TAG, "Read handle=0x%04x  len=%d", attr->handle, len);
        ESP_LOG_BUFFER_HEX_LEVEL(TAG, buf, len, ESP_LOG_INFO);
    } else {
        ESP_LOGI(TAG, "Read failed: status=%d", error->status);
    }
    s_pending_ops--;
    check_discovery_done();
    return 0;
}

/* Descriptor discovery callback */
static int on_dsc_cb(uint16_t conn_handle, const struct ble_gatt_error *error,
                     uint16_t chr_def_handle, const struct ble_gatt_dsc *dsc,
                     void *arg)
{
    if (error->status == 0 && dsc) {
        ESP_LOGI(TAG, "Descriptor found: handle=0x%04x", dsc->handle);
        print_uuid(&dsc->uuid.u);

        /* CCCD? Subscribe to notifications */
        if (ble_uuid_u16(&dsc->uuid.u) == 0x2902) {
            uint8_t val[] = {0x01, 0x00};  /* enable notifications */
            ESP_LOGI(TAG, "Enabling notifications on CCCD 0x%04x", dsc->handle);
            s_pending_ops++;
            ble_gattc_write_flat(conn_handle, dsc->handle, val, sizeof(val),
                                 on_write_cb, NULL);
        }
    } else {
        /* discovery finished for this characteristic */
        s_pending_ops--;
        check_discovery_done();
    }
    return 0;
}

/* Characteristic discovery callback */
static int on_chr_cb(uint16_t conn_handle, const struct ble_gatt_error *error,
                     const struct ble_gatt_chr *chr, void *arg)
{
    if (error->status == 0 && chr) {
        if (s_chr_count < MAX_CHRS) {
            s_chrs[s_chr_count].chr     = *chr;
            s_chrs[s_chr_count].svc_end = s_cur_svc_end;
            s_chr_count++;
        }

        ESP_LOGI(TAG, "Characteristic: def=0x%04x val=0x%04x props=0x%02x",
                 chr->def_handle, chr->val_handle, chr->properties);
        print_uuid(&chr->uuid.u);

        /* Discover descriptors (to find CCCD) */
        s_pending_ops++;
        ble_gattc_disc_all_dscs(conn_handle, chr->val_handle, s_cur_svc_end,
                                on_dsc_cb, NULL);

        /* Read if readable */
        if (chr->properties & BLE_GATT_CHR_PROP_READ) {
            ESP_LOGI(TAG, "Queuing read for val_handle=0x%04x", chr->val_handle);
            s_pending_ops++;
            ble_gattc_read(conn_handle, chr->val_handle, on_read_cb, NULL);
        }
    } else {
        /* discovery finished for this service */
        s_pending_ops--;
        check_discovery_done();
    }
    return 0;
}

/* Service discovery callback */
static int on_svc_cb(uint16_t conn_handle, const struct ble_gatt_error *error,
                     const struct ble_gatt_svc *svc, void *arg)
{
    if (error->status == 0 && svc) {
        if (s_svc_count < MAX_SVCS) {
            s_svcs[s_svc_count++] = *svc;
        }
        ESP_LOGI(TAG, "Service: 0x%04x-0x%04x", svc->start_handle, svc->end_handle);
        print_uuid(&svc->uuid.u);
    } else {
        /* All services discovered — now discover characteristics */
        for (int i = 0; i < s_svc_count; i++) {
            s_cur_svc_end = s_svcs[i].end_handle;
            s_pending_ops++;
            ble_gattc_disc_all_chrs(conn_handle,
                                    s_svcs[i].start_handle,
                                    s_svcs[i].end_handle,
                                    on_chr_cb, NULL);
        }
        check_discovery_done();
    }
    return 0;
}

/* --- GAP event handler ---------------------------------------------------- */
static void ble_gap_event_handler(struct ble_gap_event *event, void *arg)
{
    switch (event->type) {

    case BLE_GAP_EVENT_DISC: {
        if (event->disc.length_data > 0 &&
            adv_matches_filter(event->disc.data, event->disc.length_data)) {

            char addr_str[BLE_ADDR_STR_LEN];
            print_addr(event->disc.addr.val, addr_str);
            ESP_LOGI(TAG, "Found target device: %s (RSSI=%d), connecting...",
                     addr_str, event->disc.rssi);

            ble_gap_disc_cancel();   /* stop scanning */

            ble_gap_connect(BLE_OWN_ADDR_PUBLIC, &event->disc.addr,
                            30000, NULL, ble_gap_event_handler, NULL);
        }
        break;
    }

    case BLE_GAP_EVENT_CONNECT: {
        if (event->connect.status == 0) {
            s_conn_handle = event->connect.conn_handle;
            ESP_LOGI(TAG, "Connected! conn_handle=%d", s_conn_handle);

            ble_att_set_preferred_mtu(PREFERRED_MTU);

            /* Kick off service discovery */
            s_chr_count    = 0;
            s_svc_count    = 0;
            s_pending_ops  = 0;
            s_summary_done = false;
            ble_gattc_disc_all_svcs(s_conn_handle, on_svc_cb, NULL);
        } else {
            ESP_LOGE(TAG, "Connection failed: status=%d", event->connect.status);
            /* Resume scanning */
            ble_gap_disc(BLE_OWN_ADDR_PUBLIC, SCAN_DURATION_MS,
                         NULL, ble_gap_event_handler, NULL);
        }
        break;
    }

    case BLE_GAP_EVENT_DISCONNECT: {
        ESP_LOGI(TAG, "Disconnected: reason=%d", event->disconnect.reason);
        s_pending_ops  = 0;   /* discard any stale callbacks */
        s_summary_done = false;
        s_conn_handle  = BLE_HS_CONN_HANDLE_NONE;

        /* Restart scanning */
        ble_gap_disc(BLE_OWN_ADDR_PUBLIC, SCAN_DURATION_MS,
                     NULL, ble_gap_event_handler, NULL);
        break;
    }

    case BLE_GAP_EVENT_MTU: {
        ESP_LOGI(TAG, "MTU negotiated: %d", event->mtu.value);
        break;
    }

    case BLE_GAP_EVENT_NOTIFY_RX: {
        if (event->notify_rx.om) {
            uint8_t buf[128];
            int len = ble_hs_mbuf_to_flat(event->notify_rx.om, buf,
                                          sizeof(buf), NULL);
            ESP_LOGI(TAG, "Notify/Indicate on handle=0x%04x, len=%d",
                     event->notify_rx.attr_handle, len);
            ESP_LOG_BUFFER_HEX_LEVEL(TAG, buf, len, ESP_LOG_INFO);
        }
        break;
    }

    default:
        break;
    }
}

/* --- NimBLE host callbacks ------------------------------------------------ */
static void ble_on_sync(void)
{
    ESP_LOGI(TAG, "BLE host synced — starting scan");
    ble_gap_disc(BLE_OWN_ADDR_PUBLIC, SCAN_DURATION_MS,
                 NULL, ble_gap_event_handler, NULL);
}

static void ble_on_reset(int reason)
{
    ESP_LOGI(TAG, "BLE host reset: reason=%d", reason);
}

/* --- NimBLE host task ----------------------------------------------------- */
static void ble_host_task(void *param)
{
    ESP_LOGI(TAG, "NimBLE host task started");
    nimble_port_run();   /* never returns */
}

/* --- App entry ------------------------------------------------------------ */
void app_main(void)
{
    /* Init NVS */
    ESP_ERROR_CHECK(nvs_flash_init());

    /* Init NimBLE controller + host */
    ESP_ERROR_CHECK(esp_nimble_hci_and_controller_init());
    nimble_port_init();

    /* Register sync / reset callbacks */
    ble_hs_cfg.sync_cb  = ble_on_sync;
    ble_hs_cfg.reset_cb = ble_on_reset;

    /* Set device name (optional, for central it is informational) */
    ble_svc_gap_device_name_set("ESP32-GATT-Client");

    /* Start NimBLE host in its own FreeRTOS task */
    nimble_port_freertos_init(ble_host_task);

    /* app_main returns; the NimBLE task drives everything */
}
