# AVRCP 控制与绝对音量失效 — 根因审阅与修复决策

日期：2026-12-21
基线：**0.1.0.43 工作区（未提交）**。最后一次提交 `65b3fdd` = 0.1.0.42，不含任何
AVRCP 代码；整套 AVRCP（`driver/AvrcpSession.{h,cpp}`、`src/avrcp.c`、
`include/avrcp.h`、`driver/EadA2dp.inf` 的 110e/110c stub 段、
`include/ead_ioctl.h` 的 `IOCTL_EAD_SET_AVRCP_VOLUME`）只存在于工作区。
审阅范围另含 `app/EadConfig/EadNative.cs`、`test/avrcp_test.c`。

现象（真机，OPPO Enco Free 4 / EDIFIER W820NB，Windows 11 26100）：

- 耳机上的播放/暂停/上下曲按键对 Windows 播放**没有任何控制作用**；
- Windows 音量条与耳机音量**互不联动**（绝对音量两个方向均不生效）。

> **后续实施结果（2026-12-22，0.1.0.68）**：最终没有采用路线 A（in-box 共存真机
> 验证失败），而是采用 **方案 B1 的简化实现**并已在 W820NB 上完成全部三项真机验证：
> Windows 音量条→耳机、耳机媒体键→Windows、耳机音量键→Windows 音量条；停止播放后
> 按键仍可用。下文 §1–§7 保留为历史审阅记录（其中“1.4+ 耳机统一使用 4 字节 AVCTP
> 头”的假设已被真机帧追踪修正），最终架构、根因与验证结果见文末 **§8**。

---

## 1. 结论摘要

三个互相独立的断点叠加，**单独修任何一处都不能恢复功能**：

| # | 层 | 根因 | 影响 |
|---|---|---|---|
| 1 | wire | AVCTP 帧头按 **3 字节**（AVRCP 1.3 时代布局）构建/解析，而支持绝对音量的 1.4+ 耳机使用 **4 字节**头 | 双向帧互相丢弃：耳机命令进不了处理逻辑，EAD 命令耳机不认 |
| 2 | 系统 | INF 用 stub 抢占 `BTHENUM\{110e}/{110c}` 挤走 in-box AvrcpTransport，EAD 收到 PASSTHROUGH 只回 ACCEPTED、不做任何转发 | 媒体键被"礼貌地吞掉" |
| 3 | 端点 | 拓扑无音量节点（`QueryHardwareSupport=0`）；`IOCTL_EAD_SET_AVRCP_VOLUME` 无调用方；`VOLUME_CHANGED` 无回写 | Windows 滑条不驱动耳机音量；耳机拧音量不动 Windows |

**修复决策（2026-12-21）：媒体键走路线 A**——放弃 110e/110c 抢占，让 in-box
AvrcpTransport 回来做媒体键→SMTC 与元数据推送；EAD 保留自己的 AVCTP 客户端，
只负责 Windows→耳机的 `SET_ABSOLUTE_VOLUME`（经新的音量节点接通）。理由与
备选路线见 §6；实施顺序与真机验证判据见 §7。

---

## 2. 根因 1：AVCTP 帧头版本错位（wire 层）

`include/avrcp.h:21-26` 与 `src/avrcp.c:9-39` 实现的 AVCTP 头：

```
octet 0   Transaction Label (7-4) | Packet Type (3-2) | C/R (1) | IPID (0)
octets 1-2   Profile Identifier (0x110E)          ← 3 字节头，PID 在 1-2
```

这是 **AVCTP 1.2 / AVRCP 1.3** 的旧布局。AVRCP 1.4+（绝对音量正是 1.4 引入；
两副耳机均通告 1.6）使用 **AVCTP 1.3+ 的 4 字节头**：

```
octet 0   同上
octet 1   保留（0x00）
octets 2-3    Profile Identifier (0x110E)          ← PID 在 2-3
```

两个方向的后果：

- **耳机 → EAD**：耳机发来的 4 字节头帧被 `avctp_parse_header` 按 3 字节解析，
  PID 读成 `0x0011 ≠ 0x110E`，在 `driver/AvrcpSession.cpp:647-650` 的第一道
  PID 校验即被静默 `return`——PASSTHROUGH、VOLUME_CHANGED、一切 TG 命令都进
  不了处理逻辑，连 ACCEPTED 都不会回。
