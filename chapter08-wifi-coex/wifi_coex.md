# 第八章：ESP32-S3 WiFi + BLE 共存机制

## 概述

ESP32-S3 芯片配备单根天线，同时支持 2.4 GHz WiFi 和 Bluetooth LE（BLE）。由于两者共享同一射频频段（ISM 2.4 GHz），如何在时间维度上协调二者对天线的使用是关键技术挑战。本章深入介绍 ESP32-S3 的硬件级共存仲裁机制、电源管理与动态调频、以及实际应用场景下的共存策略。

---

## 1. 单天线双射频共存原理

ESP32-S3 的 WiFi 和 BLE 共用同一根天线和 2.4 GHz 射频前端。两个协议栈通过以下机制实现共存：

- **时域复用（TDM, Time Division Multiplexing）**：将时间划分为微小的时间片（slot），WiFi 和 BLE 按优先级轮流占用天线。
- **射频调度器（RF Scheduler）**：位于硬件层，根据各协议栈的请求（RF Request），仲裁哪个协议获得当前时间片的使用权。
- **共存信令（Coexistence Signaling）**：WiFi 和 BLE 的 MAC 层通过硬件连线（3-wire PTA 接口）交换状态信息，通知对端自己的活跃时段。

共存并不是简单的"先到先得"，而是需要根据帧的优先级、协议时效性约束进行动态决策。

---

## 2. PTA（Packet Traffic Arbitration）硬件仲裁机制

ESP32-S3 内置了 3 线 PTA（Packet Traffic Arbitration）硬件模块，这是实现 WiFi/BLE 共存的核心。PTA 的三条信号线如下：

| 信号线 | 方向 | 含义 |
|--------|------|------|
| **REQUEST** | BLE → WiFi | BLE 请求天线使用权 |
| **GRANT** | WiFi → BLE | WiFi 批准/拒绝 BLE 的请求 |
| **PRIORITY** | BLE → WiFi | BLE 声明当前帧为高优先级（如连接事件、扫描窗口） |

**工作流程**：

1. BLE 在需要发送或接收时，拉高 REQUEST 信号。
2. WiFi MAC 检查自身状态：
   - 如果没有正在进行的帧传输且不在关键窗口内（如 Beacon 接收、ACK 等待），拉高 GRANT 批准。
   - 如果 WiFi 正忙于高优先级操作，保持 GRANT 低电平，BLE 等待。
3. 如果 BLE 处在关键链路事件中（如连接事件窗口），同时拉高 PRIORITY，WiFi 优先让步。

PTA 的仲裁策略可以通过 `CONFIG_ESP_COEX_ENABLED` 和相关 Kconfig 选项配置优先级权重。

---

## 3. 共存优先级模式

ESP-IDF 支持三种共存优先级模式，通过 `esp_coex_preference_set()` 配置：

### 3.1 WiFi 优先模式（ESP_COEX_PREFER_WIFI）

- WiFi 的所有帧优先于 BLE 帧。
- 适用场景：需要最大化 WiFi 吞吐量（视频流、OTA 升级）。
- 代价：BLE 连接间隔可能被拉伸，甚至丢失连接事件。

### 3.2 BLE 优先模式（ESP_COEX_PREFER_BT）

- BLE 的连接事件和扫描窗口优先。
- 适用场景：BLE 音频流、实时传感器数据、低延迟控制。
- 代价：WiFi 吞吐量可能显著下降（可能降至 1 Mbps 以下）。

### 3.3 平衡模式（ESP_COEX_PREFER_BALANCE）

- 默认模式。PTA 根据帧优先级动态决策：
  - BLE 连接事件 > WiFi ACK > WiFi 管理帧 > BLE 广播 > WiFi 数据帧
- 适用场景：绝大多数 IoT 应用（传感器数据 + 周期性云端同步）。
- 此模式下两者均能保持基本功能，但峰值吞吐量均有损失。

**配置示例**：

```c
#include "esp_coexist.h"
esp_coex_preference_set(ESP_COEX_PREFER_BALANCE);
```

---

## 4. 共存对 BLE 和 WiFi 吞吐量的影响

