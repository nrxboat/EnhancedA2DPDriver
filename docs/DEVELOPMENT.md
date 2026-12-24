# Enhanced A2DP Driver (EAD) — 开发者文档

> 面向用户的安装、功能与已知限制请看根目录 [`README.md`](../README.md)。
> 本文是开发者的架构、构建、测试与里程碑说明。
>
> **当前状态（2026-12-24）**：版本 `0.1.0.116`（已运行并完成真机验证），
> Windows 11 26H2 x64 开发机测试签名运行；0.1.0.116 已提交/推送；
> 0.1.0.113 修复 acceptor 在 96 kHz 流下停留在 48 kHz LDAC 的问题；
> 0.1.0.114 修复 ABR 因单次主机 Resync 把 LDAC HQ 降为 SQ 的问题；
> 0.1.0.115 在 >48 kHz 流中保持 LDAC ABR 为 HQ，并把所有 LDAC 质量切换推迟到下次建流
> （避免 W820NB 96 kHz 播放中切换 eqmid/帧长后卡在噪声状态，已真机验证）；
> 0.1.0.116 在 `EAD_STATUS` 追加耳机公告采样率掩码（200→212 字节），应用显示公告采样率，
> 并对 >48 kHz LDAC ABR/延迟切换给出提示；同时修复播放启动首帧 Resync 被误报为链路拥塞。

---

## 1. 项目定位

EAD 是一个从公开规范独立实现的 Windows 蓝牙 **A2DP Source** 驱动，替换耳机
`BTHENUM\{0000110b-…}` A2DP AudioSink 节点的系统函数驱动（`BthA2dp.sys`），
让 Windows 可以使用 LDAC、LHDC V5、SBC，并提供配置应用、AVRCP 媒体键/绝对音量。

**不是**商业产品的破解、反编译或代码再分发；不包含从其他驱动复制/提取的代码、表或常量。

### 源码规则（不可违反）

- 协议常量、消息布局、编解码器能力字段来自 Bluetooth SIG 公开规范
  （A2DP 1.3.2/1.4、AVDTP 1.3、AVCTP/AVRCP 1.4/1.6、SBC Annex B 等）。
- `third_party/libldac`：AOSP `libldac`（Apache-2.0，未修改）。
- `third_party/lhdcv5`：`WillyBilly06/LHDC-V5-Encoder`（Apache-2.0；`lhdcv5_fft.c`
  含 KISS FFT BSD-3，未修改）。
- PortCls/WaveRT 骨架参考 Microsoft `Windows-driver-samples/sysvad`（MIT）。
- 不得从任何第三方驱动/实现复制代码、数据表或常量；只参考公开规范和文档。

---

## 2. 当前状态（0.1.0.114）

| 项目 | 状态 |
|---|---|
| 平台 | Windows 11 26H2 x64 已验证；Windows 10 暂无条件测试；ARM64 暂不支持（x64-only，INF 已移除 ARM64 声明） |
| 编码器 | SBC ✅、LDAC ✅、LHDC V5 ✅；AAC-LC / aptX / aptX LL / LC3 未实现 |
| 端采样率/位深 | 16/24-bit × 44.1/48/96/192 kHz；整数 2..8 倍盒式抽取（LDAC 最高 96 kHz，LHDC 最高 192 kHz，SBC 最高 48 kHz） |
| 已验证耳机 | EDIFIER W820NB 双金标版（LDAC/SBC）、OPPO Enco Free 4（LHDC V5/SBC） |
| A2DP 协议 | source initiator + sink-initiated acceptor（PSM 0x19 server）；sink 可自行开信令/媒体通道 |
| 音频链路 | 异步 TX 线程 + 32 包队列；LDAC ABR / LHDC AUTO（安全起步、降档粘滞）；SBC 双帧合包 |
| 配置应用 | WinUI 3 `EadConfig`：多设备页头选择、每设备配置、ABR/质量、测试音、实时统计、链路拥塞警告、托盘/自启 |
| AVRCP | 媒体键（VHF HID）+ 绝对音量双向（W820NB/OPPO 验证）；**部分实现**，标准差距与未完成项见 `avrcp-review-2026-12-21.md` §9 |
| 连接状态 | 端点存在性跟随 ACL（Jack），断开/关机后端点未插入；radio off→on 驱动干净卸载/重载 |
| 签名/发布 | 仅测试签名；无生产签名/安装包/卸载/升级；`testsigning` 开启；代码许可证 Apache-2.0 |
| 已知限制 | `docs/limitations-2026-12-20.md`、`README.md`、`avrcp-review` §9 |

