/*
 * 第 2 章：BLE 广播
 *
 * 功能：
 *  - 普通 BLE 广播：包含 Flags、完整设备名称、TX Power Level
 *  - iBeacon 广播：Apple iBeacon 格式（Manufacturer Data）
 *  - 每 5 秒交替切换广播模式
 *  - 60 秒后自动停止广播
 *  - 验证广播包结构的正确性
 *
 * 预期现象：
 *  - 使用 nRF Connect 扫描时，可以看到设备名称在普通广播和
 *    iBeacon 广播之间每 5 秒切换一次
 *  - 60 秒后设备停止广播，不再能被扫描到
 *  - 串口输出详细的广播切换日志
 */

#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/timers.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"

/* ================================================================
 * 宏定义
 * ================================================================ */

#define TAG "ble_adv"

/** 普通广播模式下的设备名称 */
#define DEVICE_NAME         "ESP32-S3-NimBLE"

/** 广播模式切换间隔（毫秒） */
#define ADV_SWITCH_INTERVAL_MS  5000

/** 总广播时长（毫秒），超时后停止所有广播 */
#define ADV_TOTAL_DURATION_MS   60000

/* -------- iBeacon 参数 -------- */

/**
 * iBeacon Proximity UUID（128-bit）
 * 此 UUID 用于标识特定的 iBeacon 应用或场所
 * 格式：E20A39F4-73F5-4BC4-A12F-17D1AD07A961
 */
static const uint8_t ibeacon_uuid[16] = {
    0xE2, 0x0A, 0x39, 0xF4,
    0x73, 0xF5, 0x4B, 0xC4,
    0xA1, 0x2F, 0x17, 0xD1,
    0xAD, 0x07, 0xA9, 0x61
};

/** iBeacon Major 值（16-bit，大端序） */
#define IBEAK_MAJOR     0x0001

/** iBeacon Minor 值（16-bit，大端序） */
#define IBEAK_MINOR     0x0001

/**
 * iBeacon 参考 RSSI (Measured Power)
 * 0xC5 = -59 dBm (二进制补码)
 * 表示在 1 米距离处的平均信号强度
 */
#define IBEAK_TX_PWR    0xC5

/**
 * iBeacon 制造商数据完整长度
 * 2 (Company ID) + 1 (iBeacon Type) + 1 (Data Length) + 16 (UUID)
 * + 2 (Major) + 2 (Minor) + 1 (TX Power) = 25 字节
 */
#define IBEAK_MFG_DATA_LEN  25

/** 普通广播下 TX Power 使用自动检测值 */
#define NORMAL_TX_PWR   BLE_HS_ADV_TX_PWR_LVL_AUTO

/* ================================================================
 * 全局变量
 * ================================================================ */

/** 当前广播模式：false=普通广播, true=iBeacon */
static bool g_is_ibeacon_mode = false;

/** 广播切换定时器句柄（每 5 秒触发） */
static TimerHandle_t g_adv_switch_timer = NULL;

/** 广播停止定时器句柄（60 秒后单次触发） */
static TimerHandle_t g_adv_stop_timer = NULL;

/** 记录广播状态（是否正在广播） */
static bool g_advertising_active = false;

/* ================================================================
 * 辅助函数：构建 iBeacon 制造商数据
 *
 * iBeacon 协议格式（Apple 定义）：
 *   Byte 0-1:   Company Identifier = 0x004C (Apple Inc.)
 *   Byte 2:     iBeacon Type = 0x02
 *   Byte 3:     iBeacon Data Length = 0x15 (21 bytes)
 *   Byte 4-19:  Proximity UUID (16 bytes)
 *   Byte 20-21: Major (2 bytes, big-endian)
 *   Byte 22-23: Minor (2 bytes, big-endian)
 *   Byte 24:    Measured Power / TX Power (1 byte, signed)
 * ================================================================ */

