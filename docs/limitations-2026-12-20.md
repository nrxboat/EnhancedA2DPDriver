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

> **当前进展快照（2026-12-24，0.1.0.116；本文其余部分保留 2026-12-20 基线 0.1.0.30 的原始记录）**：
> - 已落地并在真机验证：LDAC/LHDC V5/SBC 与 192 kHz 整数抽取、sink 主动 A2DP acceptor
>   （0.1.0.96–106）、AVRCP 媒体键+绝对音量（W820NB/OPPO Enco Free 4，部分实现，
>   见 `docs/avrcp-review-2026-12-21.md` §9）、编码器偏好即时重建（0.1.0.109）、
>   异步 TX 队列 + 安全 ABR + 链路拥塞提示（0.1.0.110–112）、多设备配置应用、
>   端点连接存在性（Jack）与卸载/重载修复；0.1.0.113 修复 acceptor 96 kHz LDAC
>   停留在 48 kHz（W820NB 已实测）；0.1.0.114 将主机 Resync 从 ABR 不健康判据中移除；
>   0.1.0.115 在 >48 kHz 保持 LDAC ABR 为 HQ 并推迟实时质量切换，规避
>   96 kHz 中途切换 eqmid 后 W820NB 解码噪声（已重启实测正常）；0.1.0.116 将耳机
>   AVDTP 公告采样率掩码暴露到 `EAD_STATUS` 并在应用显示，同时提示 >48 kHz LDAC
>   ABR 固定 HQ 与手动切换延迟到下次建流，并修复播放启动 Resync 误报拥塞（已实测）。
> - P1 3.1–3.9 已基本修复并有构建/测试记录；**仍开放的发布/功能项**：
>   - 无生产签名/安装包/卸载/升级；当前开发机仍为测试签名（运行 0.1.0.116；`restore-machine` 待执行）；
>   - 根目录已有 `LICENSE`（Apache-2.0）/`NOTICE`/`THIRD_PARTY_NOTICES.md`；LHDC 商业授权待评估；
>   - ARM64 已从 INF 删除（暂不支持，当前 x64-only）；Windows 10 / 其他耳机暂无条件测试；
>   - 仅整数盒式抽取（不支持 44.1↔48 非整数比/上采样）；无 AAC-LC/aptX/LC3；
>   - 单流/单设备（不支持多副耳机同时播放）；
>   - AVRCP 元数据/Browsing/通知/分片/TL 匹配等未完成（§9.3 清单）；
>   - 无 APO/sysfx、WMI/WPP ETW；CI 已配置用户态测试与应用构建（不构建内核驱动）。
> - 旧的“待硬件验证”注记是 2026-12-20 当时状态；后续硬件验证记录见
>   `docs/audio-pump.md`、`docs/config-app.md`、`docs/avrcp-review-2026-12-21.md` 与 `HANDOFF.md`。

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
>
> **2026-12-20 P1 第二批修复（代码已完成，待硬件验证）**：
> 3.1 `CA2dpSession` 在每次协商前重试 `CA2dpBthTransport::Initialize`（蓝牙未就绪不再永久失效，外层 2 s 退避）；
> 3.5 `SubmitBrb` 超时后取消该单个 IRP 并等待其完成，不再无限静默等待；
> 3.6 控制设备按 FDO 实例化（首个保留 `\\.\EadCtl`，其余 `\.\EadCtl<N>`，移除全局单例与无锁竞态；应用多设备选择仍属 P2）；
> 3.8 `RequestResponse` 在协商等待期间应答 peer command（DELAY_REPORT→ACCEPT、CLOSE/ABORT→ACCEPT 并中止等待、未知→GENERAL_REJECT）。
> `build-driver.bat` / `-diag` / `build-analyze.bat` 与全部用户态测试通过。

---

## 1. 总览

