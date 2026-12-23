# 第三方组件与许可声明（Third-Party Notices）

EAD 自身代码的许可证尚未最终确定（仓库暂无根 `LICENSE`）。以下为本项目使用或参考的
第三方组件；分发二进制或源码时需保留其对应许可与声明。

| 组件 | 位置/来源 | 许可证 | 说明 |
|---|---|---|---|
| [**libldac**](https://android.googlesource.com/platform/external/libldac)（Sony / AOSP） | `third_party/libldac`（子模块，commit `eeee1a3`） | Apache-2.0 | 原样链接，未修改；`NOTICE` 含 Sony LDAC 认证说明，商业产品使用 LDAC 可能需完成 Sony 认证流程 |
| [**LHDC-V5-Encoder**](https://github.com/WillyBilly06/LHDC-V5-Encoder) | `third_party/lhdcv5`（子模块，commit `3f9d198`） | Apache-2.0 | C99 移植实现；LHDC/Savitech 相关商业授权/认证需另行评估 |
| [**KISS FFT**](https://github.com/mborgerding/kissfft) | `third_party/lhdcv5/src/lhdcv5_fft.c` | BSD-3-Clause | Copyright (c) 2003-2010 Mark Borgerding（见文件头 SPDX 注释与上游 README） |
| [**Microsoft Windows-driver-samples / sysvad**](https://github.com/microsoft/Windows-driver-samples/tree/main/audio/sysvad) | GitHub `microsoft/Windows-driver-samples` | MIT | 仅作为 PortCls/WaveRT 音频端点骨架参考，未直接复制代码 |
| [**Microsoft Fluent UI System Icons**](https://github.com/microsoft/fluentui-system-icons) | GitHub `microsoft/fluentui-system-icons` | MIT | 应用图标造型参考；`Assets/icon-src/` 为本项目自绘 SVG |

## 协议规范

实现所依据的协议字段与流程来自 [Bluetooth SIG 公开规范](https://www.bluetooth.com/specifications/specs/)
（A2DP 1.3.2/1.4、AVDTP 1.3、AVCTP/AVRCP 1.4/1.6、SBC Annex B 等）以及
[Microsoft 公开文档/WDK 头文件](https://learn.microsoft.com/windows-hardware/drivers/)；代码与
常量表为本项目独立编写，不含从商业/第三方实现复制或提取的内容。

## 待办

- [ ] 确定根目录 `LICENSE`（开源许可证选择）。
- [ ] 在正式二进制分发前核对并随包附带各组件完整许可证文本/版权声明。
- [ ] 评估 LHDC（Savitech/HWA）与 LDAC（Sony 认证）在商业分发场景下的授权要求。