static void build_ibeacon_mfg_data(uint8_t *buf, size_t buf_len)
{
    /* 安全性检查：确保缓冲区足够大 */
    if (buf_len < IBEAK_MFG_DATA_LEN) {
        ESP_LOGE(TAG, "iBeacon 缓冲区不足: 需要 %d 字节, 实际 %zu 字节",
                 IBEAK_MFG_DATA_LEN, buf_len);
        return;
    }

    /* Company ID: Apple (0x004C), 小端存储 */
    buf[0] = 0x4C;  /* Apple Company ID 低字节 */
    buf[1] = 0x00;  /* Apple Company ID 高字节 */

    /* iBeacon 类型 */
    buf[2] = 0x02;  /* Type: iBeacon */

    /* iBeacon 数据长度 */
    buf[3] = 0x15;  /* 21 字节: UUID(16) + Major(2) + Minor(2) + TX(1) */

    /* Proximity UUID (16 bytes) */
    memcpy(&buf[4], ibeacon_uuid, 16);

    /* Major (2 bytes, 大端序) */
    buf[20] = (uint8_t)((IBEAK_MAJOR >> 8) & 0xFF);   /* 高字节 */
    buf[21] = (uint8_t)(IBEAK_MAJOR & 0xFF);          /* 低字节 */

    /* Minor (2 bytes, 大端序) */
    buf[22] = (uint8_t)((IBEAK_MINOR >> 8) & 0xFF);   /* 高字节 */
    buf[23] = (uint8_t)(IBEAK_MINOR & 0xFF);          /* 低字节 */

    /* TX Power (1 byte, 有符号值) */
    buf[24] = IBEAK_TX_PWR;
}

/* ================================================================
 * 设置普通广播数据
 *
 * 广播包内容：
 *   AD1: Flags — LE General Discoverable + BR/EDR Not Supported
 *   AD2: Complete Local Name — "ESP32-S3-NimBLE"
 *   AD3: TX Power Level — 自动检测
 *
 * 布局示例（假设名称 14 字节）：
 *   02 01 06 0F 09 45 53 50 33 32 2D 53 33 2D 4E 69 6D 42 4C 45 02 0A FE
 *   |-----|  |---------------------------------------------------|  |-----|
 *   Flags    Complete Name (含长度和类型)                         TX Power
 * ================================================================ */

static int set_normal_adv_data(void)
{
    struct ble_hs_adv_fields adv_fields;
    int rc;

    memset(&adv_fields, 0, sizeof(adv_fields));

    /* FLAGS:
     * bit 0: LE Limited Discoverable Mode
     * bit 1: LE General Discoverable Mode      ← 设置
     * bit 2: BR/EDR Not Supported              ← 设置
     * bit 3: Simultaneous LE+BR/EDR (Controller)
     * bit 4: Simultaneous LE+BR/EDR (Host)
     */
    adv_fields.flags = BLE_HS_ADV_F_DISC_GEN |    /* General Discoverable */
                       BLE_HS_ADV_F_BREDR_UNSUP;   /* BR/EDR Not Supported */

    /* 设备完整名称 */
    adv_fields.name = (uint8_t *)DEVICE_NAME;
    adv_fields.name_len = strlen(DEVICE_NAME);
    adv_fields.name_is_complete = 1;  /* 这是完整的名称，非缩写 */

    /* TX Power Level */
    adv_fields.tx_pwr_lvl = NORMAL_TX_PWR;
    adv_fields.tx_pwr_lvl_is_present = 1;

    /* 将字段写入广播数据 */
    rc = ble_gap_adv_set_fields(&adv_fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "设置普通广播数据失败, rc=%d", rc);
    }

    return rc;
}

/* ================================================================
 * 设置 iBeacon 广播数据
 *
 * 广播包内容：
 *   AD1: Flags — LE General Discoverable + BR/EDR Not Supported
 *   AD2: Manufacturer Specific Data — Apple iBeacon 格式
 *
 * iBeacon 使用 Manufacturer Specific Data (AD Type 0xFF) 携带数据。
 *
 * 布局（30 字节）：
 *   02 01 06  1A FF [25 字节 iBeacon 数据]
 *   |--------|  |-----------------------------|
 *   Flags       Manufacturer Data (含长度和类型)
 *   (3 bytes)   (27 bytes: 1 len + 1 type + 25 mfg data)
 *
 * 总计: 3 + 27 = 30 bytes ≤ 31 bytes ✓
 * ================================================================ */