| 优先级 | 主题 | 摘要 |
|---|---|---|
| P0 | 发布链路 | 无生产签名、无安装包/服务/卸载流程；ARM64 已移除声明（x64-only）；许可与第三方署名未落地 |
| P0 | 兼容性验证 | 仅单一机器 / 耳机 / Windows 11 26100 实测；无 Win10、多耳机、长稳测试 |
| P1 | 驱动健壮性 | 蓝牙只启动一次、泵线程错误路径、跨线程状态同步、取消 BRB 误伤、控制设备全局单例 |
| P2 | 编解码与协议 | 仅 SBC + LDAC + LHDC V5；AVRCP 0.1.0.43 工作区已实现但真机媒体键/绝对音量失效，根因与路线决策（A：放回 in-box）见 `avrcp-review-2026-12-21.md`；已支持 GET_ALL_CAPABILITIES / RECONFIGURE / DELAY_REPORT 解析（0.1.0.42）；仅整数盒式抽取（无通用/非整数重采样与上采样）；SBC 配置固定 |
| P2 | 产品体验 | 配置不持久化到驱动、应用不驻留/不自启、应用功能与多设备选择有限、无 APO/WMI/WPP |
| P3 | 工程卫生 | 测试无 CI、脚本硬编码路径、文档漂移、未使用子模块与临时产物 |

---

## 2. 发布与合规阻断项（P0）

### 2.1 无生产签名与安装包

- 当前只有测试签名路径：`driver/sign-package.ps1` + `pnputil` + `testsigning on`；
  未接入 EV 证书、attestation/WHQL、MSI、服务、卸载与升级流程。
- 普通用户无法安装；系统恢复依赖 `driver/restore-machine.ps1`。

### 2.2 ARM64 — 已移除声明（当前 x64-only）

- 2026-12-23：ARM64 暂不做，`driver/EadA2dp.inf` 已移除 `NTarm64` 模型与安装节，
  只保留 NTamd64；`driver/build-driver.bat` 只构建 x64。将来支持 ARM64 时需补齐
  ARM64 `.sys`、恢复 INF 声明并单独验证硬件/签名。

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

- 仅 SBC + LDAC + LHDC V5（LHDC 已在 OPPO Enco Free 4 上完成 48/96/192 kHz、1000 kbps 协商/传输验证：failed=0；48/96/192 kHz 听感均正常（用户确认））；无 AAC-LC、aptX / aptX HD / aptX LL、LC3。
- 编解码器未抽象：`m_Codec` 为 0/1/2/3，`m_Encoder`、`m_Ldac`、`m_Lhdc` 并存于 `CAudioPump`，
  `A2dpSession::Negotiate()`、`AudioPump::TryConfigure()/EncodeOne()`、状态结构与
  应用 UI 均为 SBC/LDAC 硬编码分支；新增一个编解码器要同时改多处并扩展 IOCTL。

### 4.2 协议能力

- 0.1.0.42 已支持 `GET_ALL_CAPABILITIES`（失败回退 `GET_CAPABILITIES`）与同编解码器
  `RECONFIGURE`：播放中 PCM 格式变化时优先在当前编码器上重配（SBC/LDAC/LHDC），
  位深变化或编码配置不变时仅重配编码器；硬件验证 OPPO LHDC 48→192 kHz、W820NB LDAC
  48→96 kHz 均在一次会话内切换（`attempts` 不变、`failed=0`），OPPO SBC 48→192 kHz
  复用同一 48 kHz 配置（抽取因子 1→4）。切换编解码器仍需 CLOSE 重连。
- 0.1.0.42 解析 sink 发来的 `DELAY_REPORT`（SEID + 16-bit 大端，单位 0.1 ms）并写入
  `EAD_STATUS.SinkDelayTenthMs`，应用状态提示显示“耳机报告延迟”；OPPO/W820NB 实测期间
  未发送延迟报告（字段为 0，解析逻辑有字节字面量单测）；无音画同步/延迟补偿调节。
