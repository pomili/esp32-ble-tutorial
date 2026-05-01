# 第7章：BLE 安全机制

## 概述

BLE（蓝牙低功耗）的安全性通过 **Security Manager（安全管理器，SM）** 协议实现。SM 负责设备之间的配对、认证和密钥分发。本章详细介绍 BLE 安全机制的各个层面，以及如何在 ESP32-S3 + NimBLE 栈上实现安全连接。

---

## 1. BLE 安全模式与级别

BLE 规范定义了两种**安全模式**（Security Mode），每种模式包含多个**安全级别**（Security Level）：

### 安全模式 1（Security Mode 1）— 加密通信

| 级别 | 名称 | 描述 |
|------|------|------|
| Level 1 | No Security | 无安全性，不对通信加密（仅 Just Works 无 MITM 保护时）|
| Level 2 | Unauthenticated pairing with encryption | 带加密但无认证的配对（使用 Just Works）|
| Level 3 | Authenticated pairing with encryption | 带认证的配对和加密（MITM 保护）|
| Level 4 | Authenticated LE Secure Connections pairing with encryption | 带认证的 LE Secure Connections 配对和加密（使用 ECDH，最高安全级别）|

### 安全模式 2（Security Mode 2）— 签名数据

用于无需加密连接的数据签名，主要用于广播数据保护。

| 级别 | 描述 |
|------|------|
| Level 1 | 无签名的数据 |
| Level 2 | 使用 CSRK（Connection Signature Resolving Key）认证的签名数据 |

---

## 2. 配对方法

BLE 定义了四种主要的配对方法：

### 2.1 Just Works（直接配对）

- **原理**: 双方自动协商，无需用户交互。
- **IO 能力组合**: 至少一方为 No Input No Output 或双方均为 Display Only。
- **安全性**: 不提供 MITM 保护，但如果是 **LE Secure Connections** 方式，可以防御被动窃听。
- **适用场景**: 无显示屏幕/键盘的外设（传感器、信标等）。

### 2.2 Passkey Display（密码显示）

- **原理**: 一方显示 6 位随机数字（Passkey），另一方用户输入此数字。
- **IO 能力组合**: 一端为 Display Only 或 Display Yes/No，另一端为 Keyboard Only 或 Keyboard Display。
- **安全性**: 提供 MITM 保护（攻击者不知道显示的密码）。
- **示例**: ESP32-S3 通过串口显示 Passkey，手机端弹出输入框。

```
ESP32-S3 (Display Only)          Smartphone (Keyboard Display)
      |----- 显示 123456 ------->      用户输入 123456
      |<---------- 确认 ----------|
```

### 2.3 Numeric Comparison（数字比较）

- **原理**: 双方显示相同的 6 位数字，用户确认是否一致。
- **IO 能力组合**: 双方均为 Display Yes/No 或 Keyboard Display。
- **安全性**: 提供 MITM 保护（用户验证数字匹配）。
- **要求**: **LE Secure Connections**（不支持 Legacy Pairing）。
- **示例**: 手机和电脑同时显示 "384721"，用户在两台设备上点击"匹配"。

### 2.4 Out-of-Band (OOB，带外配对)

- **原理**: 配对信息通过非 BLE 信道传输（如 NFC、二维码）。
- **安全性**: 提供 MITM 保护，安全性取决于 OOB 信道的安全性。
- **适用场景**: 工业设备、需要极高安全性的场景。

---

## 3. LE Legacy Pairing vs LE Secure Connections

### 3.1 LE Legacy Pairing（传统配对，BLE 4.0/4.1）

- **密钥交换**: 使用 **AES-CMAC** 和临时密钥（TK）。
- **TK 来源**: Just Works 时 TK=0，Passkey 时 TK 由 6 位密码派生。
- **弱点**: Just Works 的 TK=0 导致被动窃听方也可解密通信。
- **加密强度**: 取决于 TK 的熵。Passkey 的 6 位数字仅提供约 20 位熵。

### 3.2 LE Secure Connections（安全连接，BLE 4.2+）

- **密钥交换**: 使用 **ECDH（Elliptic Curve Diffie-Hellman）** 在 P-256 椭圆曲线上。
- **TK 来源**: 同样由 IO 能力决定。
- **优势**:
  - Just Works 即使 TK 泄漏，因 ECDH 提供前向安全性，攻击者无法解密。
  - Numeric Comparison 提供强大的 MITM 保护。
  - 密钥强度为 128 位对抗暴力破解（而非 Legacy 的约 20 位）。
- **要求**: 双方均支持 BLE 4.2+。

| 对比项 | Legacy Pairing | Secure Connections |
|--------|---------------|-------------------|
| 密钥交换算法 | AES-CMAC | ECDH P-256 |
| 前向安全性 | 无 | 有 |
| Just Works 防窃听 | 否 | 是 |
| Numeric Comparison | 不支持 | 支持 |
| 最低版本要求 | BLE 4.0 | BLE 4.2 |

---

## 4. IO Capabilities（IO 能力）