实测数据（ESP32-S3，平衡模式）：

| 场景 | WiFi TCP 吞吐量 | BLE 有效吞吐量 | BLE 连接间隔 |
|------|----------------|---------------|-------------|
| WiFi only（无 BLE） | ~40 Mbps | — | — |
| BLE only（无 WiFi） | — | ~80 KB/s | 30 ms |
| WiFi + BLE 共存 | ~15-25 Mbps | ~40 KB/s | 30-60 ms（可能抖动） |
| WiFi 重度负载 + BLE | ~10 Mbps | ~15 KB/s | 大幅抖动 |

**关键影响因素**：

- **WiFi 信道与 BLE 信道的位置关系**：WiFi 信道 1 与 BLE 信道 37/38/39 重叠最严重，信道 11 重叠最小。
- **BLE 连接间隔**：间隔越短，BLE 请求天线的频率越高，对 WiFi 的抢占越多。
- **WiFi DTIM 间隔**：越短（如 DTIM=1），WiFi 必须在每个 Beacon 周期醒来，导致更多争抢。
- **BLE 数据速率**：使用 2M PHY 或 LE Coded PHY（S=2/S=8）会影响空中占用时间。

---

## 5. ESP32 电源模式对比

ESP32 系列支持多级电源管理，从全速运行到深度休眠：

| 模式 | CPU 时钟 | 外设状态 | 唤醒延迟 | 典型功耗 | 适用场景 |
|------|---------|---------|---------|---------|---------|
| **Active（活动）** | 240 MHz 全速 | 全开 | 0 | ~95 mA | 高负载处理 |
| **Modem Sleep（调制解调器休眠）** | 80-240 MHz | CPU 运行，RF 休眠 | <1 ms | ~30 mA | WiFi 连接保持 + CPU 低负载 |
| **Light Sleep（轻度休眠）** | 暂停 | CPU 暂停，数字外设时钟门控 | <1 ms | ~0.8 mA | 周期性唤醒 + BLE/WiFi 保持 |
| **Deep Sleep（深度休眠）** | 关闭 | RTC 域仅存 | ~5 ms | ~5 uA | 电池供电传感器、长期待机 |

**重要说明**：

- Light Sleep 下 WiFi 和 BLE 的连接信息保存在 RTC 内存中，唤醒后可快速恢复连接，无需重新关联/配对。
- Deep Sleep 下所有连接信息丢失，唤醒后需完整的 WiFi 关联和 BLE 重连。
- ESP32-S3 支持自动 Light Sleep（`light_sleep_enable=true`），当 FreeRTOS 空闲时间超过阈值时自动进入。

---

## 6. 动态调频（DFS）

**DFS（Dynamic Frequency Scaling）** 允许 ESP32-S3 在 80 MHz、160 MHz 和 240 MHz 之间动态切换 CPU 频率：

```c
esp_pm_config_esp32s3_t pm_cfg = {
    .max_freq_mhz      = 240,   // 负载高时使用
    .min_freq_mhz      = 80,    // 空闲时降频
    .light_sleep_enable = true, // 允许自动 Light Sleep
};
esp_pm_configure(&pm_cfg);
```

**工作原理**：

- FreeRTOS Tickless Idle 机制检测到所有任务阻塞时，降低 CPU 频率或进入 Light Sleep。
- 当任务就绪或中断到达时，CPU 恢复到配置的最大频率。
- 降频不仅降低功耗，还减少了热量产生，对电池供电设备至关重要。

**需要注意**：
- 不能降到低于 XTAL 频率（40 MHz）。
- WiFi/BLE 未激活时才能进入深度降频或 Light Sleep；Modem Sleep 可与较低 CPU 频率共存。

---

## 7. BLE 连接参数对功耗的影响

BLE 连接有三个核心参数直接影响功耗：

| 参数 | 增大对功耗的影响 | 增大对延迟的影响 |
|------|----------------|----------------|
| **连接间隔（Connection Interval）** | 功耗↓（睡眠时间更长） | 延迟↑（响应变慢） |
| **从设备延迟（Slave Latency）** | 功耗↓（可跳过连接事件） | 偶尔延迟↑ |
| **监管超时（Supervision Timeout）** | 基本无影响 | 无直接影响（决定断连检测速度） |

