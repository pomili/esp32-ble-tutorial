/*
 * Chapter 8: ESP32-S3 WiFi + BLE Coexistence Demo (NimBLE + ESP-IDF v5.x)
 *
 * 功能:
 *  - WiFi STA 与 BLE Peripheral 同时运行（共存）
 *  - GATT 服务 0x6666: WiFi RSSI, 空闲堆内存, BLE 连接状态
 *  - 每 5 秒更新 WiFi RSSI 特征并通知已订阅客户端
 *  - 每 10 秒打印共存状态摘要
 *  - 电源管理: DFS 动态调频 + Light Sleep 自动休眠
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include "esp_log.h"
#include "esp_system.h"
#include "nvs_flash.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_wifi.h"
#include "esp_pm.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

/* ---- 宏定义 ---- */
#define TAG                     "WIFI_BLE"
#define WIFI_SSID               "WiFi-BLE-Demo"
#define WIFI_PASSWORD           "esp32demo"
#define WIFI_RETRY_MS           10000
#define BLE_DEVICE_NAME         "ESP32-BLE-WiFi"
#define GATT_SVC_UUID           0x6666
#define CHAR_RSSI_UUID          0x6661
#define CHAR_HEAP_UUID          0x6662
#define CHAR_STATUS_UUID        0x6663
#define RSSI_UPDATE_MS          5000
#define STATUS_PRINT_MS         10000

/* ---- 全局状态 ---- */
static uint16_t g_conn_handle   = BLE_HS_CONN_HANDLE_NONE;
static uint16_t g_rssi_handle   = 0;
static uint16_t g_heap_handle   = 0;
static uint16_t g_status_handle = 0;
static bool g_ble_connected     = false;
static bool g_rssi_subscribed   = false;
static bool g_wifi_connected    = false;
static int  g_wifi_retry_count  = 0;

/* ---- GATT 访问回调 ---- */
static int gatt_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                          struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    uint16_t uuid = ble_uuid_u16(ctxt->chr->uuid);
    char buf[32];
    int rc;

    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        switch (uuid) {
        case CHAR_RSSI_UUID: {
            wifi_ap_record_t ap;
            snprintf(buf, sizeof(buf), "%s%d",
                     (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) ? "" : "N/A",
                     (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) ? ap.rssi : 0);
            if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK) {
                snprintf(buf, sizeof(buf), "N/A");
            } else {
                snprintf(buf, sizeof(buf), "%d", ap.rssi);
            }
            rc = os_mbuf_append(ctxt->om, buf, strlen(buf));
            return (rc == 0) ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        case CHAR_HEAP_UUID:
            snprintf(buf, sizeof(buf), "%" PRIu32, esp_get_free_heap_size());
            rc = os_mbuf_append(ctxt->om, buf, strlen(buf));
            return (rc == 0) ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        case CHAR_STATUS_UUID: {
            const char *s = g_ble_connected ? "connected" : "disconnected";
            rc = os_mbuf_append(ctxt->om, s, strlen(s));
            return (rc == 0) ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        default:
            return BLE_ATT_ERR_UNLIKELY;
        }
    }
    return 0;
}

/* ---- GATT 服务定义 ---- */
static const struct ble_gatt_svc_def gatt_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(GATT_SVC_UUID),
        .characteristics = (struct ble_gatt_chr_def[]) {
            {
                .uuid       = BLE_UUID16_DECLARE(CHAR_RSSI_UUID),
                .access_cb  = gatt_access_cb,
                .flags      = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY,
                .val_handle = &g_rssi_handle,
            },
            {
                .uuid       = BLE_UUID16_DECLARE(CHAR_HEAP_UUID),
                .access_cb  = gatt_access_cb,
                .flags      = BLE_GATT_CHR_F_READ,
                .val_handle = &g_heap_handle,
            },
            {
                .uuid       = BLE_UUID16_DECLARE(CHAR_STATUS_UUID),
                .access_cb  = gatt_access_cb,
                .flags      = BLE_GATT_CHR_F_READ,
                .val_handle = &g_status_handle,
            },
            { 0 }
        },
    },
    { 0 }
};

