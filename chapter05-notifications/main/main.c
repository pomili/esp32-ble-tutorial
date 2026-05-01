/*
 * Chapter 5: BLE Notifications & Indications Demo
 * ESP32-S3 + NimBLE stack + ESP-IDF v5.x
 *
 * 本示例演示BLE通知(Notification)和指示(Indication)的完整流程。
 * 通过 #define ROLE_PERIPHERAL / ROLE_CENTRAL 选择角色编译。
 *
 * 外设角色(Peripheral/Server):
 *   - 创建服务 UUID 0x3333，包含三个特征:
 *       0x3331: Notify特征 - 每2秒发送递增计数器 (Notification)
 *       0x3332: Indicate特征 - 每5秒发送时间戳       (Indication)
 *       0x3333: Write特征  - 接收 "start"/"stop" 控制指令
 *   - 通过CCCD回调跟踪客户端订阅状态
 *   - 仅在客户端已订阅时才发送数据
 *
 * 中心角色(Central/Client):
 *   - 扫描并连接匹配名称的外设
 *   - 发现服务和特征，订阅通知和指示
 *   - 打印接收到的数据
 *   - 通过Write特征发送控制指令
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include "freertos/event_groups.h"
#include "esp_log.h"
#include "nvs_flash.h"

/* NimBLE headers */
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/util/util.h"
#include "host/ble_hs_adv.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#define TAG "CH05_NOTIFY"

/* ================================================================
 * 全局配置
 * ================================================================ */
#define DEVICE_NAME         "ESP32-NOTIFY-DEMO"
#define SERVICE_UUID        0x3333
#define CHAR_NOTIFY_UUID    0x3331
#define CHAR_INDICATE_UUID  0x3332
#define CHAR_WRITE_UUID     0x3333

/* 选择编译角色: ROLE_PERIPHERAL (服务端) 或 ROLE_CENTRAL (客户端) */
#define ROLE_PERIPHERAL
// #define ROLE_CENTRAL

/* ================================================================
 * 连接跟踪 (用于多连接场景)
 * ================================================================ */
#define MAX_CLIENTS         4

typedef struct {
    uint16_t conn_handle;
    bool     notify_subscribed;    /* CCCD 写入 0x0001 */
    bool     indicate_subscribed;  /* CCCD 写入 0x0002 */
    bool     active;
} client_t;

static client_t g_clients[MAX_CLIENTS];

static int find_client_idx(uint16_t conn_handle) {
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (g_clients[i].active && g_clients[i].conn_handle == conn_handle) {
            return i;
        }
    }
    return -1;
}

static int add_client(uint16_t conn_handle) {
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (!g_clients[i].active) {
            g_clients[i].conn_handle = conn_handle;
            g_clients[i].notify_subscribed = false;
            g_clients[i].indicate_subscribed = false;
            g_clients[i].active = true;
            return i;
        }
    }
    return -1;
}

static void remove_client(uint16_t conn_handle) {
    int idx = find_client_idx(conn_handle);
    if (idx >= 0) {
        memset(&g_clients[idx], 0, sizeof(client_t));
    }
}

/* 检查是否有任何客户端订阅了通知/指示 */
static bool has_notify_subscriber(void) {
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (g_clients[i].active && g_clients[i].notify_subscribed) return true;
    }
    return false;
}

static bool has_indicate_subscriber(void) {
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (g_clients[i].active && g_clients[i].indicate_subscribed) return true;
    }
    return false;
}

/* ================================================================
 * 服务端: GATT 服务定义
 * ================================================================ */
#ifdef ROLE_PERIPHERAL

static uint16_t g_notify_val_handle = 0;
static uint16_t g_indicate_val_handle = 0;
static uint16_t g_write_val_handle = 0;

static bool g_sending_active = true;  /* start/stop 控制 */

/* FreeRTOS定时器句柄 */
static TimerHandle_t g_notify_timer = NULL;
static TimerHandle_t g_indicate_timer = NULL;

/* 同步事件组 */
static EventGroupHandle_t g_sync_evt_group = NULL;
#define SYNC_BIT_NOTIFY    BIT0
#define SYNC_BIT_INDICATE  BIT1

static uint32_t g_counter = 0;

