# 已知不足与改进路线 — 2026-12-20

基线：Enhanced A2DP Driver (EAD) 0.1.0.30（提交 `00c524f`，`main`）。
依据：全量源码与构建产物复核、公开规范一致性检查、对完整 A2DP 源端能力面的对照。
本文只记录不足、风险与建议顺序；不修改 `code-review-2026-10-24.md`、
`code-review-2026-12-20.md` 等历史审核文档的结论。

优先级：

- **P0** — 对外发布 / 合规阻断
- **P1** — 正确性、可靠性或安全风险，日常使用前应修
- **P2** — 功能与体验缺口
- **P3** — 工程卫生与可维护性

> **新 EAD 仓库中的状态（2026-12-20，`00c524f`）**：
> - 2.5 命名问题已解决：项目已完整改名为 Enhanced A2DP Driver (EAD)，驱动/服务/控制设备/应用/配置路径全部切换为 EAD 命名。
> - 2.3 的未使用 `ldacBT` 子模块已移除；新仓库只保留 `third_party/libldac` 子模块。
> - 5.2 的 `test/build-libldac.bat` 硬编码路径已改为相对仓库根路径；`driver/build-driver.bat` 仍硬编码本机 VS/WDK 路径。
> - 5.3 的 README “SBC/AAC-LC/LC3” 表述已修正为“SBC 已实现；AAC-LC / LC3 尚未实现”。
> - 其余 P0/P1/P2/P3 项仍待处理，行号以本基线仓库为准。
>
> **2026-12-20 P1 第一批修复（代码已完成，待硬件验证）**：
> 3.2 泵/会话线程引用失败清理 + `SetState(KSSTATE_RUN)` 返回失败；
> 3.3 `m_StateLock` 保护会话状态 + `EAD_SESSION_STATE` 快照供泵/IOCTL 读取；
> 3.4 BRB 取消按 `CONTROL`/`MEDIA` 范围（泵 Stop 只取消媒体通道）；
> 3.7 SBC 多候选 `SET_CONFIGURATION` 回退；
> 3.9 `bufferDurationMs` 64 位计算与空闲循环忽略超大 peer 命令。
> `build-driver.bat` / `-diag` / `build-analyze.bat` 与全部用户态测试通过；
> 因机器已恢复，尚未重新安装做硬件验证。

---

## 1. 总览

| 优先级 | 主题 | 摘要 |
|---|---|---|
| P0 | 发布链路 | 无生产签名、无安装包/服务/卸载流程；ARM64 仅声明未验证；许可与第三方署名未落地 |
| P0 | 兼容性验证 | 仅单一机器 / 耳机 / Windows 11 26100 实测；无 Win10、多耳机、长稳测试 |
| P1 | 驱动健壮性 | 蓝牙只启动一次、泵线程错误路径、跨线程状态同步、取消 BRB 误伤、控制设备全局单例 |
| P2 | 编解码与协议 | 仅 SBC + LDAC；无 AVRCP / Reconfigure / GetAllCaps / Delay Report；无重采样；SBC 配置固定 |
| P2 | 产品体验 | 配置不持久化到驱动、应用不驻留/不自启、应用功能与多设备选择有限、无 APO/WMI/WPP |
| P3 | 工程卫生 | 测试无 CI、脚本硬编码路径、文档漂移、未使用子模块与临时产物 |

---

## 2. 发布与合规阻断项（P0）

### 2.1 无生产签名与安装包

- 当前只有测试签名路径：`driver/sign-package.ps1` + `pnputil` + `testsigning on`；
  未接入 EV 证书、attestation/WHQL、MSI、服务、卸载与升级流程。
- 普通用户无法安装；系统恢复依赖 `driver/restore-machine.ps1`。

### 2.2 ARM64 仅声明、未构建验证

- `driver/EadA2dp.inf:80`（及 88/91 行）声明了 `NTarm64` 模型，但
  `driver/build-driver.bat` 只构建 x64，也没有 ARM64 测试记录；`HANDOFF.md:296-298`
  也承认这一点。发布前要么补齐 ARM64 构建/签名/硬件验证，要么删除 ARM64 声明。

### 2.3 许可与第三方署名未落地