/* ---- 发送 WiFi RSSI 通知 ---- */
static void send_rssi_notification(void)
{
    if (!g_rssi_subscribed || g_conn_handle == BLE_HS_CONN_HANDLE_NONE) return;

    wifi_ap_record_t ap;
    char buf[8];
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        snprintf(buf, sizeof(buf), "%d", ap.rssi);
    } else {
        snprintf(buf, sizeof(buf), "N/A");
    }

    struct os_mbuf *om = ble_hs_mbuf_from_flat(buf, strlen(buf));
    if (!om) return;

    int rc = ble_gattc_notify_custom(g_conn_handle, g_rssi_handle, om);
    if (rc != 0) {
        ESP_LOGW(TAG, "Notify send failed: rc=%d", rc);
        os_mbuf_free_chain(om);
    }
}

/* ---- GAP 事件回调 ---- */
static int gap_event_cb(struct ble_gap_event *event, void *arg)
{
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            g_conn_handle = event->connect.conn_handle;
            g_ble_connected = true;
            ESP_LOGI(TAG, "BLE connected: handle=%d", g_conn_handle);
        } else {
            ESP_LOGE(TAG, "BLE connect failed: status=%d", event->connect.status);
        }
        break;

    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "BLE disconnected: reason=0x%02x", event->disconnect.reason);
        g_conn_handle = BLE_HS_CONN_HANDLE_NONE;
        g_ble_connected = false;
        g_rssi_subscribed = false;
        ble_gap_adv_start(BLE_GAP_DISC_MODE_GEN, NULL);
        break;

    case BLE_GAP_EVENT_SUBSCRIBE:
        if (event->subscribe.attr_handle == g_rssi_handle) {
            g_rssi_subscribed = (event->subscribe.cur_notify != 0);
            ESP_LOGI(TAG, "RSSI notify %s",
                     g_rssi_subscribed ? "SUBSCRIBED" : "unsubscribed");
        }
        break;

    case BLE_GAP_EVENT_MTU:
        ESP_LOGI(TAG, "MTU negotiated: %d bytes", event->mtu.value);
        break;

    default:
        break;
    }
    return 0;
}

/* ---- WiFi 事件处理（仅设置标志，不阻塞） ---- */
static void wifi_event_handler(void *arg, esp_event_base_t base,
                                int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
        ESP_LOGI(TAG, "WiFi connecting to '%s'...", WIFI_SSID);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *d = (wifi_event_sta_disconnected_t *)data;
        g_wifi_connected = false;
        g_wifi_retry_count++;
        ESP_LOGW(TAG, "WiFi disconnected (reason=%d, retry #%d)",
                 d->reason, g_wifi_retry_count);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = (ip_event_got_ip_t *)data;
        ESP_LOGI(TAG, "WiFi GOT IP: " IPSTR, IP2STR(&e->ip_info.ip));
        g_wifi_connected = true;
        g_wifi_retry_count = 0;
    }
}

/* ---- WiFi STA 初始化 ---- */
static void wifi_init_sta(void)
{
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                               &wifi_event_handler, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                               &wifi_event_handler, NULL);

    wifi_config_t sta_cfg = { .sta = { .ssid = WIFI_SSID,
                                        .password = WIFI_PASSWORD } };
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
}