- **EAD → 耳机**：3 字节头命令被 1.4+ 固件按 4 字节解析，PID 对不上，
  `GET_CAPABILITIES` / `REGISTER_NOTIFICATION` / `SET_ABSOLUTE_VOLUME`
  大概率被直接丢弃。

**测试盲区**：`test/avrcp_test.c` 的 mock 帧与驱动共用同一套 build/parse
（帧首即 `10 11 0E …`），自洽测试永远通过，无法暴露与真机的头版本错位——
这是用户态测试全绿而真机不生效的直接原因。

---

## 3. 根因 2：媒体键没有系统出口（系统层）

- `driver/EadA2dp.inf:85-118` 用 stub 安装故意抢占
  `BTHENUM\{0000110e-…}`（AVRCP）与 `{0000110c-…}`（AVRCP Controller）两个
  服务节点，注释自证意图："*keep Microsoft's AvrcpTransport away from the
  headset's AVCTP channel*"；`driver/Adapter.cpp:422-424` 让这些节点挂上
  **只转发 IRP 的空 FDO**（`EadCreateStubDevice`，`Adapter.cpp:378-458`）。
- 被挤走的 in-box `Microsoft_Bluetooth_AvrcpTransport` + `BthAvctpSvc` 正是把
  耳机 PASSTHROUGH 翻译成 SMTC / HID 消费控制媒体键的组件；抢占部署后这条
  翻译链不存在了。
- EAD 自己收到 PASSTHROUGH（`driver/AvrcpSession.cpp:665-680`）后**只做两件事**：
  存进诊断变量 `m_LastKey` + 回 ACCEPTED。没有任何向系统的转发（无 SMTC、
  无 HID 注入、无 IOCTL 通知 app），且 `m_LastKey` 未暴露进 `EAD_STATUS`。

结果：耳机按键 → EAD 确认"已收到" → Windows 上什么都没发生。

---

## 4. 根因 3：绝对音量的桥两端缺失（端点层）

**Windows → 耳机**（拖 Windows 音量条改变耳机音量）：

- 拓扑 filter **没有任何节点**：`driver/Tables.h:183-238` 中 wave/topo 描述符
  节点数为 0、`PCFILTER_NODE` 直连、无 `KSNODETYPE_VOLUME`、无 automation table，
  `driver/MiniportWaveRT.cpp` 无 `KSPROPERTY_AUDIOVOLUMELEVEL` 处理。音频引擎
  据此判定端点无硬件音量 → `IAudioEndpointVolume::QueryHardwareSupport()==0`
  （0.1.0.42 实测）→ **Windows 音量条是纯软件衰减，从不通知驱动**。
- 驱动里唯一的写路径 `IOCTL_EAD_SET_AVRCP_VOLUME`
  （`driver/Adapter.cpp:871-898` → `CAvrcpSession::SetVolume`）**没有任何调用方**：
  `app/EadConfig/EadNative.cs` 只封装了 GET_STATUS / GET_INFO / GET_CONFIG /
  SET_CONFIG 四个 IOCTL，系统侧更无人发送。

**耳机 → Windows**（拧耳机音量改变 Windows 音量条）：

- 即使帧格式修好，`VOLUME_CHANGED` 处理（`driver/AvrcpSession.cpp:909-923`）
  也只是更新驱动内部 `m_Volume`，之后仅经 `EAD_STATUS.AscrpVolume` 暴露给
  app 显示；**没有任何组件把它写回 Windows 端点音量**。
- 0.1.0.42 时代 OPPO volwatch 观察到端点 scalar 0.77→0.09，是 in-box 栈
  **尚在处理 AVRCP** 的结果（当时无抢占）；0.1.0.43 部署抢占后这条路径
  一并消失——"以前耳机调音量 Windows 有反应，现在没了"由此而来。
- 附带细节：音量事件注册依赖 `GET_CAPABILITIES` 应答列出
  `EVENT_VOLUME_CHANGED`（`AvrcpSession.cpp:885-905` 置位
  `m_NeedVolRegister`）；解析失败则永不注册。可考虑连接后无条件注册
  （更稳）。

---

## 5. 修复路线对比