- AVRCP（0.1.0.43 起实现，0.1.0.68 完成，2026-12-23 更新）：驱动内 AVCTP/AVRCP
  单通道（PSM 0x17）同时提供 CT（Windows→耳机绝对音量）与 TG（耳机媒体键/音量→
  Windows），媒体键经 VHF consumer HID，音量经 `KSNODETYPE_VOLUME/MUTE` 节点 +
  `volume_taper.h` 曲线桥接；W820NB（2026-12-21/22）与 OPPO Enco Free 4
  （2026-12-23 用户实测媒体键与音量双向可用）均已验证。**仍是部分实现**：无元数据/
  播放状态（`GET_ELEMENT_ATTRIBUTES` 返回空、`GET_PLAY_STATUS` 占位）、无 AVRCP
  Browsing（PSM 0x1B）、无 AVCTP 分片/重组与 TL 匹配、`PLAYBACK_STATUS_CHANGED`/
  `TRACK_CHANGED` 只宣告未实现、静音映射为音量 0、仅 PASSTHROUGH 基础按键；默认先发
  3 字节 AVCTP 头再自适应、单条 PSM 0x17 控制连接同时充当 CT/TG（未处理对端把
  CT/TG 分成两条 AVCTP 控制连接的情况）、110e/110c stub 独占 in-box 通道对其他设备
  存在通用性风险；仅两副耳机/Windows 11 验证。标准一致性与完整待办清单见
  `docs/avrcp-review-2026-12-21.md` §9。
- 无编码器侧延迟上报，`GetHWLatency` 返回全零（`driver/MiniportWaveRT.cpp:374-385`）。

### 4.3 音频格式与转换

- 仅支持整数抽取（0.1.0.41）：协商选择与流采样率相等或可被流采样率整除（因子 2..8）
  的最高编码采样率，编码前对每组输入帧做盒式平均（`include/pcm_resample.h`、
  `driver/AudioPump.cpp`、`driver/A2dpSession.cpp`）。因此 192 kHz 流可落到 96 kHz
  LDAC/LHDC 或 48 kHz SBC（4:1），96 kHz 流可落到 48 kHz SBC（2:1）；不支持上采样、
  非整数比（如 44.1 kHz 流配仅支持 48 kHz 的耳机仍静默），盒式滤波有通带 sinc 下垂且
  无状态/无延迟，音质不如多相 FIR；端点仍为 8 种立体声格式（16/24-bit × 44.1/48/96/192 kHz，
  `driver/Tables.h`），无单声道，无 88.2/176.4 kHz。硬件验证（2026-12-21）：OPPO SBC
  192 kHz→48 kHz（4:1，`failed=0 fps=375`）与 96 kHz→48 kHz（2:1，`failed=0 fps=374`）、
  OPPO LHDC 192 kHz 原生回归（1000 kbps，`failed=0 fps=199`）、W820NB LDAC 192 kHz→96 kHz
  （2:1，990 kbps，`failed=0 fps=750`）；三个场景的 1 kHz 测试音听感正常（用户确认）；
  `test/resample_test.c` 覆盖抽取因子、16/24/32-bit、负值舍入与 32-bit 极值。
- SBC 前 24/32→16-bit 直接截断，无舍入/抖动（`EadPcmToS16`，`driver/AudioPump.cpp:852-876`）。

### 4.4 SBC 与 ABR

- SBC bitpool 固定从 53 起，只按对端 min/max 钳制；对端 max > 53 时不会用满
  （`driver/A2dpSession.cpp:143-167`）；不能配置 block length/subbands/allocation。
- ABR 覆盖 LDAC EQMID 与 LHDC AUTO；0.1.0.112 起健康判据改为 TX 队列深度
  （≥12）、失败/丢包、Resync、平均发送耗时 >4 ms 与帧率，LHDC AUTO 从 900 kbps 起步、
  LDAC ABR 从 SQ 起步，降档后本流不再反复升档（30 s 健康才探测上一档）；仍无
  LDAC↔SBC 自动切换、无 SBC bitpool 调节；固定 1000/990 kbps 在链路吞吐不足时仍会
  丢包（应用有拥塞警告，实际限制见 `docs/audio-pump.md` 0.1.0.110–112）。

### 4.5 系统集成

- 无 sysfx/APO 注册（INF 仅注释预留私有 CLSID）。
- 无 WMI、WPP/ETW、PnP 通知；诊断只有 `DbgPrint` 与仅 `-diag` 构建启用的 `M2*` 注册表值。
- 无服务/安装器/自动恢复/升级机制。

### 4.6 单流、单设备

- `ValidateStreamCreate` 仅允许一个已打开流（`driver/MiniportWaveRT.cpp:797-801`）；
  控制面已按 FDO 实例化（3.6）；应用通过 `IOCTL_EAD_GET_INFO` 按蓝牙名称+地址列出设备，
  每台设备独立保存/下发配置，但还不支持多耳机同时播放。