/* ---- WiFi 监控任务: 定期重连 + 共存状态打印 ---- */
static void wifi_monitor_task(void *param)
{
    TickType_t last_status = xTaskGetTickCount();

    while (1) {
        TickType_t now = xTaskGetTickCount();

        /* 每 10 秒打印共存状态 */
        if ((now - last_status) >= pdMS_TO_TICKS(STATUS_PRINT_MS)) {
            wifi_ap_record_t ap;
            char ssid[33] = "N/A";
            int8_t rssi = 0;

            if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
                memcpy(ssid, ap.ssid, sizeof(ap.ssid));
                ssid[32] = '\0';
                rssi = ap.rssi;
            }

            ESP_LOGI(TAG, "========= COEX STATUS =========");
            ESP_LOGI(TAG, "WiFi: %s  SSID=%-20s RSSI=%d dBm",
                     g_wifi_connected ? "OK " : "DOWN", ssid, rssi);
            ESP_LOGI(TAG, "BLE:  %s  %s",
                     g_ble_connected ? "connected " : "advertising",
                     g_rssi_subscribed ? "(subscribed)" : "");
            ESP_LOGI(TAG, "Heap: %" PRIu32 " bytes free",
                     esp_get_free_heap_size());
            ESP_LOGI(TAG, "================================");

            /* WiFi 断开时自动重连 */
            if (!g_wifi_connected) {
                ESP_LOGI(TAG, "Attempting WiFi reconnect...");
                esp_wifi_connect();
            }
            last_status = now;
        }

        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

/* ---- BLE RSSI 通知定时器回调（从 NimBLE 上下文触发） ---- */
static TimerHandle_t g_rssi_timer = NULL;
static void rssi_timer_cb(TimerHandle_t t) {
    send_rssi_notification();
}

/* ---- NimBLE 同步回调 ---- */
static void on_sync(void)
{
    int rc;

    rc = ble_gatts_count_cfg(gatt_svcs);
    assert(rc == 0);
    rc = ble_gatts_add_svcs(gatt_svcs);
    assert(rc == 0);
    ESP_LOGI(TAG, "GATT services registered (UUID 0x%04X)", GATT_SVC_UUID);

    rc = ble_svc_gap_device_name_set(BLE_DEVICE_NAME);
    assert(rc == 0);

    rc = ble_gap_adv_start(BLE_GAP_DISC_MODE_GEN, NULL);
    if (rc != 0) {
        ESP_LOGE(TAG, "Advertising start failed: rc=%d", rc);
    } else {
        ESP_LOGI(TAG, "Advertising: '%s' (GATT Svc 0x%04X)",
                 BLE_DEVICE_NAME, GATT_SVC_UUID);
    }

    /* 启动 RSSI 通知定时器（SoftTimer，在 BLE Host 上下文中触发） */
    g_rssi_timer = xTimerCreate("rssi", pdMS_TO_TICKS(RSSI_UPDATE_MS),
                                 pdTRUE, NULL, rssi_timer_cb);
    if (g_rssi_timer) xTimerStart(g_rssi_timer, 0);
}

/* ---- NimBLE 重置回调 ---- */
static void on_reset(int reason)
{
    ESP_LOGE(TAG, "NimBLE reset: reason=%d", reason);
}

/* ---- 电源管理配置 ---- */
static void configure_power_mgmt(void)
{
    esp_pm_config_esp32s3_t pm = {
        .max_freq_mhz      = 240,
        .min_freq_mhz      = 80,
        .light_sleep_enable = true,
    };
    esp_err_t ret = esp_pm_configure(&pm);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "Power mgmt: DFS %d-%d MHz, Light Sleep enabled",
                 pm.min_freq_mhz, pm.max_freq_mhz);
    } else {
        ESP_LOGW(TAG, "Power management not configured: %s", esp_err_to_name(ret));
    }
}

/* ---- 应用入口 ---- */
void app_main(void)
{
    esp_err_t ret;

    ESP_LOGI(TAG, "===== WiFi + BLE Coexistence Demo =====");

    /* 1. nvs_flash_init */
    ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES ||
        ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    /* 2. esp_netif_init */
    esp_netif_init();

    /* 3. esp_event_loop_create_default */
    esp_event_loop_create_default();

    /* 4. esp_netif_create_default_wifi_sta */
    esp_netif_create_default_wifi_sta();

    /* 5. wifi_init_sta() */
    wifi_init_sta();

    /* 6. Power management */
    configure_power_mgmt();

    /* 7. esp_nimble_hci_and_controller_init */
    esp_nimble_hci_and_controller_init();

    /* 8. nimble_port_init */
    nimble_port_init();

    /* 9. Set NimBLE callbacks */
    ble_hs_cfg.sync_cb  = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.gatts_register_cb = gap_event_cb;

    /* 10. nimble_port_freertos_init(NULL) — starts internal BLE host task */
    nimble_port_freertos_init(NULL);

    /* 11. Create wifi_monitor_task */
    xTaskCreate(wifi_monitor_task, "wifi_mon", 3072, NULL, 3, NULL);

    ESP_LOGI(TAG, "All subsystems initialized. Coexistence running.");
}
