# 第2章：BLE 广播

本章介绍 BLE 广播的基础知识，并通过一个交替切换普通广播与 iBeacon 广播的示例，演示 NimBLE 广播 API 的使用。

## 1. BLE 广播概述

BLE 广播是 Peripheral 设备向周围 Central 设备宣告自身存在的过程。广播包在 3 个广播信道（37、38、39）上周期性发送，这三个信道分布在 2.4GHz ISM 频段的不同位置以避免 Wi-Fi 干扰。

| 信道 | 频率 | 用途 |
|------|------|------|
| 37 | 2402 MHz | 广播 |
| 38 | 2426 MHz | 广播 |
| 39 | 2480 MHz | 广播 |

## 2. 广播包结构

每个广播包由多个 AD Structure 组成，每个 AD Structure 的格式为：

```
| Length (1 byte) | Type (1 byte) | Data (Length-1 bytes) |
```

各 AD Structure 首尾相连，填充在 31 字节的广播数据（AdvData）和 31 字节的扫描响应数据（ScanRspData）中。

### 常用 AD Type

| Type | 名称 | 说明 |
|------|------|------|
| 0x01 | Flags | 广播标志位 |
| 0x02 | Incomplete List of 16-bit UUIDs | 部分 16-bit 服务 UUID |
| 0x03 | Complete List of 16-bit UUIDs | 完整 16-bit 服务 UUID |
| 0x08 | Shortened Local Name | 缩写设备名 |
| 0x09 | Complete Local Name | 完整设备名 |
| 0x0A | TX Power Level | 发射功率 (dBm) |
| 0xFF | Manufacturer Specific Data | 厂商自定义数据 |

### Flags 字段位说明

```
bit 0: LE Limited Discoverable Mode
bit 1: LE General Discoverable Mode      ← 通常设置
bit 2: BR/EDR Not Supported             ← BLE 单模设备设置
bit 3: Simultaneous LE + BR/EDR (Controller)
bit 4: Simultaneous LE + BR/EDR (Host)
```

典型 Flag 值：`0x06` = LE General Discoverable + BR/EDR Not Supported。

## 3. 广播类型

| 类型 | 可连接 | 可扫描 | 说明 |
|------|--------|--------|------|
| ADV_IND | 是 | 是 | 通用广播，最常见 |
| ADV_DIRECT_IND | 是 | 否 | 定向广播，针对特定设备 |
| ADV_NONCONN_IND | 否 | 否 | 不可连接广播（如 Beacon） |
| ADV_SCAN_IND | 否 | 是 | 可扫描但不可连接 |

## 4. 广播间隔

广播间隔决定了设备发送广播包的频率，以 0.625ms 为单位（范围：20ms ~ 10.24s）。

- **短间隔（20-30ms）**：发现速度快，功耗高，适用于快速配对场景
- **中间隔（100-500ms）**：平衡发现速度和功耗，通用场景
- **长间隔（1-4s）**：省电，适用于长期运行的低功耗传感器

## 5. iBeacon 协议

iBeacon 是 Apple 定义的基于 BLE 的微定位协议，使用 Manufacturer Specific Data 承载数据：

| 字段 | 字节 | 说明 |
|------|------|------|
| Company ID | 2 | Apple Inc. = 0x004C |
| iBeacon Type | 1 | 固定为 0x02 |
| Data Length | 1 | 固定为 0x15 (21 bytes) |
| UUID | 16 | 标识 Beacon 所属应用/场所 |
| Major | 2 | 区域标识 |
| Minor | 2 | 子区域标识 |
| TX Power | 1 | 1 米处参考 RSSI (有符号值) |

## 6. NimBLE 广播 API

### 设置广播数据

```c
struct ble_hs_adv_fields adv_fields = {0};
adv_fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
adv_fields.name = (uint8_t *)"MyDevice";
adv_fields.name_len = 8;
adv_fields.name_is_complete = 1;
ble_gap_adv_set_fields(&adv_fields);
```

### 启动广播

```c
struct ble_gap_adv_params params = {
    .conn_mode = BLE_GAP_CONN_MODE_UND,    /* 可连接 */
    .disc_mode = BLE_GAP_DISC_MODE_GEN,    /* 通用发现 */
    .itvl_min = BLE_GAP_ADV_ITVL_MS(30),   /* 30ms */
    .itvl_max = BLE_GAP_ADV_ITVL_MS(60),   /* 60ms */
};
ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, BLE_HS_FOREVER,
                  &params, gap_event_cb, NULL);
```

### 停止广播

```c
ble_gap_adv_stop();
```

## 7. 本章代码解析

本章示例实现了广播模式自动切换：
- **普通模式**：发送 Flags + 完整设备名 + TX Power
- **iBeacon 模式**：发送 Flags + Apple iBeacon 制造商数据
- 每 5 秒通过 FreeRTOS 定时器切换模式
- 60 秒后自动停止所有广播

核心流程：
1. `ble_on_sync()` 中启动首次广播（普通模式）
2. 创建两个 FreeRTOS 定时器：切换定时器（5s 周期）和停止定时器（60s 单次）
3. 切换定时器回调中执行：停止当前广播 → 切换模式标志 → 启动新模式广播
4. 停止定时器回调中执行：停止广播 → 删除定时器 → 设备进入空闲

## 8. 编译与测试

```bash
cd chapter02-ble-advertising
idf.py set-target esp32s3
idf.py build
idf.py -p /dev/ttyUSB0 flash monitor
```

使用手机上的 **nRF Connect** APP 扫描，可以看到设备名称在 "ESP32-S3-NimBLE" 和 iBeacon 标识之间每 5 秒切换，60 秒后停止广播。
