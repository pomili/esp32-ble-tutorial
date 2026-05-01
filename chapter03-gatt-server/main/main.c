/*
 * ESP32-S3 BLE Tutorial - Chapter 3: GATT Server (Peripheral)
 *
 * Demonstrates a GATT server implementing:
 *   - Device Information Service (0x180A): Manufacturer Name String
 *   - Battery Service (0x180F): Battery Level (read + notify)
 *   - Custom Service (0x2222): Read (uptime), Write (LED toggle), Notify (periodic counter)
 *
 * NimBLE stack, ESP-IDF v5.x
 */

#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/timers.h"

/* NimBLE headers */
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"

#define TAG "GATT_SERVER"

/* ------------------------------------------------------------------ */
/*  Handle storage                                                      */
/* ------------------------------------------------------------------ */
static uint16_t dis_mfr_name_handle;       /* Device Information Service: Manufacturer Name */
static uint16_t bas_battery_handle;        /* Battery Service: Battery Level */
static uint16_t custom_read_handle;        /* Custom Service: Read (uptime) */
static uint16_t custom_write_handle;       /* Custom Service: Write (LED toggle) */
static uint16_t custom_notify_handle;      /* Custom Service: Notify (periodic counter) */

/* ------------------------------------------------------------------ */
/*  Runtime state                                                       */
/* ------------------------------------------------------------------ */
static uint16_t g_conn_handle = 0;         /* Current connection handle, 0 = none */
static bool     g_led_on        = false;   /* Simulated LED state */
static uint32_t g_counter       = 0;       /* Notification counter */
static TimerHandle_t g_notify_timer = NULL;/* FreeRTOS timer for periodic notify */

/* ================================================================== */
/*  1. Device Information Service (0x180A) access callback              */
/*     Manufacturer Name String (UUID 0x2A29)                          */
/* ================================================================== */
static int dis_mfr_name_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                                   struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    /* Manufacturer Name: Espressif */
    const char *mfr_name = "Espressif";

    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        int rc = os_mbuf_append(ctxt->om, mfr_name, strlen(mfr_name));
        if (rc != 0) {
            ESP_LOGE(TAG, "DIS read: os_mbuf_append failed, rc=%d", rc);
            return BLE_ATT_ERR_UNLIKELY;
        }
        ESP_LOGI(TAG, "DIS Manufacturer Name read request -> \"%s\"", mfr_name);
        return 0;
    }

    return BLE_ATT_ERR_UNLIKELY;
}

/* ================================================================== */
/*  2. Battery Service (0x180F) access callback                         */
/*     Battery Level (UUID 0x2A19), read + notify                       */
/* ================================================================== */
static uint8_t g_battery_level = 85;

static int bas_battery_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                                  struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        int rc = os_mbuf_append(ctxt->om, &g_battery_level, sizeof(g_battery_level));
        if (rc != 0) {
            ESP_LOGE(TAG, "BAS read: os_mbuf_append failed, rc=%d", rc);
            return BLE_ATT_ERR_UNLIKELY;
        }
        ESP_LOGI(TAG, "BAS Battery Level read request -> %d%%", g_battery_level);
        return 0;
    }

    return BLE_ATT_ERR_UNLIKELY;
}

/* ================================================================== */
/*  3. Custom Service (0x2222) access callbacks                         */
/*     3a. Read characteristic (UUID 0x2223) - reports uptime in seconds */
/*     3b. Write characteristic (UUID 0x2224) - toggles simulated LED    */
/*     3c. Notify characteristic (UUID 0x2225) - periodic counter        */
/* ================================================================== */

/* --- 3a. Read characteristic: uptime in seconds --- */
static int custom_read_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                                  struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        uint32_t uptime_sec = xTaskGetTickCount() * portTICK_PERIOD_MS / 1000;
        char buf[32];
        int len = snprintf(buf, sizeof(buf), "%" PRIu32, uptime_sec);

        int rc = os_mbuf_append(ctxt->om, buf, len);
        if (rc != 0) {
            ESP_LOGE(TAG, "Custom Read: os_mbuf_append failed, rc=%d", rc);
            return BLE_ATT_ERR_UNLIKELY;
        }
        ESP_LOGI(TAG, "Custom Read (uptime) request -> %s seconds", buf);
        return 0;
    }

    return BLE_ATT_ERR_UNLIKELY;
}

