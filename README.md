# Enhanced A2DP Driver（EAD）

**让 Windows 使用 LDAC / LHDC V5 等高质量蓝牙音频编码的开源 A2DP 源驱动。**

> **注意：本项目是 vibecoding 项目。**
> 驱动、配置应用与文档主要通过使用 AI 协作生成、审查和迭代完成；
> 虽然经过真机验证和用户态测试，但整体工程审计、兼容性与长期维护无法保证。
> 使用前请自行评估风险并做好备份，不要直接使用。
> 目前只能作为玩具；需要稳定使用请考虑 Alternative A2DP Driver。

EAD 是一个独立的、按公开蓝牙规范实现的 A2DP Source 驱动，安装后 Windows 会把 EAD
识别为蓝牙耳机的音频输出设备，并在耳机支持时自动协商 **LDAC**、**LHDC V5** 或回退 **SBC**。

> **项目状态：预览 / 开发版**
> 目前主要在一台 Windows 11 26H2 x64 开发机和两副耳机上验证
> （EDIFIER W820NB 双金标版、OPPO Enco Free 4）。
> 安装程序、Windows 10 / 更多设备兼容性仍在完善中；ARM64 暂不支持（仅 x64）。

## 界面预览

![EadConfig 配置应用（深色主题）](docs/images/eacconfig-dark.png)

配置应用（EadConfig）：顶部切换控制设备，查看当前协商编码与链路状态，调整编码器/
质量设置；下方还有实时统计（帧率、延迟、发送耗时、Resync、包统计）和托盘/自启动设置。

---

## 功能特性

### 音频编码

| 编码器 | 支持情况 | 备注 |
|---|---|---|
| **SBC** | ✅ | A2DP 强制编码，作为稳定回退；48 kHz 两帧合包 |
| **LDAC** | ✅ | HQ / SQ / MQ 以及 ABR 自动质量；最高 96 kHz |
| **LHDC V5** | ✅ | 400 / 500 / 900 / 1000 kbps 以及 AUTO；最高 192 kHz |
| AAC-LC | ❌ 尚未实现 | |
| aptX / aptX HD / aptX LL | ❌ 尚未实现 | |
| LC3 / LE Audio | 不需要，微软目前已支持（LE Audio 走系统蓝牙栈，不在本驱动范围） | |

- Windows 输出端点支持 **16/24-bit、44.1/48/96/192 kHz 立体声**；当编码器采样率
  低于输出格式时，驱动内做整数倍抽取（例如 192 kHz 输出 → SBC 48 kHz 4:1）。
- **ABR 自动质量控制**：LHDC AUTO 从 900 kbps 起步、LDAC ABR 在 ≤48 kHz 从 SQ
  起步；检测到蓝牙链路拥塞时自动降档并在当前流内保持，避免反复升降档造成杂音。
  在 >48 kHz 流（如 96 kHz LDAC）中 ABR 保持 HQ 990 kbps，且播放中不切换 LDAC
  质量档（推迟到下次建流），避免部分耳机在切换后解码异常。
- **异步发送队列**：媒体发送与 1 ms 音频泵解耦，短暂蓝牙发送卡顿由队列吸收，
  减少高码率下的细碎杂音/断续。

### 连接与系统集成

- **自动重连**：支持耳机开机后主动发起 A2DP 连接（AVDTP L2CAP PSM 0x19 server +
  acceptor）；W820NB 关机再开机可自动恢复播放。
- **设备状态跟随蓝牙连接**：耳机断开后 Windows 中对应的 EAD 音频设备变为
  “未插入/消失”；重新连接后自动恢复。
- **低延迟传输**：WaveRT 事件驱动端点、高精度定时器音频泵。
- **AVRCP 支持（部分实现）**：
  - Windows 音量 ↔ 耳机音量双向联动（绝对音量）
  - 耳机播放/暂停、上一曲/下一曲、停止、快进/快退媒体键 → Windows
  - W820NB 与 OPPO Enco Free 4 已验证；其他设备兼容性见“已知限制”
- 蓝牙关闭再开启后可干净卸载/重新加载驱动，无需重启系统。

### 配置应用（EadConfig）

