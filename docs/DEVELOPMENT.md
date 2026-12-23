# Enhanced A2DP Driver (EAD) — 一个独立实现的 Windows A2DP 源驱动

> **开发者文档（2026-12-23 更新）**：面向用户的安装、功能和已知限制请看根目录
> [`README.md`](../README.md)。本文保留项目架构、构建、签名路径与开发里程碑。
> 当前工程版本为 **0.1.0.112**（测试签名运行于开发机；正式签名方案暂搁置）。

用公开规范与公开资料实现 Windows 蓝牙 A2DP 源（Source）驱动，让 Windows 能用上比 SBC 更好的
蓝牙音频编解码器。

**本项目是面向互操作性的独立实现，不是对任何商业产品的破解或再分发。** 协议常量与结构来自
Bluetooth SIG 公开规范（A2DP 1.3.2/1.4、AVDTP 1.3、SBC 附录 B 等）、Microsoft 公开文档与
WDK 头文件；LDAC 编码器使用 Apache-2.0 的 `libldac`；LHDC V5 编码器使用 Apache-2.0 的
`WillyBilly06/LHDC-V5-Encoder`（AOSP Rust 实现的 C99 移植，`lhdcv5_fft.c` 另含 KISS FFT
BSD-3-Clause）；PortCls/WaveRT 端点骨架参考 Microsoft `Windows-driver-samples` 的 `sysvad`
示例（MIT）。代码中不含从第三方实现复制或提取的代码、数据表或常量。

---

## 一、先讲清楚范围：哪些编解码器"能做"，哪些"做不了"

这是这个项目最重要的约束，而且**它首先是工程约束，其次才是授权约束**：

| 编解码器 | 可用实现 | 许可 | 结论 |
|---|---|---|---|
| **SBC** | 规范即为实现依据（A2DP 附录 B） | 规范自带，无授权 | **自己实现**（A2DP 强制要求，必须有） |
| **LDAC** | **`libldac`（Sony，托管在 AOSP）** | **Apache-2.0** | **直接链接库** ✅ |
| **LC3** | `liblc3`（Google） | Apache-2.0 | 直接链接库（LE Audio 路径）✅ |
| **aptX / aptX HD** | `libfreeaptx`（源自 FFmpeg） | LGPL-2.1+ | 可链接，但注意 LGPL 与静态链接内核驱动的问题 ⚠️ |
| **AAC-LC** | FFmpeg / fdk-aac | LGPL-2.1+ / 非自由 | ⚠️ |
| **aptX LL（低延迟）** | 无 | — | ❌ 无公开实现 |
| **LHDC V5** | `WillyBilly06/LHDC-V5-Encoder`（AOSP Rust 实现的 C99 移植） | Apache-2.0 + KISS FFT BSD-3 | **已编译进驱动** ✅（需 LHDC V5 耳机验证；商业分发需评估 Savitech/HWA 授权/认证）⚠️ |

**关键点：真正没有公开实现的只有 aptX LL。** LDAC、LC3、aptX、aptX HD 都有可用的开源实现；
LDAC、LC3 和 LHDC V5 的编码器是 Apache-2.0——**可以静态链接进任何许可形态的驱动（包括专有），
只需保留版权声明**；LHDC 还涉及 Savitech/HWA 的编解码器授权/认证，商业分发前需要单独评估。本项目的许可尚未决定；使用 Apache-2.0 库不限制以后的选择，这也正是
"编解码器表只从规范取、不从别的实现抄"的原因之一：来源干净，许可条款才留得下来。
这比"自己从规范写"轻松得多，也完全合法：使用开源库是正常依赖，和复制/逆向别人的编码器实现是两回事。

（注意许可差异：Apache-2.0 可以静态链接进任何许可形态的二进制；LGPL-2.1+ 的 `libfreeaptx`、
FFmpeg 在静态链接场景下要求使用者能替换库，对内核驱动是个需要单独处理的合规问题。个人自用
无碍，要分发就得认真设计。）

如果你的耳机只支持 aptX LL 或 AAC-LC 而不支持其他任何东西，目前仍没有现成可用的改善路径。

---

## 二、核心机制

