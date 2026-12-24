# 配置应用与控制接口（0.1.0.24 起，2026-12-24 更新至 0.1.0.116）

目标：不看注册表诊断值，也能在普通用户权限下查看当前码流状态并切换编码器偏好、
LDAC/LHDC 质量档和测试音。当前应用界面/行为：页头右上角控制设备选择、多设备独立
配置、即时生效、实时统计、链路拥塞警告、耳机公告采样率显示、>48 kHz LDAC 质量切换提示、
托盘/单实例恢复（详见下文 2026-12-24 条目）。

## 驱动控制接口

驱动在 `StartDevice` 创建一个独立的控制设备（不是 PortCls FDO，因此可以使用自己的
安全描述符，普通用户无需管理员即可打开）：

```
内核设备名    \Device\EadCtl
Win32 路径    \\.\EadCtl
SDDL          D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;AU)
```

- 设备在 PnP `IRP_MN_REMOVE_DEVICE` 时注销符号链接并删除；控制设备持有一份
  `CAdapterCommon` 引用，移除时先拆除控制设备再释放 adapter common。
- 每个 FDO 一个控制设备：首个实例占用 `\\.\EadCtl`，后续实例为 `\\.\EadCtl1`、
  `\\.\EadCtl2`……（P1 3.6）。应用会枚举当前存在的全部控制设备，把配置下发到
  所有设备，并优先显示正在传输（`Streaming=1`）的设备状态；空闲时保留上次选择，
  首次则选择 `Attempts` 最大的（最近使用过的）设备。
- 驱动在 StartDevice 读取蓝牙地址与名称，通过 `IOCTL_EAD_GET_INFO` 返回；同时把 FDO 的
  FriendlyName 设为 `EAD - <蓝牙设备名>`，Windows 声音设置端点显示为
  `扬声器 (EAD - OPPO Enco Free4)` 这类可识别名称。应用设备下拉框按名称+地址列出设备，
  设置按蓝牙地址分别保存到 `config.json` 的 `Devices` 字典，只下发到当前选中的控制设备。
- `DriverEntry` 在 `PcInitializeAdapterDriver` 之后保存 PortCls 原先的
  `IRP_MJ_CREATE` / `IRP_MJ_CLEANUP` / `IRP_MJ_CLOSE` / `IRP_MJ_DEVICE_CONTROL`
  分发函数，并用包装函数替换：只有控制设备的请求由本模块处理，其他设备对象
  （KS 滤波器、PortCls 内部对象）仍链到原处理函数。
- 接口契约在 `include/ead_ioctl.h`（驱动与 C 测试共用；C# 应用在
  `app/EadConfig/EadNative.cs` 中镜像同样的布局和常量）。
  `test/ioctl_contract_test.c` 校验结构大小（CONFIG 48 / STATUS 212 / 内部
  snapshot 76 / DEVICE_INFO 148 字节）和四个 `CTL_CODE` 数值（0.1.0.25 起 STATUS 增加
  `BitsPerSample` 字段，占用原 Reserved 槽位，结构大小不变；LHDC V5 增加
  `EAD_CONFIG.LhdcQuality` 与 `EAD_STATUS.LhdcQualityInUse`，同样使用保留槽位；
  0.1.0.116 在 STATUS 末尾追加 `SinkSbcRateMask` / `SinkLdacRateMask` /
  `SinkLhdcRateMask`（AVDTP 公告采样率掩码），STATUS 从 200 增至 212 字节，
  内部 `EAD_PUMP_SNAPSHOT` 保持 76 字节）。

| IOCTL | 代码 | 输入 | 输出 |
|---|---|---|---|
| `IOCTL_EAD_GET_STATUS` | `0x00226000` | — | `EAD_STATUS` |
| `IOCTL_EAD_SET_CONFIG` | `0x0022E004` | `EAD_CONFIG` | 可选的当前 `EAD_CONFIG` |
| `IOCTL_EAD_GET_CONFIG` | `0x00226008` | — | `EAD_CONFIG` |
| `IOCTL_EAD_GET_INFO` | `0x0022600C` | — | `EAD_DEVICE_INFO`（蓝牙名 + 48-bit 地址） |