设备的 IO 能力决定了可以使用的配对方法。组合规则如下：

| 角色 | 能力 | 显示 | 输入 |
|------|------|------|------|
| **Display Only** | 仅显示 | 是 | 否 |
| **Display Yes/No** | 显示 + 确认按钮 | 是 | 是（仅确认）|
| **Keyboard Only** | 仅键盘 | 否 | 是 |
| **Keyboard Display** | 显示 + 键盘 | 是 | 是 |
| **No Input No Output** | 无 IO | 否 | 否 |

### IO Capability 配对方法矩阵

| 发起方 \ 响应方 | Display Only | Display Yes/No | Keyboard Only | No Input No Output |
|-----------------|-------------|----------------|---------------|-------------------|
| **Display Only** | Just Works | Just Works | Passkey Entry | Just Works |
| **Display Yes/No** | Just Works | Just Works(4.0)/NumCmp(4.2+) | Passkey Entry | Just Works |
| **Keyboard Only** | Passkey Entry | Passkey Entry | Passkey Entry | Just Works |
| **No Input No Output** | Just Works | Just Works | Just Works | Just Works |

---

## 5. 加密过程（密钥分发）

配对完成后，双方通过 **3 种密钥分发类型** 建立安全关联：

### 5.1 LTK（Long Term Key，长期密钥）

- **用途**: 用于链路层的 AES-CCM 加密，保护数据内容。
- **生成**: 由 STK（短期密钥）派生（Legacy）或 ECDH 派生（SC）。
- **分发**: EDIV（加密分集值）和 Rand（随机数）伴随 LTK 分发。
  - 传统方式：分发 LTK + EDIV + Rand。
  - SC 方式：分发 LTK（直接加密，不需 EDIV/Rand）。

### 5.2 IRK（Identity Resolving Key，身份解析密钥）

- **用途**: 用于解析私有可解析地址（Private Resolvable Address）。
- **原理**: 
  - 设备使用 IRK 和随机数生成随机地址（peer IRK 可解析此地址）。
  - 只有拥有对方 IRK 的设备才能识别该随机地址属于哪个设备。
- **应用**: 隐私保护 — 设备定期更换广播地址，仅绑定的对端可以识别。

### 5.3 CSRK（Connection Signature Resolving Key，签名解析密钥）

- **用途**: 用于数据签名（Security Mode 2），无需加密连接。
- **应用**: 对 GATT 特性的写入进行签名认证（ATT 签名）。

---

## 6. Bonding（绑定）

**绑定（Bonding）** 是将配对后协商的密钥**持久化存储**，以便未来连接时快速恢复加密，无需重新配对。

### 绑定流程：

```
首次连接 → 配对 → 密钥交换 → Bonding（存储密钥）→ 断开
                                                      ↓
再次连接 ← 使用存储的 LTK 加密（无需配对）← 从存储加载密钥
```

### 绑定的好处：

1. **用户体验**: 用户只需配对一次，后续自动加密。
2. **安全性**: 使用强 LTK 而非每次依赖 STK/TK。
3. **隐私**: IRK 私有地址解析仅对绑定设备有效。

### NVS 中的绑定存储

在 NimBLE 中，绑定信息通过 NVS（Non-Volatile Storage）持久化：

```
CONFIG_BT_NIMBLE_PERSIST=y  ← 启用绑定持久化
```

绑定的密钥存储于 `ble_store` 分区（NVS 子分区）。清除 NVS 即清除所有绑定信息。

---

## 7. MITM 保护详解

**MITM（Man-In-The-Middle，中间人攻击）** 保护确保通信双方直接配对，而非通过恶意中间代理。

### MITM 保护的实现方式：

| 配对方法 | MITM 保护 | 原理 |
|---------|----------|------|
| Just Works | **无** | TK=0，攻击者可透明截获 |
| Passkey Entry | **有** | 攻击者只能猜测 6 位密码（百万分之一成功率）|
| Numeric Comparison | **有** | 用户视觉验证 6 位数字匹配 |
| OOB | **有** | 取决于 OOB 信道安全 |

### 启用 MITM 保护的影响：

- 使用 `Just Works` 时，设置 `sm_mitm=1` 会导致配对**失败**（Just Works 不带 MITM）。
- 需要升级到支持 MITM 的配对方法（Passkey 或 NumCmp），这由 **IO Capability 组合** 自动决定。
- 本示例使用 `Display Only`，必须搭配 `Keyboard Only` 或 `Keyboard Display` 的对端才能实现 MITM。

---

## 8. NimBLE SM 配置选项

### 基本配置（ble_hs_cfg）

