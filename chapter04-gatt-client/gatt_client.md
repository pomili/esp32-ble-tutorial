# 第4章：GATT 客户端

本章介绍如何实现 BLE GATT 客户端（Central 角色），包括设备扫描、连接、服务发现、特征发现和读写操作。

## 1. Central 与 Peripheral

BLE 连接是主从结构：

| 角色 | BLE 术语 | 主动方 | 典型设备 |
|------|----------|--------|----------|
| Central | 中心设备 | 发起扫描和连接 | 手机、电脑 |
| Peripheral | 外设 | 广播等待连接 | 传感器、手环 |

## 2. 扫描流程

### 扫描参数配置

```c
struct ble_gap_disc_params disc_params = {
    .itvl = BLE_GAP_SCAN_FAST_INTERVAL,    // 扫描间隔 (0.625ms 单位)
    .window = BLE_GAP_SCAN_FAST_WINDOW,    // 扫描窗口 (0.625ms 单位)
    .filter_policy = BLE_HCI_SCAN_FILT_NO_WL,  // 不过滤
    .limited = 0,        // 不限于有限发现模式
    .passive = 0,        // 主动扫描（请求 Scan Response）
    .filter_duplicates = 0,  // 不过滤重复包
};
```

### 启动扫描

```c
ble_gap_disc(BLE_OWN_ADDR_PUBLIC, BLE_HS_FOREVER, &disc_params,
             gap_event_cb, NULL);
```

### 处理扫描结果

```c
case BLE_GAP_EVENT_DISC:
    // 解析广播数据
    ble_hs_adv_parse_fields(&fields, event->disc.data, event->disc.length_data);
    // 按设备名过滤
    if (fields.name != NULL && strncmp(fields.name, "Target", 6) == 0) {
        ble_gap_disc_cancel();  // 停止扫描
        ble_gap_connect(BLE_OWN_ADDR_PUBLIC, &event->disc.addr,
                        3000, NULL, gap_event_cb, NULL);
    }
    break;
```

## 3. 连接建立

```c
ble_gap_connect(BLE_OWN_ADDR_PUBLIC, &peer_addr,
                3000,        // 连接超时 (ms)
                NULL,        // 连接参数（NULL = 默认）
                gap_event_cb, NULL);
```

连接事件处理：
```c
case BLE_GAP_EVENT_CONNECT:
    if (event->connect.status == 0) {
        s_conn_handle = event->connect.conn_handle;
        ble_att_set_preferred_mtu(256);  // 设置首选 MTU
        // 开始服务发现
        ble_gattc_disc_all_svcs(s_conn_handle, svc_disc_cb, NULL);
    }
    break;
```

## 4. 服务发现

### 发现所有服务

```c
ble_gattc_disc_all_svcs(conn_handle, svc_disc_cb, NULL);
```

服务发现回调：
```c
static int svc_disc_cb(uint16_t conn_handle, const struct ble_gatt_error *error,
                       const struct ble_gatt_svc *service, void *arg) {
    if (error->status == BLE_HS_EDONE) {
        ESP_LOGI(TAG, "Service discovery complete");
        return 0;
    }
    ESP_LOGI(TAG, "Found service: UUID=0x%04X, start=0x%04X, end=0x%04X",
             ble_uuid_u16(&service->uuid.u),
             service->start_handle, service->end_handle);
    // 发现该服务的特征
    ble_gattc_disc_all_chrs(conn_handle, service->start_handle,
                             service->end_handle, chr_disc_cb, NULL);
    return 0;
}
```

## 5. 特征发现

```c
ble_gattc_disc_all_chrs(conn_handle, start_handle, end_handle, chr_disc_cb, NULL);
```

特征发现回调中可获取 UUID、属性句柄、特征属性（READ/WRITE/NOTIFY 等）。

## 6. 读写操作

### 读取特征值

```c
ble_gattc_read(conn_handle, chr_val_handle, read_cb, NULL);
```

### 写入特征值

```c
uint8_t val = 0x01;
ble_gattc_write_flat(conn_handle, chr_val_handle, &val, sizeof(val),
                      write_cb, NULL);
```

### 订阅通知（写入 CCCD）

```c
uint16_t cccd_val = 0x0001;  // 使能 Notify
ble_gattc_write_flat(conn_handle, cccd_handle, &cccd_val, 2, NULL, NULL);
```

## 7. 本章代码解析

本章实现了一个完整的 GATT 客户端：

1. **on_sync**：启动主动扫描
2. **GAP 事件处理**：
   - `BLE_GAP_EVENT_DISC`：解析广播数据，按名称过滤目标设备，发起连接
   - `BLE_GAP_EVENT_CONNECT`：设置 MTU，启动服务发现
   - `BLE_GAP_EVENT_DISCONNECT`：清理状态，重新扫描
   - `BLE_GAP_EVENT_NOTIFY_RX`：打印接收到的通知数据
3. **服务发现回调**：打印服务 UUID，对每个服务发起特征发现
4. **特征发现回调**：打印特征 UUID/句柄/属性，对有 READ 属性的特征发起读取，发现描述符
5. **描述符发现回调**：查找 CCCD (UUID 0x2902)，写入 0x0001 订阅通知
6. **读取完成回调**：打印读取到的数据

## 8. 测试方法

需要两个 ESP32-S3 设备：
- 设备 A：运行第 3 章 GATT 服务器
- 设备 B：运行本章 GATT 客户端

```bash
cd chapter04-gatt-client
idf.py set-target esp32s3
idf.py build
idf.py -p /dev/ttyUSB0 flash monitor
```
