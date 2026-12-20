# 审核问题修复报告 — 2026-10-24

本文供**第三方审核**使用：它逐条说明 `docs/code-review-2026-10-24.md` 中每一条
问题的处理方式、改动位置和判定依据。审核者不需要相信本文，按"核对方法"一列
直接读代码即可验证。

## 0. 仓库状态与如何取代码

- 仓库根：`D:\Documents\EnhancedA2dpDriver`，已 `git init`，当前提交：
  - `37803fd` Initial import（包含全部代码，**包括本次修复后的版本**）
  - `557760d` submodule 忽略规则
  - `397a1ca` 审核修复的文档（HANDOFF / 审核报告）
  - 以及本文件所在提交
- **注意（对审核很重要）**：仓库是在修复**之后**才建立的，所以 git 历史里看不到
  "修复前 → 修复后" 的 diff。修复前的状态由审核报告正文（引用旧行号）记录；
  审核者应把本文的"改动"一列当作声明，直接在当前代码里验证。
- vendored 库是 submodule（`third_party/libldac` @ `eeee1a3`），不含在本文审核范围内。
- 构建/测试命令见 §4。

## 1. A 类（正确性/健壮性）

### A1. 通知事件链表数据竞争

- **原问题**：`RegisterNotificationEvent` / `UnregisterNotificationEvent` 在不持
  `m_PositionLock` 的情况下增删 `m_NotificationList`；`TimerCallback` 在
  DISPATCH_LEVEL 持锁遍历同一链表。
- **改动**（`driver/MiniportWaveRT.cpp`）：
  - 两个函数现在都在 `KeAcquireSpinLock(&m_PositionLock, &oldIrql)` 内做遍历、
    重复检查、插入/摘除；摘下节点后先释放锁再 `ExFreePoolWithTag`（释放可能
    block，不能在 DISPATCH 锁内做）。
  - `RegisterNotificationEvent` 的池分配移到锁**外**（避免持自旋锁分配内存），
    锁内只做"查重 + 插入"；重复时释放锁后立即释放刚分配的节点。
  - 析构路径不变：先 `ExDeleteTimer(timer, TRUE, TRUE, NULL)`（取消并等待回调
    结束）再清空链表，因此析构与 DPC 不会相遇。
- **核对方法**：读 `RegisterNotificationEvent`（约 231 行）与
  `UnregisterNotificationEvent`（约 283 行），确认所有 `InsertTailList` /
  `RemoveEntryList` / 链表遍历都在 `m_PositionLock` 内；确认
  `ExFreePoolWithTag` 在 `KeReleaseSpinLock` 之后。再看 `TimerCallback`
  （602 行起，锁在 622 行获取）确认它持同一把锁遍历。

### A2. 格式校验过松导致内核除零

- **原问题**：`IsFormatSupported` 只比较声道数/采样率/位深；`nBlockAlign == 0`
  或 `nAvgBytesPerSec == 0` 的畸形 WAVEFORMATEX 能通过，随后在
  `bufferDurationMs`（除 `m_ulDmaMovementRate`）与
  `RequestedSize % nBlockAlign` 两处除零 → bugcheck。
- **改动**：
  1. `driver/MiniportWaveRT.cpp::IsFormatSupported`（约 753 行）新增：
     - 拒绝 `nChannels == 0`、`nSamplesPerSec == 0`、`wBitsPerSample == 0`、
       `wBitsPerSample % 8 != 0`；
     - 要求 `nBlockAlign == nChannels * (wBitsPerSample / 8)`；
     - 要求 `nAvgBytesPerSec == nSamplesPerSec * nBlockAlign`。
  2. 防御性判零（不依赖调用路径先做校验）：
     - `CMiniportWaveRTStream::Init`（约 112 行）：`m_ulDmaMovementRate == 0 ||
       nBlockAlign == 0` → `STATUS_INVALID_PARAMETER`；
     - `AllocateBufferWithNotification`（约 201 行）：`m_ulDmaMovementRate == 0`
       → 直接返回；
     - `AllocateAudioBuffer`（约 400 行）：`m_pWfExt == NULL ||
       nBlockAlign == 0` → 返回失败，再做取模。
- **核对方法**：读上述三处；确认所有除法/取模前都有非零前提。注意
  `driver/Tables.h` 声明了 **4** 个格式（44.1/48 kHz × 单声道/立体声，均为
  16 位），四个都满足新增等式（例如立体声 44.1k：`nAvgBytesPerSec = 176400 =
  44100 * 4`、`nBlockAlign = 4`），正常客户端不会被误拒。