---

## 3. 架构总览

```
BTHENUM\{0000110b-…} A2DP AudioSink 节点（+ 110e/110c AVRCP service stub FDO）
                │
             EadA2dp.sys
   ┌────────────┼─────────────────────────────────────────┐
   │ CAdapterCommon / Adapter.cpp                          │
   │  - PnP、PortCls 子设备、电源管理、控制设备 IOCTL      │
   │  - Endpoint volume/AVRCP 音量桥、VHF 媒体键           │
   ├────────────┼─────────────────────────────────────────┤
   │ MiniportWaveRT + MiniportTopology                     │
   │  - KS render/topology filter、WaveRT 通知、音量节点   │
   │  - Jack 存在性跟随蓝牙 ACL                            │
   ├────────────┼─────────────────────────────────────────┤
   │ AudioPump (AudioPump.cpp)                             │
   │  - WaveRT 循环缓冲 → 整数抽取 → SBC/LDAC/LHDC 编码     │
   │  - 1 ms 高精度泵线程 → 异步 TX 队列(32) → SendMedia    │
   │  - ABR：LDAC(SQ→HQ/MQ) / LHDC AUTO(900→500)，队列健康  │
   ├────────────┼─────────────────────────────────────────┤
   │ A2dpSession (A2dpSession.cpp)                         │
   │  - source initiator: DISCOVER→CAPS→SET_CONFIG→OPEN→START
   │  - sink acceptor: PSM 0x19 server，处理 sink 主动连接  │
   ├────────────┼─────────────────────────────────────────┤
   │ AvrcpSession (AvrcpSession.cpp) + VhfButtons          │
   │  - 单条 AVCTP 通道：CT 绝对音量 + TG 媒体键/音量       │
   ├────────────┼─────────────────────────────────────────┤
   │ BthTransport (BthTransport.cpp)                       │
   │  - BRB/L2CAP 通道、PSM server、收发取消、链路检测      │
   └───────────────────────────────────────────────────────┘
```

关键 IOCTL 契约在 `include/ead_ioctl.h`，应用镜像在 `app/EadConfig/EadNative.cs`。
详细设计/历史问题记录按主题分布在 `docs/`（见 §8）。

---

## 4. 仓库结构

```text
EnhancedA2dpDriver/
├─ README.md                 用户向说明
├─ CONTRIBUTING.md           贡献指南
├─ SECURITY.md               安全问题报告
├─ THIRD_PARTY_NOTICES.md    第三方组件许可声明
├─ HANDOFF.md                交接记录（历史 + 当前状态）
├─ docs/                     设计/审核/里程碑文档（本文件为开发入口）
├─ .github/workflows/ci.yml  CI：用户态测试 + 配置应用构建
├─ driver/
│  ├─ EadA2dp.inf            设备节点绑定、服务、KS 接口、AVRCP stub
│  ├─ Adapter.{h,cpp}        DriverEntry/PnP、CAdapterCommon、控制 IOCTL、音量桥
│  ├─ MiniportWaveRT.{h,cpp} WaveRT 小端口/流（软件位置、通知定时器）
│  ├─ MiniportTopology.{h,cpp} 音量/静音/Jack 节点
│  ├─ Tables.h               端点格式/KSPIN 描述符
│  ├─ BthTransport.{h,cpp}   BRB/L2CAP、PSM server、取消范围
│  ├─ A2dpSession.{h,cpp}    AVDTP initiator + sink acceptor
│  ├─ AudioPump.{h,cpp}      音频泵、编码器、ABR、异步 TX 队列
│  ├─ AvrcpSession.{h,cpp}   AVCTP/AVRCP CT+TG
│  ├─ VhfButtons.{h,cpp}     VHF consumer HID
│  ├─ BthDiag.{h,cpp}        -diag 诊断
│  ├─ build-driver.bat / build-analyze.bat / sign-package.ps1
│  └─ run-m1-test.ps1 / m1-test.cmd / restore-machine.ps1 / instrument.ps1
├─ app/
│  ├─ EadConfig/             WinUI 3 配置应用（C# .NET 8，自包含）
│  └─ build-app.bat
├─ include/                  avdtp.h avrcp.h ead_ioctl.h sbc.h pcm_resample.h
│                            a2dp_media.h volume_taper.h
├─ src/                      avdtp.c avrcp.c sbc_encoder.c sbc_tables.c a2dp_media.c
├─ test/                     用户态测试 + 构建脚本
├─ third_party/libldac/      Sony libldac（Apache-2.0 子模块）
├─ third_party/lhdcv5/       LHDC V5 C99 编码器（Apache-2.0 + KISS FFT BSD-3 子模块）
└─ build/, bin/, obj/       构建输出（gitignore）
```