所有 IOCTL 都是 `METHOD_BUFFERED`，结构全部由 `ULONG` 组成并带 `Size`/`Version`
校验（版本 1）。`SET_CONFIG` 校验取值范围：`PreferredCodec` 0..3，`LdacEqmid`
0..3，`LhdcQuality` 0..4，`TestTone` 0..1；非法组合返回 `STATUS_INVALID_PARAMETER`，
结构版本不符返回 `STATUS_REVISION_MISMATCH`。

### 配置语义

`EAD_CONFIG`：

- `PreferredCodec`：0 = 自动（LDAC 与 LHDC V5 作为同一优先级，按当前质量档估算码率选择；
  第一主编码器被拒绝时再尝试另一主编码器，都不行才回退 SBC）；1 = 仅 SBC；
  2 = 仅 LDAC；3 = 仅 LHDC V5。在下一次 AVDTP 协商（建立新流）时生效。0.1.0.68
  起 R5 空闲关闭时间提高到 5 分钟（保持 W820NB 的 AVRCP 按键在停止播放后可用），
  空闲超时后关闭流，重新播放即重新协商。
- `LdacEqmid`：0 = HQ（44.1 kHz 909 kbps）、1 = SQ（606 kbps）、2 = MQ（303 kbps）、
  3 = 自动 ABR（从 HQ 开始，按链路健康度每秒评估并在 HQ/SQ/MQ 间升降，
  见 `docs/audio-pump.md` 0.1.0.27）。手动档位在流运行中约 1 秒内通过
  `ldacBT_set_eqmid()` 切换；ABR 模式下 `LdacEqmidInUse` 显示实际档位。
  0.1.0.41 起 SBC 也支持 96/192 kHz 流：驱动按整数因子（2..8）抽取到 48 kHz 编码，
  应用不再对“仅 SBC + 高采样率”告警，而在状态提示中显示重采样关系。
- `LhdcQuality`：0 = AUTO（编码器从 400 kbps 起步并在协商 min/max 范围内调整）、
  1 = 400 kbps、2 = 500 kbps、3 = 900 kbps、4 = 1000 kbps；固定档位会被钳制到耳机
  在 `bitrate_and_depth` 中协商出的范围内。流运行中约 1 秒内通过
  `lhdcv5_enc_set_bitrate_index()` 切换；`LhdcQualityInUse` 显示实际档位（钳制后的固定档；
  AUTO 时显示编码器当前实际档位，如 400），`BitrateKbps` 显示当前目标码率；应用在自动
  模式下显示 `400 kbps（自动）`。
- `TestTone`：1 = 用泵内生成的 1 kHz 方波替换 WaveRT 缓冲内容，下一帧即生效；
  用于不播放音乐时验证链路。

驱动按蓝牙地址把每台设备的配置持久化到服务键 `HKLM\\SYSTEM\\CurrentControlSet\\Services\\EadA2dp\\Config_<12位地址>`
（`PreferredCodec` / `LdacEqmid` / `LhdcQuality` / `TestTone`），StartDevice 时自动恢复；
应用同时把每台设备的配置保存到 `%LOCALAPPDATA%\\EAD\\config.json` 的 `Devices` 字典，
启动并在控制设备可用时自动 `SET_CONFIG` 下发。

`-diag` 构建中的原有旋钮仍可用：`M2ForceSbc=1` 强制仅 SBC；
`M2LdacEqmid=0/1/2` 在设置时覆盖应用配置（未设置时使用应用配置）。

### 状态快照

`EAD_STATUS` 汇总：

- 会话：`Streaming`、`NegotiatedCodec`（0 无 / 1 SBC / 2 LDAC / 3 LHDC V5）、`SampleRate`、
  `Channels`、`Attempts`；泵快照另带 `BitsPerSample`（端点打开的 PCM 位深
  16/24）。0.1.0.28 起还带 `StreamRate` / `StreamChannels` / `StreamBits`
  （泵告知会话的 KS 流格式，未协商成功时也可用）；0.1.0.42 起末尾原 `Reserved`
  改为 `SinkDelayTenthMs`（sink 最近一次 `DELAY_REPORT` 的延迟，单位 0.1 ms；
  未收到时为 0）。播放中 PCM 格式变化时驱动优先用 `RECONFIGURE` 在同一编解码器上
  切换，应用提示会显示“PCM x Hz 按 N:1 抽取到 y Hz”及耳机报告延迟。