/* --- 3b. Write characteristic: receives commands to toggle LED --- */
static int custom_write_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                                   struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        uint8_t val = 0;
        uint16_t om_len = OS_MBUF_PKTLEN(ctxt->om);

        if (om_len > 0) {
            int rc = os_mbuf_copydata(ctxt->om, 0, sizeof(val), &val);
            if (rc != 0) {
                ESP_LOGE(TAG, "Custom Write: os_mbuf_copydata failed, rc=%d", rc);
                return BLE_ATT_ERR_UNLIKELY;
            }
        }

        ESP_LOGI(TAG, "Custom Write received: 0x%02X (%s)",
                 val, val ? "ON" : "OFF");

        /* Toggle simulated LED based on command */
        if (val == 1) {
            g_led_on = true;
            ESP_LOGI(TAG, "Simulated LED: ON");
        } else if (val == 0) {
            g_led_on = false;
            ESP_LOGI(TAG, "Simulated LED: OFF");
        } else {
            /* Toggle */
            g_led_on = !g_led_on;
            ESP_LOGI(TAG, "Simulated LED: %s (toggled)", g_led_on ? "ON" : "OFF");
        }

        return 0;
    }

    return BLE_ATT_ERR_UNLIKELY;
}

/* --- 3c. Notify characteristic: read returns current counter --- */
static int custom_notify_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                                    struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        char buf[32];
        int len = snprintf(buf, sizeof(buf), "%" PRIu32, g_counter);

        int rc = os_mbuf_append(ctxt->om, buf, len);
        if (rc != 0) {
            ESP_LOGE(TAG, "Custom Notify read: os_mbuf_append failed, rc=%d", rc);
            return BLE_ATT_ERR_UNLIKELY;
        }
        ESP_LOGI(TAG, "Custom Notify read request -> %s", buf);
        return 0;
    }

    return BLE_ATT_ERR_UNLIKELY;
}

/* ================================================================== */
/*  Characteristic definitions (must be static-allocated at file scope) */
/* ================================================================== */

/* --- Device Information Service characteristics (0x180A) --- */
static const struct ble_gatt_chr_def dis_chars[] = {
    {
        .uuid        = BLE_UUID16_DECLARE(0x2A29),          /* Manufacturer Name String */
        .access_cb   = dis_mfr_name_access_cb,
        .flags       = BLE_GATT_CHR_F_READ,
        .val_handle  = &dis_mfr_name_handle,
    },
    { 0 }  /* Terminator */
};

/* --- Battery Service characteristics (0x180F) --- */
static const struct ble_gatt_chr_def bas_chars[] = {
    {
        .uuid        = BLE_UUID16_DECLARE(0x2A19),          /* Battery Level */
        .access_cb   = bas_battery_access_cb,
        .flags       = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY,
        .val_handle  = &bas_battery_handle,
    },
    { 0 }  /* Terminator */
};

/* --- Custom Service characteristics (0x2222) --- */
static const struct ble_gatt_chr_def custom_chars[] = {
    {
        .uuid        = BLE_UUID16_DECLARE(0x2223),          /* Read: uptime */
        .access_cb   = custom_read_access_cb,
        .flags       = BLE_GATT_CHR_F_READ,
        .val_handle  = &custom_read_handle,
    },
    {
        .uuid        = BLE_UUID16_DECLARE(0x2224),          /* Write: LED toggle */
        .access_cb   = custom_write_access_cb,
        .flags       = BLE_GATT_CHR_F_WRITE,
        .val_handle  = &custom_write_handle,
    },
    {
        .uuid        = BLE_UUID16_DECLARE(0x2225),          /* Notify: periodic counter */
        .access_cb   = custom_notify_access_cb,
        .flags       = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY,
        .val_handle  = &custom_notify_handle,
    },
    { 0 }  /* Terminator */
};

/* ================================================================== */
/*  GATT Service definitions (must be static-allocated at file scope)  */
/* ================================================================== */
static const struct ble_gatt_svc_def gatt_svcs[] = {
    {
        .type            = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid            = BLE_UUID16_DECLARE(0x180A),      /* Device Information Service */
        .characteristics = dis_chars,
    },
    {
        .type            = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid            = BLE_UUID16_DECLARE(0x180F),      /* Battery Service */
        .characteristics = bas_chars,
    },
    {
        .type            = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid            = BLE_UUID16_DECLARE(0x2222),      /* Custom Service */
        .characteristics = custom_chars,
    },
    { 0 }  /* Terminator */
};