| 维度 | A：放回 in-box（删抢占） | B：保留抢占 + 自建桥 |
|---|---|---|
| AVCTP 通道 | 两条并存（in-box 一条 + EAD 一条） | EAD 独占一条 |
| 媒体键翻译 | 微软原生：BthAvctpSvc → SMTC/HID | EAD 自建：虚拟 HID 消费设备（B1）或 IOCTL→app→SendInput（B2） |
| 歌曲元数据/播放状态 | in-box 白送（SMTC → 耳机显示/播报） | 无：`GET_ELEMENT_ATTRIBUTES` 回"无属性"，补齐需监听 SMTC + 整套 metadata 应答 |
| 耳机→Windows 音量回写 | in-box 大概率继续代理（0.1.0.42 实测） | EAD 自己做（音量节点 GET 返回 `m_Volume`） |
| 工作量 | 改 INF + 重装节点（半天级） | B1 新增虚拟 HID 组件 + INF 安装节；B2 一两天但锁屏失效、依赖 app 常驻 |
| 主要风险 | **双 AVCTP 通道共存未验证**：耳机固件对两条连接行为不一，按键可能落到 EAD 这条（EAD 只回 ACCEPTED）→ 按键仍死 | 自研链路全部维护成本；元数据缺口永久存在 |
| 回环问题 | in-box 回写与 EAD 音量节点同时作用于同一端点 scalar，可能形成回环，需真机观察并去重 | 闭环在驱动内，回环可控 |

厂商佐证：商业版 Alternative A2DP Driver 保留了 `AvctpConnectionCheck`、
`DisableAbsoluteVolume` 选项名，说明它也在处理与系统 AVRCP 栈的共存冲突——
共存是实际可做、但需要真机调的。

**决策：路线 A。** 理由：媒体键与元数据直接复用微软维护的 SMTC 集成，
工作量与长期维护成本最小；EAD 的 AVRCP 范围收缩为只剩"Windows→耳机
绝对音量"一件事，与音量节点方案（无论 A/B 都要做）正好拼成完整功能面。
若真机验证共存失败（判据见 §7 第 3 步），按 §7 第 6 步转 B1 兜底。

---

## 6. 修复计划（按依赖顺序，含验证判据）

1. **修 AVCTP 头（前提，最小工作量）**
   - 发送统一 4 字节头：`octet1 = 0x00`，PID 移到 octets 2-3
     （`src/avrcp.c` 的 build/parse 与 `include/avrcp.h` 的 `AVCTP_HEADER_LEN`）。
   - 解析兼容两种布局：`buf[1]==0x00 && buf[2]==0x11 && buf[3]==0x0E`
     判为 4 字节头，否则按 3 字节兜底（老式 AVRCP 1.3-only 耳机仍可用）。
   - `test/avrcp_test.c` 更新既有向量为 4 字节，并新增 4 字节头用例：
     耳机→CT 的 PASSTHROUGH 帧、`VOLUME_CHANGED` 的 INTERIM/CHANGED 响应。
   - 真机验证：重连后读 `EAD_STATUS`，`AscrpRxCount/AscrpLastTx/AscrpLastRx`
     开始活动、耳机端音量档位对 `IOCTL_EAD_SET_AVRCP_VOLUME`（可用
     `ioctl_contract_test` 扩展）有响应。

2. **INF 放回 in-box（路线 A 的本体）**
   - 删除 `EadA2dp.inf` 中 110e/110c 两行模型与 `EadA2dpAvrcp` /
     `EadA2dpIdle` 安装段；`AvrcpSession` 跑在 0000110b FDO 内，不受影响。
   - 重装后确认 in-box 回绑：110e/110c 节点 Service 不再是 `EadA2dp`、
     `BthAvctpSvc` 运行中。

3. **双通道共存验证（A 的命门，判据明确）**
   - 按耳机媒体键：观察 in-box 侧（ETW `Microsoft-Windows-BTH-AudioClassDriver`
     + `build/smtc_watch.ps1` 的 SMTC 状态）是否动作；同时读
     `EAD_STATUS.AscrpLastRx` 看按键是否落在 EAD 通道（`0x7Cxx`）。
   - **判据**：按键进 in-box 且 SMTC 变化 → A 成立；按键持续落在 EAD 通道
     或 in-box 起不来 → A 失败，转第 6 步。
   - 耳机拧音量：观察 Windows scalar 是否跟随（in-box 回写是否仍对 EAD
     端点生效），记录 `m_Volume` 是否同步。

