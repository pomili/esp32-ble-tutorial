# 第 1 章：BLE 简介与 NimBLE 初始化

## 学习目标

通过本章学习，你将：
- 理解 BLE 协议栈的分层架构（Controller + Host）
- 理解 GAP 和 GATT 的核心概念
- 了解 NimBLE 与 Bluedroid 的区别及选择依据
- 掌握在 ESP-IDF 中启用 NimBLE 的配置方法
- 成功运行第一个 NimBLE 初始化程序并读取设备地址

---

## 1. BLE 协议栈架构

BLE（Bluetooth Low Energy）协议栈分为两个主要层次，由 **HCI（Host Controller Interface）** 分隔：

### 1.1 Controller（控制器层）

Controller 运行在蓝牙射频硬件上，负责最底层的物理和链路层操作：

| 子层 | 职责 |
|------|------|
| **Physical Layer (PHY)** | 2.4GHz ISM 频段，GFSK 调制，40 个信道（3 个广播信道 + 37 个数据信道），1Mbps/2Mbps 速率 |
| **Link Layer (LL)** | 广播、扫描、连接建立与维护、跳频算法、数据包重传、加密 |

ESP32-S3 的蓝牙 Controller 由 `esp_nimble_hci_and_controller_init()` 初始化，运行在独立的硬件逻辑中。

### 1.2 Host（主机层）

Host 运行在应用处理器上，提供高层协议和抽象：

| 子层 | 职责 |
|------|------|
| **L2CAP** | 逻辑链路控制与适配协议：数据分片/重组、协议复用 |
| **ATT** | 属性协议：客户端-服务端的数据访问模型 |
| **SM** | 安全管理器：配对、绑定、加密密钥分发 |
| **GAP** | 通用访问配置文件：设备发现、连接管理、广播控制 |
| **GATT** | 通用属性配置文件：基于 ATT 的服务/特征值数据组织 |

### 1.3 HCI（主机控制器接口）

HCI 是 Host 和 Controller 之间的标准通信接口。在 ESP32-S3 上，HCI 传输通过共享内存实现（不经过物理 UART/SPI 总线），`esp_nimble_hci_and_controller_init()` 会自动配置此传输层。

```
┌─────────────────────────────────────┐
│           应用层 (Application)       │
├─────────────────────────────────────┤
│  GATT 服务 / 特征值                  │
├─────────────────────────────────────┤
│  GAP (通用访问配置文件)               │  Host 层
├─────────────────────────────────────┤
│  ATT (属性协议)    SM (安全管理器)   │
├─────────────────────────────────────┤
│  L2CAP (逻辑链路控制适配协议)         │
├─────────────────────────────────────┤
│          HCI (主机控制器接口)          │  ←── 分界线
├─────────────────────────────────────┤
│  Link Layer (链路层)                 │  Controller 层
├─────────────────────────────────────┤
│  Physical Layer (物理层)             │
└─────────────────────────────────────┘
```

---

## 2. GAP 和 GATT 概念

### 2.1 GAP（Generic Access Profile — 通用访问配置文件）

GAP 定义了 BLE 设备如何相互发现、连接和广播。它规定了四种设备角色：

| 角色 | 描述 | 典型设备 |
|------|------|----------|
| **Broadcaster** | 仅发送广播，不接受连接 | 信标（Beacon）、温度传感器标签 |
| **Observer** | 仅扫描广播，不发起连接 | 室内定位网关 |
| **Peripheral** | 广播并接受连接 | 传感器、手环、心率带 |
| **Central** | 扫描并发起连接 | 手机、平板、电脑 |

本章的 ESP32-S3 初始化为 Peripheral 角色，后续章节再启动广播。

### 2.2 GATT（Generic Attribute Profile — 通用属性配置文件）

GATT 定义了设备间数据交换的规范，基于 **客户端-服务端** 模型：