/*
 * GATT访问回调
 * 处理特征值的读写以及CCCD描述符的写入。
 * NimBLE在定义了 NOTIFY/INDICATE 标志的特征后会自动添加CCCD，
 * CCCD句柄 = 特征值句柄 + 1。
 */
static int
gatt_svr_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                   struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    uint16_t cccd_val;

    switch (ctxt->op) {

    /* --- CCCD描述符写入 --------------------------------
     * 客户端通过写入CCCD来订阅/取消订阅通知或指示:
     *   0x0001 = 订阅通知 (Notification)
     *   0x0002 = 订阅指示 (Indication)
     *   0x0000 = 取消订阅
     *
     * CCCD的attr_handle = 特征值句柄 + 1
     * -------------------------------------------------- */
    case BLE_GATT_ACCESS_OP_WRITE_CHR:
    case BLE_GATT_ACCESS_OP_WRITE_DSC:

        /* 判断是否写入Notify特征的CCCD */
        if (g_notify_val_handle != 0 &&
            attr_handle == g_notify_val_handle + 1) {
            assert(ctxt->om->om_len >= 2);
            cccd_val = *(uint16_t *)(ctxt->om->om_data);
            int idx = find_client_idx(conn_handle);
            if (idx >= 0) {
                g_clients[idx].notify_subscribed = (cccd_val != 0);
                ESP_LOGI(TAG, "Client %d Notify CCCD = 0x%04X (%s)",
                         conn_handle, cccd_val,
                         g_clients[idx].notify_subscribed ? "subscribed" : "unsubscribed");
            }
            return 0;
        }

        /* 判断是否写入Indicate特征的CCCD */
        if (g_indicate_val_handle != 0 &&
            attr_handle == g_indicate_val_handle + 1) {
            assert(ctxt->om->om_len >= 2);
            cccd_val = *(uint16_t *)(ctxt->om->om_data);
            int idx = find_client_idx(conn_handle);
            if (idx >= 0) {
                g_clients[idx].indicate_subscribed = (cccd_val != 0);
                ESP_LOGI(TAG, "Client %d Indicate CCCD = 0x%04X (%s)",
                         conn_handle, cccd_val,
                         g_clients[idx].indicate_subscribed ? "subscribed" : "unsubscribed");
            }
            return 0;
        }

        /* Write特征 (0x3333): 接收 "start"/"stop" 指令 */
        if (g_write_val_handle != 0 && attr_handle == g_write_val_handle) {
            if (ctxt->om->om_len >= 4) {
                char cmd[16] = {0};
                int copy_len = (ctxt->om->om_len < (int)sizeof(cmd) - 1)
                               ? ctxt->om->om_len : (int)sizeof(cmd) - 1;
                memcpy(cmd, ctxt->om->om_data, copy_len);

                if (strncmp(cmd, "start", 5) == 0) {
                    g_sending_active = true;
                    ESP_LOGI(TAG, "Command: START - notifications enabled");
                } else if (strncmp(cmd, "stop", 4) == 0) {
                    g_sending_active = false;
                    ESP_LOGI(TAG, "Command: STOP - notifications disabled");
                } else {
                    ESP_LOGW(TAG, "Unknown command: '%s' (use 'start' or 'stop')", cmd);
                }
            }
            return 0;
        }
        break;

    default:
        break;
    }

    return BLE_ATT_ERR_UNLIKELY;
}

/* GATT服务定义 — NimBLE会自动为NOTIFY/INDICATE特征添加CCCD */
static const struct ble_gatt_svc_def gatt_svr_svcs[] = {
    {
        .uuid = BLE_UUID16_DECLARE(SERVICE_UUID),
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .characteristics = (struct ble_gatt_chr_def[]) {
            {
                /* Notify特征: 每2秒发送计数器 */
                .uuid = BLE_UUID16_DECLARE(CHAR_NOTIFY_UUID),
                .access_cb = gatt_svr_access_cb,
                .flags = BLE_GATT_CHR_F_NOTIFY,
                .val_handle = &g_notify_val_handle,
            },
            {
                /* Indicate特征: 每5秒发送时间戳 */
                .uuid = BLE_UUID16_DECLARE(CHAR_INDICATE_UUID),
                .access_cb = gatt_svr_access_cb,
                .flags = BLE_GATT_CHR_F_INDICATE,
                .val_handle = &g_indicate_val_handle,
            },
            {
                /* Write特征: 接收控制指令 */
                .uuid = BLE_UUID16_DECLARE(CHAR_WRITE_UUID),
                .access_cb = gatt_svr_access_cb,
                .flags = BLE_GATT_CHR_F_WRITE,
                .val_handle = &g_write_val_handle,
            },
            { 0 }  /* 数组结束标记 */
        },
    },
    { 0 }  /* 服务列表结束标记 */
};