4. **音量节点（接通 Windows→耳机）**
   - topo filter 增加 `KSNODETYPE_VOLUME` 节点 + automation table 处理
     `KSPROPERTY_AUDIOVOLUMELEVEL`（GET/SET/BASIC_SUPPORT，范围 0..127）：
     SET → `CAvrcpSession::SetVolume()`；GET → 返回最新 `m_Volume`。
   - 效果：`QueryHardwareSupport` 恢复非 0，Windows 音量条直接驱动
     `SET_ABSOLUTE_VOLUME`；设置页的"绝对音量"语义自然恢复。
   - `avrcp_test.c` 已修好头格式的前提下，此步才在真机有意义。

5. **回环观察（音量节点落地后）**
   - in-box 回写与 EAD 音量节点将同时作用于同一端点 scalar，可能形成
     "耳机拧音量 → in-box 改 scalar → EAD SET → 再发耳机"的回环。
   - 如出现：EAD 侧记录最近一次 SET 的值/时间戳，对短窗口内等值的
     `VOLUME_CHANGED` 不再回发；或让音量节点 GET 直接取耳机当前值。

6. **兜底（仅在 A 共存失败时）**
   - 转 B1：驱动创建**虚拟 HID 消费控制设备**（vhidmini 样例模式，
     report descriptor 声明 Play/Pause、Next/Prev、Volume 等 usage），
     收到 PASSTHROUGH 后提交对应 input report，Windows 原生路由给 SMTC。
     不采用 B2（app `SendInput`）作为终态：锁屏/登出失效、依赖 app 常驻。

---

## 7. 备注

- 本文为审阅与决策记录，**未改动任何代码**；0.1.0.43 工作区的 AVRCP 代码
  保持原样待修。
- 顺带建议：把 `m_LastKey` 暴露进 `EAD_STATUS`（诊断字段），真机验证
  第 3 步时能直接看到按键是否落到 EAD 通道。
- 历史背景：0.1.0.42 及之前 media keys / 耳机→Windows 音量方向由 in-box
  AvrcpTransport 处理（OPPO volwatch 0.77→0.09 即其回写行为）；0.1.0.43
  工作区加入抢占 + 自研 AVCTP 后两个功能一起失效，时间线与本审阅的
  三层根因完全吻合。

---

## 8. 最终落地（2026-12-22，0.1.0.68，方案 B1 简化版）

### 8.1 最终架构

- `110e`/`110c` 继续由 EAD 的常驻 stub FDO 占用，阻止 in-box
  `Microsoft_Bluetooth_AvrcpTransport` 抢走耳机的 AVCTP 通道（路线 A 真机验证时
  in-box 节点 Problem 10 且媒体键/音量全部失效）。
- A2DP FDO 内的 `AvrcpSession` 维护**单条** AVCTP 通道（PSM 0x17）：优先接受耳机
  主动发起的连接（等待 60×20 ms），否则主动 `OpenChannel` 兜底；同一通道同时承担
  CT（Windows→耳机 `GetCapabilities` / `RegisterNotification(VOLUME_CHANGED)` /
  `SetAbsoluteVolume`）和 TG（耳机媒体键 PASSTHROUGH、`RegisterNotification` /
  `GetPlayStatus` / `GetElementAttributes`、耳机 `SetAbsoluteVolume` 与
  `VOLUME_CHANGED` 上报）。
- 媒体键：PASSTHROUGH → VHF 16-bit consumer usage HID（Play/Pause、Next/Prev、
  Stop、FF/Rewind，INF `LowerFilters=vhf`）；音量键 0x41/0x42/0x43 由驱动内
  `OnAvrcpVolumeButton` 按 2% taper 步进端点音量，不经过 VHF 的全局音量键。
- 绝对音量：拓扑 filter 增加 `KSNODETYPE_VOLUME` + `KSNODETYPE_MUTE` 节点
  （-96..0 dB，0.5 dB 步进），经 `include/volume_taper.h` 的 Windows 测量曲线把
  滑条% ↔ dB ↔ AVRCP 0..127 双向映射；端点音量变化经 `IPortEvents` 的
  `KSEVENT_CONTROL_CHANGE` 通知 Windows。短回声窗（1 s / ±4 级）吸收耳机对
  主机 SET 的量化回显，同时不滞留后续真实按键事件。