/* ================================================================== */
/*  Helper: Send notification with data via NimBLE mbuf                */
/* ================================================================== */
static int send_notification(uint16_t conn_handle, uint16_t attr_handle,
                              const void *data, uint16_t len)
{
    struct os_mbuf *om = ble_hs_mbuf_from_flat(data, len);
    if (om == NULL) {
        ESP_LOGE(TAG, "send_notification: ble_hs_mbuf_from_flat failed");
        return BLE_HS_ENOMEM;
    }

    int rc = ble_gattc_notify_custom(conn_handle, attr_handle, om);
    if (rc != 0) {
        ESP_LOGE(TAG, "send_notification: ble_gattc_notify_custom failed, rc=%d", rc);
    }
    return rc;
}

/* ================================================================== */
/*  GAP Event Handler                                                   */
/* ================================================================== */
static int ble_gap_event_cb(struct ble_gap_event *event, void *arg)
{
    switch (event->type) {

    case BLE_GAP_EVENT_CONNECT:
        /* A central device has connected */
        if (event->connect.status == 0) {
            g_conn_handle = event->connect.conn_handle;
            ESP_LOGI(TAG, "Connected! conn_handle=%u", g_conn_handle);

            /* Start the periodic notification timer */
            if (g_notify_timer != NULL) {
                xTimerStart(g_notify_timer, 0);
            }
        } else {
            ESP_LOGE(TAG, "Connection failed, status=%d", event->connect.status);
            /* Resume advertising */
            ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, BLE_HS_FOREVER,
                              NULL, ble_gap_event_cb, NULL);
        }
        break;

    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "Disconnected, reason=%d", event->disconnect.reason);
        g_conn_handle = 0;

        /* Stop the notification timer */
        if (g_notify_timer != NULL) {
            xTimerStop(g_notify_timer, 0);
        }

        /* Resume advertising so another client can connect */
        ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, BLE_HS_FOREVER,
                          NULL, ble_gap_event_cb, NULL);
        break;

    case BLE_GAP_EVENT_NOTIFY_TX:
        /* Notification transmission status. Only log on error. */
        if (event->notify_tx.status != 0) {
            ESP_LOGW(TAG, "Notify TX error, status=%d", event->notify_tx.status);
        }
        break;

    case BLE_GAP_EVENT_SUBSCRIBE:
        /* CCCD subscription changed (client enabled/disabled notify/indicate) */
        if (event->subscribe.attr_handle == custom_notify_handle) {
            ESP_LOGI(TAG, "Notify subscription: %s",
                     event->subscribe.cur_notify ? "ENABLED" : "DISABLED");
        }
        if (event->subscribe.attr_handle == bas_battery_handle) {
            ESP_LOGI(TAG, "Battery notify subscription: %s",
                     event->subscribe.cur_notify ? "ENABLED" : "DISABLED");
        }
        break;

    case BLE_GAP_EVENT_MTU:
        ESP_LOGI(TAG, "MTU updated: conn_handle=%u, mtu=%u",
                 event->mtu.conn_handle, event->mtu.value);
        break;

    default:
        break;
    }

    return 0;
}

/* ================================================================== */
/*  FreeRTOS Timer: periodic notification (every 3 seconds)             */
/* ================================================================== */
static void notify_timer_cb(TimerHandle_t xTimer)
{
    if (g_conn_handle == 0) {
        return;  /* No client connected */
    }

    g_counter++;
    ESP_LOGI(TAG, "Timer tick: sending notification #%" PRIu32, g_counter);

    char payload[32];
    int len = snprintf(payload, sizeof(payload), "Counter: %" PRIu32, g_counter);

    send_notification(g_conn_handle, custom_notify_handle, payload, (uint16_t)len);
}

/* ================================================================== */
/*  NimBLE sync / reset callbacks                                       */
/* ================================================================== */

/**
 * on_sync: Called when the NimBLE host stack is synchronized with the
 * controller. This is where we register GATT services and start advertising.
 */