Windows 在配对蓝牙耳机时，会为耳机提供的 **A2DP AudioSink 服务**创建一个 PnP 设备节点，
硬件 ID 是：

```
BTHENUM\{0000110b-0000-1000-8000-00805f9b34fb}
```

微软自己的 A2DP 源驱动 `BthA2dp.sys` 就是绑在这个 ID 上的。**装一个声明同一个硬件 ID 的
驱动，这个设备节点的函数驱动就换成了我们的驱动。** 这就是"换驱动"的全部原理——不是运行
时替换，是让 PnP 重新做驱动选择。

```
   蓝牙耳机 ──── 配对 ────┐
                          ▼
              BTHENUM\{0000110b-…}   ← A2DP AudioSink 服务
                          │
        ┌─────────────────┴─────────────────┐
        │  PnP 驱动选择：谁赢谁绑            │
        └─────────────────┬─────────────────┘
                          ▼
                 EadA2dp.sys
                 ├─ WDM 驱动对象 + PnP
                 ├─ PortCls 音频小端口（WaveRT）
                 │   ├ Wave 过滤器      (KSCATEGORY_RENDER)
                 │   └ Topology 过滤器  (KSCATEGORY_TOPOLOGY)
                 ├─ 软件位置源（定时器/DPC 泵，非 DMA）
                 ├─ AVDTP 信令层   ← 编解码器协商在这里
                 ├─ L2CAP/AVDTP 传输（BRB 接口）
                 └─ 编解码器 (SBC 自研；LDAC 经 libldac, Apache-2.0)
```

### 驱动栈位置

和微软的 A2DP 源驱动一样，这是一个 **KS（Kernel Streaming）音频小端口 + WDMAudio 注册**
的驱动（`Include = ks.inf,wdmaudio.inf`）。它把自己呈现成一个音频**渲染端点**，所以
WASAPI / DirectSound 能直接选它、系统音量、媒体键都能用。

---

## 三、目录结构

```
EnhancedA2dpDriver/
├─ README.md                     用户版说明（功能、安装、已知限制）
├─ HANDOFF.md                    跨会话交接：现状、坑、下一步
├─ docs/                         设计、审核与历史记录（DEVELOPMENT.md 本文件）
├─ driver/
│  ├─ EadA2dp.inf               驱动安装描述（设备节点、服务注册、KS 过滤器、AVRCP stub）
│  ├─ Adapter.cpp                DriverEntry / PnP、PortCls 子设备装配、音量桥/控制设备
│  ├─ MiniportWaveRT.cpp         WaveRT 小端口 + 流（软件位置、通知定时器）
│  ├─ MiniportTopology.cpp       Topology 小端口（音量/静音/Jack 节点）
│  ├─ Tables.h                   端点广告的格式与 KSPIN 描述符
│  ├─ BthTransport.{h,cpp}       BRB / L2CAP 客户端（开通道、收发、取消、PSM server）
│  ├─ A2dpSession.{h,cpp}        AVDTP 信令会话线程（source initiator + sink acceptor）
│  ├─ AudioPump.{h,cpp}          音频泵：WaveRT 缓冲 → 编码 → 异步 TX 队列 → RTP → Send
│  ├─ AvrcpSession.{h,cpp}       AVCTP/AVRCP 会话（CT 绝对音量 + TG 媒体键/音量）
│  ├─ VhfButtons.{h,cpp}         VHF consumer HID 媒体键
│  ├─ BthDiag.{h,cpp}            仅 -diag 构建启用的寄存器诊断
│  ├─ build-driver.bat           编译发布版 / -diag 版驱动
│  ├─ build-analyze.bat          全量 /analyze 静态分析
│  ├─ sign-package.ps1           测试签名并暂存安装包
│  ├─ run-m1-test.ps1            硬件测试：prepare / observe / cleanup / status
│  └─ restore-machine.ps1        一键恢复机器（卸包、回退、关测试签名）
├─ app/
│  ├─ EadConfig/                 WinUI 3 配置应用（C# .NET 8，多设备/ABR/统计/托盘）
│  └─ build-app.bat              构建配置应用
├─ include/
│  ├─ avdtp.h / avrcp.h          AVDTP / AVCTP+AVRCP 结构、消息、编解码器能力
│  ├─ ead_ioctl.h                控制设备 IOCTL / 配置状态契约
│  ├─ sbc.h / pcm_resample.h     SBC 参数 API / 整数抽取
│  ├─ volume_taper.h             Windows 音量曲线 ↔ AVRCP 映射
│  └─ a2dp_media.h               RTP + 媒体载荷头打包接口
├─ src/
│  ├─ avdtp.c / avrcp.c          AVDTP / AVRCP 消息解析与构造
│  ├─ sbc_encoder.c / sbc_tables.c  SBC 编码器及附录 B 表
│  └─ a2dp_media.c               RTP 头 + 媒体载荷头
├─ test/                         用户态测试（sbc/a2dp_media/avdtp_ldac/avrcp/lhdc/ioctl 等）
├─ build/                        本机构建输出与临时产物（gitignore）
├─ third_party/libldac/          Sony libldac（Apache-2.0，子模块）
├─ third_party/lhdcv5/           LHDC V5 C99 编码器（Apache-2.0 + KISS FFT BSD-3，子模块）
└─ third_party/*                 其余子模块与本地素材
```

