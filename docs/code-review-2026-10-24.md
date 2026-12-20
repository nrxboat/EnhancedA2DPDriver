# EadA2dp 代码审核报告 — 2026-10-24

全量代码审核。审核对象为 `EadA2dp` 下全部自研代码，逐行阅读，不含
`third_party/libldac`（外部库）和 `_tools/`（参考资料）。

## 审核范围

| 目录 | 内容 | 行数 |
|---|---|---|
| `driver/` | 内核驱动（Adapter、WaveRT/Topology 小端口、A2dpSession、BthTransport、BthDiag、Tables、INF） | ~4600 |
| `src/` | 便携协议/编解码库（sbc_encoder、sbc_tables、avdtp、a2dp_media） | ~2100 |
| `include/` | 对外头文件（sbc.h、avdtp.h、a2dp_media.h） | ~710 |
| `test/` | 用户态测试（独立解码器、字节向量、媒体打包） | ~1700 |

审核时的项目状态：M1 已在硬件上通过（2026-10-23）；SBC 编码器往返验证通过
（2026-10-24）；BRB/L2CAP + AVDTP 会话（M2a）已写完、可编译链接，**尚未上机**。

## 总体结论

**质量明显高于业余驱动项目的水准，也高于多数商业代码。** 架构判断（PortCls/WaveRT、
session 与 miniport 分层、协议层纯 C 可移植、诊断编译开关）全部正确；内核基本功扎实；
文档和测试的诚实度罕见地高。发现的问题里没有架构级错误，只有一个真正的并发 bug
（A1）和一个可触发 bugcheck 的输入校验缺口（A2），修复量都在十几行的级别。
**四个 A 类问题全部落在"上机那天才会暴露、暴露时最难排查"的类别里，建议 M2 上机前
一并修掉。**

## 做得好的地方

值得保持、且不常见于一般工程的做法：

1. **注释写"为什么"而不是"是什么"，且带出处。** 每个反直觉决定都有来源：内核
   `IID_IUnknown ≠ COM 标准`（`driver/EadA2dp.h:34`）、CUnknown 构造后引用计数
   为零导致 M1 的四次崩溃（`driver/Adapter.cpp:191`）、BRB 超时后为什么只能等不能取消
   （`driver/BthTransport.cpp:214`）、INF 用 `EP\0` 而非微软自用的 `MSEP\n`
   （`driver/EadA2dp.inf:130`）。
2. **错误历史写进代码，并用测试向量锁住。** `include/avdtp.h` 记录了三次曾经写错的
   字节布局（service category 打包 18-23 行、采样率掩码复用 183-187 行、vendor ID
   端序 272-276 行），每次都指向 `test/avdtp_ldac_test.c` 的字面向量。"bug → 向量 →
   回归锁"的闭环是成熟工程的做法。
3. **测试方法论正确。** `test/sbc_test.c` 的解码器独立按规范另写（不是编码器镜像）；
   测试向量用对端真实通告的字节（微软 sysvad 的 SBC 值、Sony 文档的 LDAC 字节）；
   并明确写出测试抓不到什么（双方共享的约定错误）。自洽往返只证明两边一致，字面向量
   才证明符合线格式——这个认识是对的。
4. **内核基本功。** `PAGED_CODE` 全覆盖、`ExAllocatePool2` + 池标签、位置引擎只做
   QPC 增量换算并带两级小数进位（`driver/MiniportWaveRT.cpp:436`，教科书级正确）、
   `PnpLockDown=1`、发内部 IOCTL 前校验 `DO_BUS_ENUMERATED_DEVICE`
   （`driver/BthTransport.cpp:119`）、BRB 完成后同时检查 NT 状态和蓝牙层状态
   （`driver/BthTransport.cpp:230`）。
5. **来源边界有物理隔离。** 规范数据表单独放 `src/sbc_tables.c`，`include/sbc.h:23`
   明确写了"缺符号链接失败，好过猜一张表解码成噪音"。QMF 矩阵系数注明是公式求值而非
   抄录，属于规范声明的公式，来源推理成立。
6. **便携层设计。** `src/` 纯 C、零分配、无运行时依赖，avdtp.c 已在内核模式编译进
   .sys；`extern "C"` 守卫解决 C++ 驱动调用 C 协议层的链接问题。
7. **状态追踪诚实。** `HANDOFF.md` 的状态表逐项区分"已验证"与"已写完未上机"；INF 的
   硬件 ID 结论标注了"对活动设备树实测，不是假设"。

