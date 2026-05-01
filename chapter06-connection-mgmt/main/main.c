/*
 * Chapter 6: BLE Connection Management (ESP32-S3 + NimBLE + ESP-IDF v5.x)
 *
 * Demonstrates:
 *  - Multi-connection peripheral (up to 3 simultaneous connections)
 *  - Connection parameter update requests
 *  - MTU exchange tracking
 *  - Connection state monitoring via GATT service
 */
#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#define TAG "CONN_MGMT"
#define DEVICE_NAME "ESP32-CONN-MGMT"
#define MAX_CONNS 3

/* ---------- Connection tracking ---------- */
typedef struct {
    uint16_t conn_handle;
    bool     active;
    uint8_t  peer_addr[6];
    uint16_t conn_itvl;  /* in 1.25ms units */
    uint16_t mtu;
} conn_info_t;

static conn_info_t g_conns[MAX_CONNS];

static int find_conn_slot(uint16_t conn_handle) {
    for (int i = 0; i < MAX_CONNS; i++) {
        if (g_conns[i].active && g_conns[i].conn_handle == conn_handle)
            return i;
    }
    return -1;
}

static int add_conn_slot(uint16_t conn_handle) {
    for (int i = 0; i < MAX_CONNS; i++) {
        if (!g_conns[i].active) {
            g_conns[i].conn_handle = conn_handle;
            g_conns[i].active = true;
            g_conns[i].mtu = 23;
            return i;
        }
    }
    return -1;
}

static void remove_conn_slot(uint16_t conn_handle) {
    int idx = find_conn_slot(conn_handle);
    if (idx >= 0) memset(&g_conns[idx], 0, sizeof(conn_info_t));
}

static int count_active_conns(void) {
    int n = 0;
    for (int i = 0; i < MAX_CONNS; i++) if (g_conns[i].active) n++;
    return n;
}

/* ---------- GATT handles ---------- */
static uint16_t g_count_handle;
static uint16_t g_detail_handle;
static uint16_t g_param_handle;

/* ---------- GATT access callback ---------- */
static int conn_gatt_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                                struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    char buf[256];
    int len, rc;

    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        if (attr_handle == g_count_handle) {
            len = snprintf(buf, sizeof(buf), "active_connections: %d", count_active_conns());
            rc = os_mbuf_append(ctxt->om, buf, len);
            return (rc == 0) ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        else if (attr_handle == g_detail_handle) {
            int off = 0;
            for (int i = 0; i < MAX_CONNS; i++) {
                if (!g_conns[i].active) continue;
                off += snprintf(buf + off, sizeof(buf) - off,
                    "conn=%u, interval=%.2fms, mtu=%u\r\n",
                    g_conns[i].conn_handle,
                    g_conns[i].conn_itvl * 1.25f,
                    g_conns[i].mtu);
            }
            if (off == 0) off = snprintf(buf, sizeof(buf), "no connections");
            rc = os_mbuf_append(ctxt->om, buf, off);
            return (rc == 0) ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
    }
    else if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        if (attr_handle == g_param_handle) {
            uint16_t req_interval_ms = 0;
            if (OS_MBUF_PKTLEN(ctxt->om) >= 2) {
                os_mbuf_copydata(ctxt->om, 0, 2, &req_interval_ms);
            }
            if (req_interval_ms < 8 || req_interval_ms > 4000) {
                ESP_LOGW(TAG, "Invalid interval: %ums (range: 8-4000ms)", req_interval_ms);
                return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
            }
            /* Convert ms to 1.25ms units */
            uint16_t itvl_units = (uint16_t)(req_interval_ms / 1.25f);
            struct ble_gap_upd_params params = {
                .itvl_min = itvl_units,
                .itvl_max = itvl_units * 2,
                .latency = 0,
                .supervision_timeout = 400, /* 400 * 10ms = 4s */
                .min_ce_len = 0,
                .max_ce_len = 0,
            };
            rc = ble_gap_update_params(conn_handle, &params);
            if (rc == 0) {
                ESP_LOGI(TAG, "Conn param update requested: %ums (conn=%u)", req_interval_ms, conn_handle);
            } else {
                ESP_LOGE(TAG, "ble_gap_update_params failed: rc=%d", rc);
            }
            return (rc == 0) ? 0 : BLE_ATT_ERR_UNLIKELY;
        }
    }
    return BLE_ATT_ERR_UNLIKELY;
}

/* ---------- GATT service definition ---------- */
static const struct ble_gatt_svc_def conn_gatt_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(0x5555),
        .characteristics = (struct ble_gatt_chr_def[]) {
            {
                .uuid = BLE_UUID16_DECLARE(0x5551),
                .access_cb = conn_gatt_access_cb,
                .flags = BLE_GATT_CHR_F_READ,
                .val_handle = &g_count_handle,
            },
            {
                .uuid = BLE_UUID16_DECLARE(0x5552),
                .access_cb = conn_gatt_access_cb,
                .flags = BLE_GATT_CHR_F_READ,
                .val_handle = &g_detail_handle,
            },
            {
                .uuid = BLE_UUID16_DECLARE(0x5553),
                .access_cb = conn_gatt_access_cb,
                .flags = BLE_GATT_CHR_F_WRITE,
                .val_handle = &g_param_handle,
            },
            { 0 }
        },
    },
    { 0 }
};

/* ---------- Periodic stats timer ---------- */
static void stats_timer_cb(TimerHandle_t xTimer) {
    ESP_LOGI(TAG, "=== Connection Stats (every 10s) ===");
    ESP_LOGI(TAG, "Active connections: %d", count_active_conns());
    for (int i = 0; i < MAX_CONNS; i++) {
        if (!g_conns[i].active) continue;
        ESP_LOGI(TAG, "  conn=%u  interval=%.2fms  mtu=%u",
                 g_conns[i].conn_handle,
                 g_conns[i].conn_itvl * 1.25f,
                 g_conns[i].mtu);
    }
}

