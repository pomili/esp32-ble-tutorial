# 第三章：GATT 服务器（Peripheral 角色）

## 1. GATT 基础概念

### 1.1 什么是 GATT？

**GATT**（Generic Attribute Profile，通用属性协议）是 BLE 数据通信的核心协议。它定义了如何使用 **ATT**（Attribute Protocol，属性协议）来发现、读取和写入对端设备上的数据（称为"属性"）。

GATT 建立在 ATT 之上，规定了数据如何组织成 **Service（服务）**、**Characteristic（特征）**和 **Descriptor（描述符）**的层次结构。

### 1.2 GATT 角色

| 角色 | 英文 | 说明 |
|------|------|------|
| **GATT 服务器** | GATT Server | 存储属性数据并响应客户端的读写请求。通常是传感器、外设等。 |
| **GATT 客户端** | GATT Client | 发起读写请求，发现服务器上的服务/特征。通常是手机、主机等。 |

**重要区分**：GATT 服务器/客户端 与 GAP 的中心/外设是不同层面的概念：

- **GAP 中心/外设**：决定谁发起连接。外设广播，中心扫描并发起连接。
- **GATT 服务器/客户端**：决定谁持有数据。服务器持有属性表，客户端读写属性。

通常的组合：**外设（Peripheral）= GATT 服务器**，**中心（Central）= GATT 客户端**。但这不是绝对的。

### 1.3 GATT 层次结构

```
GATT Profile（协议栈）
  │
  ├── Service（服务）
  │     ├── Characteristic（特征）
  │     │     ├── Properties（属性：Read/Write/Notify/Indicate...）
  │     │     ├── Value（值：实际数据）
  │     │     └── Descriptor（描述符）
  │     │           ├── Characteristic User Description (0x2901)
  │     │           └── Client Characteristic Configuration (0x2902) ← CCCD
  │     └── Characteristic ...
  │
  └── Service ...
```

### 1.4 关键术语

| 术语 | 说明 |
|------|------|
| **Service（服务）** | 相关数据点的逻辑集合。例如电池服务包含电池电量特征。 |
| **Characteristic（特征）** | 单个数据点，包含值和属性。例如电池电量值。 |
| **UUID** | 唯一标识符。标准 UUID 为 16 位（Bluetooth SIG 分配），自定义 UUID 为 128 位。 |
| **Attribute Handle** | 属性句柄，16 位数字，服务器用于引用特定属性。 |
| **CCCD** | Client Characteristic Configuration Descriptor，用于启用/禁用 Notify 或 Indicate。 |

### 1.5 UUID 格式

NimBLE 中 UUID 有两种常用格式：

```c
// 16 位 UUID（Bluetooth SIG 标准分配）
BLE_UUID16_DECLARE(0x180A)   // Device Information Service
BLE_UUID16_DECLARE(0x2A19)   // Battery Level Characteristic

// 自定义 16 位 UUID（教程使用，实际产品应使用 128 位）
BLE_UUID16_DECLARE(0x2222)   // 自定义服务 UUID
BLE_UUID16_DECLARE(0x2223)   // 自定义特征 UUID
```

