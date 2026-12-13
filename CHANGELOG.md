# 更新日志 (Changelog)

## v1.3.1 (2026-12-13)

### 修复与优化
- **彻底消除开启 Wi-Fi 时 USB DAC 的间歇性轻微卡顿**：
  - 实机定位根因为 TrimUI Brick 原厂内核默认以 `console=ttyS0,115200 loglevel=8` 启动，联网状态下 `xradio` Wi-Fi 驱动每 2～8 秒打印 ~500 字节 `<3>` 警告日志，导致 115200 波特率轮询串口关中断忙等长达 **30～46 ms**，抽空 USB EHCI/OHCI 等时 URB 队列。
  - 在 `launch.sh` 启动 `vibe` 前自动将 `/proc/sys/kernel/printk` 设为 `1 4 1 7`（仅静默未接线的 `ttyS0` 串口输出，`dmesg` 内存日志与致命崩溃打印照常保留），实测 `xradio` 事件耗时由 ~45 ms 降至 <1 ms，60 秒连续播放实测 0 XRUN、最大抖动仅 0.67 ms。
- **位深音频管线改为默认自动匹配 DAC 最高位深（`32 → 24 → 16-bit`）**：
  - 修复此前开启高位深管线时无条件尝试 `plughw S32` 导致纯 16-bit USB DAC（如 KZ Acoustics M4）被迫走 `plughw S32 → S16` 截断链路的问题，现在按 DAC 硬件支持掩码严格依次匹配 `S32_LE → S24 → S16_LE`（纯 16-bit DAC 直接独占 `hw:N,0 S16_LE`）。
  - 同步更新 USB 音频中心菜单文案为「位深音频管线 / 自动匹配最高位深 (32-bit / 24-bit / 16-bit)」。

---

## v1.3.0 (2026-12-13)