/* ================================================================
 * 发送通知和指示
 * ================================================================ */

/*
 * 发送通知到所有已订阅的客户端
 * 通知(Notification): 发送后不等待确认，不保证送达
 */
static void
send_notification_to_subscribers(void)
{
    if (!g_sending_active) return;
    if (g_notify_val_handle == 0) return;

    uint32_t counter = g_counter++;
    uint8_t data[4];
    data[0] = (counter >> 24) & 0xFF;
    data[1] = (counter >> 16) & 0xFF;
    data[2] = (counter >> 8) & 0xFF;
    data[3] = counter & 0xFF;

    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (!g_clients[i].active || !g_clients[i].notify_subscribed) {
            continue;
        }

        struct os_mbuf *om = ble_hs_mbuf_from_flat(data, sizeof(data));
        if (om == NULL) {
            ESP_LOGE(TAG, "Failed to alloc mbuf for notification");
            continue;
        }

        int rc = ble_gattc_notify_custom(g_clients[i].conn_handle,
                                         g_notify_val_handle, om);
        if (rc == 0) {
            ESP_LOGI(TAG, "Notification sent to conn=%d: counter=%" PRIu32,
                     g_clients[i].conn_handle, counter);
        } else {
            ESP_LOGE(TAG, "Notification failed to conn=%d, rc=%d",
                     g_clients[i].conn_handle, rc);
            os_mbuf_free_chain(om);
        }
    }
}

/*
 * 发送指示到所有已订阅的客户端
 * 指示(Indication): 发送后等待客户端确认(ACK)，保证送达
 */
static void
send_indication_to_subscribers(void)
{
    if (!g_sending_active) return;
    if (g_indicate_val_handle == 0) return;

    /* 构造时间戳数据 */
    int64_t timestamp_ms = esp_timer_get_time() / 1000;
    uint8_t data[8];
    data[0] = (timestamp_ms >> 56) & 0xFF;
    data[1] = (timestamp_ms >> 48) & 0xFF;
    data[2] = (timestamp_ms >> 40) & 0xFF;
    data[3] = (timestamp_ms >> 32) & 0xFF;
    data[4] = (timestamp_ms >> 24) & 0xFF;
    data[5] = (timestamp_ms >> 16) & 0xFF;
    data[6] = (timestamp_ms >> 8) & 0xFF;
    data[7] = timestamp_ms & 0xFF;

    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (!g_clients[i].active || !g_clients[i].indicate_subscribed) {
            continue;
        }

        struct os_mbuf *om = ble_hs_mbuf_from_flat(data, sizeof(data));
        if (om == NULL) {
            ESP_LOGE(TAG, "Failed to alloc mbuf for indication");
            continue;
        }

        int rc = ble_gattc_indicate_custom(g_clients[i].conn_handle,
                                           g_indicate_val_handle, om);
        if (rc == 0) {
            ESP_LOGI(TAG, "Indication confirmed by conn=%d: ts=%" PRIu64 " ms",
                     g_clients[i].conn_handle, timestamp_ms);
        } else {
            ESP_LOGE(TAG, "Indication failed to conn=%d, rc=%d",
                     g_clients[i].conn_handle, rc);
            os_mbuf_free_chain(om);
        }
    }
}

/* --- FreeRTOS定时器回调 ----------------------------------- */
static void notify_timer_cb(TimerHandle_t xTimer) {
    BaseType_t xHigherPriorityTaskWoken = pdFALSE;
    xEventGroupSetBitsFromISR(g_sync_evt_group, SYNC_BIT_NOTIFY,
                              &xHigherPriorityTaskWoken);
    portYIELD_FROM_ISR(xHigherPriorityTaskWoken);
}