```
┌──────────────────────────────────────┐
│              GATT 服务端              │
│  ┌────────────────────────────────┐  │
│  │  服务 (Service)                 │  │
│  │  ├── 特征值1 (Characteristic)   │  │
│  │  │   ├── 属性: 值 (Value)       │  │
│  │  │   ├── 属性: 描述符 (Descriptor)│  │
│  │  ├── 特征值2                    │  │
│  │  │   └── ...                    │  │
│  │  └── ...                       │  │
│  └────────────────────────────────┘  │
└──────────────────────────────────────┘
         ▲ GATT 操作 (读/写/通知)
         │
┌────────┴─────────────────────────────┐
│           GATT 客户端                 │
│  (手机 APP / Central 设备)            │
└──────────────────────────────────────┘
```

核心概念：
- **服务（Service）**：一组相关功能的集合，由 16-bit 或 128-bit UUID 标识
- **特征值（Characteristic）**：服务中的数据单元，包含值属性和可选的描述符
- **描述符（Descriptor）**：描述特征值的元数据（如 CCCD 用于使能通知）
- **UUID**：唯一标识符，16-bit（SIG 标准）或 128-bit（自定义）

---

## 3. NimBLE vs Bluedroid 的选择

ESP-IDF 支持两种 BLE 协议栈：**Bluedroid** 和 **NimBLE**。

| 维度 | NimBLE | Bluedroid |
|------|--------|-----------|
| **来源** | Apache Mynewt OS | Android 蓝牙栈移植 |
| **代码体积** | ~70KB | ~500KB+ |
| **RAM 占用** | ~20KB | ~100KB+ |
| **API 风格** | 简单、过程式 C | 复杂、事件驱动 |
| **经典蓝牙** | 不支持 | 支持 (BR/EDR) |
| **BLE 5.0+ 特性** | 支持（扩展广播、2M PHY、Long Range） | 支持 |
| **文档丰富度** | 较少 | 较多 |
| **社区活跃度** | 活跃（Apache 顶级项目） | 活跃（Espressif 维护） |
| **适用场景** | 资源受限、仅需 BLE 的产品 | 需要双模蓝牙（经典+BLE） |

### 选择 NimBLE 的理由

1. **固件体积小**：对于只有 4MB Flash 的 ESP32-S3 模组，NimBLE 节省 ~400KB 空间
2. **内存效率高**：运行时仅占 ~20KB RAM（Bluedroid 需要 ~100KB+）
3. **启动更快**：协议栈初始化时间更短
4. **API 简洁**：学习曲线低，代码量少
5. **开源社区**：Apache 2.0 许可证，适合商业产品

### 选择 Bluedroid 的场景

- 需要经典蓝牙（A2DP、SPP、HFP 等）
- 依赖 Bluedroid 特定的 API 或生态
- 团队已有 Bluedroid 开发经验

---

## 4. ESP-IDF 中启用 NimBLE 的方法

### 4.1 项目配置（sdkconfig）

运行 `idf.py menuconfig` 进行图形化配置，或直接编辑 `sdkconfig`：

```
Component config → Bluetooth → Bluetooth host → NimBLE
```

关键路径：
```
1. Component config
   └── Bluetooth
       ├── [*] Bluetooth                          # 启用蓝牙
       └── Bluetooth host
           └── (X) NimBLE                         # 选择 NimBLE
```

### 4.2 sdkconfig.defaults 快捷配置

在项目根目录创建 `sdkconfig.defaults` 文件，声明式指定配置：

```
CONFIG_BT_ENABLED=y
CONFIG_BT_NIMBLE_ENABLED=y
CONFIG_BT_NIMBLE_MAX_CONNECTIONS=1
CONFIG_BT_NIMBLE_ROLE_PERIPHERAL=y
```

首次编译时，这些值会自动合并到 `sdkconfig` 中，无需每次都通过 menuconfig 手动配置。

### 4.3 CMake 构建声明

组件的 `main/CMakeLists.txt` 必须声明对 NimBLE 的依赖：

