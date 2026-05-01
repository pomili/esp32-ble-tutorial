/*
 * Chapter 7: BLE Security Demo (ESP32-S3 + NimBLE)
 *
 * 功能演示:
 *  - Security Manager (SM) 配置: Display Only, bonding, MITM, LE Secure Connections
 *  - GATT 服务: 公开特性 / 加密保护特性 / 绑定保护特性
 *  - 配对流程: Just Works (Display Only), Passkey Display
 *  - 绑定信息 NVS 持久化存储
 *  - 重新连接已绑定设备
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "esp_system.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_store.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"

#define TAG "BLE_SEC"

/* ---- GATT Service & Characteristic UUIDs ---- */
#define SEC_SERVICE_UUID          0x4444
#define CHAR_PUBLIC_UUID          0x4441
#define CHAR_PROTECTED_UUID       0x4442
#define CHAR_BONDED_UUID          0x4443

/* ---- Pairing / Security Configuration ---- */
#define PAIRING_DELAY_MS          3000   /* 连接后延迟 3 秒发起配对 */
#define PASSKEY_VALUE             123456 /* 固定 Passkey（Display Only 场景） */

/* ---- Connection handle tracking ---- */
static uint16_t g_conn_handle = BLE_HS_CONN_HANDLE_NONE;

/* ---- GATT 读写回调函数声明 ---- */
static int sec_gatt_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                              struct ble_gatt_access_ctxt *ctxt, void *arg);

/* ---- GATT 服务定义 ---- */
/* 公开特性值 (0x4441): 无需加密即可读取 */
static const char *public_value = "public data";

/* 保护特性值 (0x4442): 需要链路加密才能读取 */
static const char *protected_value = "encrypted data";

/* 绑定特性值 (0x4443): 需要绑定才能读取 */
static const char *bonded_value = "bonded-only data";

static const struct ble_gatt_svc_def sec_gatt_svcs[] = {
    {
        /* 服务: UUID 0x4444 */
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(SEC_SERVICE_UUID),
        .characteristics = (struct ble_gatt_chr_def[]) {
            {
                /* 公开特性: UUID 0x4441, 读取无需加密 */
                .uuid = BLE_UUID16_DECLARE(CHAR_PUBLIC_UUID),
                .access_cb = sec_gatt_access_cb,
                .flags = BLE_GATT_CHR_F_READ,
            },
            {
                /* 保护特性: UUID 0x4442, 读取需要链路加密 */
                .uuid = BLE_UUID16_DECLARE(CHAR_PROTECTED_UUID),
                .access_cb = sec_gatt_access_cb,
                .flags = BLE_GATT_CHR_F_READ,
            },
            {
                /* 绑定特性: UUID 0x4443, 仅已绑定设备可读 */
                .uuid = BLE_UUID16_DECLARE(CHAR_BONDED_UUID),
                .access_cb = sec_gatt_access_cb,
                .flags = BLE_GATT_CHR_F_READ,
            },
            {
                0, /* 空终止 */
            }
        },
    },
    {
        0, /* 空终止 */
    },
};

/* ---- 安全密钥分发回调 ---- */

/**
 * @brief Passkey 回调 — Display Only 模式下显示 Passkey
 *
 * 当配对需要显示 Passkey 时，此函数被调用。
 * 在 Display Only 场景中，设备显示一个固定的或随机的 6 位数字。
 * 调用 ble_sm_inject_io() 确认 Passkey 已显示。
 */
static int sm_passkey_cb(uint16_t conn_handle,
                         struct ble_sm_io *smi, void *arg)
{
    ESP_LOGI(TAG, "===== PAIRING PASSKEY =====");
    ESP_LOGI(TAG, "Passkey: %06d", PASSKEY_VALUE);
    ESP_LOGI(TAG, "Please verify this passkey on the peer device");
    ESP_LOGI(TAG, "===========================");

    /* 注入 Passkey: action=BLE_SM_IOACT_DISP (主动显示) */
    smi->passkey = PASSKEY_VALUE;
    smi->action  = BLE_SM_IOACT_DISP;

    return 0;
}

/* ---- GAP 事件处理 ---- */

/**
 * @brief GAP 事件回调: 处理连接、断开、加密变更、配对事件
 */