- **已知边界**：本端点只支持 16 位 PCM（`Tables.h`），`wBitsPerSample % 8`
  检查对 24-in-32 之类容器格式会拒绝——这是有意的，该格式本就未在
  `g_EadWaveFormats` 中声明。

### A3. AVDTP 响应匹配忽略事务标签

- **原问题**：`RequestResponse` 只匹配 signal id + 消息类型，不比对
  transaction label。
- **改动**：`driver/A2dpSession.h` 与 `.cpp` 的 `RequestResponse` 增加
  `_In_ uint8_t ExpectedTl` 参数；匹配条件改为
  `signal == ExpectedSignal && tl == ExpectedTl &&` 消息类型为 ACCEPT/REJECT。
  五个调用点（DISCOVER / GET_CAPABILITIES / SET_CONFIGURATION / OPEN / START）
  都传入 `m_Tl`，即构造该命令时使用的事务标签。
- **核对方法**：读 `driver/A2dpSession.cpp` 约 585–640 行的匹配条件，以及
  5 个 `RequestResponse(...)` 调用点——签名是
  `RequestResponse(ExpectedSignal, ExpectedTl, Command, …)`，调用处第二个实参
  应为 `m_Tl`。

### A4. `Stop()` 可能永久挂在卡住的 BRB 上

- **原问题**：`SubmitBrb` 超时后无限等待（理由正确：不能释放端口可能仍在使用的
  IRP/BRB），于是 `Stop()` → 等线程 → 线程等 IRP 的链条会永久阻塞。
- **改动**：
  - `driver/BthTransport.h/.cpp` 新增在飞 IRP 登记：
    `m_PendingLock`（KSPIN_LOCK）、`m_PendingIrp`、`m_CancelRequested`。
  - `SubmitBrb`：提交前在锁内登记 `m_PendingIrp = irp` 并读取
    `m_CancelRequested`；若此前已请求取消，在 `IoCallDriver` 之后立即
    `IoCancelIrp`；等待结束后、`IoFreeIrp` **之前**在锁内把 `m_PendingIrp`
    置空（这是防止"取消已释放 IRP"的关键顺序）。
  - `CancelPending()`：在**同一把锁**内设置 `m_CancelRequested = TRUE` 并对
    当前 IRP 调 `IoCancelIrp`。锁保证取消与 `SubmitBrb` 的摘除互斥，因此
    不会出现"指针已失效但仍被取消"。
  - `CA2dpSession::Stop()` 在等待线程之前调用 `m_Transport->CancelPending()`。
- **为什么没有在超时时取消**：旧代码在超时路径取消并释放，存在端口未完成时
  的 use-after-free 窗口（M1 四次崩溃的同类问题）。现在的规则是：超时只记录，
  继续等；只有 teardown（`CancelPending`）才取消。取消由 I/O 管理器保证把 IRP
  以 `STATUS_CANCELLED` 完成（bthddi.h 的错误码表列出该状态），从而唤醒
  等待者。
- **核对方法**：
  1. `BthTransport.cpp` 约 205–270 行：登记的加锁位置、`cancelNow` 的用法、
     摘除在 `IoFreeIrp` 之前；
  2. `CancelPending`（约 271 行）：锁内 `IoCancelIrp`；
  3. `A2dpSession.cpp` 约 231 行：`Stop()` 先 `CancelPending` 再等线程。
- **已知限制**：若端口在收到取消后仍永不完成该 IRP，线程仍会等待——这是端口
  违约，此时没有任何安全的替代动作（释放即 UAF）。取消是 I/O 管理器提供的
  正规通道，不是绕过。

## 2. B 类