---

## 四、构建要求

**本机已装 WDK（10.0.26100），驱动可以直接构建。** 构建不依赖 WDK 的 MSBuild 集成，
`driver/build-driver.bat` 直接调用 `cl` / `link`：

```bat
cd driver
build-driver.bat            :: 发布版 EadA2dp.sys
build-driver.bat -diag      :: 带诊断寄存器的版本
build-analyze.bat           :: 全部翻译单元 /analyze（项目文件应零告警）
```

需要：

1. **Visual Studio 2026**（Community）✅
2. **Windows Driver Kit (WDK) 10.0.26100** ✅
3. **Windows SDK 10.0.26100.0**（Inf2Cat / signtool）✅

用户态测试：`build-sbc-test.bat`、`build-a2dp-media-test.bat`、`test/build-harness.bat`。

---

## 五、安装与签名（正规路径）

**这是本项目和"关掉驱动签名强制"那套做法的根本区别。** 正规路径分两级：

### 开发期：测试签名

仅用于本机开发和自测，会开启测试模式（桌面右下角有水印）：

```bat
:: 1. 生成自签名测试证书（只在本机信任）
makecert -r -pe -ss PrivateCertStore -n "CN=EAD Test" EadTest.cer

:: 2. 签名驱动
signtool sign /v /s PrivateCertStore /n "EadA2dp Test" /fd SHA256 EadA2dp.sys

:: 3. 生成并签名目录文件
inf2cat /driver:. /os:10_X64
signtool sign /v /s PrivateCertStore /n "EadA2dp Test" /fd SHA256 EadA2dp.cat

:: 4. 开启测试模式后安装
bcdedit /set testsigning on
pnputil /add-driver EadA2dp.inf /install
```

### 发布期：EV 证书 + Microsoft attestation 签名

要在别人机器上正常使用、不需要任何测试模式，走这条：

1. 从 CA 申请 **EV 代码签名证书**（组织验证，需要企业实体）
2. 注册 **Microsoft Partner Center / Hardware Dev Center** 账号
3. 对驱动做 **attestation 签名**（提交 .cab，微软回签），现在不需要过 WHQL
4. 用回签后的驱动打包发布

这条路才是"能正常用而不必关签名强制"的解法。测试模式 + 自签名根证书那是绕过，不是方案。

---

## 六、里程碑与当前状态