static int sec_gap_event_cb(struct ble_gap_event *event, void *arg)
{
    struct ble_gap_conn_desc desc;

    switch (event->type) {

    case BLE_GAP_EVENT_CONNECT:
        /* 新连接建立 */
        ESP_LOGI(TAG, "BLE_GAP_EVENT_CONNECT: conn_handle=%d", event->connect.conn_handle);
        if (event->connect.status == 0) {
            g_conn_handle = event->connect.conn_handle;

            /* 获取连接信息 */
            if (ble_gap_conn_find(event->connect.conn_handle, &desc) == 0) {
                ESP_LOGI(TAG, "Peer address: %02x:%02x:%02x:%02x:%02x:%02x",
                         desc.peer_id_addr.val[5], desc.peer_id_addr.val[4],
                         desc.peer_id_addr.val[3], desc.peer_id_addr.val[2],
                         desc.peer_id_addr.val[1], desc.peer_id_addr.val[0]);
                ESP_LOGI(TAG, "Connection interval: %d x 1.25ms = %.2fms",
                         desc.conn_itvl, desc.conn_itvl * 1.25f);
            }

            /* 延迟 PAIRING_DELAY_MS 后发起配对 */
            ESP_LOGI(TAG, "Initiating pairing in %d ms...", PAIRING_DELAY_MS);
            vTaskDelay(pdMS_TO_TICKS(PAIRING_DELAY_MS));

            int rc = ble_gap_security_initiate(event->connect.conn_handle);
            if (rc == 0) {
                ESP_LOGI(TAG, "Pairing initiated successfully");
            } else {
                ESP_LOGE(TAG, "Failed to initiate pairing: rc=%d", rc);
            }
        } else {
            ESP_LOGE(TAG, "Connection failed: status=%d", event->connect.status);
        }
        break;

    case BLE_GAP_EVENT_DISCONNECT:
        /* 连接断开 */
        ESP_LOGI(TAG, "BLE_GAP_EVENT_DISCONNECT: conn_handle=%d, reason=%d",
                 event->disconnect.conn.conn_handle, event->disconnect.reason);

        /* 打印断开原因 */
        switch (event->disconnect.reason) {
            case BLE_ERR_REM_USER_CONN_TERM:
                ESP_LOGI(TAG, "Reason: Remote user terminated connection");
                break;
            case BLE_ERR_CONN_TERM_LOCAL:
                ESP_LOGI(TAG, "Reason: Local host terminated connection");
                break;
            case BLE_ERR_CONN_FAIL_ESTABLISH:
                ESP_LOGI(TAG, "Reason: Connection failed to establish");
                break;
            default:
                ESP_LOGI(TAG, "Reason code: 0x%02x", event->disconnect.reason);
                break;
        }

        g_conn_handle = BLE_HS_CONN_HANDLE_NONE;
        ESP_LOGI(TAG, "Restarting advertising...");
        ble_gap_adv_start(BLE_GAP_DISC_MODE_GEN, NULL);
        break;

    case BLE_GAP_EVENT_ENC_CHANGE:
        /* 链路加密状态变更 */
        if (event->enc_change.status == 0) {
            ESP_LOGI(TAG, "BLE_GAP_EVENT_ENC_CHANGE: Link is now ENCRYPTED");
            ESP_LOGI(TAG, "Authenticated: %s",
                     event->enc_change.authenticated ? "YES" : "NO");
            ESP_LOGI(TAG, "Bonded: %s",
                     event->enc_change.bonded ? "YES" : "NO");
            ESP_LOGI(TAG, "Key size: %d bits", event->enc_change.key_size * 8);

            /* 检查是否已绑定 */
            if (event->enc_change.bonded) {
                ESP_LOGI(TAG, "Device is now bonded (keys stored in NVS)");
            }
        } else {
            ESP_LOGE(TAG, "BLE_GAP_EVENT_ENC_CHANGE: Encryption failed, status=%d",
                     event->enc_change.status);
        }
        break;

    case BLE_GAP_EVENT_PASSKEY_ACTION:
        /* Passkey 操作请求 */
        ESP_LOGI(TAG, "BLE_GAP_EVENT_PASSKEY_ACTION: conn_handle=%d",
                 event->passkey.conn_handle);

        if (event->passkey.params.action == BLE_SM_IOACT_DISP) {
            /* 显示 Passkey 给用户 */
            ESP_LOGI(TAG, "Display passkey: %06d", event->passkey.params.passkey);
            ESP_LOGI(TAG, "Enter this passkey on the peer device");

            /* 确认 Passkey 已显示 */
            struct ble_sm_io smi = {
                .action  = BLE_SM_IOACT_DISP,
                .passkey = event->passkey.params.passkey,
            };
            ble_sm_inject_io(event->passkey.conn_handle, &smi);

        } else if (event->passkey.params.action == BLE_SM_IOACT_INPUT) {
            /* 需要用户输入 Passkey（对端设备显示了 Passkey） */
            ESP_LOGI(TAG, "Please enter the passkey displayed on the peer device");

            /* 自动应答: 使用固定 Passkey（仅演示） */
            /* 实际产品应等待用户输入 */
            struct ble_sm_io smi = {
                .action  = BLE_SM_IOACT_INPUT,
                .passkey = PASSKEY_VALUE,
            };
            ble_sm_inject_io(event->passkey.conn_handle, &smi);

        } else if (event->passkey.params.action == BLE_SM_IOACT_NUMCMP) {
            /* Numeric Comparison: 双方显示相同的数字，用户确认是否匹配 */
            ESP_LOGI(TAG, "Numeric Comparison: %06d", event->passkey.params.numcmp);
            ESP_LOGI(TAG, "Do the numbers match? (auto-confirming YES)");

            struct ble_sm_io smi = {
                .action  = BLE_SM_IOACT_NUMCMP,
                .numcmp_accept = 1, /* 自动接受（演示用） */
            };
            ble_sm_inject_io(event->passkey.conn_handle, &smi);

        } else if (event->passkey.params.action == BLE_SM_IOACT_OOB) {
            ESP_LOGI(TAG, "OOB data requested (not supported)");
        }

        break;

    case BLE_GAP_EVENT_REPEAT_PAIRING:
        /* 重复配对: 已绑定设备重连，恢复加密 */
        ESP_LOGI(TAG, "BLE_GAP_EVENT_REPEAT_PAIRING: conn_handle=%d",
                 event->repeat_pairing.conn_handle);

        /* 自动重新分发密钥，完成加密恢复 */
        struct ble_gap_conn_desc rp_desc;
        ble_gap_conn_find(event->repeat_pairing.conn_handle, &rp_desc);
        /* NimBLE 自动处理重复配对 */
        int rp_rc = ble_gap_security_initiate(event->repeat_pairing.conn_handle);
        ESP_LOGI(TAG, "Re-pairing security initiate: rc=%d", rp_rc);
        break;

    case BLE_GAP_EVENT_NOTIFY_RX:
        /* 收到的通知 (指示/通知) */
        break;

    case BLE_GAP_EVENT_NOTIFY_TX:
        /* 通知发送完成 */
        break;

    case BLE_GAP_EVENT_MTU:
        ESP_LOGI(TAG, "BLE_GAP_EVENT_MTU: conn_handle=%d, mtu=%d",
                 event->mtu.conn_handle, event->mtu.value);
        break;

    case BLE_GAP_EVENT_SUBSCRIBE:
        ESP_LOGI(TAG, "BLE_GAP_EVENT_SUBSCRIBE: conn_handle=%d, attr=%d, subscribed=%d",
                 event->subscribe.conn_handle, event->subscribe.attr_handle,
                 event->subscribe.cur_notify);
        break;

    default:
        ESP_LOGI(TAG, "Unhandled GAP event: %d", event->type);
        break;
    }

    return 0;
}

