# 第三方组件与许可声明（Third-Party Notices）

EAD 自身代码采用 **Apache License 2.0**（见根目录 [`LICENSE`](LICENSE)）。
以下为本项目使用或参考的第三方组件；分发二进制或源码时需保留其对应许可与声明。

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

## 第三方许可文本

### Apache License 2.0
本项目及 `libldac`、`LHDC-V5-Encoder` 使用 Apache-2.0；完整文本见根目录
[`LICENSE`](LICENSE)、`third_party/libldac/LICENSE`、`third_party/lhdcv5/LICENSE`。
`libldac` 额外的 Sony 认证声明保留在 `third_party/libldac/NOTICE`。

### BSD-3-Clause (KISS FFT)
```text
Copyright (c) 2003-2010, Mark Borgerding
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

1. Redistributions of source code must retain the above copyright notice,
   this list of conditions and the following disclaimer.
2. Redistributions in binary form must reproduce the above copyright notice,
   this list of conditions and the following disclaimer in the documentation
   and/or other materials provided with the distribution.
3. Neither the name of the author nor the names of its contributors may be
   used to endorse or promote products derived from this software without
   specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
POSSIBILITY OF SUCH DAMAGE.
```

### MIT (Microsoft sysvad, Fluent UI System Icons)
```text
Copyright (c) Microsoft Corporation

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## 待办

- [x] 确定根目录 `LICENSE`（Apache-2.0）。
- [ ] 在正式二进制分发前核对并随包附带各组件完整许可证文本/版权声明。
- [ ] 评估 LHDC（Savitech/HWA）与 LDAC（Sony 认证）在商业分发场景下的授权要求。