- 诊断：`EAD_STATUS`（196 B）含 `AvrcpNotifyCount` / `TopoPortEvents` /
  `VhfSubmits` / `VhfDrops` 等；`-diag` 构建的 `BthDiag` 新增
  `EadDiagAvrcpTrace`，把最近 24 帧 TX/RX 原始字节写入服务注册表
  `M2AvrcpTrace`（生产构建编译为空操作）。

### 8.2 三个真机根因与修复

1. **AVCTP 头版本假设错误（0.1.0.67）**：W820NB 帧实际是标准 **3 字节**头
   （`20 11 0E …`），4 字节头（`10 00 11 0E …`）被耳机静默丢弃。原实现在连接后
   先用 4 字节头发 `GET_CAPABILITIES` 和 `REGISTER_NOTIFICATION(VOLUME_CHANGED)`，
   两条命令都无应答，所以音量通知从未注册成功（`AvrcpVolume` 一直 255），耳机
   音量键自然不产生 `VOLUME_CHANGED`；之后驱动从耳机来帧学到 3 字节头，后续
   `SET_ABSOLUTE_VOLUME` 才被接受，表现为“Windows 调音量正常、耳机音量键无效”。
   修复：默认 3 字节，收到对端 4 字节帧后自适应切换。
2. **接收队列只读一帧（0.1.0.65）**：0.1.0.64 简化后每个 DATA 唤醒只调用一次
   `RecvFrame`；多次 L2CAP indication 合并成一个唤醒标志时，后续帧会滞留在队列里。
   修复：每次唤醒排空所有已排队帧，并保留 1 s 兜底轮询。
3. **停止播放后流关闭导致耳机停发按键（0.1.0.68）**：R5 在音频泵停止 2 s 后发送
   AVDTP CLOSE 并关闭信令/媒体通道；W820NB 约 0.1 s 后随之关闭 AVCTP。驱动 2 s 后
   主动重连虽成功，但耳机在无 A2DP 流期间不再发按键/音量通知（`rx` 无变化）。
   修复：将 `EAD_STREAM_IDLE_CLOSE_MS` 从 2000 ms 提高到 **300000 ms（5 分钟）**，
   停止播放后保持流打开，耳机按键与音量联动继续工作，恢复播放也无需重新协商。
   代价是空闲时耳机侧 A2DP 流可能保持更久（由耳机自身空闲策略兜底）。

### 8.3 真机验证（W820NB，0.1.0.68，2026-12-21/22）

- 拖动 Windows 音量条 → 耳机音量跟随且跟手；
- 耳机播放/暂停、切歌键 → Windows 媒体响应（VHF；播放器已完全停止时是否响应取决于
  播放器/SMTC 会话，不是驱动丢键）；
- 耳机音量加/减键 → Windows 音量条移动，`AvrcpNotifyCount` 递增、
  `EndpointVolumeLevel` 跟随；
- 停止播放等待约 10 s 后按播放/切歌/音量键仍生效；
- `TopoPortEvents=1`；`IOCTL_EAD_SET_AVRCP_VOLUME` 设 64/32 时 Windows 端点
  scalar 精确变为 0.5039/0.2519（64/127、32/127）且通知计数递增。

### 8.4 未覆盖 / 后续

- ~~OPPO Enco Free 4 的 AVRCP 与绝对音量尚未真机测试~~：**2026-12-23 用户实测 OPPO
  Enco Free 4 的 AVRCP 媒体键与音量（Windows↔耳机两个方向）均正常**；W820NB 与
  OPPO 两副耳机现已覆盖，但仍没有第三副设备/手机/车机验证通用性。
- 元数据（`GET_ELEMENT_ATTRIBUTES`）仍返回无属性；mute 仍映射为 AVRCP 音量 0。
- 0.1.0.65–0.1.0.68 为方案 B 的真机迭代版本（65 排空修复、66 diag 帧追踪、
  67 3 字节头默认、68 空闲流保持 5 分钟）；回退的“纯 A2DP 0.1.0.65”方案未采用。
- 更完整的标准一致性评估与未完成清单见 §9。

---

## 9. 标准一致性评估与未完成清单（2026-12-23）

### 9.1 与公开规范一致的部分