- 仓库没有根 `LICENSE` 或 `THIRD_PARTY_NOTICES`；项目许可仍未决定。
- `third_party/libldac`（Apache-2.0）：其 `NOTICE` 还包含 Sony LDAC 相关条款，分发前需核对并保留。
- 驱动骨架参考 Microsoft `sysvad`（MIT）：目前仅在 README 致谢，未在源码/声明文件中落地 MIT 版权与许可文本。
- 应用图标造型参考 Microsoft Fluent UI System Icons（MIT）：仅见于 SVG 注释。
- `third_party/ldacBT` 子模块固定了版本但构建完全未使用。

### 2.4 验证覆盖面单薄

- 只在 Windows 11 26100 x64、一台开发机、一个蓝牙适配器、一副耳机
  （EDIFIER W820NB）上验证。
- 未在 Windows 10 上运行；未覆盖其它 sink 的 SEP 布局、低 max bitpool、
  仅 SBC、LDAC 不同能力位等情况。
- 无多小时连续播放、睡眠/唤醒、反复切换格式、断连重连、无线电关闭/开启等压力测试。

### 2.5 命名与所替代产品的命名过近 —— 已解决

- 2026-12-20 已完整改名为 **Enhanced A2DP Driver (EAD)**：驱动/服务 `EadA2dp`、
  控制设备 `\\.\EadCtl`、配置应用 `EadConfig`、配置目录 `%LOCALAPPDATA%\EAD`、
  AUMID `EnhancedA2dpDriver.Config`、快捷方式 `Enhanced A2DP Driver 配置.lnk`。
- `LdacEqmid` 仍保留为 Sony `libldac` API 术语（`ldacBT.h` 的 eqmid），不属于旧产品命名。

---

## 3. 驱动健壮性与代码级风险（P1）

### 3.1 蓝牙启动只尝试一次（静默失效风险）

`StartBluetooth()` 只在 `StartDevice` 中调用一次（`driver/Adapter.cpp:274-281`）。
若开机时蓝牙无线电未就绪 / profile 接口 QI 暂时失败，端点仍会创建并返回成功，
但此后没有 transport/session，也没有重试或 PnP 通知机制，只能重启设备恢复。

### 3.2 泵线程创建失败路径存在生命周期漏洞

`CAudioPump::Start()` 在 `PsCreateSystemThread` 成功之后，若
`ObReferenceObjectByHandle` 失败会把 `m_Thread` 置 NULL（`driver/AudioPump.cpp:180-186`），
但线程仍在运行并引用 `this`；`Stop()` 因 `m_Thread == NULL` 直接返回，析构释放对象后
线程继续访问 → 潜在 use-after-free。`SetState(KSSTATE_RUN)` 也忽略 Start 的返回值。

### 3.3 跨线程共享状态缺少正式同步

- `m_Streaming`、`m_Codec`、`m_Config`、`m_LdacConfig` 由会话线程写、泵线程读，
  而 `IsStreaming()`/`Codec()`/`LdacConfiguration()` 都是无锁内联读取
  （`driver/A2dpSession.h:74-87`，字段见 `184-201`）；`m_Streaming` 甚至不是 `volatile`。
- `volatile` 不是原子操作也不是内存屏障；在 x64 上可能“碰巧可用”，ARM64 弱内存序下有风险。
- 建议：用 `Interlocked*` / `KeMemoryBarrier` / 自旋锁发布不可变配置快照，或把
  “流状态 + 配置”封装为受锁保护的快照结构。

### 3.4 泵 Stop 会取消 transport 上所有在途 BRB

`CAudioPump::Stop()` 超时后调用 `CA2dpSession::CancelPendingIo()`
（`driver/AudioPump.cpp:238-249` → `driver/A2dpSession.cpp:684-696` →
`BthTransport::CancelPending()`），会连同会话线程的信令读/命令一起取消，
可能干扰会话状态机。应改为按 BRB/调用方细分取消，或只取消媒体通道上的在途请求。

### 3.5 BRB 超时后无限等待

`BthTransport::SubmitBrb()` 在超时后仅打印日志，然后无超时等待完成
（`driver/BthTransport.cpp:252-262`）。链路卡死时泵线程可能长期挂起；
目前依赖泵 Stop 的全局取消路径兜底。

### 3.6 控制设备是驱动级全局单例，且缺少锁