- 驱动当前配置：`PreferredCodec`、`LdacEqmidConfig`、`LhdcQualityConfig`、`TestTone`。
- 连接状态（0.1.0.71+）：`LinkConnected`（1 = `BRB_ACL_GET_MODE` 报告 ACL 已连接，0 = 断开）。
  0.1.0.116 末尾追加 `SinkSbcRateMask` / `SinkLdacRateMask` / `SinkLhdcRateMask`：
  从 sink 的 AVDTP `GET_ALL_CAPABILITIES`/`GET_CAPABILITIES` 解析到的公告采样率掩码
  （0 = 尚未获取；公告值不等于全部会被接受，如 OPPO LHDC 公告 44.1/48 但扩展模式接受 96/192）。
  `EAD_STATUS` 因此从 196→200→212 字节；`EadNative.GetStatus` 用 512 字节缓冲区读取并只
  拷贝 min(返回长度, 应用已知大小)，新应用配旧驱动（200 字节）时新增字段补 0，旧应用配新驱动
  也仍可工作。
- 应用在状态卡显示“耳机公告采样率（AVDTP 能力）”；当 LDAC 流采样率 >48 kHz 时，
  若配置为 ABR，提示当前保持 HQ 990；若手动配置与使用中档位不同，提示切换将在下一次
  建立流时生效（0.1.0.116，W820NB 96 kHz 已实测）。
- 链路拥塞提示启动基线（0.1.0.116）：`Frames`/`Resyncs` 按流累计，但播放刚开始时泵的
  首次读取位置对齐会产生一次 Resync；应用在 idle→active 时重置基线，并忽略流开始阶段
  （首 2 秒或 `Frames <= 2000`）的单次 Resync，避免把启动对齐误报为“蓝牙链路拥塞”而
  盖住正常状态/质量提示（W820NB 96 kHz 启动实测不再误报）。
- 泵/编码器：`PumpConfigured`、`EncoderCodec`、`BitrateKbps`、`LdacEqmidInUse`、
  `LhdcQualityInUse`、`Frames`、`PacketsSent`、`PacketsFailed`、`FramesPerSec`、
  `MaxLagMs`、`Resyncs`、`SendMaxUs`、`SendAvgUs`、`WakesPerSec`、`ConfigStatus`
  （末次编码器配置 NTSTATUS，0 正常）、`SinkDelayTenthMs`（0.1.0.42）。

泵不直接暴露对象给 IOCTL：`CAudioPump` 在启动/停止、配置尝试和每秒统计时把
`EAD_PUMP_SNAPSHOT` 发布到 `CAdapterCommon` 的自旋锁保护区，IOCTL 只读该副本，
避免控制设备与音频流生命周期竞争。

## 应用

`app/EadConfig/`：C# + .NET 8 + WinUI 3，unpackaged 且 self-contained
（`WindowsPackageType=None`，`WindowsAppSDKSelfContained=true`；依赖
`Microsoft.WindowsAppSDK 1.8.260921001` 与 `Microsoft.Windows.SDK.BuildTools
10.0.26100.9457`）。

界面（2026-12-20 按 Windows 11 / Fluent 设计规范重做）：