| # | 处理 |
|---|---|
| B5 miniport 弱引用 adapter common | **未改**，按审核建议留到泵里程碑：届时 stream 需要反向访问 session/编码器，同时把 `Init` 改为 `AddRef`、析构 `Release`（sysvad 模式）。当前没有代码在 Init 之后解引用该指针，风险仍是有界的 |
| B6 对端地址字节序 | **代码不动**，硬件验证项。`-diag` 构建把解析结果写入 `M2Info0`（低 32 位）与 `M2Info1`（高 16 位）；上机第一步是把它与耳机实际 MAC 对照。解析器（`BthTransport.cpp::GetPeerAddress`）接受 12 个十六进制位、忽略分隔符，按字面顺序组成 48 位地址 |
| B7 空闲循环丢弃对端命令 | **已修**：`A2dpSession.cpp` 空闲循环现在按类型应答——`DELAY_REPORT` → `RESPONSE_ACCEPT`（回显同一 TL 与 signal id）；其余未知命令 → `GENERAL_REJECT`（header 的 signal 字段携带被拒命令的 id，AVDTP 1.3 §8.4）；对端 `CLOSE` → `RESPONSE_ACCEPT` 后退出，且 teardown 不再重复发 CLOSE；对端 `ABORT` 无应答（协议如此），直接退出 |
| B8 `/GS-` | **已修**：`driver/build-driver.bat` 的 `KFLAGS` 去掉 `/GS-`；因为链接行本来就有 `bufferoverflowk.lib`，去掉后直接链接通过，内核栈保护现在是真实的。`avdtp.c` 的内核编译检查行原本就没有 `/GS-` |
| B9 INF WPP 参数 | **已修**：`driver/EadA2dp.inf` 删除了 `[EadA2dp_ServiceInstall]` 的 `AddReg` 与空的/无效的 `[EadA2dp_ServiceInstall_AddReg]`；原处留注释说明驱动用 DbgPrint、要接 WPP 时连代码一起加 |

## 3. C 类

| # | 处理 |
|---|---|
| C10 | `include/sbc.h` 注释改为"10·M-tap（M=4 时 40 taps，M=8 时 80 taps）"；同时删除"表尚未填写、缺符号即链接失败"的过时段落（表已转录并通过 `test/sbc_test.c` 验证） |
| C11 | `A2dpSession::Run` 用 `streaming` / `m_Configured`（新增成员）/ `peerClosed` 三个状态决定 teardown：已 START → `CLOSE`；已配置未 START → `ABORT`；对端已关 → 什么都不发。不再无条件把 status 覆盖为 SUCCESS |
| C12 | 线程不再记录 `EAD_DIAG_SESSION_START`；该阶段只由 `CAdapterCommon::StartBluetooth` 在线程创建前后记录（覆盖创建失败） |
| C13 | `CA2dpBthTransport` 新增 `m_Peer`，`OpenChannel` 时记下；`CloseChannel` / `Send` / `Receive` 的 BRB 都填真实地址，不再传 0 |
| C14 | `README.md` 许可表述改为"可以静态链接进任何许可形态的驱动（包括专有）"，并写明**项目许可未定**、来源干净是为了保留许可选择权 |

## 4. 验证（审核者可复跑）

全部在 `D:\Documents\EnhancedA2dpDriver` 下：

```bat
driver\build-driver.bat          :: 生产构建；期望 [OK] built ...sys，/W4 无警告
driver\build-driver.bat -diag    :: 诊断构建；同样应通过
driver\build-analyze.bat         :: /analyze，覆盖全部 8 个编译单元，逐文件检查 errorlevel
test\build-harness.bat && test\build\avdtp_ldac_test.exe   :: 期望 "all checks passed (0 failing checks)"
build\sbc_test.exe               :: 期望 "all round-trip checks passed"（六配置，增益≈1.0000）
build\a2dp_media_test.exe        :: 期望 "all media packet checks passed"
```

2026-10-24 的实际结果：生产构建与 `-diag` 构建均 `[OK]`、/W4 零警告；
`build-analyze.bat` 对 8 个编译单元全部通过，**项目文件零告警**（仅剩 wdm.h
的批注噪声）；三个用户态测试全部通过；`driver\build\EadA2dp.sys` 为生产版本。

> **更正（审核后）**：本报告最初写的 `/analyze` 结论在当时是空洞为真——
> `build-analyze2.bat` 的包含路径写错，`A2dpSession.cpp` 根本没有编译成功，
> 而脚本又无条件 `exit /b 0` 掩盖了失败。现脚本已修（见 §6 F2），上面的
> 结论是修正后实测的。

**这些修复没有被自动化测试覆盖**（A1/A2/A3/A4/B7 都是内核路径，无法在用户态
单测）。验证方式是代码阅读 + 构建 + 既有测试回归。审核者若认为某条需要更强的
证据（例如 A4 的取消时序），可以在 VM 上用 Driver Verifier + 定向注入（让某个
BRB 永不完成）做动态验证——但那需要额外的测试驱动，不在本次范围内。

## 5. 给审核者的检查清单

1. 每个 A 项按"核对方法"读对应函数，确认陈述与代码一致。
2. 特别检查 A4 的加锁顺序：`m_PendingIrp` 的登记/摘除/取消是否都在
   `m_PendingLock` 下，且摘除严格发生在 `IoFreeIrp` 之前。
3. 检查 A2 是否有任何残留的除法/取模在未校验的字段上（搜索 `/`、`%` 与
   `nAvgBytesPerSec`、`nBlockAlign`）。