- 使用标准 L2CAP PSM `0x0017`（AVCTP 控制通道）；AVCTP Transaction Label / Packet
  Type / C/R / IPID 位布局、Profile Identifier `0x110E`、AV/C Panel Subunit
  Vendor-Dependent（`0x00` 19 58）和 PASSTHROUGH（`0x7C`）帧格式按公开 AVCTP 1.2/1.3+
  与 AVRCP 1.3/1.4 规范实现，字节字面量由 `test/avrcp_test.c` 覆盖。
- 已实现标准 CT 侧流程：`GET_CAPABILITIES(EVENTS_SUPPORTED)`、
  `REGISTER_NOTIFICATION(VOLUME_CHANGED)`、`SET_ABSOLUTE_VOLUME`（参数 0..127，
  最高位保留）以及音量通知的 INTERIM/CHANGED 解析与重注册。
- 已实现标准 TG 侧流程：PASSTHROUGH 的 press/release 识别与 ACCEPTED 应答、
  `GET_CAPABILITIES` / `REGISTER_NOTIFICATION`（VOLUME_CHANGED 返回当前端点音量）、
  `SET_ABSOLUTE_VOLUME`（回写 Windows 端点音量）、`GET_PLAY_STATUS`、
  `GET_ELEMENT_ATTRIBUTES`、`UNITINFO`/`SUBUNITINFO`、未知 AV/C opcode 回
  NOT_IMPLEMENTED、未知 PDU 回 REJECTED(INVALID_COMMAND)。
- 媒体键通过 VHF（标准 HID consumer-control usage array）交给 Windows 原生路由；
  绝对音量通过标准 `KSNODETYPE_VOLUME` / `KSNODETYPE_MUTE` 节点与
  `KSEVENT_CONTROL_CHANGE` 接通 Windows 音频引擎。

### 9.2 非标准点 / 通用性风险（对其他蓝牙设备）

1. **AVCTP 头长度默认值**：实现默认先发 3 字节旧式头，收到对端帧后才学习为 4 字节
   （W820NB 只认 3 字节；OPPO 通过自适应也能工作）。标准 AVCTP 1.3+ 应为 4 字节；
   若某设备只接受 4 字节且不主动先发帧，最初的 `GET_CAPABILITIES` /
   `REGISTER_NOTIFICATION` 可能被忽略。可考虑“先发 4 字节、超时后回退 3 字节”或
   按设备能力探测，但需避免破坏 W820NB。
2. **单条 AVCTP 控制连接同时承担 CT 与 TG**：当前只有一条 PSM 0x17
   AVCTP 控制连接（`m_Channel`），既发送本机 CT 命令又接收对端 CT 的 TG 命令，
   依赖对端允许在同一通道上双向混合角色。部分设备/协议栈会为 CT 与 TG 分别建立
   **两条** PSM 0x17 AVCTP 控制连接，本实现没有维护多连接，也没有按角色路由；
   这类设备上可能只有其中一条能工作。
   > 说明：这里的“双通道”指两条 AVCTP 控制连接（CT/TG 分开），不是 A2DP 的
   > 左右声道。AVRCP Browsing 使用的 PSM 0x1B 是另一条标准定义的信道，见下文第 6 点。
3. **无 AVCTP 分片/重组**：`HandleFrame` 只接受 `AVCTP_PKT_SINGLE`，忽略
   `START/CONTINUE/END`；发送也不分片。标准允许分片大响应（元数据、浏览列表、
   大能力响应），其他设备/业务长度超过 MTU 时会失败。
4. **无 Transaction Label 匹配与超时/重试**：`HandleVendorResponse` 忽略 `Tl`，
   仅按 PDU ID/Ctype 处理；没有请求超时、重发或重复响应去重，也没有对畸形/非法
   帧的统一错误应答。单请求同步场景可用，但并发请求或乱序响应时不合规。
5. **通知语义不完整**：TG `GET_CAPABILITIES(EVENTS_SUPPORTED)` 宣告了
   `PLAYBACK_STATUS_CHANGED`、`TRACK_CHANGED`、`VOLUME_CHANGED`，但前两者只回
   INTERIM（`GET_PLAY_STATUS` 恒为 stopped/0xFFFFFFFF，track 全零），从不发送
   CHANGED；严格依赖这些通知的耳机会一直等到超时/状态错误。要么实现真实播放/
   曲目通知（需接 Windows SMTC/媒体会话），要么不要把未实现的事件列入能力宣告。
