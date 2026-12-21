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