WinUI 3 配置应用，支持浅色/深色主题、系统托盘、开机自动启动：

- 顶部“控制设备”下拉框切换多副已配对耳机；每副耳机独立保存并下发配置
- 查看当前协商编码、PCM 输入格式、实际码率、实时帧率、发送耗时、Resync 等状态
- 显示耳机公告的采样率（AVDTP 能力掩码；公告值不一定全部会被接受，例如 LHDC 扩展模式）
- 在 >48 kHz 的 LDAC 流中提示 ABR 保持 HQ 990，以及手动质量切换将在下次建流生效
- 选择首选编码器：自动 / 仅 SBC / 仅 LDAC / 仅 LHDC V5
- 设置 LDAC 质量（HQ / SQ / MQ / ABR）与 LHDC V5 质量（AUTO / 400 / 500 / 900 / 1000）
- 测试音开关：不播放音乐时用 1 kHz 方波验证链路
- 链路拥塞提示：出现发送卡顿/丢包/Resync 时提示降低质量档或切到自动模式
- 关闭窗口最小化到系统托盘，可从托盘重新打开

---

## 当前验证情况

| 项目 | 状态 |
|---|---|
| Windows 11 26H2 x64 | ✅ 已验证 |
| Windows 10 | ❌ 暂无条件测试（未验证） |
| ARM64 | ❌ 暂不支持（仅 x64，INF 未声明 ARM64） |
| EDIFIER W820NB 双金标版 | ✅ LDAC / SBC、重连、AVRCP、绝对音量 |
| OPPO Enco Free 4 | ✅ LHDC V5 / SBC、AVRCP 媒体键/音量（用户实测） |
| 其他耳机 / 手机 / 车机 | ❌ 暂无条件测试（未验证） |
| 多副耳机同时播放 | ❌ 未实现 |

### 耳机设置建议

- **LHDC**：建议先用「自动（AUTO）」或固定 500 kbps。OPPO 等设备的 LHDC 能力
  公告上限通常为 400 kbps，1000 kbps 属于扩展模式；在蓝牙环境干扰较大时固定
  1000 kbps 可能超过链路可用吞吐并出现杂音（应用会弹出拥塞提示）。
- **LDAC**：建议「ABR — 自动调整」或「SQ — 标准音质」。HQ（48 kHz 约 990 kbps）
  在部分链路上会触发同样的问题。
- **SBC**：最稳定，任何设备都支持，可用来排查音频链路问题。

---

## 已知限制

### 音频与协议

- 未实现 AAC-LC、aptX/aptX HD；LE Audio 走 Windows 系统蓝牙栈，不在本驱动范围。
- 重采样仅支持整数倍盒式抽取（2..8 倍），不支持非整数比（如 44.1↔48 kHz）
  或高质量多相滤波/上采样。
- 同一设备只支持一个活动 A2DP 流；不支持多副耳机同时播放。
- 固定最高码率（LHDC 1000 kbps / LDAC HQ 990 kbps）在链路条件差时仍可能丢包；
  请使用自动/ABR 或降低一档。
- 无 APO/sysfx、WMI/WPP ETW 等系统级扩展。

### AVRCP（部分实现）

当前 AVRCP 已验证两副耳机的**媒体键与音量双向控制**，但不是完整的 AVRCP 标准栈：

- 无曲目元数据/播放状态（`GET_ELEMENT_ATTRIBUTES` 为空，`GET_PLAY_STATUS` 为占位值）
- 无 AVRCP Browsing（PSM 0x1B）与 AVRCP 1.6 Cover Art
- 无 AVCTP 分片/重组、Transaction Label 匹配/重试
- `PLAYBACK_STATUS_CHANGED` / `TRACK_CHANGED` 已宣告但未实际发送 CHANGED 通知
- 静音通过 AVRCP 音量 0 实现；音量曲线基于 Windows 11 实测；仅映射常用媒体键
- 默认先发送 3 字节 AVCTP 头再自适应 4 字节；假设 CT/TG 共用一条 AVCTP 控制连接
- 通过 110e/110c stub 独占 AVCTP 通道，屏蔽了系统 in-box AvrcpTransport 的元数据等能力