**不要提交任何私钥/PFX/测试证书**（`.gitignore` 已忽略 `*.pfx`、`*.cer`）。

---

## 5. 构建

### 驱动

```bat
cd driver
build-driver.bat          :: 发布版 driver\build\EadA2dp.sys
build-driver.bat -diag    :: 带诊断旋钮/注册表记录版本
build-analyze.bat         :: /analyze 静态分析（除 WDK 头文件告警外应为空）
```

依赖：Visual Studio（C++ 桌面工具链，含 WDK 集成/头文件）、Windows SDK/WDK
10.0.26100、`cl`/`link`（脚本直接调用，不依赖 MSBuild）。脚本优先使用 VS 18
默认路径，找不到时通过 `vswhere` 自动定位已安装的 Visual Studio；WDK/SDK 路径仍按
开发机 `C:\Program Files (x86)\Windows Kits\10` 假定，如安装位置不同需调整脚本。

> **杀毒软件误报提示**：自行构建/测试签名的内核驱动容易触发杀毒软件启发式误报。
> 已知火绒会把新构建的 `EadA2dp.sys` 报为 `Trojan/W64.ShellLoader.ht!crit` 并隔离，
> 或在 `pnputil` 安装时删除 `C:\Windows\System32\DriverStore\Temp` 中的临时解压文件。
> 确认来源后请对项目目录、`driver\build`、用户 `Temp` 和 DriverStore Temp 添加排除项；
> 构建/签名脚本会把 Inf2Cat 的 TEMP 重定向到项目内的 `build\tmp`。

### 配置应用

```bat
app\build-app.bat
```

产物：`app\EadConfig\bin\x64\Release\net8.0-windows10.0.19041.0\win-x64\EadConfig.exe`
（.NET 8 + Windows App SDK 自包含，WinUI 3 unpackaged）。

### 测试包/签名（仅开发测试）

```powershell
pwsh -File driver\sign-package.ps1   # 自签测试证书签 sys -> Inf2Cat -> 签 cat，输出 driver\build\stage
```

安装测试包并开启测试签名属于开发机专用流程；详细步骤/恢复见 `HANDOFF.md`、
`driver/run-m1-test.ps1`、`driver/restore-machine.ps1`。**生产签名和正式安装程序尚未完成。**

---

## 6. 测试

用户态测试位于 `test/`，各脚本会编译到 `test/build/`（已 gitignore）：

