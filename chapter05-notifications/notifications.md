# 第5章：通知与指示

本章详解 BLE 的数据推送机制——Notification 和 Indication，并演示如何在 NimBLE 中实现服务端推送和客户端订阅。

## 1. Notification vs Indication

| 特性 | Notification | Indication |
|------|-------------|------------|
| 需要确认 (ACK) | 否 | 是 |
| 可靠性 | 不保证送达 | 保证送达 |
| 吞吐量 | 高 | 较低（受 ACK 限制） |
| 适用场景 | 高频数据（传感器流） | 关键数据（告警、配置确认） |
| GATT 属性标志 | `BLE_GATT_CHR_F_NOTIFY` | `BLE_GATT_CHR_F_INDICATE` |
| 发送 API | `ble_gattc_notify_custom()` | `ble_gattc_indicate_custom()` |

## 2. CCCD（客户端特征配置描述符）

CCCD (Client Characteristic Configuration Descriptor) 是 UUID 为 0x2902 的特殊描述符，由 BLE 协议栈在定义了 NOTIFY 或 INDICATE 属性的特征上自动创建。

### CCCD 取值

| 值 | 含义 |
|----|------|
| 0x0000 | 未订阅（默认） |
| 0x0001 | 订阅 Notification |
| 0x0002 | 订阅 Indication |

**注意**：每个连接有独立的 CCCD 状态。一个客户端订阅不影响其他客户端。

## 3. 服务端发送流程

```
客户端                服务端
  |                     |
  |--- CCCD Write ----->|  客户端写入 0x0001/0x0002 到 CCCD
  |                     |  服务端记录订阅状态
  |                     |  (可选) 服务端收到 BLE_GAP_EVENT_SUBSCRIBE
  |                     |
  |<--- Notification ---|  服务端调用 ble_gattc_notify_custom()
  |                     |  无需客户端确认
  |                     |
  |<--- Indication -----|  服务端调用 ble_gattc_indicate_custom()
  |----- Confirm ------>|  协议栈自动回复确认
```

### 服务端检测订阅

**方法一：CCCD 写入回调**

```c
// 判断是 Notify 特征的 CCCD (handle = 特征 handle + 1)
if (attr_handle == g_notify_val_handle + 1) {
    cccd_val = *(uint16_t *)ctxt->om->om_data;
    subscribed = (cccd_val != 0);
}
```

**方法二：GAP 事件**

```c
case BLE_GAP_EVENT_SUBSCRIBE:
    // event->subscribe.attr_handle   — 特征 handle
    // event->subscribe.cur_notify    — 当前通知订阅状态
    // event->subscribe.cur_indicate  — 当前指示订阅状态
    break;
```

### 发送数据

```c
// 从数据创建 mbuf
struct os_mbuf *om = ble_hs_mbuf_from_flat(data, len);

// 发送通知
ble_gattc_notify_custom(conn_handle, chr_val_handle, om);

// 发送指示
ble_gattc_indicate_custom(conn_handle, chr_val_handle, om);
```

**注意**：不要手动 `os_mbuf_free_chain(om)`——协议栈在使用完毕后自动释放。仅在发送失败时才需要手动释放。

## 4. 客户端订阅流程

```
1. 发现服务 (ble_gattc_disc_all_svcs)
2. 发现特征 (ble_gattc_disc_all_chrs)
3. 发现描述符 (ble_gattc_disc_all_dscs)
4. 找到 CCCD (UUID 0x2902)
5. 写入 CCCD 使能通知/指示 (ble_gattc_write_flat)
```

### 客户端使能通知

```c
uint16_t cccd_val = 0x0001;  // Notification
ble_gattc_write_flat(conn_handle, cccd_handle,
                      &cccd_val, sizeof(cccd_val), NULL, NULL);
```

### 客户端接收数据

```c
case BLE_GAP_EVENT_NOTIFY_RX:
    // event->notify_rx.attr_handle  — 特征 handle
    // event->notify_rx.data         — 数据指针
    // event->notify_rx.length       — 数据长度
    // event->notify_rx.indication   — 1=Indication, 0=Notification
    break;
```

## 5. 选择策略

- **高频传感器数据**（如温度每 100ms 上报）：使用 Notification，减少 ACK 开销
- **关键事件**（如设备故障告警）：使用 Indication，确保对端收到
- **固件升级**：使用 Indication 确认每包写入
- **实时数据流**：使用 Notification 达到最高吞吐

## 6. 本章代码解析

本章代码通过 `#define ROLE_PERIPHERAL` / `#define ROLE_CENTRAL` 支持两种角色编译。

### Peripheral 部分
- 服务 UUID 0x3333，包含三个特征：
  - 0x3331 Notify 特征：每 2 秒发送递增计数器
  - 0x3332 Indicate 特征：每 5 秒发送时间戳
  - 0x3333 Write 特征：接收 "start"/"stop" 指令
- 通过 CCCD 写入回调跟踪每个客户的订阅状态
- 使用 FreeRTOS 定时器 + Event Group 进行周期性数据发送
- 仅在有客户端订阅时才发送数据

### Central 部分
- 扫描并连接匹配名称的设备
- 服务发现 → 特征发现 → 描述符发现（查找 CCCD）
- 写入 CCCD 使能通知和指示
- BLE_GAP_EVENT_NOTIFY_RX 中解析收到的数据
- 通过 Write 特征发送 "start"/"stop" 控制指令

## 7. 编译与测试

```bash
# 编译 Peripheral 版本（默认）
cd chapter05-notifications
idf.py set-target esp32s3
idf.py build
idf.py -p /dev/ttyUSB0 flash monitor

# 编译 Central 版本：修改 main.c 中 #define ROLE_PERIPHERAL → #define ROLE_CENTRAL
```

测试时可以用手机 nRF Connect APP 作为另一方进行交互。