6. **元数据与浏览通道缺失**：`GET_ELEMENT_ATTRIBUTES` 固定返回 0 个属性；
   AVRCP 1.4+ Browsing Channel（PSM `0x001B`：`GetFolderItems` /
   `GetItemAttributes` / `SetAddressedPlayer` 等）完全未实现；AVRCP 1.6 Cover Art
   也未实现。OPPO/W820 只验证了媒体键和音量，未验证显示曲目信息。
7. **播放器设置 (Player Application Settings) 不一致**：`LIST_PLAYER_ATTRIBUTES`
   返回 equalizer/repeat/shuffle/scanning，但 `GET_CURRENT_PLAYER_VALUE` 回
   INVALID_COMMAND、`SET_PLAYER_VALUE` 回 INVALID_PARAM，容易让对端认为功能残缺；
   应改成明确 REJECT 未支持或实现真实状态同步。
8. **RequestContinuing / AbortContinuing 静默忽略**：`HandleVendorCommand` 对两者
   直接 `return`，不回任何响应；标准流程下对端可能等待超时。
9. **音量曲线与静音语义**：`volume_taper.h` 是 Windows 11 26100 实测曲线，
   0..127↔滑条%映射在其它设备/其它 Windows 版本可能不同；静音实现为把 AVRCP 音量
   设为 0（取消静音恢复原音量），而标准/部分设备更习惯独立 Mute 或保留音量值。
10. **PASSTHROUGH 支持范围**：只映射 play/pause/next/prev/stop/ff/rewind 与
    音量/静音；其他 opcode（如 shuffle/repeat/channel、厂商自定义）仍回 ACCEPTED
    但无动作；不支持 vendor-dependent 帧。
11. **110e/110c stub 抢占的兼容代价**：为独占 AVCTP 通道，EAD 屏蔽了 in-box
    `AvrcpTransport`，因此 in-box 免费提供的元数据/SMTC 深度集成被放弃；对其他
    依赖 in-box 行为的设备/播放器可能出现兼容差异。`AvrcpMode` 只能在注册表按
    设备地址覆盖（0/1/2），应用里还没有开关/回退入口。
12. **验证覆盖**：仅 W820NB 与 OPPO Enco Free 4 两副耳机（Windows 11 26100）；
    没有手机、车机、其他品牌耳机（尤其是只支持 AVRCP 1.3、使用 4 字节头优先、
    双通道或 Browsing 的设备）以及 Windows 10 验证。

### 9.3 尚未完成 / 待办清单

- [ ] 元数据与播放状态：监听 Windows 媒体会话/SMTC（或引入用户态服务），实现
      `GET_ELEMENT_ATTRIBUTES`、`GET_PLAY_STATUS`（真实状态/时长/位置）、
      `PLAYBACK_STATUS_CHANGED`、`TRACK_CHANGED`、`PLAYBACK_POS_CHANGED`；
      或者至少撤下未实现的 `PLAYBACK_STATUS_CHANGED`/`TRACK_CHANGED` 能力宣告。
- [ ] AVRCP Browsing（PSM 0x1B）与 AVCTP 分片/重组；`REQUEST_CONTINUING` /
      `ABORT_CONTINUING` 响应与长响应处理。
- [ ] Transaction Label 匹配、请求超时/重试、重复/乱序响应、畸形帧错误应答。
- [ ] 多 AVCTP 控制连接/双角色设备兼容（对端把 CT、TG 分成两条 PSM 0x17 连接
      时的维护与角色路由）、4 字节头优先设备探测、AVRCP 版本/角色协商策略。
- [ ] Player Application Settings 的真实状态或统一拒绝；扩充 PASSTHROUGH 映射或
      明确回 NOT_IMPLEMENTED。
- [ ] 静音/音量曲线按设备/系统版本适配（或改用标准绝对音量+系统静音语义），
      并记录已知差异。
- [ ] 为其他设备（手机、车机、其他品牌耳机、Windows 10）补兼容测试；在应用里
      增加 AVRCP 模式/回退 in-box 的开关与诊断展示。
- [ ] 增加 `avrcp_test.c` 覆盖：4/3 字节混合帧、分片、TL 不匹配、非法长度、
      通知重注册、播放器设置拒绝等边界向量。