4. 检查 B7 的 `GENERAL_REJECT` 头是否与 AVDTP 1.3 §8.4 的格式一致
   （octet1 = 被拒命令的 signal id，消息类型位 = 01）。
5. 检查 C11 的分支是否覆盖三种退出：正常 STOP、协商失败、对端关闭。
6. 若发现本文陈述与代码不符，以代码为准——这本身就是需要修的缺陷。

## 6. 对 `docs/fix-audit-2026-10-24.md`（第三方复审）的回应

复审对 14 项修复的判定是"全部正确实现"，同时提出 9 条新发现。逐条处理如下，
其中 F1 和 F2 是真问题，F2 还推翻了我原报告里的一个验证声明。

| 复审项 | 处理 |
|---|---|
| **F1 对端 ABORT 不应答** | **属实，已修。** 规范 `avdtp13.txt` §8.16.2（3642-3643 行）原文："AVDTP_ABORT_RSP is sent on acknowledgment of an AVDTP_ABORT_CMD in case it contains a valid SEID. If an AVDTP_ABORT_CMD contains an invalid SEID, no response shall be sent." 当前实现改为：CLOSE 与 ABORT 都先取命令体第一个 octet 的 SEID（bits 7-2），合法（1..62）时回 `RESPONSE_ACCEPT`（signal id 回显原命令），非法则沉默；ABORT 在 IDLE 状态同样应答（§8.16.2 与 §8.18）。`driver/A2dpSession.cpp` 空闲循环的 teardown 分支 |
| **F2 analyze 脚本路径错误、吞掉失败** | **属实，是我的过程错误，已修。** 原 `build-analyze2.bat` 用 `/I"..\..\include"`（从 `driver\` 解析到不存在的 `EnhancedA2dpDriver\include`），`A2dpSession.cpp` 以 `C1083` 失败；脚本末尾无条件 `exit /b 0` 掩盖了它，而我当时的 grep 又只匹配 `.cpp(`（报错行是 `A2dpSession.h(31): fatal error`），于是漏检。**已删除 `build-analyze2.bat`**，把 `build-analyze.bat` 扩成唯一脚本：正确包含路径 `/I"..\include"`、覆盖全部 8 个编译单元、每个 `cl` 检查 `errorlevel` 并在失败时 `exit /b 1`、去掉 `/GS-` |
| **F3 ThreadEntry 缺注解** | **已修。** `_Function_class_(KSTART_ROUTINE)` 加到声明与定义（只加声明会触发 C28252 不一致） |
| **F4 sbc.h 残留句** | **已修。** "缺符号即链接失败更好"改为"表已转录并验证，规则保留给下一张表" |
| **F5 Tables.h 格式数写错** | **属实，已更正。** `g_EadWaveFormats` 是 **4** 个（44.1/48 kHz × mono/stereo），全部满足新增等式；§1 A2 的措辞已改 |
| **F6 analyze 脚本残留 `/GS-`** | **已随 F2 去掉**（分析应与生产构建使用相同的代码生成） |
| **F7 `m_CancelRequested` 单向置位** | **已加注释。** 写明"若在同一 transport 上重启 session，必须先在锁内复位，否则后续每个 BRB 一提交就被取消" |
| **F8 匹配块缩进** | **已修** |
| **F9 GENERAL_REJECT 适用范围** | **接受为已知偏差，暂不改。** §8.18 的 General Reject 严格用于无效 Signal Identifier；合法但不支持的 signal 应回 RESPONSE_REJECT + 错误码（如 0x19 NOT_SUPPORTED_COMMAND）。当前 source 端只会收到 DELAY_REPORT（已回 ACCEPT），该分支实际不可达；留待上机后按对端真实行为决定是否细分。**这是有意的取舍，不是遗漏。** |

**额外的（复审未列、但脚本修好后 /analyze 真正覆盖才暴露的）**：`PnpHandler` 缺
`_Function_class_(DRIVER_DISPATCH)`、`TimerCallback` 缺 `_Function_class_(EXT_CALLBACK)`、
四个 `NonDelegatingQueryInterface` 定义用 `_Out_` 而 `stdunk.h` 声明是
`_COM_Outptr_`（C28252）、`operator new` 的 C28160（分析器看不到调用点的
`POOL_FLAG_NON_PAGED`）。前三项已按正确注解修掉；最后一项用带理由的
`#pragma warning(suppress: 28160)` 抑制在分配点。**现在 8 个编译单元在 /analyze
下项目文件零告警**（只剩 wdm.h/ntddk.h 自带的批注噪声）。