详细评估与未完成清单见 [`docs/avrcp-review-2026-12-21.md`](docs/avrcp-review-2026-12-21.md) §9。

### 安装与分发

- **目前只能使用测试签名**：Windows 10/11 x64 内核驱动正常加载需要
  Microsoft Attestation/WHQL 签名；目前测试构建只适用于测试模式/自签名开发环境。
- 没有正式安装程序/卸载程序/自动更新；需要按文档手动构建、签名和安装。
- 测试签名证书与测试模式配置需要按机器处理。
- 本项目代码采用 [Apache License 2.0](LICENSE)；第三方组件声明与许可见 [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md)。

---

## 安装（预览 / 开发版）

> ⚠️ 当前为开发预览版，面向愿意在测试机上折腾的用户/开发者。
> 不要在有重要数据或启用了 BitLocker/安全启动的日常主力机上随意关闭安全启动或
> 开启测试签名；操作前请先备份并阅读系统安全提示。

当前流程需要使用测试签名：

1. 准备 Visual Studio、Windows SDK/WDK、.NET 8 SDK 环境。
2. 构建驱动和应用：
   ```bat
   driver\build-driver.bat
   driver\sign-package.ps1
   app\build-app.bat
   ```
   （签名脚本使用本地测试证书；默认在新建证书时生成随机密码并保存到被忽略的
   `build\tmp\ead-test-pfx.pass`，也可用 `-PfxPassword` / `EAD_TEST_PFX_PASS` 指定。
   不要使用或提交任何共享私钥。）
3. 在本机信任测试证书并开启测试签名（管理员 PowerShell）：
   ```powershell
   bcdedit /set testsigning on
   ```
   部分机器需要先在固件中关闭 Secure Boot 才能生效；重启后桌面会出现“测试模式”水印。
4. 安装已签名的驱动包（管理员）：
   ```powershell
   pnputil /add-driver driver\build\stage\EadA2dp.inf /install
   ```
5. 启动 `app\EadConfig\bin\x64\Release\...\win-x64\EadConfig.exe`，配对并连接耳机。

> 说明：如果只把自签名证书导入“受信任的根证书颁发机构/受信任的发布者”，而不开启
> 测试签名或禁用驱动签名强制，Windows 通常仍会在加载内核驱动时拒绝并报 Code 52。
> 无需测试模式的正式安装方案需要 Microsoft Attestation Signing 签名的驱动。

---

## 使用说明

1. 启动 **Enhanced A2DP Driver 配置**（可在托盘常驻，并设置开机自动启动）。
2. 右上角“控制设备”下拉框选择要查看/配置的耳机。
3. 在“播放设置”中选择：
   - **首选编码器**：自动 / 仅 SBC / 仅 LDAC / 仅 LHDC V5
   - **LDAC 质量** / **LHDC V5 质量**
   - **测试音**（不播放音乐时验证链路）
4. 播放任意音频，驱动会自动建立 AVDTP 流；状态卡会显示当前编码、输入格式、
   实际码率与实时统计。
5. 出现“链路拥塞”警告时，按提示降低质量档或切到自动模式。

### 排查问题

- 耳机声音/设备异常：先确认耳机已连接蓝牙，检查应用右上角是否识别到控制设备。
- 没有声音：在 Windows 声音设置中确认输出设备为 `扬声器 (EAD - <耳机名>)`；
  尝试把输出格式设为 24-bit/48000 Hz 并用测试音验证。
- 出现细碎杂音：把 LHDC 改为“自动/500 kbps”，或把 LDAC 改为“ABR/SQ”。
- 想恢复系统默认 A2DP 驱动：卸载 EAD 驱动包并关闭测试签名
  （仓库提供 `driver/restore-machine.ps1`，使用前请阅读脚本内容）。

### 杀毒软件误报（火绒等）

本项目是自行构建/测试签名的内核驱动，且开发和重建频繁，部分杀毒软件可能因启发式
规则误报或拦截它。例如 **火绒** 可能将新构建的 `EadA2dp.sys` 报为
`Trojan/W64.ShellLoader.ht!crit` 并隔离/删除，或在 `pnputil` 安装时删除临时解压的
驱动文件，导致安装失败。