static void indicate_timer_cb(TimerHandle_t xTimer) {
    BaseType_t xHigherPriorityTaskWoken = pdFALSE;
    xEventGroupSetBitsFromISR(g_sync_evt_group, SYNC_BIT_INDICATE,
                              &xHigherPriorityTaskWoken);
    portYIELD_FROM_ISR(xHigherPriorityTaskWoken);
}

/* ================================================================
 * BLE GAP事件处理
 * ================================================================ */
static int
peripheral_gap_event_cb(struct ble_gap_event *event, void *arg)
{
    struct ble_gap_conn_desc desc;
    int rc;

    switch (event->type) {

    case BLE_GAP_EVENT_CONNECT:
        /* 新连接建立 */
        if (event->connect.status != 0) {
            ESP_LOGE(TAG, "Connection failed, status=%d", event->connect.status);
            return 0;
        }

        rc = ble_gap_conn_find(event->connect.conn_handle, &desc);
        if (rc != 0) {
            ESP_LOGE(TAG, "ble_gap_conn_find failed: %d", rc);
            return 0;
        }

        add_client(event->connect.conn_handle);
        ESP_LOGI(TAG, "=== Connected ===");
        ESP_LOGI(TAG, "  Conn handle: %d", event->connect.conn_handle);
        ESP_LOGI(TAG, "  Peer addr:   %02x:%02x:%02x:%02x:%02x:%02x",
                 desc.peer_ota_addr.val[5], desc.peer_ota_addr.val[4],
                 desc.peer_ota_addr.val[3], desc.peer_ota_addr.val[2],
                 desc.peer_ota_addr.val[1], desc.peer_ota_addr.val[0]);

        /* 启动广告以便接受更多连接 */
        ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, BLE_HS_FOREVER,
                          NULL, NULL, NULL);
        return 0;

    case BLE_GAP_EVENT_DISCONNECT:
        /* 连接断开 */
        ESP_LOGI(TAG, "=== Disconnected ===");
        ESP_LOGI(TAG, "  Conn handle: %d, Reason: 0x%02x",
                 event->disconnect.conn.conn_handle,
                 event->disconnect.reason);

        remove_client(event->disconnect.conn.conn_handle);

        /* 重新开始广告 */
        ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, BLE_HS_FOREVER,
                          NULL, NULL, NULL);
        return 0;

    case BLE_GAP_EVENT_SUBSCRIBE:
        /* CCCD订阅事件:
         * 当客户端通过CCCD订阅/取消订阅时触发。
         * 此事件作为CCCD写入的补充通知，可用于确认订阅状态。
         */
        ESP_LOGI(TAG, "=== Subscribe Event ===");
        ESP_LOGI(TAG, "  Conn handle:  %d", event->subscribe.conn_handle);
        ESP_LOGI(TAG, "  Attr handle:  %d", event->subscribe.attr_handle);
        ESP_LOGI(TAG, "  Cur notify:   %d", event->subscribe.cur_notify);
        ESP_LOGI(TAG, "  Cur indicate: %d", event->subscribe.cur_indicate);
        ESP_LOGI(TAG, "  Prev notify:  %d", event->subscribe.prev_notify);
        ESP_LOGI(TAG, "  Prev indicate:%d", event->subscribe.prev_indicate);
        return 0;

    case BLE_GAP_EVENT_MTU:
        ESP_LOGI(TAG, "MTU negotiated: conn=%d, mtu=%d",
                 event->mtu.conn_handle, event->mtu.value);
        return 0;

    default:
        return 0;
    }
}