- 参考 Microsoft Learn 的 [Design guidelines — Windows apps](https://learn.microsoft.com/windows/apps/design/guidelines-overview)
  与 [Guidelines for app settings](https://learn.microsoft.com/windows/apps/design/app-settings/guidelines-for-app-settings)
  （以及 [Mica material](https://learn.microsoft.com/windows/apps/design/style/mica)、
  [Typography in Windows](https://learn.microsoft.com/windows/apps/design/signature-experiences/typography)）：
  Mica 作为窗口底层材质 + 透明自定义
  标题栏（`ExtendsContentIntoTitleBar`/`SetTitleBar`），卡片使用系统
  `CardBackgroundFillColorDefaultBrush`/`CardStrokeColorDefaultBrush`、8 px 圆角，
  单列滚动、最大宽度 1000 epx，4 px 间距节奏，Segoe UI Variable 类型层级
  （Title / BodyStrong / Body / Caption），所有颜色使用主题资源（Light/Dark 均适配，
  标题栏按钮颜色随 `ActualTheme` 更新）。
- 应用图标（2026-12-20 重做）：按 Microsoft「Design guidelines for Windows app
  icons」与 Fluent 产品图标思路绘制——透明底单一物体隐喻：冷灰蓝头梁、Fluent 蓝
  双色耳罩、橙色三段声波条，不使用通用的圆角底板 + 白色图形。造型与配色参考
  [Microsoft Fluent UI System Icons](https://github.com/microsoft/fluentui-system-icons)（MIT，`Headphones Color`、`Headphones Sound
  Wave`）和 Windows 11 自带应用（设置、录音机、媒体播放器、WinUI 3 Gallery），
  图形为本项目自绘。`Assets/EadConfig.ico` 含
  16/20/24/32/40/48/64/128/256 九个帧：16 px 用两段声波的
  `EadIcon.micro.svg`（三段在小尺寸下会糊成一块），20/24 px 用去掉双色壳层
  与投影并加粗的 `EadIcon.small.svg`，32 px 及以上用完整版
  `EadIcon.svg`。`Assets/AppIcon.png`（256 px 完整版）与
  `Assets/AppIconTitleBar.png`（256 px 小尺寸加粗版，供 28 px 自定义标题栏在
  Mica 深/浅背景上使用）由 `build_icons.py` 一并生成。
  `<ApplicationIcon>` 把 ICO 嵌入 exe；`MainWindow.ApplyWindowIcon()` 调用
  `AppWindow.SetIcon()` 设置窗口图标；`App` 构造函数调用
  `SetCurrentProcessExplicitAppUserModelID("EnhancedA2dpDriver.Config")`，给未打包应用
  固定的任务栏身份——否则 Windows 按 exe 路径分组并缓存旧任务栏图标，重建 exe
  后任务栏仍会显示旧图标。自定义标题栏用 `AppIconTitleBar.png` 替换原来的
  AccentFill 蓝牙 `FontIcon`。桌面快捷方式 `Enhanced A2DP Driver 配置.lnk` 的
  `IconLocation` 指向 `…\win-x64\Assets\EadConfig.ico,0`（不再指向 `exe,0`，
  避免 Explorer 对旧 exe 图标的缓存）。矢量源与重建脚本在
  `Assets/icon-src/`（Python + Pillow，用 Edge/Chrome headless 栅格化；
  `Assets/icon-src` 已从 WinUI 默认的 `Assets/**` Content 中移除）。
- 页头：页面标题 + 右上角「控制设备」下拉框（取代旧连接状态胶囊）；下拉框按
  蓝牙名称+地址列出全部控制设备，选择后立即切换查看/配置目标并保存到
  `config.json`；ToolTip 显示当前设备名称、控制设备路径或连接错误；未连接/
  无设备时禁用并显示对应占位文字（“未连接驱动控制设备”/“未找到驱动控制设备”），
  断连时清空旧列表与选中项。无管理员权限说明保留在页脚。
- 当前状态卡：大号当前编码（LDAC/SBC/无）+ 传输中/流已建立/空闲徽章、编码格式摘要行
  （采样率/码率/PCM 输入位深）、两列键值信息（PCM 输入格式、LDAC/LHDC 使用中质量档、
  编码器配置状态、驱动配置），底部为 `InfoBar` 状态提示（流已建立但无音频播放=
  Informational，传输中=Success，SBC+不支持采样率/协商失败=Warning/Error）。
  “传输中”以 `PumpConfigured` 为准，`Streaming` 仅表示 AVDTP 流处于 STARTED（播放停止后
  驱动会保留流最多 5 分钟）；2026-12-23 起驱动在泵停止时清零每窗口统计，避免残留帧率。
  链路拥塞告警（0.1.0.112）：播放中若 `SendMaxUs >= 5 ms`、失败/丢包数或 `Resyncs`
  增长，状态 InfoBar 显示 4 秒 Warning（发送峰值、Resync/丢包增量），提示将 LHDC
  切到 AUTO/500 kbps 或 LDAC 切到 ABR/SQ；流启动时的一次 Resync 不触发告警。
- 设置区：以 SettingsCard 风格卡片呈现「首选编码器」「LDAC 质量」
  「LHDC V5 质量」「测试音」「开机自动启动」；控制设备选择已移至页头右上角，
  不再重复出现设置卡片；每台设备独立保存/下发配置。首选编码器切换后驱动立即
  关闭并按新偏好重建当前流（播放中立即切换；未播放时关闭旧流，下次播放按新编码器
  建立），无需再改 Windows 采样率触发重协商。
  按设置页规范取消独立“应用”按钮，更改立即 `SET_CONFIG` 并保存到
  `%LOCALAPPDATA%\\EAD\\config.json`（成功/警告/失败通过 `InfoBar` 反馈，
  成功 3 秒后自动收起）；驱动控制设备未连接时先在本地保存，连接恢复后自动下发。
  页脚提供「打开 Windows 声音设置」HyperlinkButton（`ms-settings:sound`）。
- 托盘/自启动：单实例互斥锁（`Local\EnhancedA2dpDriver.Config`）+ 激活事件
  （`Local\EnhancedA2dpDriver.Config.Activate`）；再次启动 exe 会向首实例发信号
  并从托盘恢复/前置已有窗口，而不是静默退出；关闭窗口最小化到系统托盘
  （`TrayIcon.cs`，消息窗口 + `Shell_NotifyIcon`，右键菜单“打开配置/退出”）；
  “开机自动启动”开关写 HKCU Run（`"...\EadConfig.exe" --minimized`），登录后隐藏启动到托盘。
- 实时统计卡：帧率、最大延迟、唤醒/秒、发送耗时平均/最大、Resync、累计编码帧、
  已发/失败包、协商尝试次数，3 列网格；每秒轮询一次（每次打开/关闭控制设备，
  PnP 禁用/重启用时自动重连）。
- 稳定性修复（2026-12-23）：`EadNative.SetConfig` 校验驱动返回的
  `Size`/`Version`，结构不匹配时抛出明确错误而不是下发未知结构；
  `AppSettings.Normalize` 用 `Keys.ToList()` 遍历并移除 `Devices` 字典中的
  null 项，损坏的 `config.json` 不再触发 `NullReferenceException`；
  `ShowFromTray` 从托盘/激活事件线程通过 `DispatcherQueue` 切回 UI 线程再
  `AppWindow.Show()`/`Activate()`。默认质量（新设备）2026-12-23 起 LDAC 为
  `abr`；验证后本机保存的配置为 OPPO `lhdc / auto`、W820NB `auto / abr`，避免
  固定 1000/990 kbps 在瓶颈链路上产生细碎杂音。
- 验证（2026-12-23，驱动 0.1.0.109）：应用构建 0 警告/0 错误；UIA 读到页头
  “控制设备”ComboBox 且已启用，截图确认右上角显示
  `EAD - OPPO Enco Free4 (A8:E6:E8:8F:A5:AD)`，设置区无重复控制设备卡片；
  再次启动 exe 后进程数保持 1 且窗口可从托盘恢复前置。驱动 0.1.0.108 实测：
  48 kHz 播放中 AUTO→SBC 立即重协商为 SBC 48 kHz（attempts 2→3、codec 3→1、
  `fail=0`）；192 kHz/24-bit 播放中 AUTO→SBC 从 LHDC 192 kHz/1000 kbps 立即切到
  SBC 48 kHz（4:1 抽取、attempts 4→5、`fail=0`、`fps=374`）。
- 交互验证（2026-12-20，驱动仍为 0.1.0.30，仅应用改动）：深色/浅色主题截图
  检查通过；用 UI Automation 切换「仅 SBC → 仅 LDAC」、LDAC 质量
  `ABR → HQ`、测试音开→关，驱动 `GET_CONFIG`/`config.json` 均即时变化并恢复为
  `ldac / hq / 测试音关`。应用图标验证（2026-12-20，仅应用改动）：exe 内
  `PrivateExtractIcons` 可提取全部 9 个尺寸帧（16 px 为两段声波、20/24 px 为
  加粗三段、32 px 以上为完整版），运行中窗口 `WM_GETICON` 返回 40×40 图标句柄，
  深色主题标题栏、桌面快捷方式和通过快捷方式启动后的任务栏按钮截图均显示新图标
  （任务栏按钮在加显式 AUMID 前曾命中 Explorer 的旧图标缓存）。

构建：

```bat
EadA2dp\app\build-app.bat
```

产物：

```
app\EadConfig\bin\x64\Release\net8.0-windows10.0.19041.0\win-x64\EadConfig.exe
```

（整个输出目录 200+ MB，因为包含自包含 .NET 与 Windows App SDK 运行库；
`bin/` 与 `obj/` 已加入 `.gitignore`。）

命令行契约/联调工具：`test\build-ioctl-test.bat` → `test\build\ioctl_contract_test.exe`
（无参数校验契约；`--live` 读取配置与状态；`--set P E T` 下发配置）。

## 硬件验证（2026-12-20，0.1.0.24）

- 0.1.0.24 安装后服务 Running、节点绑定正常；普通权限运行
  `ioctl_contract_test.exe --live` 成功打开 `\\.\EadCtl`，读到默认配置
  （auto / HQ / 测试音关）与状态结构，证明 SDDL 无需管理员即可访问。
- 配置应用界面显示正常；在应用中把 LDAC 质量切到 SQ 后，驱动侧
  `GET_CONFIG` 变为 `eqmid=1`，诊断值 `M2LdacEq 1` / `M2LdacBitrate 606` /
  `M2PumpConfig 0xAC440201`，流保持 LDAC 44.1 kHz 立体声，`M2Failed 0`、
  `M2Rate 344`、`M2LagMs 3`；切回后设置持久化到
  `%LOCALAPPDATA%\\EAD\\config.json`。
- 用户确认：SQ 声音正常；测试音开关正常；首选编码器切“仅 SBC”后显示 SBC
  并正常出声，切回“自动”重新播放回到 LDAC；关闭重开应用后 SQ 设置保留并
  自动下发。
- 小修正：`AppSettings` 的计算属性加 `[JsonIgnore]`，`config.json` 只保留
  `PreferredCodec` / `LdacQuality` / `TestTone` 三项。
- 0.1.0.27 硬件验证：应用新增“自动（ABR）”档可正常下发并在流中看到
  HQ（990 kbps）→ SQ（660 kbps）→ HQ（990 kbps）的自动变化（配合
  `-diag` 旋钮 `M2AbrForceBad=1/0`）。
- 桌面快捷方式：`Enhanced A2DP Driver 配置.lnk` 指向应用构建输出
  `app\EadConfig\bin\x64\Release\net8.0-windows10.0.19041.0\win-x64\EadConfig.exe`，
  `IconLocation` 指向同目录 `Assets\EadConfig.ico,0`
  （通过 `app\build-app.bat` 重新构建后路径不变）。

## 2026-12-22：状态结构升级后的兼容修复

- 现象：0.1.0.68 驱动运行时应用显示“未连接驱动控制设备”、设备下拉框为空。
- 根因：0.1.0.62 将 `EAD_STATUS` 从 180 字节扩到 196 字节（新增 AVRCP 诊断
  字段）并同步了 `EadNative.cs`，但应用二进制仍是 06:43 的旧构建（结构仍是
  180 字节）；驱动对 `OutputLength < sizeof(EAD_STATUS)` 返回
  `STATUS_BUFFER_TOO_SMALL`，`Poll()` 把所有异常统一吞成“未找到驱动控制设备”。
- 修复：`EadNative.GetStatus` 改为申请 512 字节输出缓冲区并按已知结构前缀
  拷贝（未来驱动在 `EAD_STATUS` 尾部追加字段时旧应用仍可工作，超出长度只
  校验 `Size`/`Version` 与最小长度）；`Poll()` 保留每个控制设备的最后错误，
  区分“未找到控制设备”和“控制设备存在但无法读取/结构不匹配”，后者在状态卡
  `InfoBar` 显示具体错误与版本匹配提示。
- 验证：重新构建 `app/build-app.bat`（0 警告/0 错误）并重启应用后，UIA 读到
  “已连接驱动控制设备（2）”，设备下拉为 `EAD - EDIFIER W820NB 双金标版` 与
  `EAD - OPPO Enco Free4`，播放时显示“传输中”与 LDAC 990 kbps/24-bit 状态。