/* ---- GATT 访问回调 ---- */


/**
 * @brief GATT 访问控制回调 — 根据加密/绑定状态控制对特性的访问
 *
 * 此函数在每个特性被读取时调用，执行访问控制:
 *  - 0x4441 (公开): 总是可读
 *  - 0x4442 (保护): 需要链路加密
 *  - 0x4443 (绑定): 需要设备已绑定
 */
static int sec_gatt_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                              struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    struct ble_gap_conn_desc desc;
    uint16_t uuid = ble_uuid_u16(ctxt->chr->uuid);
    int rc;

    /* 获取连接描述信息（包含安全状态） */
    rc = ble_gap_conn_find(conn_handle, &desc);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gap_conn_find failed: rc=%d", rc);
        return BLE_ATT_ERR_UNLIKELY;
    }

    switch (uuid) {

    case CHAR_PUBLIC_UUID:
        /* 公开特性: 无需任何安全条件 */
        ESP_LOGI(TAG, "Accessing PUBLIC characteristic (0x4441) - no encryption required");
        if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
            rc = os_mbuf_append(ctxt->om, public_value, strlen(public_value));
            return (rc == 0) ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        break;

    case CHAR_PROTECTED_UUID:
        /* 保护特性: 需要链路加密 */
        ESP_LOGI(TAG, "Accessing PROTECTED characteristic (0x4442)");
        if (!(desc.sec_state.flags & BLE_GAP_SEC_STATE_ENCRYPTED)) {
            ESP_LOGW(TAG, "Access DENIED: link not encrypted");

            /* 返回加密不足错误 — 客户端应发起配对该特性 */
            /* 某些实现中，返回此错误会触发客户端自动配对 */
            return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
        }
        ESP_LOGI(TAG, "Access GRANTED: link is encrypted");

        if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
            rc = os_mbuf_append(ctxt->om, protected_value, strlen(protected_value));
            return (rc == 0) ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        break;

    case CHAR_BONDED_UUID:
        /* 绑定特性: 仅已绑定设备可访问 */
        ESP_LOGI(TAG, "Accessing BONDED characteristic (0x4443)");
        if (!(desc.sec_state.flags & BLE_GAP_SEC_STATE_BONDED)) {
            ESP_LOGW(TAG, "Access DENIED: device not bonded");

            return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
        }
        ESP_LOGI(TAG, "Access GRANTED: device is bonded");

        if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
            rc = os_mbuf_append(ctxt->om, bonded_value, strlen(bonded_value));
            return (rc == 0) ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        break;

    default:
        ESP_LOGW(TAG, "Unknown characteristic UUID: 0x%04x", uuid);
        return BLE_ATT_ERR_UNLIKELY;
    }

    return 0;
}