/* 广告启动后回调 */
static void
peripheral_on_sync(void)
{
    int rc;

    /* 注册GATT服务 */
    rc = ble_gatts_count_cfg(gatt_svr_svcs);
    assert(rc == 0);
    rc = ble_gatts_add_svcs(gatt_svr_svcs);
    assert(rc == 0);
    ESP_LOGI(TAG, "GATT services registered");

    /* 设置设备名称 */
    rc = ble_svc_gap_device_name_set(DEVICE_NAME);
    assert(rc == 0);

    /* 配置广告数据 */
    struct ble_hs_adv_fields adv_fields = {0};
    adv_fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    adv_fields.tx_pwr_lvl_is_present = true;
    adv_fields.tx_pwr_lvl = BLE_HS_ADV_TX_PWR_LVL_AUTO;
    adv_fields.name = (uint8_t *)DEVICE_NAME;
    adv_fields.name_len = strlen(DEVICE_NAME);
    adv_fields.name_is_complete = true;

    rc = ble_gap_adv_set_fields(&adv_fields);
    assert(rc == 0);

    /* 启动广告 (持续广播以接受多连接) */
    rc = ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, BLE_HS_FOREVER,
                           peripheral_gap_event_cb, NULL);
    assert(rc == 0);
    ESP_LOGI(TAG, "Advertising started, device name: '%s'", DEVICE_NAME);

    /* 创建并启动定时器 */
    g_sync_evt_group = xEventGroupCreate();
    assert(g_sync_evt_group != NULL);

    g_notify_timer = xTimerCreate("notify_tmr",
                                  pdMS_TO_TICKS(2000),   /* 2秒周期 */
                                  pdTRUE,                 /* 自动重载 */
                                  (void *)0,
                                  notify_timer_cb);
    assert(g_notify_timer != NULL);

    g_indicate_timer = xTimerCreate("indicate_tmr",
                                    pdMS_TO_TICKS(5000), /* 5秒周期 */
                                    pdTRUE,               /* 自动重载 */
                                    (void *)1,
                                    indicate_timer_cb);
    assert(g_indicate_timer != NULL);

    xTimerStart(g_notify_timer, pdMS_TO_TICKS(2000));
    xTimerStart(g_indicate_timer, pdMS_TO_TICKS(5000));
    ESP_LOGI(TAG, "Timers started: notify=2s, indicate=5s");

    /* 事件处理循环 */
    while (1) {
        EventBits_t bits = xEventGroupWaitBits(
            g_sync_evt_group,
            SYNC_BIT_NOTIFY | SYNC_BIT_INDICATE,
            pdTRUE,    /* 读取后清除 */
            pdFALSE,   /* 等待任意一个bit */
            pdMS_TO_TICKS(1000));

        if (bits & SYNC_BIT_NOTIFY) {
            send_notification_to_subscribers();
        }
        if (bits & SYNC_BIT_INDICATE) {
            send_indication_to_subscribers();
        }
    }
}

/* NimBLE主机重置回调 */
static void
peripheral_on_reset(int reason)
{
    ESP_LOGE(TAG, "BLE host reset, reason=%d", reason);
}

#endif /* ROLE_PERIPHERAL */

/* ================================================================
 * 客户端: 中心设备角色
 * ================================================================ */
#ifdef ROLE_CENTRAL

static uint16_t g_central_conn_handle = BLE_HS_CONN_HANDLE_NONE;
static uint16_t g_notify_cccd_handle = 0;
static uint16_t g_indicate_cccd_handle = 0;
static uint16_t g_write_chr_handle = 0;
static bool g_svc_discovery_done = false;

/* 通过写入CCCD订阅通知/指示 */
static int
central_subscribe(uint16_t conn_handle, uint16_t cccd_handle, uint16_t cccd_val)
{
    if (cccd_handle == 0) {
        ESP_LOGE(TAG, "CCCD handle not found");
        return -1;
    }

    int rc = ble_gattc_write_flat(conn_handle, cccd_handle,
                                  &cccd_val, sizeof(cccd_val),
                                  NULL, NULL);
    if (rc == 0) {
        ESP_LOGI(TAG, "CCCD write success: handle=0x%04X, value=0x%04X (%s)",
                 cccd_handle, cccd_val,
                 (cccd_val == 0x0001) ? "notify" :
                 (cccd_val == 0x0002) ? "indicate" : "unknown");
    } else {
        ESP_LOGE(TAG, "CCCD write failed: rc=%d", rc);
    }
    return rc;
}

/* 发送控制指令 "start" / "stop" */
static int
central_send_command(uint16_t conn_handle, const char *cmd)
{
    if (g_write_chr_handle == 0) {
        ESP_LOGE(TAG, "Write characteristic handle not found");
        return -1;
    }

    int rc = ble_gattc_write_flat(conn_handle, g_write_chr_handle,
                                  cmd, strlen(cmd),
                                  NULL, NULL);
    if (rc == 0) {
        ESP_LOGI(TAG, "Command sent: '%s'", cmd);
    } else {
        ESP_LOGE(TAG, "Command send failed: rc=%d", rc);
    }
    return rc;
}