- `g_EadControlDevice` / `g_EadControlOwnerFdo` 为文件级全局
  （`driver/Adapter.cpp:397-399`）；`EadCreateControlDevice` 在已有设备时直接返回
  `STATUS_OBJECT_NAME_COLLISION`（`driver/Adapter.cpp:683-686`）；`driver/Adapter.h:113-117`
  也注明“one control device is created with the first adapter instance”。
- 多副耳机同时配对并绑定驱动时，只有第一个设备有控制接口；应用也无法选择设备。
- 全局变量在创建/销毁路径无锁；PnP 并发加载多设备时存在竞态风险。
- 建议：控制设备按 FDO 实例化（每设备一个符号链接/实例名），或者改为统一的服务 + 设备枚举。

### 3.7 SBC 协商无多候选回退

LDAC 的 `SET_CONFIGURATION` 失败后会尝试一次 SBC 配置
（`driver/A2dpSession.cpp:1218-1305`）；若对端拒绝该 SBC 组合（block length/subbands/
bitpool/声道模式），不会在候选组合间重试，直接进入 2 s 退避后重复同一组合。
建议枚举若干合法且 byte-aligned 的候选并逐个尝试。

### 3.8 协商等待期间的 peer command 被丢弃

`RequestResponse()` 收到非期望响应（包括对端发来的 COMMAND）时直接 `continue`
（`driver/A2dpSession.cpp:1016-1021`），未排队/回复。

### 3.9 其它小项

- `AllocateBufferWithNotification` 的 `(m_ulBufferSize * 1000)` 为 32 位乘法
  （`driver/MiniportWaveRT.cpp:239`），超大缓冲区会溢出（实际缓冲区通常远小于阈值）。
- `m_Rx[1024]`（`driver/A2dpSession.h:201`）与 `payload[256]`
  （`driver/A2dpSession.cpp:516`）对超长信令/能力响应直接返回 `BUFFER_TOO_SMALL` 并拆流。
- `PowerChangeState` 只记录状态（`driver/Adapter.cpp:1015-1020`），
  未用于 D3 时停止泵或释放蓝牙链路。

---

## 4. 功能与体验缺口（P2）

### 4.1 编解码器与扩展性

- 仅 SBC + LDAC；无 AAC-LC、aptX / aptX HD / aptX LL、LHDC、LC3。
- 编解码器未抽象：`m_Codec` 仅 0/1，`m_Encoder` 与 `m_Ldac` 并存于 `CAudioPump`，
  `A2dpSession::Negotiate()`、`AudioPump::TryConfigure()/EncodeOne()`、状态结构与
  应用 UI 均为 SBC/LDAC 硬编码分支；新增一个编解码器要同时改多处并扩展 IOCTL。

### 4.2 协议能力

- 不支持 `RECONFIGURE`、`GET_ALL_CAPABILITIES`；格式变化只能 CLOSE 后重连，
  播放中切换格式会有可感知中断（`driver/A2dpSession.cpp:522-529`）。
- 不发送 Delay Report，无音画同步/延迟调节。
- 无 AVRCP 交互：不做绝对音量、AVRCP 连接检查、媒体键同步。
- 无编码器侧延迟上报，`GetHWLatency` 返回全零（`driver/MiniportWaveRT.cpp:374-385`）。

### 4.3 音频格式与转换

- 无重采样器：Windows 流格式必须与协商格式完全一致，否则静默；
  SBC 只支持 44.1/48 kHz，96 kHz 只能配 LDAC（`driver/AudioPump.cpp:588-598`、`driver/Tables.h`）。
- 端点仅 6 种立体声格式（16/24-bit × 44.1/48/96 kHz，`driver/Tables.h:67-75`）；
  无单声道，无 88.2/176.4/192 kHz（目标耳机不支持 88.2，但其它设备可能支持）。
- SBC 前 24/32→16-bit 直接截断，无舍入/抖动（`EadPcmToS16`，`driver/AudioPump.cpp:852-876`）。

### 4.4 SBC 与 ABR

- SBC bitpool 固定从 53 起，只按对端 min/max 钳制；对端 max > 53 时不会用满
  （`driver/A2dpSession.cpp:143-167`）；不能配置 block length/subbands/allocation。
- ABR 仅调 LDAC EQMID 的简单启发式（`driver/AudioPump.cpp:1367-1456`）：阈值写死、
  只看 1 s 窗口、无长期统计/迟滞（仅 20 s 升档），无 LDAC↔SBC 切换、无 SBC bitpool 调节。

### 4.5 系统集成