static int set_ibeacon_adv_data(void)
{
    struct ble_hs_adv_fields adv_fields;
    uint8_t mfg_data[IBEAK_MFG_DATA_LEN];
    int rc;

    memset(&adv_fields, 0, sizeof(adv_fields));

    /* FLAGS — 与普通广播一致 */
    adv_fields.flags = BLE_HS_ADV_F_DISC_GEN |
                       BLE_HS_ADV_F_BREDR_UNSUP;

    /* 构建 iBeacon 制造商数据 */
    build_ibeacon_mfg_data(mfg_data, sizeof(mfg_data));

    /* 设置制造商特定数据字段 */
    adv_fields.mfg_data = mfg_data;
    adv_fields.mfg_data_len = sizeof(mfg_data);

    /* iBeacon 不包含名称和 TX Power（使用制造商数据代替） */

    rc = ble_gap_adv_set_fields(&adv_fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "设置 iBeacon 广播数据失败, rc=%d", rc);
    }

    return rc;
}

/* ================================================================
 * 启动广播
 *
 * 根据 g_is_ibeacon_mode 决定使用哪种广播数据。
 * iBeacon 模式使用不可连接广播（纯信标），
 * 普通模式使用可连接的非定向广播。
 * ================================================================ */

static int start_advertising(void)
{
    struct ble_gap_adv_params adv_params;
    int rc;

    /* 根据当前模式设置广播数据 */
    if (g_is_ibeacon_mode) {
        rc = set_ibeacon_adv_data();
    } else {
        rc = set_normal_adv_data();
    }

    if (rc != 0) {
        ESP_LOGE(TAG, "设置广播数据失败，无法启动广播");
        return rc;
    }

    /* 配置广播参数 */
    memset(&adv_params, 0, sizeof(adv_params));

    if (g_is_ibeacon_mode) {
        /* iBeacon 是纯信标，不接受连接请求，节省功耗 */
        adv_params.conn_mode = BLE_GAP_CONN_MODE_NON;   /* 不可连接 */
        adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN;    /* 普通发现模式 */
    } else {
        /* 普通 Peripheral 广播，允许 Central 设备连接 */
        adv_params.conn_mode = BLE_GAP_CONN_MODE_UND;   /* 非定向可连接 */
        adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN;    /* 普通发现模式 */
    }

    /* 广播间隔：30ms ~ 60ms
     * 取值 0x0020 (32) ~ 0x4000 (16384)，单位 0.625ms
     *
     * 30ms = 48 * 0.625 → min_interval = 0x0030
     * 60ms = 96 * 0.625 → max_interval = 0x0060
     *
     * 快速广播间隔有利于提高被发现概率（但增加功耗）。
     */
    adv_params.itvl_min = BLE_GAP_ADV_ITVL_MS(30);  /* 30ms = 48 units */
    adv_params.itvl_max = BLE_GAP_ADV_ITVL_MS(60);  /* 60ms = 96 units */

    /* 广播信道：全部三个信道（37, 38, 39） */
    adv_params.channel_map = BLE_GAP_ADV_DFLT_CHANNEL_MAP;

    /* 过滤器策略：接受所有扫描请求和连接请求 */
    adv_params.filter_policy = BLE_GAP_ADV_FP_ANY;

    /* 高占空比广播：使用 NON 定向模式
     * 不使用定向广播（定向广播仅针对特定设备） */
    adv_params.high_duty_cycle = 0;

    /* 启动广播
     * instance=0: 使用传统广播（非扩展广播）
     * duration=0: 持续广播（由定时器控制停止）
     * cb=NULL: 不注册 GAP 事件回调（本章不需要） */
    rc = ble_gap_adv_start(0,              /* 广播实例 ID */
                           NULL,           /* 对端地址（定向广播时使用） */
                           BLE_HS_FOREVER, /* 持续时长（由定时器控制） */
                           &adv_params,     /* 广播参数 */
                           NULL,           /* GAP 事件回调 */
                           NULL);          /* 回调参数 */

    if (rc != 0) {
        ESP_LOGE(TAG, "启动广播失败, rc=%d", rc);
        g_advertising_active = false;
    } else {
        g_advertising_active = true;
        if (g_is_ibeacon_mode) {
            ESP_LOGI(TAG, ">>> iBeacon 广播已启动 (不可连接, 30-60ms 间隔)");
        } else {
            ESP_LOGI(TAG, ">>> 普通广播已启动 \"%s\" (可连接, 30-60ms 间隔)",
                     DEVICE_NAME);
        }
    }

    return rc;
}