## 问题清单

严重度：**A** = 正确性/健壮性缺陷，建议 M2 上机前修复；**B** = 设计/前瞻问题；
**C** = 小问题。

### A1. 通知事件链表数据竞争（唯一的并发 bug）

- **位置**：`driver/MiniportWaveRT.cpp:220-283`（Register/UnregisterNotificationEvent）
  vs `driver/MiniportWaveRT.cpp:619-626`（TimerCallback 遍历）。
- **问题**：Register/Unregister 在**不持 `m_PositionLock`** 的情况下增删
  `m_NotificationList`；TimerCallback 在 DISPATCH_LEVEL 持锁遍历同一条链表。任何 KS
  客户端在流 RUN 状态下注册/注销通知事件（KS 属性随时可调），即与 DPC 竞争。
- **影响**：链表损坏或 use-after-free → bugcheck。WASAPI 正常流程在 RUN 前注册，
  但正确性不应依赖客户端行为。
- **修复**：两个方法里也拿 `m_PositionLock`（PASSIVE 下开销可忽略）。约 15 行。

### A2. 格式校验过松，可触发除零 bugcheck

- **位置**：`driver/MiniportWaveRT.cpp:721-755`（IsFormatSupported）；除法在
  `:203`（`bufferDurationMs` 除以 `m_ulDmaMovementRate`）和 `:374`（`RequestedSize %
  nBlockAlign`）。
- **问题**：IsFormatSupported 只比较声道数/采样率/位深，不校验 `nBlockAlign` 与
  `nAvgBytesPerSec`。畸形格式（三个字段匹配但 `nBlockAlign=0` 或
  `nAvgBytesPerSec=0`）能通过引脚范围检查，随后两处除零。
- **影响**：内核除零 = bugcheck。不需要恶意客户端，一个写错格式的应用即可。
- **修复**：IsFormatSupported 增加
  `nBlockAlign == nChannels * wBitsPerSample / 8`（非零）且
  `nAvgBytesPerSec == nSamplesPerSec * nBlockAlign`。约 10 行。

### A3. AVDTP 响应匹配忽略事务标签

- **位置**：`driver/A2dpSession.cpp:575-578`（RequestResponse）。
- **问题**：只匹配 signal id 和消息类型，不比对 transaction label；AVDTP 规范要求按
  TL 配对。迟到的旧响应或对端重发可能被当成当前命令的应答。
- **影响**：当前顺序请求流程下概率低，但 M2 上机遇到慢对端/乱序时恰好会出诡异问题，
  排查成本最高。
- **修复**：把命令的 TL 传入并比对。约 5 行。

### A4. `Stop()` 可能永久挂死在卡住的 BRB 上

- **位置**：`driver/BthTransport.cpp:206-226`（SubmitBrb 超时后无限等待，理由正确——
  放弃 IRP 即日后的 use-after-free）；`driver/A2dpSession.cpp:215-229`（Stop 等线程）。
- **问题**：BTHPORT 一旦卡死，Stop → 等线程 → 线程等 IRP，链条全阻塞。
- **影响**：拔设备/卸载驱动挂死，只能重启。
- **修复**：transport 记住 in-flight 的 IRP，Stop 路径 `IoCancelIrp`——这是内部 IOCTL
  的正规取消通道。工作量中等。

### B5. miniport 对 adapter common 的弱引用（泵落地时必须处理）

- **位置**：`driver/MiniportWaveRT.h:152`。
- **现状**：`m_pAdapterCommon` 弱引用。目前安全：Init 后无人解引用，且 PortCls 的电源
  注册持有引用。但"Init 之后不许用"是隐式约束。
- **前瞻**：音频泵里程碑需要 stream 反向访问 session/编码器，恰好打破该约束。届时改为
  sysvad 模式（Init 里 `AddRef`、析构里 `Release`），一次性消掉这类生命周期问题。

### B6. `GetPeerAddress` 字节序未被硬件验证

- **位置**：`driver/BthTransport.cpp:286-348`。
- `DEVPKEY_Bluetooth_DeviceAddress` 在不同文档版本里被描述为 reverse byte order。若解析
  结果字节翻转，第一条 `BRB_L2CA_OPEN_CHANNEL` 即蓝牙层失败。-diag 构建已记录解析出的
  地址（`M2Info0/1`）。**列入 M2 上机检查清单第一项：核对 diag 地址与耳机实际 MAC。**

### B7. 空闲循环丢弃对端命令且不回应