```cmake
idf_component_register(SRCS "main.c"
                       INCLUDE_DIRS "."
                       REQUIRES nimble)
```

---

## 5. sdkconfig 关键配置项说明

本章 `sdkconfig.defaults` 中各配置项的含义：

| 配置项 | 值 | 说明 |
|--------|-----|------|
| `CONFIG_BT_ENABLED` | `y` | 启用蓝牙子系统 |
| `CONFIG_BT_NIMBLE_ENABLED` | `y` | 使用 NimBLE Host（而非 Bluedroid） |
| `CONFIG_BT_NIMBLE_MAX_CONNECTIONS` | `1` | NimBLE 最大并发连接数（章节 1 不连接，设为最小值节省内存） |
| `CONFIG_BT_NIMBLE_ROLE_PERIPHERAL` | `y` | 启用 Peripheral 角色支持 |
| `CONFIG_BT_NIMBLE_EXT_ADV` | `n` | 禁用 BLE 5.0 扩展广播（减小体积） |
| `CONFIG_BT_NIMBLE_LOG_LEVEL` | `1` | NimBLE 日志级别：1=INFO |
| `CONFIG_BT_CTRL_MODE_EFF` | `1` | 蓝牙控制器效率模式 |
| `CONFIG_NVS_ENABLED` | `y` | 启用 NVS（存储 BLE 绑定数据） |
| `CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_160` | `y` | CPU 主频 160MHz |

---

## 6. 本章代码解析

### 6.1 整体流程

```
app_main()
  │
  ├─ [1] nvs_flash_init()
  │     初始化 NVS 分区（用于存储 BLE 绑定/配对信息）
  │
  ├─ [2] esp_nimble_hci_and_controller_init()
  │     初始化 ESP32 蓝牙射频硬件和 HCI 传输层
  │     此函数必须在 nimble_port_init() 之前调用
  │
  ├─ [3] nimble_port_init()
  │     初始化 NimBLE Host 协议栈内部数据结构：
  │     — mbuf 内存池（BLE 包缓冲区）
  │     — 事件队列
  │     — GAP 子系统
  │     — GATT 子系统
  │     — SM 安全管理器
  │
  ├─ [4] ble_hs_cfg.sync_cb = ble_on_sync
  │     注册 Host-Controller 同步完成回调
  │
  ├─ [5] nimble_port_freertos_init()
  │     将当前任务转为 NimBLE Host 任务
  │     进入事件循环，此函数不返回
  │
  └─→  [回调] ble_on_sync()
         ├─ ble_hs_id_copy_addr() — 读取 BLE 设备地址
         ├─ ble_svc_gap_device_name_set() — 设置设备名称
         ├─ 打印 NimBLE 版本号
         └─ 打印配置摘要
```

### 6.2 关键 API 详解

#### `nvs_flash_init()`

```c
int rc = nvs_flash_init();
if (rc == ESP_ERR_NVS_NO_FREE_PAGES ||
    rc == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    nvs_flash_erase();    // 擦除损坏的 NVS 分区
    nvs_flash_init();     // 重新初始化
}
```

NimBLE 使用 NVS 存储绑定密钥和设备地址等持久化信息。当 NVS 分区首次使用或文件系统版本不匹配时，需要擦除后重新初始化。

#### `esp_nimble_hci_and_controller_init()`

ESP-IDF 提供的集成初始化函数，内部完成：
1. 使能蓝牙基带/RF 硬件
2. 分配 HCI 命令/事件缓冲区
3. 配置 HCI 传输层（ESP32 使用 VHCI — 虚拟 HCI 接口，通过共享内存通信）

#### `nimble_port_init()`

初始化 NimBLE Host 的所有子系统。此函数必须在注册回调之后调用（或至少同步完成之前），但可在 `ble_hs_cfg` 配置之前调用——重点是回调在 `nimble_port_freertos_init()` 之前设置好即可。