/* ================================================================
 * 客户端: 服务与特征发现
 * ================================================================ */

/* 描述符发现回调 — 查找 CCCD (UUID 0x2902) */
static int
central_dsc_discovery_cb(uint16_t conn_handle, const struct ble_gatt_error *error,
                         uint16_t chr_val_handle, const struct ble_gatt_dsc *dsc,
                         void *arg)
{
    if (error->status != 0 && error->status != BLE_HS_EDONE) {
        ESP_LOGE(TAG, "Descriptor discovery error: status=%d", error->status);
        return 0;
    }

    if (error->status == BLE_HS_EDONE) {
        /* 描述符发现完成 */
        if (*(uint16_t *)arg == CHAR_NOTIFY_UUID) {
            ESP_LOGI(TAG, "Descriptor discovery done for Notify char");
        } else if (*(uint16_t *)arg == CHAR_INDICATE_UUID) {
            ESP_LOGI(TAG, "Descriptor discovery done for Indicate char");
        }
        return 0;
    }

    /* 检查是否为 CCCD (UUID 0x2902) */
    if (ble_uuid_u16(&dsc->uuid.u) == 0x2902) {
        if (*(uint16_t *)arg == CHAR_NOTIFY_UUID) {
            g_notify_cccd_handle = dsc->handle;
            ESP_LOGI(TAG, "Found Notify CCCD: handle=0x%04X", dsc->handle);
        } else if (*(uint16_t *)arg == CHAR_INDICATE_UUID) {
            g_indicate_cccd_handle = dsc->handle;
            ESP_LOGI(TAG, "Found Indicate CCCD: handle=0x%04X", dsc->handle);
        }
    }

    return 0;
}

/* 特征发现回调 */
static int
central_chr_discovery_cb(uint16_t conn_handle, const struct ble_gatt_error *error,
                         const struct ble_gatt_chr *chr, void *arg)
{
    static uint16_t last_chr_uuid = 0;

    if (error->status != 0 && error->status != BLE_HS_EDONE) {
        ESP_LOGE(TAG, "Characteristic discovery error: status=%d", error->status);
        return 0;
    }

    if (error->status == BLE_HS_EDONE) {
        ESP_LOGI(TAG, "Characteristic discovery complete");
        return 0;
    }

    uint16_t uuid16 = ble_uuid_u16(&chr->uuid.u);
    ESP_LOGI(TAG, "Found characteristic: UUID=0x%04X, handle=0x%04X, properties=0x%02X",
             uuid16, chr->val_handle, chr->properties);

    if (uuid16 == CHAR_NOTIFY_UUID) {
        last_chr_uuid = CHAR_NOTIFY_UUID;
        /* 发现此特征的描述符以找到 CCCD */
        ble_gattc_disc_all_dscs(conn_handle, chr->val_handle,
                                chr->def_handle,
                                central_dsc_discovery_cb, &last_chr_uuid);
    } else if (uuid16 == CHAR_INDICATE_UUID) {
        last_chr_uuid = CHAR_INDICATE_UUID;
        ble_gattc_disc_all_dscs(conn_handle, chr->val_handle,
                                chr->def_handle,
                                central_dsc_discovery_cb, &last_chr_uuid);
    } else if (uuid16 == CHAR_WRITE_UUID) {
        g_write_chr_handle = chr->val_handle;
        ESP_LOGI(TAG, "Found Write char: handle=0x%04X", chr->val_handle);
    }

    return 0;
}

/* 服务发现回调 */
static int
central_svc_discovery_cb(uint16_t conn_handle, const struct ble_gatt_error *error,
                         const struct ble_gatt_svc *service, void *arg)
{
    if (error->status != 0 && error->status != BLE_HS_EDONE) {
        ESP_LOGE(TAG, "Service discovery error: status=%d", error->status);
        return 0;
    }

    if (error->status == BLE_HS_EDONE) {
        ESP_LOGI(TAG, "Service discovery complete");
        if (!g_svc_discovery_done) {
            g_svc_discovery_done = true;
        }
        return 0;
    }

    uint16_t uuid16 = ble_uuid_u16(&service->uuid.u);
    ESP_LOGI(TAG, "Found service: UUID=0x%04X, start_handle=0x%04X, end_handle=0x%04X",
             uuid16, service->start_handle, service->end_handle);

    if (uuid16 == SERVICE_UUID) {
        /* 发现服务中的特征 */
        ble_gattc_disc_all_chrs(conn_handle, service->start_handle,
                                service->end_handle,
                                central_chr_discovery_cb, NULL);
    }

    return 0;
}

