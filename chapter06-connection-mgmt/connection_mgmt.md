# 第6章：连接管理

本章介绍 BLE 连接参数的管理，包括连接间隔更新、MTU 协商、多连接处理和连接事件监控。

## 1. 连接参数

BLE 连接建立后，连接参数决定了通信的节奏和功耗：

| 参数 | 范围 | 单位 | 说明 |
|------|------|------|------|
| Connection Interval | 7.5ms ~ 4s | 1.25ms | 两个连接事件之间的间隔 |
| Slave Latency | 0 ~ 499 | 个连接事件 | 从设备可跳过的连接事件数 |
| Supervision Timeout | 100ms ~ 32s | 10ms | 连接超时时间，超时即断连 |

### 参数权衡

| 配置 | 功耗 | 延迟 | 吞吐量 | 适用场景 |
|------|------|------|--------|----------|
| 间隔 7.5ms, Latency 0 | 高 | 极低 | 高 | 音频流、实时控制 |
| 间隔 30ms, Latency 0 | 中 | 低 | 中 | 传感器高频上报 |
| 间隔 100ms, Latency 4 | 低 | 高 | 低 | 温湿度传感器 |
| 间隔 1s, Latency 0 | 极低 | 极高 | 极低 | 电池供电设备 |

### 约束条件

```c
 Supervision_Timeout > (1 + Latency) * Interval * 2
```

即超时时间必须大于最坏情况下的两个连接间隔。违反此条件会导致连接建立失败。

## 2. 连接参数更新

Peripheral 可以**请求**更新，但由 Central **最终决定**。

```c
struct ble_gap_upd_params params = {
    .itvl_min = 24,           // 24 * 1.25ms = 30ms
    .itvl_max = 48,           // 48 * 1.25ms = 60ms
    .latency = 0,
    .supervision_timeout = 400,  // 400 * 10ms = 4s
    .min_ce_len = 0,          // 让协议栈选择
    .max_ce_len = 0,
};
ble_gap_update_params(conn_handle, &params);
```

处理结果：

```c
case BLE_GAP_EVENT_CONN_UPDATE:
    if (event->conn_update.status == 0) {
        // 参数已生效，更新本地记录
    }
    break;
```

## 3. MTU 协商

MTU (Maximum Transmission Unit) 决定单次 ATT 操作可传输的最大数据量。

| MTU | 有效数据 | ATT 包大小 | 说明 |
|-----|---------|-----------|------|
| 23 (默认) | 20 bytes | 27 bytes | BLE 4.0/4.1 标准 |
| 185 | 182 bytes | 189 bytes | BLE 4.2 新增 LE Data Length Extension |
| 512 | 509 bytes | 516 bytes | BLE 5.0 支持 |

### 请求更大的 MTU

```c
ble_att_set_preferred_mtu(256);  // 在连接前或连接后设置

// 连接后收到协商结果
case BLE_GAP_EVENT_MTU:
    ESP_LOGI(TAG, "MTU negotiated: %u", event->mtu.value);
    break;
```

## 4. 多连接管理

NimBLE 支持同时维持多个 BLE 连接，最大连接数由 `sdkconfig.defaults` 中配置：

```
CONFIG_BT_NIMBLE_MAX_CONNECTIONS=4
```

### 连接跟踪模式

```c
#define MAX_CONNS 4

typedef struct {
    uint16_t conn_handle;
    bool     active;
    uint16_t conn_itvl;
    uint16_t mtu;
} conn_info_t;

static conn_info_t g_conns[MAX_CONNS];
```

### 多连接外设的关键操作

**每次连接后恢复广播**以接受新连接：

```c
case BLE_GAP_EVENT_CONNECT:
    add_conn_slot(event->connect.conn_handle);
    // 恢复广播以接受更多连接
    ble_gap_adv_start(...);
    break;
```

## 5. 连接事件回调

| GAP 事件 | 说明 |
|----------|------|
| `BLE_GAP_EVENT_CONNECT` | 连接建立（status=0 成功） |
| `BLE_GAP_EVENT_DISCONNECT` | 连接断开（reason 指示原因） |
| `BLE_GAP_EVENT_CONN_UPDATE` | 连接参数更新完成 |
| `BLE_GAP_EVENT_CONN_UPDATE_REQ` | 对端请求更新参数（仅 Central） |
| `BLE_GAP_EVENT_MTU` | MTU 协商完成 |

### 常见断连原因码

| 值 | 名称 | 说明 |
|----|------|------|
| 0x08 | Connection Timeout | 监督超时，对端无响应 |
| 0x13 | Remote User Terminated | 对端主动断开 |
| 0x16 | Local Host Terminated | 本地主动断开 |
| 0x3E | Connection Failed to Establish | 连接建立失败 |

## 6. 本章代码解析

本章实现了一个支持多连接的外设：

1. **GATT 服务 (0x5555)**：
   - 0x5551 (READ)：返回当前活跃连接数
   - 0x5552 (READ)：返回每个连接的详情（handle、间隔、MTU）
   - 0x5553 (WRITE)：接收客户端请求的连接间隔（2 字节 uint16，单位 ms）
2. **连接管理**：
   - `g_conns[]` 数组跟踪最多 3 个连接
   - `BLE_GAP_EVENT_CONNECT`：添加到跟踪数组，恢复广播
   - `BLE_GAP_EVENT_DISCONNECT`：从数组移除，恢复广播
   - `BLE_GAP_EVENT_CONN_UPDATE`：更新连接间隔记录
   - `BLE_GAP_EVENT_MTU`：更新 MTU 记录
3. **连接参数更新**：Write 特征接收毫秒值，转换为 1.25ms 单位后调用 `ble_gap_update_params()`
4. **定时器**：每 10 秒打印连接统计摘要

## 7. 编译与测试

```bash
cd chapter06-connection-mgmt
idf.py set-target esp32s3
idf.py build
idf.py -p /dev/ttyUSB0 flash monitor
```

测试建议：
- 使用 nRF Connect APP 连接设备，在特征 0x5551 和 0x5552 读取连接信息
- 向 0x5553 写入不同的间隔值（如 0x001E = 30ms），观察参数更新上报
- 尝试连接多个客户端（最多 3 个），查看多连接统计