/* ================================================================
 * 停止广播
 * ================================================================ */

static int stop_advertising(void)
{
    int rc;

    if (!g_advertising_active) {
        return 0; /* 已经处于停止状态 */
    }

    rc = ble_gap_adv_stop();
    if (rc != 0) {
        ESP_LOGW(TAG, "停止广播失败, rc=%d", rc);
    } else {
        ESP_LOGI(TAG, "广播已停止");
        g_advertising_active = false;
    }

    return rc;
}

/* ================================================================
 * 广播模式切换定时器回调（每 5 秒触发）
 *
 * 在普通广播和 iBeacon 广播之间切换。
 * 处理流程：
 *   1. 停止当前广播
 *   2. 切换模式标志
 *   3. 启动新模式的广播
 *   4. 记录模式名称用于日志
 * ================================================================ */

static void adv_switch_timer_cb(TimerHandle_t xTimer)
{
    int rc;

    /* 统计切换次数：60 秒 / 5 秒 = 12 次切换（含首次） */
    static int switch_count = 0;
    switch_count++;

    ESP_LOGI(TAG, "--- 广播切换 #%d ---", switch_count);

    /* 步骤 1：停止当前广播 */
    stop_advertising();

    /* 步骤 2：切换模式 */
    g_is_ibeacon_mode = !g_is_ibeacon_mode;

    /* 步骤 3：启动新模式广播 */
    rc = start_advertising();
    if (rc != 0) {
        ESP_LOGE(TAG, "无法启动广播（切换 #%d），停止所有操作", switch_count);
        /* 发生错误时停止定时器并退出 */
        if (g_adv_stop_timer != NULL) {
            xTimerStop(g_adv_stop_timer, 0);
            xTimerDelete(g_adv_stop_timer, 0);
            g_adv_stop_timer = NULL;
        }
        if (g_adv_switch_timer != NULL) {
            xTimerStop(g_adv_switch_timer, 0);
            xTimerDelete(g_adv_switch_timer, 0);
            g_adv_switch_timer = NULL;
        }
    }
}

/* ================================================================
 * 广播停止定时器回调（60 秒后单次触发）
 *
 * 停止所有广播活动，删除定时器，程序进入空闲状态。
 * ================================================================ */

static void adv_stop_timer_cb(TimerHandle_t xTimer)
{
    ESP_LOGI(TAG, "==========================================");
    ESP_LOGI(TAG, "60 秒广播时长已到，正在停止所有广播...");
    ESP_LOGI(TAG, "==========================================");

    /* 停止当前广播 */
    stop_advertising();

    /* 停止并删除切换定时器 */
    if (g_adv_switch_timer != NULL) {
        xTimerStop(g_adv_switch_timer, 0);
        xTimerDelete(g_adv_switch_timer, 0);
        g_adv_switch_timer = NULL;
    }

    /* 删除自身 */
    g_adv_stop_timer = NULL;

    ESP_LOGI(TAG, "广播演示结束。设备进入空闲状态。");
}

/* ================================================================
 * NimBLE 协议栈同步回调
 *
 * Host 与 Controller 同步完成后调用。
 * 在此处启动初始广播并创建控制定时器。
 * ================================================================ */