| 测试 | 覆盖 | 构建/运行 |
|---|---|---|
| `sbc_test.c` / `sbc_packet_check.c` | SBC 编解码、帧格式、CRC、媒体打包 | 根目录 `build-sbc-test.bat` / `build-packet-check.bat` |
| `a2dp_media_test.c` | RTP + A2DP 媒体头/分片/LDAC/LHDC 载荷 | 根目录 `build-a2dp-media-test.bat` |
| `avdtp_ldac_test.c` | AVDTP DISCOVER/CAPS/SET_CONFIG/RECONFIGURE/DELAY_REPORT 字节级向量 | `test\build-harness.bat` |
| `acceptor_test.c` | AVDTP acceptor 能力/发现响应 round-trip | `test\build-acceptor-test.bat` |
| `avrcp_test.c` | AVCTP/AVRCP 3/4 字节头、PDU 构造解析 | `test\build-avrcp-test.bat` |
| `lhdc_test.c` | LHDC V5 编码器静态上下文/位率/192 kHz | `test\build-lhdc-test.bat` |
| `resample_test.c` | 整数抽取（16/24/32-bit、因子、舍入） | `test\build-resample-test.bat` |
| `volume_taper_test.c` | Windows 音量曲线 ↔ AVRCP 映射 | `test\build-volume-test.bat` |
| `ioctl_contract_test.c` | IOCTL 结构大小/CTL_CODE 契约；`--live` 读取真实设备 | `test\build-ioctl-test.bat` |
| `bindtest.c/.inf` | M1 PnP 绑定测试（历史） | `test\build-bindtest.bat` |

硬件验证记录不在此重复，见 `docs/audio-pump.md`（音频/ABR/队列）、
`docs/bth-transport.md`（连接/通道生命周期）、`docs/config-app.md`（应用）与
`docs/avrcp-review-2026-12-21.md`（AVRCP）。截至 0.1.0.114：驱动
`build-driver.bat`、`-diag`、`build-analyze.bat`、应用 `build-app.bat`（0 警告）与
用户态测试均通过。CI 配置见 `.github/workflows/ci.yml`（`windows-latest` 上运行
`test/run-all-tests.bat` 并构建 `EadConfig` 应用；驱动本身需要本机 WDK，未纳入
GitHub-hosted CI，仍需本地 `build-driver.bat` / `build-analyze.bat` 验证）。

---

## 7. 签名与发布状态

- 目前只有测试签名：`driver/sign-package.ps1`（`CN=EAD Test` 自签）+
  `testsigning on`；**普通用户正式安装所需的 Microsoft 生产签名/安装包未完成**，
  正式签名相关准备工作已暂时搁置。
- 代码许可证已确定：根目录 `LICENSE` / `NOTICE` 为 Apache-2.0；第三方组件与完整许可
  文本见 `THIRD_PARTY_NOTICES.md`（libldac Apache-2.0 + Sony NOTICE、
  LHDC-V5-Encoder Apache-2.0 + KISS FFT BSD-3、sysvad MIT、Fluent 图标 MIT）。
  发布前仍需做 LHDC/Savitech 商业授权与 LDAC/Sony 认证评估。
- 发布前仍需解决：Microsoft 生产签名/安装器、更多耳机/系统测试
  （Windows 10/其他耳机暂无条件验证）、AVRCP 标准缺口（`avrcp-review` §9）。

---

## 8. 里程碑

