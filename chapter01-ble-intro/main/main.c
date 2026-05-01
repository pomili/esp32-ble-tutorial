/*
 * 第 1 章：BLE 简介与 NimBLE 初始化
 *
 * 功能：
 *  - 初始化 ESP32-S3 蓝牙控制器
 *  - 初始化 NimBLE Host 协议栈
 *  - 设置设备名称
 *  - 打印 BLE 设备地址和 NimBLE 版本信息
 *  - 不启动广播（纯初始化验证）
 *
 * 预期串口输出：
 *  - BLE 设备地址（Public 或 Random 地址）
 *  - 设备名称确认
 *  - NimBLE 协议栈版本号
 *  - 初始化成功提示
 */

#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "nvs_flash.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"

/* ================================================================
 * 宏定义
 * ================================================================ */

#define TAG "ble_intro"

/** 本设备在 BLE 广播中显示的名称 */
#define DEVICE_NAME "ESP32-S3-NimBLE"

/* ================================================================
 * NimBLE 协议栈同步回调
 *
 * 当 NimBLE Host 与 Controller 成功同步后调用。
 * 在此处执行所有需要协议栈就绪的初始化操作。
 * ================================================================ */

static void ble_on_sync(void)
{
    int rc;
    uint8_t addr[BLE_HS_ADV_PUBLIC_DEV_ADDR_LEN];
    char addr_str[18]; /* 标准 BLE MAC 字符串: XX:XX:XX:XX:XX:XX\0 */

    ESP_LOGI(TAG, "=== NimBLE Host 与 Controller 同步完成 ===");

    /* ------------------------------------------------------------
     * 步骤 1：获取并打印 BLE 设备地址
     *
     * ble_hs_id_copy_addr() 拷贝设备的身份地址。
     * 参数 0 = 主地址类型（0 为 Public，1 为 Random Static）。
     * 如果设备使用 Public 地址，则读取 efuse 中的 MAC。
     * ------------------------------------------------------------ */
    rc = ble_hs_id_copy_addr(BLE_ADDR_PUBLIC, addr, NULL);
    if (rc == 0) {
        /* 格式化地址为可读字符串 */
        snprintf(addr_str, sizeof(addr_str),
                 "%02X:%02X:%02X:%02X:%02X:%02X",
                 addr[5], addr[4], addr[3],
                 addr[2], addr[1], addr[0]);
        ESP_LOGI(TAG, "BLE 设备地址 (Public): %s", addr_str);

        /* 判断地址类型：ESP32 默认使用 Public 地址 */
        if (ble_hs_id_addr_type() == BLE_ADDR_RANDOM) {
            ESP_LOGI(TAG, "  地址类型: Random Static");
        } else {
            ESP_LOGI(TAG, "  地址类型: Public");
        }
    } else {
        /* Public 地址不可用时尝试 Random 地址 */
        ESP_LOGW(TAG, "获取 Public 地址失败 (rc=%d)，尝试 Random 地址", rc);
        rc = ble_hs_id_copy_addr(BLE_ADDR_RANDOM, addr, NULL);
        if (rc == 0) {
            snprintf(addr_str, sizeof(addr_str),
                     "%02X:%02X:%02X:%02X:%02X:%02X",
                     addr[5], addr[4], addr[3],
                     addr[2], addr[1], addr[0]);
            ESP_LOGI(TAG, "BLE 设备地址 (Random): %s", addr_str);
            ESP_LOGI(TAG, "  地址类型: Random Static");
        } else {
            ESP_LOGE(TAG, "获取 BLE 地址完全失败 (rc=%d)", rc);
        }
    }

    /* ------------------------------------------------------------
     * 步骤 2：设置设备名称
     *
     * ble_svc_gap_device_name_set() 将名称写入 GAP 服务的
     * Device Name 特征值，扫描请求可读取此名称。
     * ------------------------------------------------------------ */
    rc = ble_svc_gap_device_name_set(DEVICE_NAME);
    if (rc == 0) {
        ESP_LOGI(TAG, "设备名称已设置: \"%s\"", DEVICE_NAME);
    } else {
        ESP_LOGE(TAG, "设置设备名称失败 (rc=%d)", rc);
    }

    /* ------------------------------------------------------------
     * 步骤 3：打印 NimBLE 协议栈版本信息
     *
     * MYNEWT_VAL(BLE_HS_VERSION) 来自编译期配置。
     * ble_hs_version 结构体包含 major/minor/patch 字段。
     * ------------------------------------------------------------ */
    ESP_LOGI(TAG, "NimBLE Host 版本: %d.%d.%d",
             ble_hs_version.major,
             ble_hs_version.minor,
             ble_hs_version.patch);
    ESP_LOGI(TAG, "NimBLE 协议栈 API 版本: %d",
             BLE_HS_VERSION);

    /* ------------------------------------------------------------
     * 步骤 4：打印 NimBLE 协议栈编译配置摘要
     * ------------------------------------------------------------ */
    ESP_LOGI(TAG, "NimBLE 配置摘要:");
    ESP_LOGI(TAG, "  - 最大连接数: %d", MYNEWT_VAL(BLE_MAX_CONNECTIONS));
    ESP_LOGI(TAG, "  - ATT 偏好 MTU: %d", MYNEWT_VAL(BLE_ATT_PREFERRED_MTU));
    ESP_LOGI(TAG, "  - L2CAP 最大信道数: %d", MYNEWT_VAL(BLE_L2CAP_MAX_CHANS));

    /* ------------------------------------------------------------
     * 步骤 5：检查 Host/Controller 状态
     * ------------------------------------------------------------ */
    if (ble_hs_synced()) {
        ESP_LOGI(TAG, "Host 同步状态: 已同步 (Synced)");
    }

    ESP_LOGI(TAG, "=== BLE 初始化全部完成，协议栈就绪 ===");
}

