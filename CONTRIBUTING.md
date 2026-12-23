# 贡献指南（Contributing to EAD）

感谢关注 Enhanced A2DP Driver (EAD)。提交代码前请阅读以下约定。

## 1. 基本规则

- 只从 **公开规范/公开文档**（Bluetooth SIG A2DP/AVDTP/AVCTP/AVRCP/SBC 等、
  Microsoft Learn/WDK 头文件）获取协议常量与行为依据。
- **不要**从任何第三方驱动/商业实现复制、提取或反编译代码、数据表或常量；
  参考行为只能作为互操作性说明。
- 不要提交任何私钥、PFX、测试证书或签名密码（`.gitignore` 已忽略 `*.pfx`/`*.cer`，
  但仍请自行检查提交内容）。
- 项目代码采用 Apache License 2.0（见根目录 `LICENSE` / `NOTICE`）；提交 PR 即表示
  同意你的贡献按 Apache-2.0 发布。
- 请勿在仓库中提交构建产物（`build/`、`bin/`、`obj/`、`*.sys` 等已忽略）。

## 2. 开发环境

- Visual Studio（含 C++ 桌面工具链 / WDK 组件）
- Windows SDK / WDK 10.0.26100
- .NET 8 SDK（配置应用）

构建脚本会自动查找 Visual Studio（`vswhere` 回退），但 WDK/SDK 路径仍按
`C:\Program Files (x86)\Windows Kits\10` 假定；如你的环境不同，请调整脚本或先在 Issue 说明。

```bat
driver\build-driver.bat
driver\build-driver.bat -diag
driver\build-analyze.bat
app\build-app.bat
test\build-acceptor-test.bat
test\build-harness.bat
test\build-avrcp-test.bat
test\build-ioctl-test.bat
test\build-resample-test.bat
test\build-volume-test.bat
test\build-lhdc-test.bat
```

测试驱动需要管理员权限、开启测试签名并信任本地测试证书；只在自己的测试机/虚拟机上做，
不要引导普通用户长期关闭驱动签名强制或 Secure Boot。

CI（`.github/workflows/ci.yml`）会在 `windows-latest` 上通过
`test\run-all-tests.bat` 构建并运行全部用户态测试，以及 `app\build-app.bat` 构建配置
应用；驱动构建（依赖 WDK）仍建议在本地执行 `driver\build-driver.bat` 与
`driver\build-analyze.bat`。

## 3. 代码约定

- **C/C++**：保持 `/W4` 警告干净（WDK 头文件警告除外）；内核代码不得在
  DISPATCH_LEVEL 做分页访问；跨线程共享状态用已有的自旋锁/快照约束；新增诊断优先走
  `BthDiag`（`-diag` 构建）而不是生产代码中的无条件日志。
- **C# / WinUI**：保持 `Nullable` 开启、零警告构建；UI 事件处理中不要阻塞 UI 线程。
- **文档**：行为/协议/ABR/IOCTL 变更需同步更新 `docs/audio-pump.md`、
  `docs/bth-transport.md`、`docs/config-app.md`、`docs/avrcp-review-2026-12-21.md`
  或 `docs/DEVELOPMENT.md` 中对应章节；用户可见变化同步更新根目录 `README.md`。
- **不要**顺手重排无关代码或改动历史审核/限制文档的旧结论（新增更新说明即可）。

## 4. PR 检查清单

- [ ] `driver\build-driver.bat` 与 `driver\build-driver.bat -diag` 通过
- [ ] `driver\build-analyze.bat` 无项目代码告警
- [ ] 相关用户态测试通过（至少 `test\build-acceptor-test.bat`、`test\build-harness.bat`、
      以及受影响的测试）
- [ ] `app\build-app.bat` 0 警告/0 错误（若改动应用）
- [ ] 有硬件验证说明（耳机型号、Windows 版本、codec/采样率、关键日志或状态字段）
- [ ] 更新相关文档；确认没有提交私钥/构建产物

## 5. 报告问题

请在 Issue 中提供：

- Windows 版本（`winver`）、蓝牙适配器型号
- 耳机型号与支持的编码器
- 复现步骤、预期与实际结果
- 是否使用测试签名/哪个版本
- 相关状态：`EadConfig` 截图或 `%LOCALAPPDATA%\EAD\config.json`（注意不要包含隐私信息）、
  以及 `driver` 诊断信息（如有）