| 阶段 | 内容 | 状态 |
|---|---|---|
| **M1** | 驱动能在 BTHENUM 上赢得设备节点，注册出 Wave + Topology 端点 | ✅ 2026-10-23 硬件通过 |
| **M2a** | AVDTP 会话：发现 → 能力 → 配置 → OPEN → 传输通道 → START | ✅ 2026-10-24 硬件通过 |
| **M2c** | 音频泵：WaveRT 缓冲 → SBC 编码 → RTP 打包 → L2CAP 发送 | ✅ 2026-12-20 硬件出声（0.1.0.19，无破音）；0.1.0.20 补 R5 流生命周期 + 默认 JOINT_STEREO；0.1.0.22 修首次启动对齐 |
| **M3** | LDAC / LHDC V5 / AAC 等扩展编解码器 | ✅ LDAC 2026-12-20 硬件验证通过（0.1.0.23：44.1 kHz/909 kbps HQ，673 字节封包，声音正常）；✅ LHDC V5 已实现（0.1.0.31 接入，0.1.0.36 补齐 192 kHz 端点与编码器、扩展能力候选回退）；2026-12-21 在 OPPO Enco Free 4 上硬件验证：耳机能力字节仅宣告 44.1/48 kHz / 400 kbps，但实际接受 48/96/192 kHz / 1000 kbps 的扩展 SET_CONFIGURATION（24-bit PCM 输入，failed=0，稳态 199 fps，发送平均约 270–280 µs）；48/96/192 kHz 听感均正常（用户确认）；AAC 等待做 |
| **M3b** | 配置应用与控制接口：控制设备 + IOCTL（GET_STATUS/GET_CONFIG/SET_CONFIG/GET_INFO）、编码器偏好/LDAC/LHDC 质量/测试音、每秒状态轮询 | ✅ 2026-12-20 基础验证；0.1.0.38 增加 `EAD - <蓝牙设备名>` 端点命名（`IoSetDevicePropertyData` 必须传 PDO，传 FDO 会 `0xCA PNP_DETECTED_FATAL_ERROR`）、`IOCTL_EAD_GET_INFO`、按蓝牙地址独立保存/下发每台设备配置、设备下拉框、自动质量档显示实际码率（如 `400 kbps（自动）`）、首选编码器 LDAC/LHDC 同级并回退 SBC；0.1.0.39 驱动按蓝牙地址持久化每台设备配置、应用支持单实例/托盘/关闭到托盘/开机自启动；0.1.0.40 LHDC AUTO 改为从最高协商码率开始的 ABR 自动升降档；`docs/config-app.md` |
| **M3c** | 高规格端点与整数抽取（0.1.0.25/0.1.0.26/0.1.0.29/0.1.0.41）：16/24-bit × 44.1/48/96/192 kHz，流格式驱动 LDAC/LHDC/SBC 协商；流采样率高于编码采样率时按整数因子 2..8 做盒式抽取 | ✅ 2026-12-20 硬件验证通过：16-bit 96 kHz、24-bit 96 kHz / 48 kHz LDAC 990 kbps 声音正常；0.1.0.26 补齐 `DataRangeIntersection` 使 24-bit 格式可选；0.1.0.29 去掉耳机不支持的 88.2 kHz、空闲状态流格式上报和脚本健壮性修复；0.1.0.41 整数抽取硬件验证（2026-12-21）：OPPO SBC 192 kHz→48 kHz（4:1，`failed=0 fps=375`）与 96 kHz→48 kHz（2:1，`failed=0 fps=374`）、LHDC 192 kHz 原生回归（1000 kbps，`failed=0 fps=199`）、W820NB LDAC 192 kHz→96 kHz（2:1，990 kbps，`failed=0 fps=750`）；三个场景 1 kHz 测试音听感正常（用户确认）；`test/resample_test.c` 单测通过（`docs/audio-pump.md`） |
| **M4** | 低延迟调优、自适应码率、多设备并发 | 🟡 LDAC ABR 自动升降档已验证（0.1.0.27）；0.1.0.30 SBC 每包 2 帧已验证（247 字节包，SendMax 8704→217 µs，48 kHz 爆音消失）；0.1.0.42 协议完善：`GET_ALL_CAPABILITIES` 优先（回退 `GET_CAPABILITIES`）、同编解码器 `RECONFIGURE`（OPPO LHDC 48→192 kHz、W820NB LDAC 48→96 kHz 一次会话切换成功，`attempts` 不变）、`DELAY_REPORT` 解析并暴露 `SinkDelayTenthMs`（应用显示耳机报告延迟/重采样提示）；多设备并发待做 |
| **M4b** | AVRCP 媒体键 + 绝对音量（驱动内 AVCTP/AVRCP + VHF HID + 拓扑音量/静音节点） | ✅ 2026-12-21/22 W820NB 硬件验证（0.1.0.68）+ 2026-12-23 用户确认 OPPO Enco Free 4 媒体键/音量双向可用：Windows 音量条→耳机、耳机媒体键→Windows、耳机音量键→Windows 音量条均正常，停止播放约 10 s 后按键仍生效；根因：W820NB 使用 3 字节 AVCTP 头（4 字节初始命令被丢弃）、接收队列需一次唤醒排空、A2DP 流关闭导致耳机拆掉 AVCTP（空闲流保持改为 5 分钟）；详见 `docs/avrcp-review-2026-12-21.md` §8；AVRCP 标准一致性与未完成项（元数据/Browsing/通知/分片/多设备兼容等）见同文 §9 |
| **M4c** | LHDC 格式切换 + 44.1 kHz 读取提前量修复（0.1.0.69/0.1.0.70） | ✅ 2026-12-22 OPPO Enco Free 4 硬件验证：Windows 声音格式在 96/48/192/44.1 kHz 间切换后音质正常（实际配置变化改为关流并用 `SET_CONFIGURATION` 重建，不再依赖原地 `RECONFIGURE`；格式切换关闭跳过 2 s 重试退避）；泵 `lead = blockBytes/2 + frameBytes` 修复 44.1 kHz 持续 `resync`（现 `fps=183`、`resync=1`）；详见 `docs/audio-pump.md` 0.1.0.69/70 |
| **M4d** | 连接状态/端点随蓝牙实际连接变化 + 蓝牙关→开驱动重载修复（0.1.0.71–0.1.0.83） | ✅ 2026-12-22 W820NB 硬件验证：会话线程用 `BRB_ACL_GET_MODE` 轮询 ACL，把 `LinkConnected` 通过拓扑 Jack `KSPROPSETID_Jack` 的 `IsConnected` + `KSEVENT_PINCAPS_JACKINFOCHANGE` 发布给 Windows（`EAD_STATUS` 200 字节含 `LinkConnected`，配置应用重建）；耳机断电/断开后 EAD 端点变为未插入/消失。修复播放中蓝牙关→开导致 `0xC000038E STATUS_DRIVER_FAILED_PRIOR_UNLOAD` 的根因：teardown 用的 `CancelPending()` 是黏性标志，把随后的 `BRB_L2CA_CLOSE_CHANNEL` 也立即取消，BTHPORT 保留 L2CAP 通道及其 `ReferenceObject`（适配器 FDO）引用；改为 `CancelPendingOnce()`（仅取消当前在飞 BRB）后，播放中蓝牙关→开 ~1.7 s 内完成卸载并重载成功、无 Event 219，重连后 LDAC 48 kHz 播放正常（`frames=1125`、`fail=0`）。详见 `docs/audio-pump.md` 0.1.0.71–0.1.0.83 与 `docs/bth-transport.md` |
| **M4e** | 耳机主动发起 A2DP（PSM 0x19 L2CAP server + AVDTP acceptor）+ 通道引用卸载修复（0.1.0.96–0.1.0.106） | ✅ 2026-12-23 W820NB 硬件验证：耳机开机重连后会主动打开 PSM 0x19 信令通道；EAD 注册 L2CAP server 并运行 acceptor（DISCOVER/GET_CAPABILITIES/GET_ALL_CAPABILITIES/SET_CONFIGURATION/GET_CONFIGURATION/OPEN/START/SUSPEND/CLOSE/ABORT/DELAY_REPORT），本地 SEP 为 SEID1 SBC / 2 LDAC / 3 LHDC（按当前 PCM 格式或 48 kHz 默认值生成能力）；W820 关机再开机后 `attempts=2`、LDAC 48 kHz 正常播放（`frames=3380 fail=0`），用户确认有声音。修复清理阶段暴露的 `0xC000038E` 回归：BTHPORT 在断链时关闭 A2DP 信令通道后未释放通道对适配器 FDO 的 `ReferenceObject`，改为 A2DP 通道不带回调/引用（仍请求 MTU/QoS，轮询收发），并补齐 PSM 注册/注销、断链不发送 CLOSE 与旧连接 Reject；播放中蓝牙关→开 6 节点 `OK`、无 Event 219；详见 `docs/audio-pump.md` 0.1.0.96–0.1.0.106 与 `docs/bth-transport.md` |
| **M4f** | 编码器偏好即时生效 + 配置应用 UI/稳定性更新（0.1.0.107–0.1.0.109） | ✅ 0.1.0.107 修复 acceptor 在显式“仅 LDAC/仅 LHDC”下仍附带 SBC SEP 的问题（OPPO LHDC 96 kHz 验证）；0.1.0.108/109 切换首选编码器时立即关闭当前 AVDTP 流并按新偏好重协商（48 kHz 与 192 kHz/24-bit 实测 AUTO↔SBC、LHDC）；`PublishStatus` 在泵停止时清零窗口统计，应用区分“传输中/流已建立/空闲”；配置应用顶部设备下拉框替代连接状态胶囊、单实例激活恢复托盘窗口、SetConfig 返回结构校验、损坏 config.json 保护；详见 `docs/audio-pump.md` 0.1.0.107–0.109 与 `docs/config-app.md` |
| **M4g** | 高码率 TX 卡顿修复 + 安全 ABR + 链路拥塞提示（0.1.0.110–0.1.0.112） | ✅ 定位细碎沙沙声根因：固定 LHDC 1000/LDAC HQ 990 kbps 超过当前链路时可导致 BRB 发送阻塞 12–25 ms，旧泵线程阻塞后 Resync 丢帧；新增异步 TX 线程 + 32 包队列（约 160 ms），泵线程不再被同步发送阻塞；ABR 改用 TX 队列深度作为健康指标，LHDC AUTO 从 900 起步、LDAC ABR 从 SQ 起步、降档后本流粘滞不再升档，30 s 健康才探测上一档；应用新增链路拥塞 InfoBar 与默认 LDAC ABR；默认 OPPO `LHDC/自动`、W820NB `LDAC/ABR`。OPPO 0.1.0.112 实测：AUTO 从 900 一次降档到 500 后稳定（`fps=199 fail+0 resync+0 sendMax<0.9 ms`）；48 kHz 独占启动/停止、radio off→on 重载正常；静态分析通过。详见 `docs/audio-pump.md` 0.1.0.110–0.112 与 `docs/config-app.md` |
| **M5** | LC3（LE Audio 路径） | ⬜ |

