# ESP32-S3 BLE 开发教程（NimBLE 协议栈）

基于 ESP-IDF v5.x 与 Apache NimBLE 协议栈的 ESP32-S3 蓝牙低功耗（BLE）开发教程。

## 教程概述

本教程系统地介绍如何在 ESP32-S3 平台上使用 NimBLE 协议栈进行 BLE 应用开发。NimBLE 是 Apache Mynewt 项目下的开源 BLE 协议栈，相比 Bluedroid 具有更小的代码体积、更低的内存占用和更简洁的 API 设计。

教程采用"逐章递进"的结构，每章对应一个独立、可编译的 ESP-IDF 项目，读者可以按顺序学习并动手实践。

## 硬件要求

| 项目 | 说明 |
|------|------|
| 主控芯片 | ESP32-S3（支持 BLE 5.0） |
| 开发板 | 任意 ESP32-S3 开发板（如 ESP32-S3-DevKitC-1） |
| USB 线缆 | USB-C 数据线（用于烧录和串口监视） |
| 调试工具 | 手机 BLE 调试 APP（如 nRF Connect、LightBlue） |

## 软件要求

| 项目 | 版本 | 说明 |
|------|------|------|
| ESP-IDF | v5.0 及以上（推荐 v5.2+） | ESP32 官方开发框架 |
| Python | 3.8+ | ESP-IDF 工具链依赖 |
| 操作系统 | Linux / macOS / Windows | 支持 ESP-IDF 的平台 |
| 工具链 | xtensa-esp-elf (GCC) | ESP-IDF 安装脚本自动配置 |

### ESP-IDF 安装

```bash
# 克隆 ESP-IDF
git clone -b v5.2 --recursive https://github.com/espressif/esp-idf.git
cd esp-idf
./install.sh esp32s3
source export.sh
```

## 编译与烧录

所有章节项目使用统一的编译和烧录命令：

```bash
# 进入章节目录
cd chapter01-ble-intro

# 设置目标芯片
idf.py set-target esp32s3

# 编译项目
idf.py build

# 烧录并查看串口输出
idf.py -p /dev/ttyUSB0 flash monitor
```

> **注意**：将 `/dev/ttyUSB0` 替换为实际的串口设备名。macOS 上通常为 `/dev/tty.usbserial-*`，Linux 上为 `/dev/ttyUSB0`，Windows 上为 `COM3` 等。

## 章节索引

| 章节 | 目录 | 主题 | 关键 API |
|------|------|------|----------|
| 第 1 章 | `chapter01-ble-intro` | BLE 简介与 NimBLE 初始化 | `nimble_port_init`, `ble_hs_cfg`, `nimble_port_freertos_init` |
| 第 2 章 | `chapter02-ble-advertising` | BLE 广播与 iBeacon | `ble_gap_adv_set_fields`, `ble_gap_adv_start`, `ble_gap_adv_stop` |
| 第 3 章 | `chapter03-gatt-server` | GATT 服务器 | `ble_gatts_count_cfg`, `ble_gatts_add_svcs`, 特征回调 |
| 第 4 章 | `chapter04-gatt-client` | GATT 客户端 | `ble_gap_disc`, `ble_gattc_disc_all_svcs`, `ble_gattc_read` |
| 第 5 章 | `chapter05-notifications` | 通知与指示 | `ble_gattc_notify_custom`, `ble_gattc_indicate_custom`, CCCD |
| 第 6 章 | `chapter06-connection-mgmt` | 连接管理 | `ble_gap_update_params`, MTU交换, 多连接 |
| 第 7 章 | `chapter07-ble-security` | BLE 安全与配对 | SM pairing, bonding, `ble_gap_security_initiate` |
| 第 8 章 | `chapter08-wifi-coex` | Wi-Fi 共存与功耗管理 | WiFi+BLE共存, `esp_pm_configure`, Light Sleep |

## 通用 API 约定

### 头文件路径

NimBLE 头文件使用相对于 NimBLE 根目录的路径引用：

```c
#include "nimble/nimble_port.h"          // NimBLE 端口抽象
#include "nimble/nimble_port_freertos.h" // FreeRTOS 适配层
#include "host/ble_hs.h"                 // BLE Host 核心 API
#include "host/ble_gap.h"                // GAP（通用访问配置文件）
#include "host/ble_gatt.h"               // GATT（通用属性配置文件）
#include "host/util/util.h"              // 工具函数（地址格式化等）
#include "services/gap/ble_svc_gap.h"    // GAP 服务
#include "services/gatt/ble_svc_gatt.h"  // GATT 服务
```

### 初始化流程

所有 NimBLE 应用遵循统一的初始化模式：

```c
void app_main(void) {
    // 1. 初始化 NVS（存储 BLE 配对信息）
    nvs_flash_init();

    // 2. 初始化 ESP32 蓝牙控制器 + HCI 传输层
    esp_nimble_hci_and_controller_init();

    // 3. 初始化 NimBLE 协议栈
    nimble_port_init();

    // 4. 配置回调函数
    ble_hs_cfg.sync_cb = ble_on_sync;    // 协议栈同步完成回调
    ble_hs_cfg.reset_cb = ble_on_reset;   // 协议栈复位回调

    // 5. 启动 NimBLE Host 任务（接管当前 FreeRTOS 任务）
    nimble_port_freertos_init();
}
```

### 回调模型

NimBLE 采用事件驱动模型，所有 BLE 事件在 NimBLE Host 任务上下文中通过回调函数处理：

- `ble_hs_cfg.sync_cb` — Host 与 Controller 同步完成后调用（在此处启动广播/扫描）
- `ble_hs_cfg.reset_cb` — Controller 复位时调用
- GAP 事件回调 — 处理广播完成、连接建立、连接断开等事件
- GATT 访问回调 — 处理特征值读写、通知等操作

### 错误处理

大多数 NimBLE API 返回 `int` 类型的错误码：
- `0` 表示成功
- 非零值表示错误（如 `BLE_HS_EBUSY`, `BLE_HS_ENOMEM` 等）

```c
int rc = ble_gap_adv_start(...);
if (rc != 0) {
    ESP_LOGE(TAG, "Advertising start failed, rc=%d", rc);
}
```

### CMakeLists.txt 要求

每个组件的 CMakeLists.txt 必须声明对 `nimble` 的依赖：

```cmake
idf_component_register(SRCS "main.c"
                       INCLUDE_DIRS "."
                       REQUIRES nimble)
```

## 许可证

本教程代码供学习和参考使用。

## 参考资料

- [ESP-IDF NimBLE 文档](https://docs.espressif.com/projects/esp-idf/zh_CN/latest/esp32s3/api-reference/bluetooth/nimble/index.html)
- [Apache NimBLE 官方文档](https://mynewt.apache.org/latest/network/ble_setup/ble_intro.html)
- [Bluetooth Core Specification 5.0](https://www.bluetooth.com/specifications/specs/core-specification-5-0/)