> **⚠️ 最低依赖说明**：内置声卡 24-bit 独占直通、设备绑定独立 EQ 与 3.5mm 热插拔联动需配套 **[UsbAudioBrick >= v2.0.0](https://github.com/Shizzle904/UsbAudioBrick/releases/tag/v2.0.0)**（依赖 `v2.0.0` 新增的全志 `sun50iw10-codec` `S24_LE` MSB 左对齐修复、`/tmp/usbeq_builtin_params.bin` 独立 SHM 与 `hp_plugged` 监听）。

### 新增与优化
- **内置声卡 24-bit 独占无损直通（默认前台独占，切后台自动释放）**：
  - 未接 USB DAC 时，前台默认启用 `ENGINE_ROUTE_BUILTIN_DIRECT`（路线 A：`plughw:audiocodec,0` + `AUDIO_S32SYS` → `usbeq` → `S24_LE` 24-bit 直通），支持 `44.1 / 48 / 96 / 192 kHz` 按轨自适应与 PCM 超采样（`44.1 kHz` 关闭超采样时锁相 `22.5792 MHz` 0 ppm 独立时钟；开启超采样时经高精度 48k 族升频至 `192 kHz`）。
  - 点击「后台继续播放」自动回退至 `PlaybackDmix` 与桌面/游戏无缝混音，返回前台自动重新接管 24-bit 独占直通。
  - 内置声卡硬门禁禁用 Native DSD / DoP，保留用户为 USB DAC 配置的 DSD 偏好并在内置态自动安全回退至 PCM `192 kHz`（界面明确标注 `[内置→PCM]`）。
- **USB DAC 与内置声卡「设备绑定独立 EQ」及 3.5mm 热插拔联动**：
  - 随当前输出设备自动独立读写 USB EQ 与内置 EQ（`/tmp/usbeq_params.bin` / `/tmp/usbeq_builtin_params.bin` 及 `settings.json`），两套调音互不干扰；内置全局 EQ 开启时同样自动旁路播放器自带 EQ 防双重 EQ。
  - 新增 3.5mm 耳机插拔实时感知：插入刷新状态徽章不中断播放，拔出按热插拔策略自动暂停防外放。
- **播放界面动态多行布局与源文件完整详情**：
  - 重构播放页状态提示区为流式自动折行胶囊组（输出路由 / 实际位深与采样率 / 超采样滤波器 / 设备绑定 EQ），彻底消除超长单行省略截断。
  - 将原 `(PCM 16-bit)` 升级为动态自适应（1~2 行）的「正在播放文件详情」卡片，完整呈现编码格式、源位深、源采样率、比特率（kbps）与声道数。

---

## v1.2.0 (2026-12-12)

### 新增与优化
- 独立解耦 HQPlayer 风格两阶段 SoC 实时超采样与 1-bit DSD 引擎（5 款风格前置滤波 + 6 款高精度基准滤波，支持 `CLANS-7` / `Trellis-4` EC DSD64/128 及 `usbdevfs` 独占 `Native DSD256`）。
- Lipshitz 5-tap 心理声学噪声整形抖动、动态真峰值（True-Peak ISP）防削波限幅器、三标签硬件中心与 `card 0` USB DAC 冷启动支持。

---

## v1.1.3 (2026-12-04)

### 新增与优化
- **Allwinner A133P 独立 CPU 降压引擎（`tcs4838 @ i2c-6 0x41 REG 0x00`）与降压挡位选择**：
  - 保持全部现有亮屏 CPU 预设（`默认 / 600M / 816M / 1.2G / 最高频`）与息屏省电预设（`关闭 / 816M·4核 / 600M·3核 / 408M·双核`）频点不变，按实机 4 核满载校验结果配置留有安全裕量的独立降压表：
    - `408 MHz`（息屏极致）：原厂 `900.0 mV` → 推荐 `-100.0 mV`（`800.0 mV`）/ 保守 `-62.5 mV`
    - `600 MHz`（亮屏极度省电 / 息屏均衡）：原厂 `900.0 mV` → 推荐 `-87.5 mV`（`812.5 mV`）/ 保守 `-50.0 mV`
    - `816 MHz`（亮屏省电降温 / 息屏轻度）：原厂 `900.0 mV` → 推荐 `-75.0 mV`（`825.0 mV`）/ 保守 `-37.5 mV`
    - `1200 MHz`（亮屏均衡）：原厂 `937.5 mV` → 推荐 `-62.5 mV`（`875.0 mV`）/ 保守 `-37.5 mV`
    - `2000 MHz`（亮屏高性能）：原厂 `1250.0 mV` → 推荐 `-50.0 mV`（`1200.0 mV`）/ 保守 `-25.0 mV`
  - 在 `MENU → 硬件与电源设置` 子菜单新增 **`CPU 降压`**（`关闭 / 保守降压 / 推荐稳压`，默认 `推荐稳压`，支持中英双语并持久化至 `settings.cfg` 的 `cpu_uv_mode`），启动自动探测 `tcs4838` 可写性并实时回读显示实际降压幅值与核压。
- **三重硬件稳压安全护栏、前后台无缝让权与崩溃兜底**：
  - 启用降压时对非默认亮屏与息屏频点采用 `performance` 锁频（防 `ondemand` 变频覆写核压），`系统默认` 下严禁悬空降压；切频、息屏唤醒恢复核心、切入后台播歌让权游戏及退出程序时均严格遵循「先恢复原厂电压再切频/恢复核心」；
  - 硬性钳位 `vsel >= 5`（`>= 775.0 mV`），并在 `/tmp/vibe_uv_stock` 记录原厂电压字节供 `launch.sh` 异常退出时安全恢复电压、4 核与 `ondemand` 调频。

---

## v1.1.2 (2026-12-03)

### 修复与优化
- **完善 USB 传歌模式（MTP）对 Windows PC 的原生即插即用支持**：
  - `pkg/usbmusic.sh` 切换为纯 MTP Gadget 配置（`/bin/setusbconfig mtp`），并写入接口级 MS OS 描述符（`functions/mtp.gs0/os_desc/interface.MTP/compatible_id = "MTP"`）及刷新 `bcdDevice`，彻底解决 Windows 端无法枚举 WPD 设备的问题，实现 **Windows / Linux 双平台** 稳定识别与免卸载直传 `/mnt/SDCARD/Music`。
- **退出 USB MTP 模式后不再占用 SD 卡挂载点**：
  - `pkg/usbmusic.sh` 的 `stop_usb()` 在拉起系统默认 `MtpDaemon` 前切换工作目录至 `/`，避免退出后仍持有 `/mnt/SDCARD` 引用。

---

## v1.1.1 (2026-12-03)

### 修复与优化
- **彻底修复 TrimUI Brick Stock OS 下 USB 传歌模式（MTP）无法启动的问题**：
  - 实机定位根因为官方 Stock OS 精简版 BusyBox 缺少 `unshare` 命令；
  - 在 `vibe` 中新增原生 Linux `unshare(CLONE_NEWNS)` + `mount(MS_BIND)` 内核系统调用入口（`./vibe --mtp-ns <music_dir>`），并更新 `usbmusic.sh` 优先调用，无需依赖外部 `unshare` 二进制即可在隔离挂载命名空间中拉起 `MtpDaemon` 且零泄漏 `/mnt/UDISK`。
- **设置菜单 MTP 开启态醒目高亮与文字提醒**：
  - 开启 USB 传歌模式后，硬件设置子菜单中 `USB 传歌 (MTP)` 卡片自动亮起绿色高亮底色/描边与 `● USB 传歌 (MTP): 已开启 · 连接电脑 (A关闭)` 提示；
  - 主菜单右列「硬件与电源」入口自动附带 `[● MTP 已开]` 标识，主菜单底部同步展示绿色运行状态横幅提醒。

---

## v1.1.0 (2026-12-03)

面向 TrimUI Brick (`TG3040`) 的大型架构重构、性能跃升与听歌体验全面升级版本：

### 新增功能与听歌体验
- **同步歌词显示（`.lrc` / 内嵌 `LYRICS` & `USLT`）**：支持双语同时间戳自动分行、增强 LRC 内联时间标签清洗、间奏空时间戳停顿、UTF-16 LE/BE BOM 兼容与 `MENU` 快捷 `±0.5s` 时间偏移微调；仅在打开歌词/暗夜视图时按需加载，不阻塞切歌渲染。
- **睡眠定时器与 15 秒平滑淡出**：支持 `15/30/45/60 分钟`、`播完当前曲`、`播完当前专辑`，最后 15 秒线性淡出音量后自动暂停、保存进度并熄灭灯效。
- **ReplayGain 响度均衡**：自动解析曲目 `REPLAYGAIN_TRACK_GAIN` / `REPLAYGAIN_ALBUM_GAIN` 标签，支持「关闭 / 单曲 / 专辑」三档平滑增益。
- **文件夹浏览器、多维排序与首字母快跳**：顶栏扩展至 6 大页签（新增 `文件夹` 直览 `/mnt/SDCARD/Music` 目录层级），支持多维排序与 `L2/R2` 首字母分组快跳气泡。
- **底部迷你播放条与完整断点续播**：浏览页底部新增紧凑迷你播放条，补齐歌单队列（`q_kind=4`）与文件夹队列（`q_kind=5`）完整断点续播上下文。
- **当前播放队列弹窗 & 一键收藏**：播放页 `MENU` 可直览并跳转队列曲目；新增内置「我喜欢的音乐 (Favorites)」置顶歌单与红心收藏快捷键。
- **暗夜床头专属视图 & 空曲库友好引导**：暗夜模式播放页升级为低对比护眼床头时钟视图（显示时间、电量、定时倒计时并自动暂停频谱）；空曲库允许正常进入主界面。
- **视觉质感全面升级**：全面切换为 9-Slice SDF 抗锯齿圆角纹理（消除直角毛刺）、底栏按键胶囊、选中行长标题低功耗走马灯、列表滚动条、播放页音频链路胶囊徽章与微电平条。

### 架构模块化与性能跃升
- **全仓模块化重构**：将原 5,954 行单文件 `src/main.c` 拆分为 `src/app_state.h` + 17 个独立 UI/服务/页面模块（`main.c` 瘦身至 360 行，-94%），引入表驱动 `ScreenOps` 状态机；同步将 `engine`（5 模块）、`platform`（4 模块）、`usbaudio`（3 模块）、`library`（3 模块）、`browse`（2 模块）、`dl`（2 模块）与共享 `sysfs_util` 全面解耦。
- **音频引擎与热路径优化**：`audio_cb()` 融合 EQ + 增益斜坡 + 立体声 VU 为单遍处理（带宽降 ~60%）；EQ 升级为 64-bit 3 槽无锁三缓冲消除连按撕裂；`wait_space()` 改用 `CLOCK_MONOTONIC` 免疫无 RTC 掌机 NTP 跳变；支持 300ms Seek 防抖与 8MB 缓冲内 0ms 瞬时跳转；解码线程复用 `AVPacket`/`AVFrame` 且暂停切采样率零轮询。
- **图形、曲库与续航优化**：升级 512 槽 Hash LRU 文本缓存与 $O(\log L)$ 二分截断；封面圆角/模糊/取色全部下沉后台线程并限流 4 张/帧上传 + 40MB 压缩磁盘缩略图缓存 + $O(150)$ 紧凑 LRU；虚拟文件夹查询改用 `g_by_path` 二分（$O(N \times D) \to O(\log N + K)$）；红心查询 $O(1)$ 位图化；走马灯停顿期零 30fps 空转；Wi-Fi 图标与底栏胶囊缓存；`frame_hex` 25Hz 持久化 fd；`Makefile` 升级为并行增量编译 + `--gc-sections` 裁剪。
- **并发安全与遗留清理**：修复 `START` 键冲突、空队列除零、`SCHED_FIFO` 线程局部存储、息屏 USB DAC 拔出 1.5s 快检、原子写盘 + `fsync`、ARM64 原子内存序、预览主题息屏回滚与多处边界越界；清理损坏的旧脚本、失实测试入口与零调用死代码。

### ✅ 历史已知问题（已修复）
- ~~**USB 传歌模式（MTP）暂时无法使用**~~：**已于 `v1.1.1`–`v1.1.2` 彻底修复**，现已完整支持 Windows 与 Linux PC 通过 MTP 直连传输 `/mnt/SDCARD/Music`（无需卸载 SD 卡，不与后台服务冲突）。

---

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