### 4.7 设置持久化与配置应用

- 驱动已按蓝牙地址持久化每台设备的配置（服务键 `Config_<地址>`，0.1.0.39），
  PnP 重启后自动恢复；应用仍把配置存于 `%LOCALAPPDATA%` + EAD 配置目录的 `config.json`，
  按 `Devices` 字典保存并在连接后推送。
- 应用已支持单实例、关闭到托盘、托盘菜单和开机自启动（0.1.0.39）；仍无 Windows 服务
  形态的常驻后台，不打开应用时依赖驱动自身持久化。
- 应用暴露首选编码器、LDAC 质量、LHDC V5 质量、测试音；无每编解码器其它参数、
  格式选择器、设备选择、日志导出、驱动/服务管理；仅中文硬编码，无本地化。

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

## 4.8 LHDC V5 接入（已实现并在 OPPO Enco Free 4 上验证到 192 kHz / 1 Mbps）

评估日期 2026-12-20；2026-12-21 已按下列阶段接入驱动、配置应用与用户态测试。
实现状态：`third_party/lhdcv5` 子模块（固定 commit `3f9d198`）；`LHDCV5_NO_MALLOC=1`、
`LHDCV5_MAX_SAMPLE_RATE=192000` 内核编译；`avdtp` 能力解析/构造/查找；`A2dpSession`
协商（自动顺序 **LDAC → LHDC → SBC**）；`AudioPump` 5 ms 帧、S16/S24 packed 输入转换、
2 字节载荷头 + RTP 打包、码率实时切换；`EAD_CONFIG.LhdcQuality` 与
`EAD_STATUS.LhdcQualityInUse`（使用保留槽位，结构大小不变）；应用支持“仅 LHDC V5”
与质量档 AUTO/400/500/900/1000；用户态测试覆盖能力字节、SET_CONFIGURATION、媒体包与
编码器编码/码率切换。2026-12-21 在 OPPO Enco Free 4 上硬件验证：耳机的 LHDC 能力字节
（GET_CAPABILITIES 与 GET_ALL_CAPABILITIES 相同）为 `30 16 11 40 00`，只宣告 44.1/48 kHz
与最高 400 kbps，但实际接受 48/96/192 kHz、1000 kbps 的 SET_CONFIGURATION。驱动 0.1.0.36
增加扩展候选：先按请求采样率/1000 kbps 尝试，被拒绝再回退到严格宣告值；端点同时加入
16/24-bit × 192 kHz。实测 48/96/192 kHz、24-bit PCM 输入、1000 kbps：`codec=3`、
`failed=0`、稳态 199 帧/秒、发送平均约 270–280 µs；48/96/192 kHz 听感均正常（用户确认）。
旧 EDIFIER W820NB 节点仍占用 `\\.\EadCtl`，OPPO 节点为 `\\.\EadCtl<N>`（重启后序号递增），
应用已改为枚举全部控制设备、按蓝牙地址独立保存配置并通过设备下拉框选择当前设备。

**可行性**：编码器已有可移植 C99 实现 `WillyBilly06/LHDC-V5-Encoder`（commit
`3f9d198`，Apache-2.0；`lhdcv5_fft.c` 另含 KISS FFT BSD-3-Clause），为 AOSP Rust
实现的逐字节移植；约 3.7k 行、12 个 `.c`，支持 44.1/48/96/192 kHz、S16/S24 packed、
5 ms 帧、码率索引 0..8（64..1000 kbps，>1 Mbps 会被核心拒绝）。`LHDCV5_NO_MALLOC`
可去掉 malloc/free，上下文 96 kHz 约 73 KB、48 kHz 约 51 KB；WDK `libcntpr.lib`
提供 `cos/sin/floor/sqrtf`，编码/初始化需 `KeSaveFloatingPointState` 包裹。