/* ================================================================
 * 客户端: BLE GAP事件处理
 * ================================================================ */
static int
central_gap_event_cb(struct ble_gap_event *event, void *arg)
{
    struct ble_gap_conn_desc desc;
    int rc;

    switch (event->type) {

    case BLE_GAP_EVENT_DISC:
        /* 扫描结果 */
        if (event->disc.event_type == BLE_HCI_ADV_RPT_EVTYPE_ADV_IND ||
            event->disc.event_type == BLE_HCI_ADV_RPT_EVTYPE_DIR_IND) {

            struct ble_hs_adv_fields fields;
            rc = ble_hs_adv_parse_fields(&fields, event->disc.data,
                                         event->disc.length_data);
            if (rc != 0) return 0;

            /* 检查设备名称是否匹配 */
            if (fields.name != NULL && fields.name_len > 0) {
                char name[32] = {0};
                int copy_len = (fields.name_len < (int)sizeof(name) - 1)
                               ? fields.name_len : (int)sizeof(name) - 1;
                memcpy(name, fields.name, copy_len);

                if (strncmp(name, "ESP32-NOTIFY", 12) == 0) {
                    ESP_LOGI(TAG, "Found target device: '%s', addr=%02x:%02x:%02x:%02x:%02x:%02x, rssi=%d",
                             name,
                             event->disc.addr.val[5], event->disc.addr.val[4],
                             event->disc.addr.val[3], event->disc.addr.val[2],
                             event->disc.addr.val[1], event->disc.addr.val[0],
                             event->disc.rssi);

                    /* 停止扫描并连接 */
                    ble_gap_disc_cancel();
                    rc = ble_gap_connect(BLE_OWN_ADDR_PUBLIC,
                                         &event->disc.addr,
                                         3000, NULL,
                                         central_gap_event_cb, NULL);
                    if (rc != 0) {
                        ESP_LOGE(TAG, "ble_gap_connect failed: %d", rc);
                    }
                }
            }
        }
        return 0;

    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status != 0) {
            ESP_LOGE(TAG, "Connection failed, status=%d", event->connect.status);
            /* 重新开始扫描 */
            ble_gap_disc(BLE_OWN_ADDR_PUBLIC, BLE_HS_FOREVER,
                         NULL, central_gap_event_cb, NULL);
            return 0;
        }

        g_central_conn_handle = event->connect.conn_handle;
        ESP_LOGI(TAG, "=== Connected to peripheral ===");
        ESP_LOGI(TAG, "  Conn handle: %d", g_central_conn_handle);

        /* 设置首选MTU */
        ble_att_set_preferred_mtu(256);

        /* 开始服务发现 */
        ble_uuid16_t svc_uuid = BLE_UUID16_INIT(SERVICE_UUID);
        ble_gattc_disc_svc_by_uuid(g_central_conn_handle, &svc_uuid.u,
                                   central_svc_discovery_cb, NULL);
        return 0;

    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "=== Disconnected ===");
        ESP_LOGI(TAG, "  Reason: 0x%02x", event->disconnect.reason);
        g_central_conn_handle = BLE_HS_CONN_HANDLE_NONE;
        g_notify_cccd_handle = 0;
        g_indicate_cccd_handle = 0;
        g_write_chr_handle = 0;
        g_svc_discovery_done = false;

        /* 重新扫描 */
        ble_gap_disc(BLE_OWN_ADDR_PUBLIC, BLE_HS_FOREVER,
                     NULL, central_gap_event_cb, NULL);
        return 0;

    case BLE_GAP_EVENT_NOTIFY_RX:
        /* 收到通知或指示数据
         * indication=1 表示这是指示(已自动确认)
         * indication=0 表示这是通知
         */
        {
            char data_hex[128] = {0};
            int max_len = event->notify_rx.length;
            if (max_len > 60) max_len = 60;
            for (int i = 0; i < max_len; i++) {
                snprintf(data_hex + i * 2, 4, "%02X",
                         event->notify_rx.data[i]);
            }

            const char *type_str = event->notify_rx.indication
                                   ? "INDICATION" : "NOTIFICATION";
            ESP_LOGI(TAG, "=== %s Received ===", type_str);
            ESP_LOGI(TAG, "  Conn handle:  %d", event->notify_rx.conn_handle);
            ESP_LOGI(TAG, "  Attr handle:  0x%04X", event->notify_rx.attr_handle);
            ESP_LOGI(TAG, "  Length:       %d", event->notify_rx.length);
            ESP_LOGI(TAG, "  Data (hex):   %s", data_hex);

            /* 解析计数器 (Notify) */
            if (event->notify_rx.attr_handle == g_notify_val_handle &&
                event->notify_rx.length >= 4) {
                uint32_t counter = ((uint32_t)event->notify_rx.data[0] << 24) |
                                   ((uint32_t)event->notify_rx.data[1] << 16) |
                                   ((uint32_t)event->notify_rx.data[2] << 8)  |
                                   ((uint32_t)event->notify_rx.data[3]);
                ESP_LOGI(TAG, "  Counter:      %" PRIu32, counter);
            }
        }
        return 0;

    case BLE_GAP_EVENT_MTU:
        ESP_LOGI(TAG, "MTU negotiated: conn=%d, mtu=%d",
                 event->mtu.conn_handle, event->mtu.value);
        return 0;

    default:
        return 0;
    }
}