| 阶段 | 内容 | 状态 |
|---|---|---|
| M1 | 抢占 BTHENUM 节点，注册 Wave + Topology 端点 | ✅ 2026-10-23 |
| M2a | AVDTP 会话：发现→能力→配置→OPEN→媒体通道→START | ✅ 2026-10-24 |
| M2c | 音频泵（WaveRT→SBC→RTP→L2CAP） | ✅ 2026-12-20（0.1.0.19） |
| M3 | LDAC / LHDC V5；AAC 等待做 | ✅ LDAC 2026-12-20；LHDC 2026-12-21（48/96/192 kHz） |
| M3b/M3c | 控制设备 + IOCTL + 配置应用；高规格端点与整数抽取 | ✅ 0.1.0.24–0.1.0.41 |
| M4 | 低延迟/ABR/协议完善（GET_ALL_CAPS、RECONFIGURE、DELAY_REPORT） | 🟡 多设备并发待做；0.1.0.42 完成协议面 |
| M4b | AVRCP 媒体键 + 绝对音量 | ✅ 0.1.0.68 W820NB；2026-12-23 OPPO 用户确认；标准缺口见 §9 |
| M4c/M4d | LHDC 格式切换 + 44.1 kHz 读取；端点存在性、卸载/重载 | ✅ 0.1.0.69–0.1.0.83 |
| M4e | sink 主动 A2DP（PSM 0x19 acceptor）+ 通道引用卸载修复 | ✅ 0.1.0.96–0.1.0.106 |
| M4f | 编码器偏好即时重建 + 配置应用 UI/稳定性 | ✅ 0.1.0.107–0.1.0.109 |
| M4g | 异步 TX 队列 + 安全 ABR + 链路拥塞提示 | ✅ 0.1.0.110–0.1.0.112 |
| M4h | acceptor 按流格式重协商最佳采样率（修复 W820NB 96 kHz 被降到 48 kHz） | ✅ 0.1.0.113（W820NB 96k LDAC / 192k→96k 2:1 实测） |
| M4i | ABR 不再把单次主机 Resync 当作链路拥塞（避免 LDAC HQ 突降 SQ） | ✅ 0.1.0.114（已提交 `eb08e20`） |
| M4j | 96 kHz LDAC 下禁止播放中质量切换（ABR 固定 HQ 990，切换推迟到下次建流，规避 W820NB 噪声状态） | ✅ 0.1.0.115（W820NB 96k 实测无杂音、ABR 保持 HQ 990） |
| M4k | `EAD_STATUS` 暴露耳机公告采样率掩码；应用显示公告采样率与 >48 kHz LDAC 延迟切换/ABR 提示；启动 Resync 不再误报拥塞 | ✅ 0.1.0.116（W820NB 96k 实测：SBC 44.1/48、LDAC 44.1/48/96，提示与播放启动均正常） |
| M5 | LC3（LE Audio 路径） | ➖ 不在本驱动范围（LE Audio 由 Windows 系统蓝牙栈处理） |

各版本详细根因、实验数据与验证记录在 `docs/audio-pump.md`；完整改动历史见 `git log`。

---

## 9. 文档索引与第三方依赖

| 文档 | 内容 |
|---|---|
| [`README.md`](../README.md) | 用户向：功能、推荐设置、限制、预览安装 |
| [`audio-pump.md`](audio-pump.md) | 音频泵、编码器、ABR、异步 TX 队列、问题历史 |
| [`bth-transport.md`](bth-transport.md) | BRB/L2CAP、AVDTP/AVCTP 通道与生命周期 |
| [`brb-l2cap-contract.md`](brb-l2cap-contract.md) | L2CAP/BRB 契约（bthddi.h） |
| [`config-app.md`](config-app.md) | 配置应用与 IOCTL |
| [`avrcp-review-2026-12-21.md`](avrcp-review-2026-12-21.md) | AVRCP 设计、验证、§9 标准一致性/未完成清单 |
| [`limitations-2026-12-20.md`](limitations-2026-12-20.md) | 已知不足、风险与改进路线 |
| [`portcls-skeleton-plan.md`](portcls-skeleton-plan.md) / [`crash-investigation.md`](crash-investigation.md) / [`sbc-implementation.md`](sbc-implementation.md) | 历史设计与调查记录 |
| [`code-review-*.md`](code-review-2026-12-20.md) / `fix-*.md` | 历史审核与修复审计 |

第三方组件：[`libldac`](https://android.googlesource.com/platform/external/libldac)（Apache-2.0）、
[`LHDC-V5-Encoder`](https://github.com/WillyBilly06/LHDC-V5-Encoder)（Apache-2.0）+
[KISS FFT](https://github.com/mborgerding/kissfft)（BSD-3-Clause）、Microsoft
[`sysvad`](https://github.com/microsoft/Windows-driver-samples/tree/main/audio/sysvad) 参考（MIT）、
[Fluent UI System Icons](https://github.com/microsoft/fluentui-system-icons)（MIT）。
协议参考：[Bluetooth SIG 规范](https://www.bluetooth.com/specifications/specs/)、
[Microsoft Learn Windows 驱动文档](https://learn.microsoft.com/windows-hardware/drivers/)。