- 无 sysfx/APO 注册（INF 仅注释预留私有 CLSID）。
- 无 WMI、WPP/ETW、PnP 通知；诊断只有 `DbgPrint` 与仅 `-diag` 构建启用的 `M2*` 注册表值。
- 无服务/安装器/自动恢复/升级机制。

### 4.6 单流、单设备

- `ValidateStreamCreate` 仅允许一个已打开流（`driver/MiniportWaveRT.cpp:797-801`）；
  控制面为全局单例（见 3.6），不支持多耳机并发或应用选择设备。

### 4.7 设置持久化与配置应用

- 驱动每次 PnP 启动重置为默认（自动 / HQ / 测试音关，`driver/Adapter.cpp:847-852`）；
  配置仅存于 `%LOCALAPPDATA%\Enhanced A2DP Driver (EAD)\config.json`，由应用启动并连接驱动后推送。
- 应用无自启动 / 托盘 / 单实例保护；不打开应用时保存的设置不会生效。
- 应用仅暴露首选编码器、LDAC 质量、测试音；无每编解码器参数、格式选择器、
  设备选择、日志导出、驱动/服务管理；仅中文硬编码，无本地化。

---

## 5. 测试、构建与文档（P3）

### 5.1 测试与 CI

- 用户态测试（`sbc_test`、`a2dp_media_test`、`avdtp_ldac_test`、`ioctl_contract_test`）
  需手工构建/运行，无 CI；无单元测试覆盖 `AudioPump`、`A2dpSession` 状态机、
  `BthTransport` 错误路径；无解析器/IOCTL 模糊测试；无常态化的 Driver Verifier / 长稳流程。

### 5.2 构建可移植性

- `driver/build-driver.bat` 仍硬编码 VS 18 与 Windows Kits 路径（`build-analyze.bat` 同样）；
  换机器/环境需手工修改，建议改为环境变量/自动探测并统一脚本入口。
  （2026-12-20 更正：`test/build-harness.bat` 与 `test/build-libldac.bat` 已改为相对仓库根路径，
  不再硬编码旧目录。）

### 5.3 文档漂移

- `driver/EadA2dp.inf:11` 仍写 “Status: milestone M1 skeleton”（现已到 0.1.0.30 全功能流）。
- `driver/A2dpSession.h:16-17` 注释仍称端点固定 44.1 kHz（实际已支持 16/24-bit × 44.1/48/96 kHz）。
- `HANDOFF.md` §5/§9 仍是 2026-10-16 的快照，多处状态已过期（建议标注为历史文档或更新）。
- （2026-12-20 更正：`README.md` “来源与引用” 原写 “SBC/AAC-LC/LC3 编码器按公开规范独立实现”，
  但 AAC-LC / LC3 尚未实现，已改为只声明 SBC。）

### 5.4 仓库卫生

- `build/` 下有大量未跟踪的抓包、截图、测试二进制与临时脚本
  （被 `.gitignore` 忽略，但工作区杂乱）。
- 未使用的 `third_party/ldacBT` 子模块；`third_party/libldac/build/` 存在未跟踪构建目录。
- 本地存在测试签名私钥文件（`test/*.pfx`，已被 `.gitignore` 排除）；共享工作区时注意不要带入。

---

## 6. 建议改进顺序

1. **先修正确性/可靠性（P1）**：泵线程错误路径（3.2）、跨线程状态发布（3.3）、
   按通道取消 BRB（3.4）、蓝牙启动重试/PnP 通知（3.1）、控制设备按 FDO 实例化（3.6）、
   SBC 多候选协商（3.7）。
2. **再补日常可用性**：驱动侧配置持久化（或服务/自启动）与多设备控制面（4.7 / 3.6）；
   重采样/格式灵活性（4.3）；SBC bitpool 用满对端能力（4.4）；AVRCP 绝对音量（4.2）。
3. **然后才是产品化与能力扩展**：编解码器抽象层与 AAC/aptX（4.1）、AVDTP Reconfigure /
   Delay Report（4.2）、APO/sysfx 与 WMI/WPP（4.5）、安装器/服务/许可/签名/ARM64（2.1–2.3）、
   兼容性测试矩阵与 CI（2.4 / 5.1）。

---

*方法：逐文件复核当前源码与构建产物，对照完整 A2DP Source 能力面与公开规范；仅记录问题，未改动驱动代码。*
