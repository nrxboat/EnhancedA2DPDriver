# 安全策略（Security Policy）

Enhanced A2DP Driver (EAD) 包含运行在 Windows 内核态（`EadA2dp.sys`）的蓝牙音频驱动，
安全问题可能影响系统稳定性或权限边界，请谨慎处理。

## 报告安全问题

- **不要**在公开 Issue 中披露未修复漏洞的利用细节、PoC 或崩溃转储。
- 请使用 GitHub 仓库的 **Private vulnerability reporting / Security Advisories**
  （仓库 Settings → Security）私下联系维护者，说明：
  - 受影响的版本/提交、Windows 版本、蓝牙适配器与耳机型号
  - 复现步骤/最小 PoC、预期影响
  - 相关日志或崩溃信息（请先移除个人隐私数据）

## 支持范围

- 当前仅测试签名开发预览版（0.1.0.116 及附近版本），只在 Windows 11 26H2 x64 上验证过。
- 未实现生产级签名/安装器；请不要在生产环境部署测试签名驱动。
- 由于驱动需要内核权限，测试时建议使用专用测试机/虚拟机，并避免长期关闭
  Secure Boot/驱动签名强制。

## 已知非安全问题

- AVRCP 的部分实现/标准缺口（元数据、Browsing、通知、分片等）见
  `docs/avrcp-review-2026-12-21.md` §9。
- 音频链路高码率拥塞（固定 LHDC 1000/LDAC HQ 990 kbps）属于已知功能限制，
  见 `README.md` 与 `docs/audio-pump.md`。
- 其他已知限制见 `docs/limitations-2026-12-20.md`。
- **杀毒软件误报**：自行构建/测试签名的内核驱动可能被杀毒软件启发式规则误报。已知
  火绒会将新构建的 `EadA2dp.sys` 报为 `Trojan/W64.ShellLoader.ht!crit` 并隔离，或在
  `pnputil` 安装时删除临时解压文件。确认来源无误后可对项目目录、`driver\build`、
  `C:\Windows\System32\DriverStore\Temp` 及用户 `Temp` 添加排除项；详见 `README.md`
  的“杀毒软件误报”章节。