现状细节、已踩过的坑（`HANDOFF.md` §7）与下一步见 [`HANDOFF.md`](HANDOFF.md)；
最新一次审核与根因结论见 [`docs/code-review-2026-12-20.md`](docs/code-review-2026-12-20.md)；
已知不足与改进优先级见 [`docs/limitations-2026-12-20.md`](docs/limitations-2026-12-20.md)。

### M1 绑定问题 —— 已解决（原为成败点）

原问题：**第三方驱动能否抢下 `BTHENUM\{0000110b-…}` 这个被微软收件箱驱动
`BthA2dp.sys` 占用的设备节点？**

已从本机实际设备树 + 微软自己的 INF 确认：

```
设备实例      BTHENUM\{0000110B-…}_LOCALMFG&0046\B&8B3D9EE&0&0CAEBDE190ED_C00000000
HardwareId    BTHENUM\{0000110b-…}_LOCALMFG&0046      ← 带本地射频厂商后缀
CompatibleId  BTHENUM\{0000110b-…}                     ← 裸 GUID 只是兼容 ID
实际绑定       BthA2dp  ←  microsoft_bluetooth_a2dp_src.inf
```

而微软 `microsoft_bluetooth_a2dp_src.inf` 的模型行是：

```
%BthA2dpSrc.DeviceDescription% = BthA2dpSrc, BTHENUM\{0000110b-0000-1000-8000-00805f9b34fb}
```