**典型配置建议**：

| 应用 | 连接间隔 | Slave Latency | 典型功耗 |
|------|---------|---------------|---------|
| 鼠标/键盘 | 7.5-11.25 ms | 0 | ~5 mA |
| 心率传感器 | 100-300 ms | 0-4 | ~1 mA |
| 温湿度记录仪 | 1-4 s | 7-14 | ~0.3 mA |
| 信标（Beacon） | N/A（仅广播） | N/A | ~0.05 mA（平均） |

**关键原则**：连接间隔越大越省电，但需要根据数据实时性要求权衡。

---

## 8. BLE TX 功率控制

ESP32-S3 的 BLE TX 功率可通过 `ble_gap_set_tx_power()` 或 `esp_ble_tx_power_set()` 调整：

```c
// 设置 BLE TX 功率 (ESP_PWR_LVL_N12 ~ ESP_PWR_LVL_P9)
esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_DEFAULT, ESP_PWR_LVL_P3); // +3 dBm
```

ESP32-S3 支持以下功率级别：

| 等级 | 值（dBm） | 适用场景 |
|------|----------|---------|
| N12 ~ N3 | -12 ~ -3 | 极近距离、省电场景 |
| N0 ~ P3 | 0 ~ +3 | 典型室内通信 |
| P6 ~ P9 | +6 ~ +9 | 远距离通信 |
| P18 ~ P21 | +18 ~ +21 | 最大范围（需注意法规限制） |

**功率选择建议**：

- 每增加 6 dBm 大约翻倍通信距离，但功耗增大 4 倍。
- 室内短距（< 5 m）：0 dBm 足够，显著省电。
- 默认 +3 dBm 是大多数场景的最佳平衡点。

---

## 9. WiFi + BLE 常见应用场景

### 9.1 智能网关（Gateway）

- **WiFi 角色**：连接云端，接收 MQTT 消息，OTA 固件下载。
- **BLE 角色**：与多个 BLE 子设备通信（传感器、灯、锁）。
- **共存策略**：平衡模式。保证 BLE 子设备数据不丢失，同时 WiFi 周期性上云。

### 9.2 BLE 配网（WiFi Provisioning）

- **WiFi 角色**：SoftAP（等待用户配置）→ STA（连接路由器）。
- **BLE 角色**：接收手机配网信息（SSID + Password）。
- **共存策略**：BLE 优先（配网阶段）。配网完成后 BLE 可停止或切换为传感器数据通道。

### 9.3 OTA 升级 + BLE 传感器数据

- **WiFi 角色**：大量吞吐（OTA 固件下载）。
- **BLE 角色**：持续传输传感器数据。
- **共存策略**：OTA 阶段暂时切换为 WiFi 优先，完成后恢复平衡模式。

---

## 10. 本章代码解析

本章示例（`main.c`）实现了一个完整的 WiFi + BLE 共存演示：

### 10.1 初始化序列

```
nvs_flash_init()
  → esp_netif_init()
  → esp_event_loop_create_default()
  → esp_netif_create_default_wifi_sta()
  → wifi_init_sta()          // 配置 STA 模式并启动连接
  → configure_power_mgmt()   // DFS 80-240 MHz + Auto Light Sleep
  → esp_nimble_hci_and_controller_init()  // 共存感知的控制器初始化
  → nimble_port_init()
  → 设置 ble_hs_cfg 回调
  → nimble_port_freertos_init(NULL)  // 启动 BLE Host Task
  → xTaskCreate(wifi_monitor_task)   // 状态监控任务
```

**关键点**：`esp_nimble_hci_and_controller_init()` 必须在 `nimble_port_init()` 之前调用，它会配置与 WiFi 的共存接口。

### 10.2 GATT 服务设计

