<p align="center">
  <img src="pkg/icon.png" width="112" height="112" alt="SonataBrick Icon" />
</p>

<h1 align="center">SonataBrick</h1>

<p align="center">
  专为 <strong>TrimUI Brick (<code>TG3040</code> / Allwinner A133P / Stock OS)</strong> 深度定制的原生 <strong>C99/C++14 + SDL2 + FFmpeg</strong> 高解析本地音乐播放器（基于 <a href="https://github.com/Ponjen/Vibe-A-Vibecoded-Music-Player-for-the-TrimUI-Brick">Vibe</a> 独立演进的 Hard Fork 衍生版）
</p>

> **🎧 推荐/最低版本依赖：[UsbAudioBrick >= v2.0.0](https://github.com/Shizzle904/UsbAudioBrick)（内置声卡 24-bit 无损直通 + Type-C USB DAC 独立 EQ 深度联动）**
>
> `SonataBrick` 内置与 `UsbAudioBrick` 的**零强耦合深度联动引擎**：自动检测安装状态与应用内一键拉起后台服务；支持 `hw:N,0` 直接独占 `S32_LE`（最高 `384 kHz`）与 **Native DSD64 / DSD128 / DSD256 (`11.29 MHz`)** 直驱；支持热插拔无缝切换、拔出自动暂停防社死、USB DAC 线控 HID 按键（`1x` 暂停 / `2x` 下一曲 / `3x` 上一曲）及暗夜模式自动切 EQ。

---

## 📸 界面预览

| 专辑浏览（霓虹光晕 & 外部文件夹封面回退） | 正在播放（氛围模糊背景 / 频谱动效 / USB DAC 链路徽章） |
| :---: | :---: |
| ![专辑浏览](docs/preview_browse.png) | ![正在播放](docs/preview_now.png) |

| 两列式分区功能与硬件设置 (`MENU`) | USB 音频联动设置 (`UsbAudioBrick`) |
| :---: | :---: |
| ![两列式分区设置面板](docs/preview_menu.png) | ![USB 音频联动设置](docs/preview_usb.png) |

---

## 🎵 核心特性一览

### 1. 无损高解析播放管线 & SoC 实时超采样 / 原生 DSD256 引擎
- **无损直通音频链路**：进程内静态编译 `FFmpeg 6.1.1`（`MP3 / FLAC / OPUS / OGG / M4A / ALAC / WAV`），全链路 `F32` 8 MB 滞回环形缓冲；USB DAC 优先直连 `hw:N,0` `S32_LE`（绕过 ALSA `plug` 隐式转换），支持 `44.1 ~ 384 kHz` 原生自适应直通与同频 Gapless 无缝衔接；内置扬声器/3.5mm 严格对齐硬件 `48 kHz`。
- **心理声学噪声整形抖动 & 动态真峰值限幅**：输出量化内置 Lipshitz 5-tap ATH 心理声学噪声整形 TPDF 抖动（`<= 48 kHz` 在人耳最敏感 `1.5–5.5 kHz` 频段底噪降低 `16.7 dB`，`>= 88.2 kHz` 24-bit 自动切换安全二阶高通抖动）；标配 `1.5 ms` 前瞻 **动态真峰值（True-Peak ISP）防削波限幅器**，低于 `-0.10 dBFS` 保持 `0 dB` 零损原值。
- **11 种高精 SoC 实时超采样与 1-bit DSD 算法**（按实机算力升序分类弹窗选择）：
  - **极速高精 PCM**：`SoXR 33-bit`（99% 带宽，线性 / 混合相位）、`r8brain 64-bit 218 dB`（0.5% 陡降，最小相位 / 线性），`408 MHz` 息屏极致省电下亦可流畅运行。
  - **64-bit 超长抽头 FDL**：`131K 64-bit Sinc-L (WTA 级)` 与 `65K 64-bit 高斯消振 (Gauss-XLA)`，基于 NEON SIMD `pffft_double` 均匀分段频域卷积。
  - **1-bit DSD 与前瞻 EC 调制**：双核并行 7 阶 `CLANS-7` 与 2-Step 4-Path `Trellis-4` 前瞻纠错调制器，覆盖 `DSD64`、`DSD64-EC`、`DSD128`、`DSD128-EC` 与动态解锁的 **`Native DSD256 (11.29 MHz)`**。
- **全档位原生 DSD 直驱（ALSA + `usbdevfs` UAC2 独占）与 Native/DoP 开关**：
  - 优先使用内核 ALSA 原生 `DSD_U32/U16`；面对 Linux 4.9 内核缺少 quirk 而标为 `Format: SPECIAL` 的现代小尾巴（如 TRN Black Pearl / CB5100 等），自动通过零依赖 **Linux `usbdevfs` UAC2 异步独占驱动**直驱 `88.2k / 176.4k / 352.8k` 原生 DSD64 / DSD128 / DSD256（带 `EP IN` 16.16 异步反馈锁相与 UAC2 Feature Unit 实时硬件音量联动），退出/切回 PCM 时自动无感归还内核驱动。
  - 在「SoC 超采样」标签页选用 DSD 算法时，第 2 行自动切换为 **DSD 传输模式**（默认原生 Native 优先，可一键切换 `DoP v1.1`）。

### 2. 三标签硬件中心、CPU 降压与极低功耗续航
- **硬件中心 (`MENU → 硬件与超采样`)**：集成「电源与性能」「SoC 超采样」「USB 音频中心」三分页，支持弹窗列表选择与算力不足时的三选一保护弹窗（一键提升 / 保持当前频率开启 / 取消）。
- **4 档息屏省电 + 5 档亮屏 CPU + `tcs4838` 独立 CPU 降压**：支持 `关闭 / 816M·4核 / 600M·3核 / 408M·双核·关灯` 四档息屏省电；内置实机稳压校验的 `tcs4838` I2C 独立降压引擎（`关闭 / 保守 / 推荐`，最高 `-100 mV`）与三重硬件安全护栏及崩溃电压兜底恢复。
- **电源键独占接管与安全息屏**：`EVIOCGRAB` 独占机身电源键并防系统 S3 挂起——短按秒级安全息屏/唤醒不断流，长按 `1.5s` 弹「保存进度并关机」弹窗；`SELECT` 一键切换暗夜低亮度护眼模式（双击 `A` 暂停防误触）。
- **自适应响度立体声 RGB 氛围灯**：23 槽位实时追踪每首曲目 dBFS 动态窗口与感知 Gamma 曲线，左右声道对称律动并融合封面光晕色。

### 3. 完整曲库管理、UI 交互升级与后台播歌
- **现代手柄交互**：全面中英双语热切；双列主设置菜单升级为**十字键纯导航 + `L1/R1` 快切选项 + `A` 弹窗列表选择**；多选项均采用居中弹窗菜单替代逐项左右盲切。
- **6 大曲库页签与完整生态**：`专辑`、`艺人`、`歌曲`、`文件夹`、`歌单`、`下载`；支持多维排序、首字母快跳、外部文件夹封面智能回退（`cover/folder/front` 等 `JPG/PNG/WebP/BMP`）、内置 10 段 EQ、同步歌词（`.lrc` / 内嵌标签 + 偏移微调）、ReplayGain、睡眠定时、本地搜索、标签编辑、断点续播、USB 传歌模式（Windows/Linux 即插即用 MTP）与 `YouTube Music` 下载器。
- **游戏内后台播歌 + 硬件礼让**：选择「后台继续播放」自动释放电源键、CPU 锁频与灯效归还游戏，通过 `MENU + START / L1 / R1` 随时切歌暂停。

---

<details>
<summary>📊 <strong>展开查看：SoC 超采样与 DSD 算法实机性能对比（TrimUI Brick A133P 实测）</strong></summary>

> 全部算法均在 TrimUI Brick (Allwinner A133P) 实机 6 档频率下经 44.1 kHz → 目标速率实测验证，按 CPU 占用率由低到高排列，最低推荐省电档位均已锁定为实测无爆音安全档：

| # | 算法名称 | 阻带抑制 / 音频段 SNR | 408M·2C | 600M·3C | 816M·4C | 1.2G·4C | 2.0G·4C (CPU%) | 最低无爆音省电档 |
|---:|---|---:|---:|---:|---:|---:|---:|---|
| 1 | **SoXR 33-bit 线性超清** (`SoXR33-L`) | `-180.3 dB` | **2.98×** | **4.26×** | **5.74×** | **8.07×** | **12.44×** (8.0%) | 408M·2C 极致省电 |
| 2 | **r8brain 64-bit 218dB 最小相位** (`r8b218-M`) | `-180.4 dB` | **2.66×** | **4.05×** | **5.71×** | **7.41×** | **11.20×** (8.9%) | 408M·2C 极致省电 |
| 3 | **r8brain 64-bit 218dB 线性** (`r8b218-L`) | `-180.5 dB` | **2.19×** | **4.45×** | **5.80×** | **7.98×** | **11.22×** (8.9%) | 408M·2C 极致省电 |
| 4 | **SoXR 33-bit 混合相位 25%** (`SoXR33-I`) | `-182.0 dB` | **1.92×** | **2.61×** | **3.29×** | **4.56×** | **6.98×** (14.3%) | 408M·2C 极致省电 |
| 5 | **131K 64-bit Sinc-L / WTA** (`Sinc131K`) | `-144.7 dB` | **1.57×** | **2.29×** | **2.91×** | **3.91×** | **5.79×** (17.3%) | 408M·2C 极致省电 |
| 6 | **65K 64-bit 高斯消振** (`Gauss65K`) | `-144.7 dB` | 1.42× | **2.25×** | **2.94×** | **3.90×** | **5.64×** (17.7%) | 600M·3C 均衡省电 |
| 7 | **DSD64 (CLANS-7)** (`DSD64`) | `+127.8 dB` SNR | 0.39× | 1.06× | **1.51×** | **2.21×** | **3.64×** (27.5%) | 816M·4C 轻度省电 |
| 8 | **DSD64 (Trellis-4 前瞻 EC)** (`DSD64-EC`) | `+129.1 dB` SNR | 0.34× | 0.83× | 1.20× | **1.79×** | **2.96×** (33.8%) | 1.2G 亮屏 / 关闭息屏降频 |
| 9 | **DSD128 (CLANS-7)** (`DSD128`) | `+148.8 dB` SNR | 0.26× | 0.63× | 0.89× | 1.31× | **2.18×** (45.9%) | 默认动态 / 关闭息屏降频 |
| 10 | **DSD128 (Trellis-4 前瞻 EC)** (`DSD128-EC`) | `+148.8 dB` SNR | 0.19× | 0.48× | 0.70× | 1.03× | **1.71×** (58.4%) | 高性能 2.0G / 关闭息屏降频 |
| 11 | **Native DSD256 (CLANS-7)** (`DSD256`, 动态解锁) | `+149.4 dB` SNR | 0.14× | 0.34× | 0.50× | 0.73× | **1.20×** (83.2%) | 高性能 2.0G / 关闭息屏降频 |

</details>

<details>
<summary>✨ <strong>展开查看：对比原版 Vibe 的完整演进清单</strong></summary>

| 功能模块 | 原版 Vibe | SonataBrick（本项目） |
| :--- | :--- | :--- |
| **界面语言** | 仅英文 | **全面简体中文化** + 设置面板一键热切 `简体中文 / English` |
| **菜单与交互** | 单列两层嵌套弹窗 | **双列主菜单（十字键导航 + `L1/R1` 快切选项）** + **三标签硬件中心** + 多选项居中弹窗菜单 |
| **音频管线与超采样** | 固定 `44.1 kHz / 16-bit` 混音输出 | **直通 `hw:N,0` `S32_LE` (至 384 kHz)**、心理声学噪声整形抖动、真峰值 ISP 限幅、**11 种 SoC 超采样 & Native DSD64/128/256** |
| **USB DAC 联动** | 无 | **深度联动 `UsbAudioBrick`**：热插拔防社死、HID 线控按键、精准匹配 DSD 档位的 DAC 硬件详情页 |
| **电源与降压** | 依赖系统 S3 休眠 | **`EVIOCGRAB` 独占电源键防休眠** + 4 档息屏省电 + 5 档亮屏 CPU + **`tcs4838` 独立 CPU 降压** + 暗夜模式 |
| **RGB 氛围灯** | 4 区静态跟随 | **23 槽位自适应响度立体声律动** + 低电量礼让 |
| **外部封面与 MTP** | 仅内嵌封面，无 MTP | **文件夹封面自动回退** + **Windows/Linux 即插即用 USB MTP 传歌** |

</details>

<details>
<summary>🎮 <strong>展开查看：完整手柄按键说明</strong></summary>

| 页面 / 场景 | 按键 | 功能 |
| :--- | :--- | :--- |
| **全局快捷键** | `电源键(短按)` | 安全黑屏息屏 / 瞬间唤醒（不断流，息屏期间防误触） |
| | `SELECT` | 一键进入 / 退出暗夜低亮度模式（暗夜下双击 `A` 暂停/继续） |
| | `电源键(长按 1.5s)` | 弹出「保存进度并关机」确认弹窗 |
| | `MENU` | 打开 / 关闭双列主设置面板 |
| **双列主设置面板 (`MENU`)** | `方向键` | 上下选择条目，左右在左列与右列间纯导航切换 |
| | `L1 / R1` | 在停留的可调选项上快捷步进切换数值 |
| | `A` / `B` | 弹出列表选择或执行操作 / 关闭菜单 |
| **硬件中心（3 标签页）** | `L1 / R1` | 切换分页（电源与性能 / SoC 超采样 / USB 音频中心） |
| | `上 / 下` / `左 / 右` | 选择条目 / 快捷微调参数（DSD 模式下第 2 行切换 Native / DoP） |
| | `A` / `B` | 弹出分类算法列表或选项菜单 / 返回 |
| **曲库浏览** | `方向键` / `L1 R1` / `L2 R2` | 光标移动 / 切换页签或翻页 / 首字母分组快跳 |
| | `A` / `B` / `START` / `X` / `Y` | 播放或进入 / 返回 / 随机播放 / 随机或歌单管理 / 回到正在播放 |
| **正在播放页** | `A` / `左 右` / `L1 R1` | 暂停续播 / 快退快进 `±10s` / 上一曲下一曲 |
| | `上` / `下` / `L2 R2` / `X Y` | 歌词视图 / 收藏 / 可视化动效 / 随机与循环模式 |
| **内置均衡器 (`EQ`)** | `左 右` / `上 下` / `L1 R1` / `X` | 选频段 / 调增益 / 切换预设 / 重置平直 |
| **后台播歌热键**（游戏中） | `MENU + START` / `L1` / `R1` | 暂停续播 / 上一曲 / 下一曲（可在 `buttons.ini` 自定义） |

</details>

---

## 📦 TrimUI Brick (Stock OS) 安装指南

1. **下载与安装**：下载 Release 压缩包 `SonataBrick_v1.3.1.zip`，解压得到 `SonataBrick` 文件夹，完整复制到 TF 卡的 `/mnt/SDCARD/Apps/SonataBrick/`（使用内置声卡 24-bit 独占直通与独立 EQ 需安装 **`UsbAudioBrick >= v2.0.0`**，推荐 **`v2.0.1+`**）。
2. **放入音乐**：将音乐文件放入 `/mnt/SDCARD/Music/`，或直接在应用内开启 `MENU → 硬件与超采样 → USB 传歌模式 (MTP)` 连电脑直传。
3. **字库回退**：自动按 `./fonts/font.otf` → `/mnt/SDCARD/Apps/SonataBrick/fonts/font.otf` → `/mnt/SDCARD/Apps/FileManager/res/DroidSansFallback.ttf` 顺序加载中文字库。

<details>
<summary>🛠️ <strong>展开查看：本地 Docker 交叉编译与配置文件说明</strong></summary>

使用社区工具链镜像 `ghcr.io/loveretro/tg5040-toolchain:latest` 即可在 Docker 环境中一键完成静态 `zlib`、`FFmpeg 6.1.1`、`libsoxr`、`r8brain` 与 `SonataBrick` 的 `aarch64` 交叉编译及宿主机 DSP 单元测试：

```bash
docker run --rm -v "$PWD:/work" ghcr.io/loveretro/tg5040-toolchain:latest bash /work/docker-build.sh
```

- `settings.cfg`：自动持久化语言、主题、均衡器、灯效、防休眠、息屏省电、亮屏 CPU、降压、超采样算法/倍率/DSD 模式/防削波及 USB 联动配置；
- `buttons.ini`：可自定义按键索引、后台热键、12/24 小时制与暗夜亮度参数。

</details>

---

## 🙏 致谢与第三方开源声明

详细许可声明请参阅 [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md)：
- [Ponjen/Vibe](https://github.com/Ponjen/Vibe-A-Vibecoded-Music-Player-for-the-TrimUI-Brick)（GPL-3.0）— 上游基础架构与曲库 UI
- [FFmpeg](https://ffmpeg.org/) — 静态编译进程内音频与封面解码引擎
- [libsoxr](https://sourceforge.net/projects/soxr/)（LGPL-2.1）— 33-bit 高精度多相重采样引擎
- [r8brain-free-src](https://github.com/avaneev/r8brain-free-src)（MIT）& PFFFT Double — 64-bit 218 dB 重采样与 NEON SIMD 频域 FFT 引擎
- [cJSON](https://github.com/DaveGamble/cJSON)（MIT）、[SDL2 & SDL2_ttf](https://www.libsdl.org/)（zlib）、[LoveRetro/tg5040-toolchain](https://github.com/LoveRetro/tg5040-toolchain)、[hugorosario/BrickTools](https://github.com/hugorosario/BrickTools)

---

## 🔗 TrimUI Brick 配套自制应用推荐

| 项目 | 简介 | 许可协议 |
| :--- | :--- | :--- |
| **[SonataBrick](https://github.com/Shizzle904/SonataBrick)** *(本项目)* | TrimUI Brick 原生高解析本地音乐播放器：SoC 11 算法超采样、Native DSD64/128/256 直驱、CPU 降压、自适应灯效与 MTP 传歌 | GPL-3.0 |
| **[UsbAudioBrick](https://github.com/Shizzle904/UsbAudioBrick)** | TrimUI Brick Type-C / USB DAC 音频增强工具：`libshmvar` 全声卡顺序音量同步、HID 线控捕获、系统级 10 段 ALSA EQ 与精准 DSD DAC 详情 | CC BY-NC-SA 4.0 |
| **[KikoeruBrick](https://github.com/Shizzle904/KikoeruBrick)** | TrimUI Brick 原生 Kikoeru (ASMR) 播放器：离线下载、双语字幕、SoC 超采样/Native DSD256、暗夜床头模式与 VU 律动灯光 | GPL-3.0 |
| **[TailscaleBrick](https://github.com/Shizzle904/TailscaleBrick)** | TrimUI Brick 原生 Tailscale 异地组网客户端：离线二维码扫码登录、Headscale 支持、后台常驻与节点测速 | CC BY-NC-SA 4.0 |

---

## 📄 许可协议

本项目基于 **[GNU General Public License v3.0 (GNU GPL-3.0)](LICENSE)** 协议开源发布。