/* ---- 打印已绑定设备信息 ---- */

/**
 * @brief 遍历并打印所有已存储的绑定设备
 */
static void print_bonded_devices(void)
{
    struct ble_store_value_sec sec;
    int num_bonds = 0;

    /* 使用 store 迭代器遍历安全记录 */
    int rc = ble_store_util_count(BLE_STORE_OBJ_TYPE_OUR_SEC, &num_bonds);
    if (rc != 0) {
        ESP_LOGW(TAG, "Failed to count bonds: rc=%d", rc);
        return;
    }

    ESP_LOGI(TAG, "========================");
    ESP_LOGI(TAG, "Stored bonds: %d", num_bonds);
    ESP_LOGI(TAG, "========================");

    if (num_bonds == 0) {
        ESP_LOGI(TAG, "No bonded devices found. NVS bond storage is empty.");
        ESP_LOGI(TAG, "Bonds will be saved after first successful pairing.");
        return;
    }

    /* 遍历所有安全记录并打印 */
    /* ble_store_util_bond_type / ble_store_util_status_r 等用于遍历 */
    struct ble_store_iterator *iter = NULL;
    /* 简化: 直接打印统计信息 */
    for (int i = 0; i < num_bonds; i++) {
        union ble_store_key key = {0};
        union ble_store_value val = {0};
        key.sec.peer_addr.type = BLE_STORE_ADDR_TYPE_PUBLIC;

        /* 使用 ble_store_read_our_sec 读取 */
        /* NimBLE 在启动后绑定信息已从 NVS 加载到内存 */
    }

    ESP_LOGI(TAG, "Bonded devices are stored in NVS partition.");
    ESP_LOGI(TAG, "When a bonded device reconnects, encryption is auto-restored.");
    ESP_LOGI(TAG, "To clear all bonds, erase NVS or call ble_store_clear().");
}

/* ---- 应用初始化与启动 ---- */

/**
 * @brief 配置 Bluetooth Host Security Manager 参数
 */
static void configure_security(void)
{
    /* IO Capability: Display Only
     * 在此模式下，设备只能显示信息（如 Passkey），不能输入。
     * 配对方法将自动根据两端的 IO Capability 组合确定：
     *   - 两端都是 DISP_ONLY → Just Works (无需 MITM)
     *   - 一端 DISP_ONLY + 一端 KEYBOARD_ONLY → Passkey Entry
     */
    ble_hs_cfg.sm_io_cap         = BLE_SM_IO_CAP_DISP_ONLY;

    /* OOB (Out-of-Band) 数据: 不使用 */
    ble_hs_cfg.sm_oob_data_flag  = 0;

    /* Bonding: 启用，配对后保存密钥 */
    ble_hs_cfg.sm_bonding        = 1;

    /* MITM (Man-In-The-Middle) 保护: 启用
     * 确保使用认证的配对方法（如 Passkey Entry、Numeric Comparison）
     * 而非 Just Works
     */
    ble_hs_cfg.sm_mitm           = 1;

    /* LE Secure Connections: 启用
     * 使用 ECDH 密钥交换替代传统 AES-CMAC，安全性更高
     */
    ble_hs_cfg.sm_sc             = 1;

    /* 本地密钥分发: 分发加密密钥(LTK)和身份密钥(IRK) */
    ble_hs_cfg.sm_our_key_dist   = BLE_SM_PAIR_KEY_DIST_ENC |
                                   BLE_SM_PAIR_KEY_DIST_ID;

    /* 对端密钥分发: 请求对端分发加密密钥和身份密钥 */
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC |
                                   BLE_SM_PAIR_KEY_DIST_ID;

    /* 设置 Passkey 回调 */
    ble_hs_cfg.sm_passkey_cb     = sm_passkey_cb;

    /* 最小/最大密钥大小（字节） */
    ble_hs_cfg.sm_min_key_sz     = 7;   /* 56 bits minimum */
    ble_hs_cfg.sm_max_key_sz     = 16;  /* 128 bits maximum */

    ESP_LOGI(TAG, "Security Manager configured:");
    ESP_LOGI(TAG, "  IO Capability: Display Only");
    ESP_LOGI(TAG, "  Bonding: Enabled");
    ESP_LOGI(TAG, "  MITM Protection: Enabled");
    ESP_LOGI(TAG, "  LE Secure Connections: Enabled");
    ESP_LOGI(TAG, "  Key Distribution: ENC + ID");
}