**与本 INF 声明的 ID 完全一致。** 所以不存在"架构上抢不下来"这回事——两者匹配同一个
ID、同一 rank。唯一剩下的变量是 rank 相同时的排序，而 Windows 在 rank 相同时优先选
DriverVer 更新的那个，微软那个 src INF 的日期是 `03/31/2024`。因此：

- 这不是架构风险，是一个小的实测确认项
- **保持本 INF 的 `DriverVer` 晚于收件箱 INF 的日期**是一个可操作的杠杆

### 音频流式模型（参考 Windows 收件箱 `BthA2dp.sys` 与 Microsoft 公开文档）

微软用定时器 + DPC 驱动的泵（`CPcmPin::SetTimer` / `CPcmPin::Timer DPC` /
`CPcmPin::Pump`）走 KS 的 leading-edge 流指针，**不是 DMA**。延迟用三个差值度量：

```
writtenMinusSubmittedInUs     引擎已写、尚未发出
submittedMinusCompletedInUs   已发出、尚未确认
completedMinusPlayedOutInUs   已确认、耳机尚未播
```

配一个拥塞退避控制器（`CongestionBackoffEnabled` / `BackoffIncrement` /
`BackoffFloorIncrement` / `StabilityIncrement`）。**这是本产品真正的工程内容——不是编解码器。**