**A2DP 协议字段**（参考 PipeWire `a2dp-codec-caps.h` / `a2dp-codec-lhdc.c`，MIT，
仅作协议事实参考）：
- Vendor ID `0x0000053A`（`3A 05 00 00`），Codec ID `0x4C35`（`35 4C`）
- 能力元素 11 字节：`sampling_freq`（0x20/0x10/0x04/0x01 对应
  44.1/48/96/192 kHz）；`bitrate_and_depth`（bit7:6 最小码率 64/160/256/400k，
  bit5:4 最大码率 1000/400/500/900k，bit2:0 位深 0x02=24-bit、0x04=16-bit）；
  `frame_len_and_version` 必须含 0x10（5 ms）+ 0x01（version 1）= `0x11`；
  `features` bit6=0x40 低延迟（双方支持则编码间隔 10 ms，否则 20 ms）；
  `reserved`=0
- AVDTP 元素 `07 0D 00 FF 3A 05 00 00 35 4C <5 字节>`（LOSC=13，
  SET_CONFIGURATION body 17 字节）
- A2DP 媒体载荷头 2 字节：byte0 低 2 位 latency、高 6 位 frame_count；
  byte1 media seq_number；编码器 MTU = L2CAP MTU - 14；RTP timestamp 按
  `frame_count × samples_per_frame` 前进
- 质量档：400 / 500 / 900 / 1000 kbps + AUTO；自动优先级 **LDAC → LHDC → SBC**（已实现）

**分阶段实施**（以下阶段均已完成；保留作为实现记录）：
1. `third_party/lhdcv5` 子模块 + 内核编译 shim/`LhdcSupport` + 用户态编码/封包测试；
   默认 `LHDCV5_MAX_SAMPLE_RATE=96000`（约 73 KB 非分页池/流）。
2. `avdtp.h/.c` 增加 LHDC 能力解析/构造/查找；`A2dpSession` 增加
   `EAD_CODEC_LHDC` 与 44.1/48/96 kHz × 16/24-bit 协商、LL 10 ms/20 ms 选择。
3. `AudioPump` 增加 5 ms 累积缓冲、S16/S24 packed 输入、LHDC 编码与
   2 字节载荷头 + RTP 打包、码率切换、状态/诊断。
4. IOCTL/配置应用增加 LHDC 偏好与质量选项（结构版本/保留字段、契约测试同步）。
5. 验证：内核构建/`/analyze`/用户态向量；硬件验证需要 LHDC V5 耳机
   （当前 EDIFIER W820NB 双金标版不支持 LHDC）。

**风险/合规**：编码器 Apache-2.0 + KISS FFT BSD-3 声明需随二进制保留；LHDC 是
Savitech/HWA 编解码器，商业产品需评估 LHDC 授权/认证（参考仓库 README 提示）；
PipeWire 仅作协议参考，不复制其实现。

## 6. 建议改进顺序

1. **先修正确性/可靠性（P1）已完成**：3.2/3.3/3.4/3.7/3.9（`d7c4113`）与 3.1/3.5/3.6/3.8
   （`4de0b5a`）均已实现并完成构建/测试与硬件验证。
2. **LHDC V5（4.8）已完成实现并在 OPPO Enco Free 4 上验证**：编码器子模块 + AVDTP 能力/协商 +
   5 ms Pump 路径 + 载荷头/IOCTL/应用 + 192 kHz 端点/编码器 + 扩展候选回退；实测 48/96/192 kHz、1 Mbps。
3. **日常可用性**：驱动侧配置持久化/多设备控制面（4.7 / 3.6）与整数抽取（4.3，0.1.0.41）
   已完成；余下为通用重采样/非整数比与 88.2 kHz 支持（4.3）、SBC bitpool 用满对端能力（4.4）、
   AVRCP 绝对音量（4.2，根因已定位、路线 A 已定，见 `avrcp-review-2026-12-21.md`）。
4. **最后产品化与能力扩展**：编解码器抽象层与 AAC/aptX（4.1）、AVRCP 绝对音量（4.2）、
   APO/sysfx 与 WMI/WPP（4.5）、安装器/服务/许可/签名/ARM64（2.1–2.3）、
   兼容性测试矩阵与 CI（2.4 / 5.1）。

---

*方法：逐文件复核当前源码与构建产物，对照完整 A2DP Source 能力面与公开规范；状态标注随 P1 与 LHDC V5 的实现更新。*