/* ---------- GAP event handler ---------- */
static int conn_gap_event_cb(struct ble_gap_event *event, void *arg) {
    struct ble_gap_conn_desc desc;
    int rc;

    switch (event->type) {

    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status != 0) {
            ESP_LOGE(TAG, "Connection failed: status=%d", event->connect.status);
            ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, BLE_HS_FOREVER,
                              NULL, conn_gap_event_cb, NULL);
            return 0;
        }
        rc = ble_gap_conn_find(event->connect.conn_handle, &desc);
        if (rc == 0) {
            int slot = add_conn_slot(event->connect.conn_handle);
            if (slot >= 0) {
                memcpy(g_conns[slot].peer_addr, desc.peer_ota_addr.val, 6);
                g_conns[slot].conn_itvl = desc.conn_itvl;
            }
            ESP_LOGI(TAG, "=== Connected (slot=%d) ===", slot);
            ESP_LOGI(TAG, "  conn_handle: %u", event->connect.conn_handle);
            ESP_LOGI(TAG, "  interval: %.2fms  latency: %u  timeout: %ums",
                     desc.conn_itvl * 1.25f, desc.conn_latency,
                     desc.supervision_timeout * 10);
        }
        /* Resume advertising for multi-connection */
        ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, BLE_HS_FOREVER,
                          NULL, conn_gap_event_cb, NULL);
        break;

    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "=== Disconnected ===");
        ESP_LOGI(TAG, "  conn_handle: %u  reason: 0x%02x",
                 event->disconnect.conn.conn_handle, event->disconnect.reason);
        remove_conn_slot(event->disconnect.conn.conn_handle);
        ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, BLE_HS_FOREVER,
                          NULL, conn_gap_event_cb, NULL);
        break;

    case BLE_GAP_EVENT_CONN_UPDATE:
        if (event->conn_update.status == 0) {
            int slot = find_conn_slot(event->conn_update.conn_handle);
            if (slot >= 0) g_conns[slot].conn_itvl = event->conn_update.conn_itvl;
            ESP_LOGI(TAG, "Connection param updated: conn=%u  interval=%.2fms",
                     event->conn_update.conn_handle,
                     event->conn_update.conn_itvl * 1.25f);
        } else {
            ESP_LOGW(TAG, "Connection update failed: status=%d", event->conn_update.status);
        }
        break;

    case BLE_GAP_EVENT_MTU:
        ESP_LOGI(TAG, "MTU negotiated: conn=%u  mtu=%u",
                 event->mtu.conn_handle, event->mtu.value);
        int slot = find_conn_slot(event->mtu.conn_handle);
        if (slot >= 0) g_conns[slot].mtu = event->mtu.value;
        break;

    case BLE_GAP_EVENT_SUBSCRIBE:
        ESP_LOGI(TAG, "Subscribe: conn=%u  attr=0x%04X  notify=%s",
                 event->subscribe.conn_handle, event->subscribe.attr_handle,
                 event->subscribe.cur_notify ? "ON" : "OFF");
        break;

    default:
        break;
    }
    return 0;
}

/* ---------- Sync callback ---------- */
static void conn_on_sync(void) {
    int rc;

    rc = ble_gatts_count_cfg(conn_gatt_svcs);
    assert(rc == 0);
    rc = ble_gatts_add_svcs(conn_gatt_svcs);
    assert(rc == 0);

    rc = ble_svc_gap_device_name_set(DEVICE_NAME);
    assert(rc == 0);

    /* Advertising: connectable, general discoverable */
    struct ble_gap_adv_params adv_params = {
        .conn_mode = BLE_GAP_CONN_MODE_UND,
        .disc_mode = BLE_GAP_DISC_MODE_GEN,
        .itvl_min = BLE_GAP_ADV_ITVL_MS(30),
        .itvl_max = BLE_GAP_ADV_ITVL_MS(60),
    };
    rc = ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, BLE_HS_FOREVER,
                            &adv_params, conn_gap_event_cb, NULL);
    if (rc != 0) {
        ESP_LOGE(TAG, "Advertising start failed: rc=%d", rc);
        return;
    }
    ESP_LOGI(TAG, "Advertising as \"%s\" (accepting up to %d connections)", DEVICE_NAME, MAX_CONNS);

    /* Periodic stats timer */
    TimerHandle_t stats_timer = xTimerCreate("stats", pdMS_TO_TICKS(10000),
                                              pdTRUE, NULL, stats_timer_cb);
    if (stats_timer) xTimerStart(stats_timer, 0);
}

static void conn_on_reset(int reason) {
    ESP_LOGE(TAG, "NimBLE reset: reason=%d", reason);
}

/* ---------- NimBLE host task ---------- */
static void ble_host_task(void *param) {
    ESP_LOGI(TAG, "NimBLE host task started");
    nimble_port_run();
}

/* ---------- Main ---------- */
void app_main(void) {
    int rc = nvs_flash_init();
    if (rc == ESP_ERR_NVS_NO_FREE_PAGES || rc == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        rc = nvs_flash_init();
    }
    ESP_ERROR_CHECK(rc);

    esp_nimble_hci_and_controller_init();
    nimble_port_init();

    ble_hs_cfg.sync_cb = conn_on_sync;
    ble_hs_cfg.reset_cb = conn_on_reset;

    nimble_port_freertos_init(ble_host_task);
}
