# TriForge-Drivers

Experimental Windows 11 ARM64 drivers for the **13-inch M5 MacBook Air (J813, T8142)**.
TriForge maintains this distribution independently. It requires a compatible platform boot environment. No Windows image, bootloader, Apple firmware, device calibration or private signing keys are included.

[Release notes](https://github.com/ByEUDay/TriForge-Drivers/releases/tag/j813-v0.1.0) · [Driver bundle](https://github.com/ByEUDay/TriForge-Drivers/releases/download/j813-v0.1.0/TriForge-J813-Drivers-arm64.zip) · [Installer manifest](https://github.com/ByEUDay/TriForge-Drivers/releases/download/j813-v0.1.0/manifest.json) · [SHA-256](https://github.com/ByEUDay/TriForge-Drivers/releases/download/j813-v0.1.0/SHA256SUMS)

## Installer integration

Pin the tag `j813-v0.1.0` and the manifest digest from the trusted installer. The release manifest lists exact download URLs, byte counts, SHA-256 hashes, hardware IDs, INF paths and prerequisites. Each component ZIP uses the same paths as the combined ZIP. Check `board`, `soc`, architecture, Windows build (26100 or newer), platform handoff and hardware IDs **before** selecting a package. Skip unmatched components. Verify each archive before extraction. A verified download alone does not authorize trusting a test certificate.

| Manifest key | Released version | INF relative to extraction root | Prerequisite |
| --- | --- | --- | --- |
| Input | 0.1.0.14 | `Input/driver/j813mtp.inf` | SLNT0002, Windows VHF, local touch firmware |
| WiFi | 0.2.3.11 | `WiFi/driver/j813wlan.inf` | N1 Alpha 1902, subsystem 4E16106B, boot mailbox |
| GPU | 0.1.889.0 | `GPU/driver/AppleAgxWddm.inf` | AURA8171, J813 unified GPU and DCP handoff |
| Audio | 0.1.351.886 | `Audio/driver/AppleAopAudio.inf` | AURA8157, A3 tuning, APO and SpeakerGuard |
| N1Control | 0.1.2.0 | `N1Control/driver/j813n1.inf` | Optional PCI control probe only |
| Storage | 0.2.0.7 source | `storage/ans` | Target-specific GPT boundaries and identifiers |

Use the INF of each selected component with its matching files. Do not recursively install every INF. Test-signed development builds require an independently configured test environment. The included public certificates are for identifying signers. This release does not install certificates, change boot policy or modify partitions.

## 实机范围与依赖

- **键盘与触控板** 支持内置键盘、移动和点击。触控板固件由目标机引导层提供，或由安装器在本机准备 `%SystemRoot%\System32\J813Mtp\tpmtfw-j813.bin`。WinPE 另需匹配的 VHF/HID 组件。多指手势和 USB-C 实验版未收录。
- **Wi-Fi** 使用 Windows 任务栏连接，依赖 J813 引导层初始化 N1 并提供共享邮箱。只安装 INF 无法替代这个过程。已正常绑定的控制设备可以保留。无需收集或导出 Wi-Fi 密码。
- **GPU** 同目录下的 SYS、DLL、JSON、INF 和 CAT 必须配套。保留基本显示恢复方案。可在 GPU 目录运行 `gpu889.exe bound` 检查绑定，运行 `gpu889.exe check` 测试像素回读。不要在其他机型上运行启动辅助工具。
- **音频** 目标机需自行提供与本机匹配的完整 `Audio/tuning`，包括 `manifest.json` 与 `AID42`。缺少时跳过音频组件。仅在受支持的测试环境中，以管理员身份运行 `Audio\INSTALL.cmd`。若返回 2，重启后再运行一次。返回 0 后重启，运行 `REPAIR34.cmd` 验证端点和保护服务。若保护检查失败，保持静音。切勿沿用另一台机器的校准文件。麦克风未单独确认。
- **存储** 已安装的 ANS 绑定本机分区。请在安装器侧为每台目标机生成并验证配置。实验性 SMC 不在本次发布中。

本次选择以一台 J813 的 Windows 驱动绑定和实机反馈为依据。发布版重新签名的 GPU 桥接库与音频内核只替换了只读数据里的构建路径。SpeakerGuard、APO 和音频安装流程经过重新构建或整理，发布组合仍需实机复测。

[Build instructions](https://github.com/ByEUDay/TriForge-Drivers/blob/j813-v0.1.0/BUILD.md) · [Component provenance](https://github.com/ByEUDay/TriForge-Drivers/blob/j813-v0.1.0/NOTICE.md)