```c
// IO 能力: 决定配对方法
ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_DISP_ONLY;    // Display Only
// BLE_SM_IO_CAP_NO_IO              — 无 IO
// BLE_SM_IO_CAP_DISP_ONLY          — 仅显示
// BLE_SM_IO_CAP_DISP_YES_NO        — 显示+确认
// BLE_SM_IO_CAP_KEYBOARD_ONLY      — 仅键盘
// BLE_SM_IO_CAP_KEYBOARD_DISP      — 键盘+显示

// OOB 数据
ble_hs_cfg.sm_oob_data_flag = 0;                    // 0=不使用 OOB

// Bonding
ble_hs_cfg.sm_bonding = 1;                          // 1=启用绑定

// MITM 保护
ble_hs_cfg.sm_mitm = 1;                             // 1=需要 MITM

// LE Secure Connections
ble_hs_cfg.sm_sc = 1;                               // 1=启用 SC

// 密钥分发
ble_hs_cfg.sm_our_key_dist =
    BLE_SM_PAIR_KEY_DIST_ENC |    // LTK (加密密钥)
    BLE_SM_PAIR_KEY_DIST_ID;      // IRK (身份密钥)
//  BLE_SM_PAIR_KEY_DIST_SIGN;    // CSRK (签名密钥)

// 密钥大小
ble_hs_cfg.sm_min_key_sz = 7;    // 最小 56 bits
ble_hs_cfg.sm_max_key_sz = 16;   // 最大 128 bits

// Passkey 回调
ble_hs_cfg.sm_passkey_cb = my_passkey_callback;
```

### 配对事件处理

```c
case BLE_GAP_EVENT_PASSKEY_ACTION:
    if (event->passkey.params.action == BLE_SM_IOACT_DISP) {
        // 显示 Passkey: event->passkey.params.passkey
        struct ble_sm_io smi = {
            .action  = BLE_SM_IOACT_DISP,
            .passkey = event->passkey.params.passkey,
        };
        ble_sm_inject_io(conn_handle, &smi);
    }
    break;

case BLE_GAP_EVENT_ENC_CHANGE:
    if (event->enc_change.status == 0) {
        // 链路已加密
        // event->enc_change.authenticated  — MITM 保护
        // event->enc_change.bonded         — 已绑定
    }
    break;
```

---

## 9. 安全实践与建议

### 9.1 选择合适的配对方法

| 产品类型 | 推荐 IO Capability | 配对方法 | 原因 |
|---------|-------------------|---------|------|
| 传感器（无显示） | No Input No Output | Just Works (SC) | 无用户交互，SC 提供被动窃听保护 |
| 智能手表 | Display Yes/No | Numeric Comparison | 屏幕确认 |
| 门锁/安防设备 | Keyboard Only | Passkey Entry | 键盘输入密码 |
| 医疗设备 | Display Only | Passkey Entry | 显示密码，手机输入 |
| 支付设备 | 任意 + OOB | OOB | 最高安全 |

### 9.2 绑定管理

- **限制绑定数量**: 通过 `CONFIG_BT_NIMBLE_MAX_BONDS` 限制。旧设备超出限制后移除。
- **提供解除绑定**: 通过按钮或串口命令清除 NVS 中所有绑定信息。
- **重复配对处理**: 当已绑定设备重新连接时，自动恢复加密（无需重新配对）。

### 9.3 生产环境注意事项

1. **固定 Passkey vs 随机 Passkey**: 产品应使用随机生成的 Passkey（而非固定值），增加安全性。
2. **NVS 加密**: 本地存储的 LTK/IRK 等密钥应使用 ESP32 的 Flash 加密保护。
3. **配对流控**: 避免同时发起多个配对，NimBLE 仅支持串行配对。
4. **超时处理**: 配对超时默认为 30 秒，缩短或加长取决于用户体验需求。
5. **安全审计**: 定期检查 GATT 特性的访问权限是否合理。

---

## 10. 本章代码说明

本章示例代码实现了以下功能：

1. **SM 配置**: Display Only + MITM + SC + Bonding
2. **三级 GATT 安全性**:
   - 0x4441 公开特性：无需加密
   - 0x4442 保护特性：需要链路加密
   - 0x4443 绑定特性：仅绑定设备可读
3. **自动配对**: 连接后 3 秒发起 `ble_gap_security_initiate()`
4. **Passkey 显示**: 固定 Passkey 666666，生产环境应随机化
5. **绑定持久化**: NVS 存储键，重连自动恢复加密
6. **IO 事件处理**: DISP、INPUT、NUMCMP 处理

### 测试方法

1. 编译烧录此示例到 ESP32-S3
2. 使用手机 BLE 扫描工具（如 nRF Connect）扫描 "ESP32-S3-Secure"
3. 连接设备，约 3 秒后将触发配对（手机弹出配对框）
4. 尝试读取 0x4442 和 0x4443 特性（配对前后对比）
5. 断开重连，观察是否自动加密（无需重新配对）

---

## 参考资料

- [Bluetooth Core Specification v5.4, Vol 3, Part H — Security Manager](https://www.bluetooth.com/specifications/specs/)
- [ESP-IDF NimBLE Security Example](https://github.com/espressif/esp-idf/tree/master/examples/bluetooth/nimble/bleprph_secure)
- [NimBLE Security Manager Documentation](https://mynewt.apache.org/latest/network/ble/ble_sec.html)