#### `ble_hs_id_copy_addr()`

```c
int ble_hs_id_copy_addr(uint8_t addr_type, uint8_t *out_addr, int *out_found);
```

- `addr_type`：`BLE_ADDR_PUBLIC` (0) 或 `BLE_ADDR_RANDOM` (1)
- `out_addr`：输出缓冲区，至少 6 字节
- `out_found`：可选的输出参数，指示是否找到了地址

NimBLE 支持两种地址类型：
- **Public Address**：从 ESP32 efuse 读取的全球唯一 MAC 地址（IEEE 分配）
- **Random Static Address**：设备生成的随机地址（最高两 bit 为 11）

#### `ble_svc_gap_device_name_set()`

```c
int ble_svc_gap_device_name_set(const char *name);
```

将设备名称写入 GAP 服务的 Device Name 特征值。当 Central 设备进行扫描请求时，此名称会出现在扫描响应包中。

### 6.3 输出示例

编译烧录后，串口监视器应输出类似以下内容：

```
I (xxx) ble_intro: 正在初始化 NVS...
I (xxx) ble_intro: NVS 初始化完成
I (xxx) ble_intro: 正在初始化 ESP32 蓝牙控制器和 HCI...
I (xxx) ble_intro: 蓝牙控制器初始化完成
I (xxx) ble_intro: 正在初始化 NimBLE Host 协议栈...
I (xxx) ble_intro: NimBLE Host 协议栈初始化完成
I (xxx) ble_intro: 协议栈回调函数已注册
I (xxx) ble_intro: 正在启动 NimBLE Host 任务...
I (xxx) ble_intro: === NimBLE Host 与 Controller 同步完成 ===
I (xxx) ble_intro: BLE 设备地址 (Public): XX:XX:XX:XX:XX:XX
I (xxx) ble_intro:   地址类型: Public
I (xxx) ble_intro: 设备名称已设置: "ESP32-S3-NimBLE"
I (xxx) ble_intro: NimBLE Host 版本: 2.0.0
I (xxx) ble_intro: NimBLE 协议栈 API 版本: 210
I (xxx) ble_intro: NimBLE 配置摘要:
I (xxx) ble_intro:   - 最大连接数: 1
I (xxx) ble_intro:   - ATT 偏好 MTU: 256
I (xxx) ble_intro:   - L2CAP 最大信道数: 3
I (xxx) ble_intro: Host 同步状态: 已同步 (Synced)
I (xxx) ble_intro: === BLE 初始化全部完成，协议栈就绪 ===
```

---

## 7. 编译和烧录命令

```bash
# 进入本章项目目录
cd chapter01-ble-intro

# 设置目标芯片为 ESP32-S3
idf.py set-target esp32s3

# 编译项目
idf.py build

# 烧录到开发板并启动串口监视器
# 将 /dev/ttyUSB0 替换为实际串口设备
idf.py -p /dev/ttyUSB0 flash monitor

# 退出串口监视器：Ctrl + ]
```

### 常见问题排查

| 问题 | 原因 | 解决方案 |
|------|------|----------|
| `fatal error: nimble/nimble_port.h` | CMakeLists.txt 缺少 REQUIRES nimble | 在 main/CMakeLists.txt 中添加 `REQUIRES nimble` |
| `NVS partition not found` | 分区表不包含 NVS | 检查 partitions.csv 或 sdkconfig 中的分区配置 |
| `HCI init failed` | 蓝牙控制器初始化失败 | 检查 sdkconfig 中 CONFIG_BT_ENABLED 已设为 y |
| 无日志输出 | 串口监视器波特率不匹配 | ESP-IDF 默认波特率 115200 |

---

## 本章小结

本章完成了 NimBLE 协议栈的初始化验证——虽然程序还没有实现 BLE 通信功能，但它验证了开发环境配置正确、协议栈可以正常启动、设备地址可读。这是所有后续章节的基础。下一章将在此基础上实现 BLE 广播功能。