/* 同步回调 — 开始扫描 */
static void
central_on_sync(void)
{
    int rc;

    ESP_LOGI(TAG, "Central: starting device scan...");

    /* 扫描参数: 被动扫描, 无限时 */
    struct ble_gap_disc_params disc_params = {
        .itvl = BLE_GAP_SCAN_FAST_INTERVAL,
        .window = BLE_GAP_SCAN_FAST_WINDOW,
        .filter_policy = BLE_HCI_SCAN_FILT_NO_WL,
        .limited = 0,
        .passive = 0,  /* active scan for more info */
        .filter_duplicates = 0,
    };

    rc = ble_gap_disc(BLE_OWN_ADDR_PUBLIC, BLE_HS_FOREVER,
                      &disc_params, central_gap_event_cb, NULL);
    if (rc != 0) {
        ESP_LOGE(TAG, "Failed to start scan: %d", rc);
    }
}

static void
central_on_reset(int reason)
{
    ESP_LOGE(TAG, "BLE host reset, reason=%d", reason);
}

#endif /* ROLE_CENTRAL */

/* ================================================================
 * 应用入口
 * ================================================================ */
void
app_main(void)
{
    int rc;

    /* 初始化NVS */
    rc = nvs_flash_init();
    if (rc == ESP_ERR_NVS_NO_FREE_PAGES ||
        rc == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        rc = nvs_flash_init();
    }
    ESP_ERROR_CHECK(rc);

    ESP_LOGI(TAG, "========================================");
#ifdef ROLE_PERIPHERAL
    ESP_LOGI(TAG, "  Chapter 5: Notifications & Indications");
    ESP_LOGI(TAG, "  Role: PERIPHERAL (Server)");
#elif defined(ROLE_CENTRAL)
    ESP_LOGI(TAG, "  Chapter 5: Notifications & Indications");
    ESP_LOGI(TAG, "  Role: CENTRAL (Client)");
#endif
    ESP_LOGI(TAG, "========================================");

    /* 初始化NimBLE */
    esp_nimble_hci_and_controller_init();
    nimble_port_init();

    /* 配置同步和重置回调 */
#ifdef ROLE_PERIPHERAL
    ble_hs_cfg.sync_cb = peripheral_on_sync;
    ble_hs_cfg.reset_cb = peripheral_on_reset;
#elif defined(ROLE_CENTRAL)
    ble_hs_cfg.sync_cb = central_on_sync;
    ble_hs_cfg.reset_cb = central_on_reset;
#endif

    /* 配置安全相关设置 (本示例不配对) */
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;
    ble_hs_cfg.sm_bonding = 0;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 0;

    /* 启动NimBLE FreeRTOS任务 */
    nimble_port_freertos_init(NULL);

    /* app_main 任务挂起，BLE主机在自己的任务中运行 */
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