- **位置**：`driver/A2dpSession.cpp:338-361`。
- 耳机主动发来的 command（如 DELAY_REPORT）被静默吞掉；严格的 sink 可能因此中止会话。
  上机前：未知命令回 GENERAL_REJECT，DELAY_REPORT 回 ACCEPT。

### B8. 构建使用 `/GS-`

- **位置**：`driver/build-driver.bat`（KFLAGS）。
- avdtp.c 在内核态解析配对设备（不完全可信）发来的字节。手工边界检查已写全（好），
  但 x64 内核 GS 开销低，且 `bufferoverflowk.lib` 已链接（当前是死重）。建议去掉
  `/GS-`，作便宜的纵深防御。

### B9. INF 注册 WPP 参数，驱动却用 `DbgPrint`

- **位置**：`driver/EadA2dp.inf:153-155` vs `driver/EadA2dp.h:47`。
- 二选一：接上 WPP（INF 已备好；free 构建中 DbgPrint 常开、污染全局日志且有开销），
  或删除 INF 的 Parameters 两行。

### C 类小问题

| # | 位置 | 问题 |
|---|---|---|
| C10 | `include/sbc.h:14` | 注释说 "32-tap polyphase"，原型实际 40/80 taps（10·M）。陈旧注释。 |
| C11 | `driver/A2dpSession.cpp:363` | 空闲循环退出后 `status = STATUS_SUCCESS` 无条件覆盖，拆链永远走 CLOSE 不走 ABORT。观感问题。 |
| C12 | `driver/Adapter.cpp:450` + `A2dpSession.cpp:283` | `EAD_DIAG_SESSION_START` 记录了两次。 |
| C13 | `driver/BthTransport.cpp:458` | CloseChannel 传 `BtAddress=0`，in-box 栈按 handle 解析没问题，但 BRB 文档期望地址；既然将来要多对端，不如现在就按 channel 存下。 |
| C14 | `README.md` 编解码器表格 | "可以直接链接进**闭源**驱动"——项目许可未定（见 HANDOFF §1），建议改为"Apache-2.0 允许静态链接进任何许可形态的驱动（包括专有）"，保留选择权。 |

## 非代码问题：没有版本控制

`D:\Documents\EnhancedA2dpDriver` 不是 git 仓库。对一般项目这是卫生问题；对这个项目是实质风险：
**来源边界的证明、每行代码的来源、许可未定状态下的贡献追溯，全部依赖能拿出历史。**
建议立即 `git init` 并做首次提交；`.gitignore` 排除 `build/`、`*.sys`、`*.cat`、
本地参考/证据目录（不进入版本库）。

## 行动清单（按优先级）

1. `git init` + 首次提交（一分钟，先做）。
2. 修 A1、A2、A3（合计 ~30 行改动 + 回归构建）。
3. 修 A4（IRP 取消，中等）。
4. M2 上机检查清单：
   - 核对 -diag 记录的 peer 地址与耳机实际 MAC（B6）；
   - 对端命令有应答（B7）；
   - A1–A4 已合入。
5. 顺手项：B8（去 `/GS-`）、B9（WPP 二选一）、C10–C14。
6. 泵里程碑开工时：处理 B5（miniport 强引用 adapter common）。

## 附：本次审核确认无误的关键路径

以下路径逐行核对过，未发现问题，列出以供后续审核跳过：

- 引用计数流：`NewStream`（创建/失败/移交）、`InstallSubdevice` 的端口指针发放、
  `StartDevice` 的 creator `AddRef` 与错误路径回滚（`driver/Adapter.cpp:185-281`）。
- 关停顺序：session 先于 transport（`driver/Adapter.cpp:463-480`）；session 线程先于
  transport `Uninitialize`。
- SBC 位分配两个循环与规范 12.6.3 伪代码逐句一致；帧长/比特率公式含正确的四舍五入；
  非字节对齐配置在 `sbc_init` 和协商端（`EadBitpoolByteAligned`）双侧拒绝，逻辑一致。
- 媒体打包分片头 F/S/L 语义与 Figure 4.3 一致（count = 剩余分片数）；RTP 头字节序、
  seq/timestamp 推进正确。
- CRC-8 覆盖范围（header + join/RFA + scale factors）、初值 0x0F、生成多项式 0x1D。
- 协商配置选择：偏好掩码顺序、bitpool 夹取与 ±delta 字节对齐搜索、min>max 畸形输入
  安全失败。