static void ble_on_sync(void)
{
    int rc;

    ESP_LOGI(TAG, "=== NimBLE Host 与 Controller 同步完成 ===");

    /* 设置设备名称（虽然 iBeacon 模式不使用，但尽量设置以备查询） */
    rc = ble_svc_gap_device_name_set(DEVICE_NAME);
    if (rc != 0) {
        ESP_LOGE(TAG, "设置设备名称失败, rc=%d", rc);
    }

    /* 启动初始广播（从普通模式开始） */
    g_is_ibeacon_mode = false;
    rc = start_advertising();
    if (rc != 0) {
        ESP_LOGE(TAG, "初始广播启动失败，演示终止");
        return;
    }

    /* 创建广播切换定时器（周期性，每 5 秒触发）
     *
     * FreeRTOS 软件定时器参数：
     *   "adv_switch"  — 定时器名称（调试用）
     *   5000 / portTICK_PERIOD_MS  — 周期（毫秒转 tick）
     *   pdTRUE         — 自动重载（周期性定时器）
     *   0              — 定时器 ID（不使用）
     *   adv_switch_timer_cb — 回调函数
     */
    g_adv_switch_timer = xTimerCreate(
        "adv_switch",
        pdMS_TO_TICKS(ADV_SWITCH_INTERVAL_MS),
        pdTRUE,   /* 周期性定时器 */
        (void *)0,
        adv_switch_timer_cb);

    if (g_adv_switch_timer == NULL) {
        ESP_LOGE(TAG, "创建切换定时器失败");
        return;
    }

    /* 创建广播停止定时器（单次，60 秒后触发） */
    g_adv_stop_timer = xTimerCreate(
        "adv_stop",
        pdMS_TO_TICKS(ADV_TOTAL_DURATION_MS),
        pdFALSE,  /* 单次定时器 */
        (void *)0,
        adv_stop_timer_cb);

    if (g_adv_stop_timer == NULL) {
        ESP_LOGE(TAG, "创建停止定时器失败");
        xTimerDelete(g_adv_switch_timer, 0);
        g_adv_switch_timer = NULL;
        return;
    }

    /* 启动两个定时器 */
    if (xTimerStart(g_adv_switch_timer, 0) != pdPASS) {
        ESP_LOGE(TAG, "启动切换定时器失败");
    }

    if (xTimerStart(g_adv_stop_timer, 0) != pdPASS) {
        ESP_LOGE(TAG, "启动停止定时器失败");
    }

    ESP_LOGI(TAG, "广播演示已启动：将在 %d 秒内每 %d 秒切换一次广播模式",
             ADV_TOTAL_DURATION_MS / 1000,
             ADV_SWITCH_INTERVAL_MS / 1000);
    ESP_LOGI(TAG, "提示：使用 nRF Connect APP 扫描观察广播内容变化");
}

/* ================================================================
 * 应用主入口
 * ================================================================ */

void app_main(void)
{
    int rc;

    /* ---------- 初始化 NVS ---------- */
    ESP_LOGI(TAG, "正在初始化 NVS...");
    rc = nvs_flash_init();
    if (rc == ESP_ERR_NVS_NO_FREE_PAGES ||
        rc == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS 分区需要擦除，正在擦除...");
        ESP_ERROR_CHECK(nvs_flash_erase());
        rc = nvs_flash_init();
    }
    ESP_ERROR_CHECK(rc);
    ESP_LOGI(TAG, "NVS 初始化完成");

    /* ---------- 初始化蓝牙控制器和 HCI ---------- */
    ESP_LOGI(TAG, "正在初始化 ESP32 蓝牙控制器和 HCI...");
    esp_nimble_hci_and_controller_init();
    ESP_LOGI(TAG, "蓝牙控制器初始化完成");

    /* ---------- 初始化 NimBLE Host ---------- */
    ESP_LOGI(TAG, "正在初始化 NimBLE Host 协议栈...");
    nimble_port_init();
    ESP_LOGI(TAG, "NimBLE Host 协议栈初始化完成");

    /* ---------- 注册协议栈回调 ---------- */
    ble_hs_cfg.sync_cb = ble_on_sync;
    ble_hs_cfg.reset_cb = NULL;
    ESP_LOGI(TAG, "协议栈回调函数已注册");

    /* ---------- 启动 NimBLE Host 任务 ---------- */
    ESP_LOGI(TAG, "正在启动 NimBLE Host 任务...");
    nimble_port_freertos_init();

    /* 代码不会执行到这里 */
}