/* ================================================================
 * 应用主入口
 *
 * ESP-IDF 应用程序的入口函数，由 FreeRTOS 调度器调用。
 * 本函数初始化所有底层模块后，将当前任务转换为
 * NimBLE Host 任务（nimble_port_freertos_init 不会返回）。
 * ================================================================ */

void app_main(void)
{
    int rc;

    /* ------------------------------------------------------------
     * 步骤 1：初始化 NVS（Non-Volatile Storage）
     *
     * NimBLE 使用 NVS 存储 BLE 绑定/配对信息、设备地址等。
     * 如果 NVS 分区损坏或首次使用，需要擦除后重新初始化。
     * ------------------------------------------------------------ */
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

    /* ------------------------------------------------------------
     * 步骤 2：初始化 ESP32 蓝牙控制器和 HCI 传输层
     *
     * esp_nimble_hci_and_controller_init() 是 ESP-IDF 提供的
     * 一体化初始化函数，它：
     *  - 初始化 ESP32 的蓝牙基带/射频硬件
     *  - 配置 HCI (Host Controller Interface) 传输层
     *  - 为 NimBLE Host 建立与 Controller 的通信通道
     *
     * 注意：此函数必须在 nimble_port_init() 之前调用。
     * ------------------------------------------------------------ */
    ESP_LOGI(TAG, "正在初始化 ESP32 蓝牙控制器和 HCI...");
    esp_nimble_hci_and_controller_init();
    ESP_LOGI(TAG, "蓝牙控制器初始化完成");

    /* ------------------------------------------------------------
     * 步骤 3：初始化 NimBLE Host 协议栈
     *
     * nimble_port_init() 初始化 NimBLE 的内部数据结构：
     *  - 内存池 (mbuf pool)
     *  - 事件队列
     *  - GAP/GATT 子系统
     *  - 各种定时器和状态机
     * ------------------------------------------------------------ */
    ESP_LOGI(TAG, "正在初始化 NimBLE Host 协议栈...");
    nimble_port_init();
    ESP_LOGI(TAG, "NimBLE Host 协议栈初始化完成");

    /* ------------------------------------------------------------
     * 步骤 4：注册协议栈回调函数
     *
     * sync_cb: 当 Host 与 Controller 完成同步后自动调用。
     *          这是启动广播/扫描等 BLE 操作的唯一安全时机。
     *
     * reset_cb: 当 Controller 发生复位时调用。
     *           在本章中不需要重置处理，设为 NULL。
     *
     * 必须在 nimble_port_freertos_init() 之前设置。
     * ------------------------------------------------------------ */
    ble_hs_cfg.sync_cb = ble_on_sync;
    ble_hs_cfg.reset_cb = NULL;
    ESP_LOGI(TAG, "协议栈回调函数已注册");

    /* ------------------------------------------------------------
     * 步骤 5：启动 NimBLE Host FreeRTOS 任务
     *
     * nimble_port_freertos_init() 将当前调用任务转换为
     * NimBLE Host 任务。该函数进入 NimBLE 事件循环，
     * 处理所有 BLE 事件——它正常情况下不会返回。
     *
     * 因此，这必须是 app_main() 中的最后一步操作。
     * ------------------------------------------------------------ */
    ESP_LOGI(TAG, "正在启动 NimBLE Host 任务...");
    nimble_port_freertos_init();

    /* 代码不会执行到这里——nimble_port_freertos_init() 不返回 */
}