/**
 * @brief GATT 资源注册复位回调
 */
static void sec_on_reset(int reason)
{
    ESP_LOGE(TAG, "NimBLE host resetting; reason=%d", reason);
}

/**
 * @brief NimBLE Host 与 Controller 同步后的回调
 *
 * 在此注册 GATT 服务并开始广播。
 */
static void sec_on_sync(void)
{
    int rc;

    /* 配置安全性 */
    configure_security();

    /* 打印已绑定的设备 */
    print_bonded_devices();

    /* 注册 GATT 服务和特性 */
    rc = ble_gatts_count_cfg(sec_gatt_svcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gatts_count_cfg failed: rc=%d", rc);
        return;
    }
    rc = ble_gatts_add_svcs(sec_gatt_svcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gatts_add_svcs failed: rc=%d", rc);
        return;
    }

    /* 设置设备名称 */
    rc = ble_svc_gap_device_name_set("ESP32-S3-Secure");
    if (rc != 0) {
        ESP_LOGW(TAG, "Failed to set device name: rc=%d", rc);
    }

    /* 启动广播（通用可发现模式） */
    rc = ble_gap_adv_start(BLE_GAP_DISC_MODE_GEN, NULL);
    if (rc != 0) {
        ESP_LOGE(TAG, "Failed to start advertising: rc=%d", rc);
    } else {
        ESP_LOGI(TAG, "Advertising started (General Discoverable)");
        ESP_LOGI(TAG, "Service UUID: 0x%04X", SEC_SERVICE_UUID);
        ESP_LOGI(TAG, "Characteristics:");
        ESP_LOGI(TAG, "  0x%04X - Public (no encryption)", CHAR_PUBLIC_UUID);
        ESP_LOGI(TAG, "  0x%04X - Protected (encryption required)", CHAR_PROTECTED_UUID);
        ESP_LOGI(TAG, "  0x%04X - Bonded (bonding required)", CHAR_BONDED_UUID);
    }
}

/**
 * @brief 应用入口
 */
void app_main(void)
{
    int rc;

    ESP_LOGI(TAG, "============================================");
    ESP_LOGI(TAG, "BLE Security Demo - Chapter 7");
    ESP_LOGI(TAG, "ESP32-S3 + NimBLE (ESP-IDF v5.x)");
    ESP_LOGI(TAG, "============================================");

    /* 1. 初始化 NVS (用于蓝牙绑定存储) */
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES ||
        ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "Erasing NVS flash...");
        nvs_flash_erase();
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    /* 2. 初始化 ESP32 蓝牙控制器和 HCI */
    esp_nimble_hci_and_controller_init();

    /* 3. 初始化 NimBLE 端口层 */
    nimble_port_init();

    /* 4. 配置 NimBLE Host 回调 */
    ble_hs_cfg.reset_cb    = sec_on_reset;
    ble_hs_cfg.sync_cb     = sec_on_sync;
    ble_hs_cfg.store_status_cb = ble_store_util_status_r;

    /* 5. 初始化 NimBLE 内存存储 */
    ble_store_config_init();

    /* 6. 启动 NimBLE Host 线程（基于 FreeRTOS） */
    ESP_LOGI(TAG, "Starting NimBLE Freertos task...");
    nimble_port_freertos_init(sec_on_sync);

    /* nimble_port_freertos_init 不返回, 应用逻辑在 sec_on_sync 中 */
}