static void on_sync(void)
{
    int rc;

    /* Step 1: Count and register GATT services.
     * ble_gatts_count_cfg() assigns handles to all attributes defined in
     * gatt_svcs[]. ble_gatts_add_svcs() actually registers them in the
     * attribute database. */
    rc = ble_gatts_count_cfg(gatt_svcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gatts_count_cfg failed, rc=%d", rc);
        return;
    }

    rc = ble_gatts_add_svcs(gatt_svcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gatts_add_svcs failed, rc=%d", rc);
        return;
    }

    ESP_LOGI(TAG, "GATT services registered successfully");
    ESP_LOGI(TAG, "  - DIS (0x180A) Manufacturer Name: handle=%u", dis_mfr_name_handle);
    ESP_LOGI(TAG, "  - BAS (0x180F) Battery Level:      handle=%u", bas_battery_handle);
    ESP_LOGI(TAG, "  - Custom (0x2222) Read:            handle=%u", custom_read_handle);
    ESP_LOGI(TAG, "  - Custom (0x2222) Write:           handle=%u", custom_write_handle);
    ESP_LOGI(TAG, "  - Custom (0x2222) Notify:          handle=%u", custom_notify_handle);

    /* Step 2: Set GAP device name (included in advertising data) */
    rc = ble_svc_gap_device_name_set("ESP32-BLE-Tutorial");
    if (rc != 0) {
        ESP_LOGW(TAG, "ble_svc_gap_device_name_set failed, rc=%d", rc);
    }

    /* Step 3: Start advertising as a connectable peripheral */
    struct ble_gap_adv_params adv_params = {
        .conn_mode = BLE_GAP_CONN_MODE_UND,           /* Undirected connectable */
        .disc_mode = BLE_GAP_DISC_MODE_GEN,            /* General discoverable */
        .itvl_min  = 0,                                 /* Let stack choose */
        .itvl_max  = 0,
    };

    rc = ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, BLE_HS_FOREVER,
                            &adv_params, ble_gap_event_cb, NULL);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gap_adv_start failed, rc=%d", rc);
        return;
    }

    ESP_LOGI(TAG, "Advertising started as \"ESP32-BLE-Tutorial\"");
}

/**
 * on_reset: Called when the NimBLE host stack resets.
 */
static void on_reset(int reason)
{
    ESP_LOGE(TAG, "NimBLE host reset, reason=%d", reason);
}

/* ================================================================== */
/*  NimBLE host task (executes the NimBLE event loop)                   */
/* ================================================================== */
static void ble_host_task(void *param)
{
    ESP_LOGI(TAG, "NimBLE host task started");
    nimble_port_run();  /* This function never returns */
}

/* ================================================================== */
/*  Application Entry Point                                             */
/* ================================================================== */
void app_main(void)
{
    int rc;

    /* ---- Initialize NVS (required by NimBLE stack) ---- */
    rc = nvs_flash_init();
    if (rc == ESP_ERR_NVS_NO_FREE_PAGES || rc == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        rc = nvs_flash_init();
    }
    ESP_ERROR_CHECK(rc);
    ESP_LOGI(TAG, "NVS initialized");

    /* ---- Initialize NimBLE HCI and controller ---- */
    esp_nimble_hci_and_controller_init();
    ESP_LOGI(TAG, "NimBLE HCI + controller initialized");

    /* ---- Initialize NimBLE host stack ---- */
    nimble_port_init();
    ESP_LOGI(TAG, "NimBLE port initialized");

    /* ---- Configure sync and reset callbacks ---- */
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;

    /* ---- Create the periodic notification timer (3-second period) ---- */
    g_notify_timer = xTimerCreate(
        "notify_tmr",
        pdMS_TO_TICKS(3000),
        pdTRUE,              /* Auto-reload */
        NULL,
        notify_timer_cb
    );
    if (g_notify_timer == NULL) {
        ESP_LOGE(TAG, "Failed to create notification timer");
        return;
    }
    ESP_LOGI(TAG, "Notification timer created (period = 3000 ms)");

    /* ---- Start the NimBLE host task on the FreeRTOS scheduler ---- */
    nimble_port_freertos_init(ble_host_task);

    /* app_main returns; the NimBLE host task handles the actual BLE work. */
    ESP_LOGI(TAG, "app_main done, NimBLE host task running");
}