| 特征 UUID | 属性 | 读取内容 | 说明 |
|-----------|------|---------|------|
| 0x6661 | READ + NOTIFY | WiFi RSSI（dBm） | 调用 `esp_wifi_sta_get_ap_info()` 获取；每 5 秒自动通知 |
| 0x6662 | READ | 空闲堆内存（字节） | 调用 `esp_get_free_heap_size()` |
| 0x6663 | READ | BLE 连接状态 | 返回 "connected" 或 "disconnected" |

### 10.3 双任务架构

- **BLE Host Task**（由 `nimble_port_freertos_init(NULL)` 内部创建）：运行 NimBLE 协议栈，处理 GAP/GATT 事件。
- **wifi_monitor_task**：每 10 秒打印共存状态，检测 WiFi 断开并自动重连。

### 10.4 WiFi 事件处理

- `WIFI_EVENT_STA_START`：触发 `esp_wifi_connect()` 开始关联。
- `WIFI_EVENT_STA_DISCONNECTED`：记录断开原因，等待 monitor task 在下一个 10 秒周期重试。
- `IP_EVENT_STA_GOT_IP`：记录获取的 IP 地址到日志。

### 10.5 核心 API 使用

| API | 用途 | 调用位置 |
|-----|------|---------|
| `esp_pm_configure()` | 配置动态调频和 Light Sleep | `app_main()` |
| `esp_wifi_sta_get_ap_info()` | 获取连接的 AP 信息（含 RSSI） | GATT 读回调、通知、状态打印 |
| `esp_get_free_heap_size()` | 获取空闲堆内存 | GATT 读回调、状态打印 |
| `ble_gattc_notify_custom()` | 向已订阅客户端发送 BLE 通知 | RSSI 定时器回调 |
| `esp_nimble_hci_and_controller_init()` | 共存感知的 NimBLE 控制器+HCI 初始化 | `app_main()` |

---

## 11. 编译与烧录

```bash
# 1. 设置 ESP-IDF 环境
. $IDF_PATH/export.sh

# 2. 进入项目目录
cd esp32-ble-tutorial/chapter08-wifi-coex

# 3. 设置目标芯片
idf.py set-target esp32s3

# 4. 编译
idf.py build

# 5. 烧录并打开串口监视器
idf.py -p /dev/ttyUSB0 flash monitor
```

**预期输出**（串口日志）：

- 芯片启动后依次初始化 NVS、TCP/IP、WiFi STA、电源管理、NimBLE。
- WiFi 关联成功后输出 `WiFi GOT IP: xxx.xxx.xxx.xxx`。
- BLE 开始广播 `'ESP32-BLE-WiFi'`。
- 每 10 秒打印共存状态（WiFi SSID+RSSI、BLE 连接状态、空闲内存）。
- 使用 nRF Connect 连接后读取 GATT 特征，开启 0x6661 的 Notify 每秒接收 RSSI 更新。

---

## 12. 注意事项

1. **WiFi 密码安全**：示例中 WiFi 密码写在 `#define` 中。生产代码应使用 NVS 安全存储或 BLE 配网流程动态获取。
2. **NimBLE 内存**：共存场景下 NimBLE 需要更多 MSYS 内存块（`CONFIG_BT_NIMBLE_MSYS1_BLOCK_COUNT`），建议 ≥ 24 块。
3. **Light Sleep 与连接稳定性**：启用 Light Sleep 后，WiFi 的 DTIM 和 BLE 的连接间隔必须大于唤醒延迟（< 1 ms），否则可能导致丢包。
4. **WiFi 信道选择**：若可控制 AP 信道，选择信道 11（与 BLE 广播信道重叠最小）可获得最佳共存性能。

---

## 参考资料

- [ESP-IDF Coexistence Documentation](https://docs.espressif.com/projects/esp-idf/en/latest/esp32s3/api-guides/coexist.html)
- [ESP32-S3 Power Management Guide](https://docs.espressif.com/projects/esp-idf/en/latest/esp32s3/api-reference/system/power_management.html)
- [ESP-IDF Wi-Fi Driver API](https://docs.espressif.com/projects/esp-idf/en/latest/esp32s3/api-reference/network/esp_wifi.html)
- [Apache NimBLE Documentation](https://mynewt.apache.org/latest/network/ble/ble_intro.html)
