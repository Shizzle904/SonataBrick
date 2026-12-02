# 更新日志 (Changelog)

## v1.0.0 (2026-12-02)

基于 [`Ponjen/Vibe-A-Vibecoded-Music-Player-for-the-TrimUI-Brick`](https://github.com/Ponjen/Vibe-A-Vibecoded-Music-Player-for-the-TrimUI-Brick) 的首个 **`SonataBrick`** 正式版本，面向 TrimUI Brick (`TG3040`) 深度整合硬件控制、高解析 USB 音频直通与中文体验：

### 新增功能
- **全面中文 UI 与双语切换**：默认简体中文，覆盖顶栏、曲库浏览、正在播放、内置均衡器、标签编辑、歌单、本地搜索、下载器与后台 OSD 提示，支持在设置面板即时切换 `简体中文 / English`。
- **两列式分区设置面板**：采用与 `KikoeruBrick` 一致的双列分区卡片面板（左列「播放与曲库」/ 右列「系统与硬件」），支持 `L1/R1` 快捷切列与 `左右/A` 即时调节。
- **UsbAudioBrick 深度联动与 Hi-Res 直通**：
  - 零硬依赖门控探活，支持应用内一键启动 `usbaudio_daemon`；
  - 升级音频引擎至 8 MB 多格式（`32-bit Float / S32 / S16`）环形缓冲，支持原生采样率自适应匹配与同频无缝 Gapless；
  - 支持 USB DAC 热插拔自动切换续播与拔出自动暂停（防外放）；
  - 新增 `USB 音频联动设置`、`USB DAC 硬件详情`（展示实时 `hw_params` 与全部 Altset）及播放页实时音频链路徽章。
- **机身电源键独占接管与防系统 S3 挂起**：通过 `EVIOCGRAB` 独占 `axp2202-pek` 电源键并管理 `/tmp/stay_awake` / `/tmp/stay_alive`；短按安全息屏/毫秒级唤醒（仅使用 `/dev/disp` 保护系统 OSD），长按 `1.5s` 唤醒并弹出「保存进度并关机」确认弹窗；切后台游戏播歌时自动礼让释放。
- **自适应响度立体声 RGB LED 音频律动**：23 槽位 `frame_hex` 驱动 Brick 14 颗物理灯珠随左右声道起伏，新增实时 dBFS 动态范围/响度窗口追踪与感知 Gamma 曲线（`0.05 + 0.95 * vu²`），支持「音频律动 / 静态跟随 / 关闭」三档与低电量自动礼让。
- **省电模式、CPU 调频与暗夜模式**：新增 4 档息屏省电（含极致 `408 MHz` 双核 + 息屏关灯）、5 档亮屏 CPU DVFS（严格 `min -> max -> min` 写入顺序）及暗夜低亮度遮罩模式（支持防误触锁与联动 `UsbAudioBrick` 自动切暗夜 EQ）。
- **文件夹外部专辑封面自动回退**：无内嵌封面时自动扫描同目录外部图片，优先匹配 `cover` / `folder` / `front` / `album` / `artwork` 等常见命名，支持 `JPG / JPEG / PNG / WebP / BMP`。

### 系统与构建改进
- 修复原版 `launch.sh` 依赖 Stock OS 缺失的 `setsid` 命令问题，新增 512 KB 日志轮转与崩溃后硬件状态兜底恢复；
- `Makefile` 开启 `-D_FORTIFY_SOURCE=2 -fstack-protector-strong -Werror=format-security`；
- 新增 NAS Dockge 远程交叉编译脚本（`scripts/dockge_build.py`）与 Dropbear SSH 流式原子部署脚本（`scripts/deploy_ssh.py`）；
- 掌机应用路径统一为 `/mnt/SDCARD/Apps/SonataBrick`。