Bluetooth SIG 定义的标准化 UUID 请参考官网 [Assigned Numbers](https://www.bluetooth.com/specifications/assigned-numbers/)。

### 1.6 Characteristic Properties（特征属性）

每个特征可以设置以下属性（按位组合）：

| 宏定义 | 含义 | 说明 |
|--------|------|------|
| `BLE_GATT_CHR_F_READ` | 可读 | 客户端可读取该特征的值 |
| `BLE_GATT_CHR_F_WRITE` | 可写 | 客户端可写入该特征的值 |
| `BLE_GATT_CHR_F_WRITE_NO_RSP` | 无响应写 | 客户端写入后服务器不回复确认 |
| `BLE_GATT_CHR_F_NOTIFY` | 可通知 | 服务器主动推送数据给客户端（无需确认） |
| `BLE_GATT_CHR_F_INDICATE` | 可指示 | 服务器主动推送数据给客户端（需客户端确认） |
| `BLE_GATT_CHR_F_READ_ENC` | 加密读 | 需要配对加密后才能读取 |
| `BLE_GATT_CHR_F_WRITE_ENC` | 加密写 | 需要配对加密后才能写入 |

## 2. 本示例的 GATT 服务设计

本示例在服务器上注册了三个 GATT 服务：

### 2.1 设备信息服务 (Device Information Service, 0x180A)

| 特征 UUID | 特征 | 属性 | 说明 |
|-----------|------|------|------|
| 0x2A29 | Manufacturer Name String | Read | 返回厂商名称 "Espressif" |

### 2.2 电池服务 (Battery Service, 0x180F)

| 特征 UUID | 特征 | 属性 | 说明 |
|-----------|------|------|------|
| 0x2A19 | Battery Level | Read + Notify | 返回电池电量百分比（单个 uint8 值）|

### 2.3 自定义服务 (Custom Service, 0x2222)

| 特征 UUID | 特征 | 属性 | 说明 |
|-----------|------|------|------|
| 0x2223 | Read Characteristic | Read | 返回设备运行时间（秒） |
| 0x2224 | Write Characteristic | Write | 接收指令：1=开灯，0=关灯，其他=切换 |
| 0x2225 | Notify Characteristic | Read + Notify | 每 3 秒推送递增计数器值 |

## 3. NimBLE GATT Server 编程流程

### 3.1 总体步骤

```
1. 定义特征数组   →  ble_gatt_chr_def[]
2. 定义服务数组   →  ble_gatt_svc_def[]
3. 编写访问回调   →  ble_gatt_access_ctxt 处理
4. [sync 回调中] 计数并注册服务  →  ble_gatts_count_cfg() + ble_gatts_add_svcs()
5. [sync 回调中] 设置设备名称    →  ble_svc_gap_device_name_set()
6. [sync 回调中] 开始广播       →  ble_gap_adv_start()
```

### 3.2 特征定义（ble_gatt_chr_def 结构体）

```c
static const struct ble_gatt_chr_def bas_chars[] = {
    {
        .uuid        = BLE_UUID16_DECLARE(0x2A19),   // 特征 UUID
        .access_cb   = bas_battery_access_cb,         // 访问回调函数
        .flags       = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY,  // 属性组合
        .val_handle  = &bas_battery_handle,           // 接收分配的属性句柄
    },
    { 0 }  // 数组必须以全零终止
};
```

### 3.3 服务定义（ble_gatt_svc_def 结构体）

```c
static const struct ble_gatt_svc_def gatt_svcs[] = {
    {
        .type            = BLE_GATT_SVC_TYPE_PRIMARY,  // 主服务
        .uuid            = BLE_UUID16_DECLARE(0x180F),  // 服务 UUID
        .characteristics = bas_chars,                   // 指向特征数组
    },
    { 0 }  // 数组必须以全零终止
};
```

### 3.4 访问回调函数

访问回调是 GATT 服务器实现的核心。每当客户端尝试读取或写入特征值时，NimBLE 都会调用相应的回调函数。

**函数签名：**
```c
static int my_access_cb(uint16_t conn_handle,
                         uint16_t attr_handle,
                         struct ble_gatt_access_ctxt *ctxt,
                         void *arg);
```

**ctxt->op 区分操作类型：**
- `BLE_GATT_ACCESS_OP_READ_CHR`：读取特征值
- `BLE_GATT_ACCESS_OP_WRITE_CHR`：写入特征值

**读取操作 - 返回数据给客户端：**
```c
if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
    os_mbuf_append(ctxt->om, data_ptr, data_len);   // 将数据追加到响应 mbuf
    return 0;                                         // 0 = 成功
}
return BLE_ATT_ERR_UNLIKELY;                          // 非零 = 错误码
```

**写入操作 - 从客户端读取数据：**
```c
if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
    os_mbuf_copydata(ctxt->om, 0, len, buffer);       // 从请求 mbuf 复制数据
    // 处理接收到的数据...
    return 0;                                          // 0 = 成功
}
return BLE_ATT_ERR_UNLIKELY;
```

**常见错误码：**

| 错误码 | 含义 |
|--------|------|
| `0` | 操作成功 |
| `BLE_ATT_ERR_UNLIKELY` | 意外错误 |
| `BLE_ATT_ERR_INVALID_HANDLE` | 无效句柄 |
| `BLE_ATT_ERR_READ_NOT_PERMITTED` | 不允许读取 |
| `BLE_ATT_ERR_WRITE_NOT_PERMITTED` | 不允许写入 |
| `BLE_ATT_ERR_INSUFFICIENT_RES` | 资源不足 |

### 3.5 服务注册（在 on_sync 中执行）

```c
// 第一步：计数并分配属性句柄
ble_gatts_count_cfg(gatt_svcs);

// 第二步：将服务注册到 NimBLE 属性数据库
ble_gatts_add_svcs(gatt_svcs);
```

这两个调用必须在 NimBLE host 同步后才能执行（即在 `ble_hs_cfg.sync_cb` 回调中调用）。

### 3.6 发送通知（Notify）

GATT 服务器主动向客户端推送数据：

```c
// 构造包含数据的 mbuf
struct os_mbuf *om = ble_hs_mbuf_from_flat(data, len);

// 发送通知（不需要客户端确认）
ble_gattc_notify_custom(conn_handle, attr_handle, om);
```

客户端必须通过写入 CCCD 描述符来启用通知，服务器才能在 GAP 事件 `BLE_GAP_EVENT_SUBSCRIBE` 中知道通知是否被开启。

### 3.7 广播（Advertising）

注册服务后，外设需要广播以让中心设备发现：

```c
struct ble_gap_adv_params adv_params = {
    .conn_mode = BLE_GAP_CONN_MODE_UND,     // 无定向可连接
    .disc_mode = BLE_GAP_DISC_MODE_GEN,      // 通用可发现
};

ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC,      // 使用公共地址
                   NULL,                      // 不定向
                   BLE_HS_FOREVER,            // 持续广播
                   &adv_params,
                   ble_gap_event_cb,          // GAP 事件回调
                   NULL);
```

## 4. 代码文件结构

```
chapter03-gatt-server/
├── CMakeLists.txt           # 顶层项目文件
├── sdkconfig.defaults       # 默认配置（外设角色 + GATT 服务器）
├── main/
│   ├── CMakeLists.txt       # 组件构建文件（依赖 nimble）
│   └── main.c               # 完整 GATT 服务器实现
└── gatt_server.md           # 本文档
```

## 5. 编译和烧录

```bash
# 设置 ESP-IDF 环境
. $IDF_PATH/export.sh

# 进入项目目录
cd esp32-ble-tutorial/chapter03-gatt-server

# 设置目标芯片
idf.py set-target esp32s3

# 编译
idf.py build

# 烧录并监视
idf.py -p /dev/ttyUSB0 flash monitor
```

## 6. 验证测试

### 6.1 使用 nRF Connect（手机 App）

1. 打开 nRF Connect，扫描设备
2. 找到名为 "ESP32-BLE-Tutorial" 的设备
3. 连接后，应看到三个服务：
   - Device Information (0x180A)
   - Battery Service (0x180F)
   - Unknown Service (0x2222)
4. 读取各特征值
5. 开启 0x2225 特征的 Notify，观察每 3 秒收到的计数器推送
6. 向 0x2224 特征写入 0x01/0x00，观察串口日志

### 6.2 使用 BLE 调试工具（桌面端）

也可以使用 Python 的 `bleak` 库或 `bluetoothctl`（Linux）进行测试。

## 7. 注意事项

1. **数组终止符**：`ble_gatt_chr_def[]` 和 `ble_gatt_svc_def[]` 数组必须以全零元素 `{ 0 }` 结尾，否则 NimBLE 会越界访问导致崩溃。

2. **句柄获取**：`val_handle` 字段传入一个 `uint16_t*` 指针，NimBLE 在 `ble_gatts_count_cfg()` 中为其分配具体的属性句柄值。

3. **MBUF 管理**：读取响应通过 `os_mbuf_append()` 直接写入 `ctxt->om`；发送通知时 `ble_hs_mbuf_from_flat()` 创建的 mbuf 由 NimBLE 栈自动释放。

4. **回调中的阻塞**：访问回调在 NimBLE 的 BLE 线程上下文中执行，不应进行长时间阻塞操作。

5. **重连处理**：断开连接后（`BLE_GAP_EVENT_DISCONNECT`），本示例自动重新开始广播以接受新连接。

6. **CCCD 绑定**：本示例未实现绑定，重新连接时需要客户端重新开启通知/指示。

## 8. 下一步

下一章将实现 GATT **客户端**（Central 角色），对应关系为：
- 第三章（本章）：GATT 服务器（外设）
- 第四章：GATT 客户端（中心）

客户端将扫描并连接到本章的服务器，执行服务发现、特征发现、读取、写入和订阅通知操作。