### 驱动框架（已定）

| | 微软 `BthA2dp.sys` | 本项目 |
|---|---|---|
| 框架 | 经典 WDM | 经典 WDM（PortCls 适配器） |
| KS 层 | 裸 KS（`KsCreateFilterFactory`） | PortCls + WaveRT 小端口 |

最终选择了 **PortCls + WaveRT**：没有硬件 DMA 也能用 `AllocatePagesForMdl` /
`MapAllocatedPages` 分配循环缓冲区，软件维护播放位置并用高分辨率定时器模拟缓冲完成中断
（sysvad 的 `a2dphpminwavert` 就是这种写法）。细节见 `docs/portcls-skeleton-plan.md`。

### 参考文档

- [Bluetooth SIG 规范](https://www.bluetooth.com/specifications/specs/)：A2DP 1.3.2/1.4、
  AVDTP 1.3、SBC（A2DP 附录 B）、Bluetooth Core（L2CAP/BR/EDR）
- [Microsoft Learn — Bluetooth Classic Audio](https://learn.microsoft.com/windows-hardware/drivers/bluetooth/bluetooth-classic-audio)
- [Microsoft Windows-driver-samples — sysvad](https://github.com/microsoft/Windows-driver-samples/tree/main/audio/sysvad)
- [AOSP libldac](https://android.googlesource.com/platform/external/libldac)
- [`docs/brb-l2cap-contract.md`](docs/brb-l2cap-contract.md) —— L2CAP / BRB 契约，
  从 WDK 的 `bthddi.h` 还原，含 A2DP 源的完整 BRB 序列


---

## 七、来源与引用

- 协议常量、消息布局和编解码参数来自公开规范：Bluetooth A2DP 1.3.2/1.4（含 SBC 附录 B）、
  AVDTP 1.3、Bluetooth Core（L2CAP/BR/EDR），以及 Microsoft 公开的 WDK 头文件与文档。
- LDAC 编码器使用 AOSP 的 `libldac`（Sony，Apache-2.0，子模块固定版本，未修改库源码）。
- LHDC V5 编码器使用 `WillyBilly06/LHDC-V5-Encoder`（Apache-2.0；`lhdcv5_fft.c` 含 KISS FFT
  BSD-3-Clause，子模块固定版本，未修改库源码）；LHDC 能力字段参考 PipeWire 的公开
  `a2dp-codec-caps.h` / `a2dp-codec-lhdc.c`（MIT，仅作协议事实参考，不复制实现）。
- PortCls/WaveRT 音频端点与驱动骨架参考 Microsoft `Windows-driver-samples` 的 `sysvad`
  示例（MIT）及 Microsoft 公开的 Bluetooth/Audio 驱动文档。
- Windows 收件箱 `BthA2dp.sys` 的公开行为与架构信息用于确认设备节点绑定和音频流模型；
  不复制任何第三方实现的代码、数据表或常量。
- 配置应用界面遵循 Microsoft Fluent / WinUI 3 设计规范，图标为项目自绘，造型参考
  Microsoft Fluent UI System Icons（MIT）。
- SBC 编码器按公开规范独立实现；AAC-LC / LC3 尚未实现（见 M3 / M5）。