- 本项目代码开源、不含恶意代码；遇到报毒请先核对驱动来源/哈希或自行从源码构建。
- 如确认是误报，可在杀毒软件中为项目目录、构建输出目录（`driver\build`）以及驱动
  安装临时目录添加排除项（例如 `C:\Windows\System32\DriverStore\Temp` 和用户
  `Temp` 目录），再重新构建/签名/安装；不建议直接关闭整个杀毒软件。
- 若 `EadA2dp.sys` 已被隔离，请先从隔离区恢复或重新构建并签名，再执行安装。

---

## 从源码构建

详细开发说明、架构、协议实现和测试记录见仓库文档：

- [`docs/audio-pump.md`](docs/audio-pump.md)：音频泵、编码器、ABR/缓冲与历史问题记录
- [`docs/bth-transport.md`](docs/bth-transport.md)：BRB/L2CAP、AVDTP 连接与通道生命周期
- [`docs/config-app.md`](docs/config-app.md)：配置应用与控制 IOCTL
- [`docs/avrcp-review-2026-12-21.md`](docs/avrcp-review-2026-12-21.md)：AVRCP 架构、验证与限制
- [`docs/limitations-2026-12-20.md`](docs/limitations-2026-12-20.md)：已知不足与改进路线
- [`docs/DEVELOPMENT.md`](docs/DEVELOPMENT.md)：开发文档、构建、测试与里程碑
- [`CONTRIBUTING.md`](CONTRIBUTING.md)：贡献指南
- [`SECURITY.md`](SECURITY.md)：安全问题报告
- [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md)：第三方组件许可声明
- [`HANDOFF.md`](HANDOFF.md)：开发交接记录

基础要求：Visual Studio（含 C++ 桌面工具链）、Windows SDK/WDK 10.0.26100、
.NET 8 SDK。构建脚本会自动查找 Visual Studio（`vswhere`）；WDK/SDK 路径仍按
`C:\Program Files (x86)\Windows Kits\10` 假定，环境不同时需调整脚本。

---

## 许可与致谢

> **代码许可证：Apache License 2.0**（见根目录 [`LICENSE`](LICENSE) 与 [`NOTICE`](NOTICE)）。
> 第三方组件声明/完整许可见 [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md)；
> LHDC/Savitech 商业授权与 LDAC/Sony 认证要求仍需在商业分发前单独确认。

本项目使用或参考的第三方组件：

- [**libldac**](https://android.googlesource.com/platform/external/libldac)（Sony / AOSP）— Apache-2.0
- [**LHDC-V5-Encoder**](https://github.com/WillyBilly06/LHDC-V5-Encoder)（WillyBilly06，基于 AOSP Rust 实现的 C99 移植）— Apache-2.0；
  其中 [KISS FFT](https://github.com/mborgerding/kissfft) 部分 — BSD-3-Clause
- Microsoft [**Windows-driver-samples / sysvad**](https://github.com/microsoft/Windows-driver-samples/tree/main/audio/sysvad)（PortCls/WaveRT 端点骨架参考）— MIT
- Microsoft [**Fluent UI System Icons**](https://github.com/microsoft/fluentui-system-icons)（应用图标造型参考）— MIT

协议实现依据 [Bluetooth SIG 公开规范](https://www.bluetooth.com/specifications/specs/)（A2DP、AVDTP、AVCTP、AVRCP、SBC 等）与
[Microsoft 公开文档 / WDK 头文件](https://learn.microsoft.com/windows-hardware/drivers/)。

---

## 参与贡献

欢迎提交问题与改进建议：

- 其他蓝牙耳机/适配器/Windows 版本的兼容性测试结果
- AVRCP 元数据、Browsing 与标准一致性完善
- 音频链路稳定性、重采样、额外编解码器
- 安装体验、开源签名/发布流程与文档

> 提交 Issue 时请说明 Windows 版本、蓝牙适配器、耳机型号、使用的编码器/质量档，
> 以及配置文件（`%LOCALAPPDATA%\EAD\config.json`）和出现的现象。