- 位置/通知时钟分离（position 时钟 vs DPC 间隔时钟各自带进位）、STOP 重置、RUN 重播种、
  pause 不计入播放时间。
- BRB 双状态检查（NT + 蓝牙层）、`ACL_SHORT_TRANSFER_OK` 接收语义、写路径短写检查。

---
*审核方法：全部自研代码逐行阅读；结论基于规范引用（AVDTP 1.3 / A2DP 1.3.2 附录 B /
WDK bthddi.h / sysvad 样例）与代码本身，未做动态验证。A1/A2 的触发条件分析见各条目。*

## 处理结果（2026-10-24，审核后当天）

逐条核实后全部属实；处理如下。改动后 `build-driver.bat`（生产与 `-diag` 两种）、
`/analyze`、三个用户态测试均重新跑过，全绿。

| # | 处理 | 位置 |
|---|---|---|
| A1 | **已修** — Register/Unregister 在 `m_PositionLock` 下遍历/插入/摘除；分配移到锁外；重复检查在锁内 | `driver/MiniportWaveRT.cpp` |
| A2 | **已修** — `IsFormatSupported` 校验 `nBlockAlign == nChannels*wBitsPerSample/8` 与 `nAvgBytesPerSec == nSamplesPerSec*nBlockAlign`，并加了三处防御性判零（Init / AllocateAudioBuffer / AllocateBufferWithNotification），不再依赖调用路径先做校验 | `driver/MiniportWaveRT.cpp` |
| A3 | **已修** — `RequestResponse` 增加 `ExpectedTl` 参数并与响应的事务标签比对 | `driver/A2dpSession.cpp` |
| A4 | **已修** — transport 在锁下登记在飞 IRP，`CancelPending()` 在锁下取消（与 `SubmitBrb` 的摘除互斥，避免取消已释放的 IRP）；`Stop()` 在等线程前调用它 | `driver/BthTransport.cpp` / `A2dpSession.cpp` |
| B5 | **推迟**（如审核建议）——泵里程碑改为 sysvad 式强引用 | — |
| B6 | **待上机**——`-diag` 的 `M2Info0/1` 已记录解析地址；列为上机检查清单第一项 | — |
| B7 | **已修** — 空闲循环对所有命令应答：DELAY_REPORT → ACCEPT，未知命令 → GENERAL_REJECT（携带原 signal id），对端 CLOSE → ACCEPT 后退出且不再重复发 CLOSE | `driver/A2dpSession.cpp` |
| B8 | **已修** — 去掉 `/GS-`；`bufferoverflowk.lib` 已在链接行，构建通过 | `driver/build-driver.bat` |
| B9 | **已修** — 删除 INF 中未使用的 WPP `Parameters` 注册（驱动用 DbgPrint） | `driver/EadA2dp.inf` |
| C10 | **已修** — 注释改为 10·M taps，并删掉"表尚未填写"的过时说明 | `include/sbc.h` |
| C11 | **已修** — 用 `streaming`/`m_Configured`/`peerClosed` 决定 CLOSE 还是 ABORT，不再无条件覆盖 status | `driver/A2dpSession.cpp` |
| C12 | **已修** — 线程不再重复记录 SESSION_START（由 adapter 记录，覆盖线程创建失败） | `driver/A2dpSession.cpp` |
| C13 | **已修** — transport 在 OpenChannel 记下 peer，Send/Receive/Close 的 BRB 都填真实地址 | `driver/BthTransport.cpp` |
| C14 | **已修** — README 改为"任何许可形态的驱动（包括专有）"，并写明项目许可未定 | `README.md` |

**版本控制**：已在 `D:\Documents\EnhancedA2dpDriver` 执行 `git init` 并建立首次提交。`.gitignore`
排除 `_tools/`（本地参考/分析材料与规范副本）、`build/` 产物、`*.pfx`（私钥）与 `*.cer`。
vendored 库（`third_party/libldac`）以 submodule
形式固定到原上游提交，而非把工作副本塞进仓库。提交身份暂用仓库内占位符
（`EAD Dev <dev@localhost>`）——如需换成本人身份：`git config user.name/user.email`
后 `git commit --amend --reset-author`。

**给第三方审核的详细报告**：`docs/fix-report-2026-10-24.md`（逐条的改动位置、
核对方法、验证命令，以及"哪些结论没有自动化测试覆盖"的说明）。注意仓库是在修复
之后才建立的，历史里没有"修复前 → 修复后"的 diff；审核者应把该报告的陈述当作
待验证的声明，直接对照当前代码。

