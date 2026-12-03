<p align="center">
  <img src="pkg/icon.png" width="112" height="112" alt="SonataBrick Icon" />
</p>

<h1 align="center">SonataBrick</h1>

<p align="center">
  专为 <strong>TrimUI Brick (<code>TG3040</code> / Allwinner A133P / Stock OS)</strong> 深度定制的原生 <strong>C99 + SDL2 + FFmpeg</strong> 高解析本地音乐播放器（基于 <a href="https://github.com/Ponjen/Vibe-A-Vibecoded-Music-Player-for-the-TrimUI-Brick">Vibe</a> 独立演进的 Hard Fork 衍生版）
</p>

> **🎧 强烈推荐搭配：[UsbAudioBrick](https://github.com/Shizzle904/UsbAudioBrick)（Type-C USB DAC 高解析直通联动）**
>
> 如果你使用 Type-C 耳机或小尾巴 USB DAC 听无损音乐，强烈推荐一并安装 [UsbAudioBrick](https://github.com/Shizzle904/UsbAudioBrick)（`v1.1.0+`）。`SonataBrick` 内置与 `UsbAudioBrick` 的**零强耦合深度联动引擎**：
> - **自动探测与应用内一键拉起**：自动检测本地是否安装 `UsbAudioBrick`；未安装时完全隐藏相关入口，零额外开销；已安装但后台未启动时，可在 `MENU` 菜单按 `A` 直接拉起守护进程并进入联动设置页。
> - **32-bit 浮点高精度管线 + 原生采样率自适应直通**：进程内 `libavcodec/libswresample` 直接输出 `AUDIO_F32SYS` → `UsbAudioBrick` 64-bit DSP，按曲目原生采样率自动匹配 DAC 硬件支持列表（`44.1 / 48 / 88.2 / 96 / 176.4 / 192 kHz`）；**同采样率曲目保持 100% 无缝 Gapless**，变采样率自动无爆音安全切换。
> - **热插拔无缝切换 & 拔出自动暂停防社死**：插入小尾巴自动无缝迁移至 USB DAC 续播；播放中途拔出小尾巴瞬间暂停并保存进度，防止外放漏声。
> - **播放页实时音频链路徽章 & USB DAC 硬件详情页**：正在播放页直接展示当前输出格式（如 `USB DAC · 32-bit Float · 96 kHz`）；独立 `USB 音频联动设置` 页顶部显示源文件编码/采样率/位深/码率，并可进入 `USB DAC 硬件详情` 查看实时 `hw_params` 与全部 Playback Altsets。
> - **暗夜模式自动切 EQ**：开启暗夜低亮度模式时可自动切换至「深夜轻听」等预设，退出暗夜模式自动还原原预设。

---

## 📸 界面预览

| 专辑浏览（霓虹光晕 & 外部文件夹封面回退） | 正在播放（氛围模糊背景 / 频谱动效 / USB DAC 链路徽章） |
| :---: | :---: |
| ![专辑浏览](docs/preview_browse.png) | ![正在播放](docs/preview_now.png) |

| 两列式分区功能与硬件设置 (`MENU`) | USB 音频联动设置 (`UsbAudioBrick`) |
| :---: | :---: |
| ![两列式分区设置面板](docs/preview_menu.png) | ![USB 音频联动设置](docs/preview_usb.png) |

---

## ✨ 对比原版 Vibe 的主要更新与新增功能

| 功能模块 | 原版 Vibe | SonataBrick（本项目） |
| :--- | :--- | :--- |
| **界面语言** | 仅英文 | **全面简体中文化** + 设置面板一键热切换 `简体中文 / English` |
| **菜单与设置架构** | 单列两层嵌套弹窗（`Options -> Settings`） | **两列式分区设置面板**（左列「播放与曲库」/ 右列「系统与硬件」），`L1/R1` 快捷切列，`左右/A` 即时调节 |
| **USB DAC 高解析直通** | 固定 `44.1 kHz / 16-bit` 走内置混音 | **8 MB 多格式环形缓冲 + `UsbAudioBrick` 深度联动**：`32-bit Float / S32 / S16`、原生采样率直通、热插拔防社死、DAC 硬件详情页 |
| **电源键接管与防休眠** | 依赖系统休眠（短按电源或空闲会触发 S3 断流） | **`EVIOCGRAB` 独占机身电源键 + 防 S3 挂起**：短按安全息屏/毫秒级亮屏（严禁写 `fb0/blank`），长按 `1.5s` 弹「保存进度并关机」弹窗；切后台游戏播歌自动礼让释放 |
| **RGB 氛围灯音频响应** | 4 区静态颜色跟随 | **23 槽位自适应响度立体声律动**：实时追踪每首曲目 dBFS 动态底噪与峰值，叠加感知 Gamma 曲线（`0.05 + 0.95·vu²`）与 `40ms` 刷新，大幅拉开鼓点与暗部亮度反差；支持「音频律动 / 静态跟随 / 关闭」三档与低电量自动礼让 |
| **省电与 CPU 调频** | 无内置调频与息屏核控 | **4 档息屏省电**（`关闭` / `轻度 816M·4核` / `均衡 600M·3核` / `极致 408M·双核·关灯`）+ **5 档亮屏 CPU DVFS** + **暗夜低亮度遮罩模式** |
| **外部文件夹封面** | 仅读取音频文件内嵌封面 | **新增文件夹封面智能回退**：无内嵌封面时自动抓取同目录外部图片，优先匹配 `cover` / `folder` / `front` / `album` / `artwork` 等常见命名，支持 `JPG / JPEG / PNG / WebP / BMP` |
| **Stock OS 稳定性** | `launch.sh` 硬编码依赖缺失的 `setsid` | 修复 BusyBox `setsid` 降级、512 KB 日志轮转、`/proc/cmdline` 精准启停系统守护进程、崩溃硬件状态兜底恢复与安全编译加固 |

---

## 🎵 核心特性一览

- **原生 Gapless 无缝高解析引擎**：进程内集成静态编译 `FFmpeg 6.1.1`（`MP3 / FLAC / OPUS / OGG / M4A / ALAC / WAV`），支持 8 MB 滞回缓冲（息屏 `408 MHz` 双核极低功耗播放不卡顿）、内置 10 段多格式均衡器（7 套预设 + 自定义）与 3 种实时音频可视化（频谱 / 波形 / 圆环）。
- **完整曲库、文件夹与歌单体验**：支持 `专辑`、`艺人`、`歌曲`、`文件夹`、`歌单`、`下载` 6 大页签；支持多维排序、首字母快跳、一键收藏（我喜欢的音乐）、当前播放队列弹窗、同步歌词（`.lrc` / 内嵌 `LYRICS` 标签 + 偏移微调）、睡眠定时（15 秒平滑淡出）、ReplayGain 响度均衡、本地搜索、无损标签编辑器、断点续播记忆（`resume.cfg`）及 `YouTube Music` 下载器（`yt-dlp` + `qjs` + `ffmpeg`）。
- **游戏内后台播歌 + 硬件自动礼让**：在菜单选择「后台继续播放」即可销毁 UI 交还屏幕畅玩模拟器，同时自动释放电源键锁、恢复全核 CPU 频率与系统灯效，并通过 `MENU + START / L1 / R1` 随时切歌/暂停，再次点击应用图标无缝唤回前台界面。
- **自适应响度立体声 RGB 氛围灯**：每首曲目独立自适应 dBFS 响度窗口，兼顾高压缩流行与大动态古典乐；顶灯左 4 颗 + `F1` + `L1/L2` 响应左声道，顶灯右 4 颗 + `F2` + `R1/R2` 响应右声道，并实时融合封面/主题光晕配色。
- **暗夜低亮度模式 & 安全息屏**：`SELECT` 或短按电源键安全息屏；菜单开启「暗夜模式」可进入极低背光 + 全屏黑色柔光遮罩与防误触锁（双击 `A` 暂停/继续）。

---

## 🎮 手柄按键说明

| 页面 / 场景 | 按键 | 功能 |
| :--- | :--- | :--- |
| **全局快捷键** | `SELECT(短按)` / `电源键(短按)` | 安全黑屏息屏 / 瞬间唤醒屏幕（开启「防休眠接管」后短按电源键黑屏不断流；息屏期间忽略其余按键） |
| | `SELECT(长按 600ms)` | 快捷进入暗夜低亮度模式（也可在 `MENU` 右列开关，或在 `buttons.ini` 中设 `start_dim=1` 将 `START` 绑定为暗屏） |
| | `电源键(长按 1.5s)` | 自动亮屏并弹出「确认关机」弹窗，确认后保存续播进度并安全关机 |
| | `MENU` | 打开 / 关闭两列式功能与硬件设置面板 |
| **曲库浏览** (`专辑`/`艺人`/`歌曲`/`歌单`) | `方向键` | 移动光标（列表中 `左/右` 快速翻页） |
| | `A` | 打开专辑/艺人/歌单，或开始播放所选歌曲 |
| | `B` | 返回上一层级 |
| | `L1 / R1` | 在 6 大顶栏页签之间切换（在子列表内为上下翻页） |
| | `START` | 随机播放全部曲库（在歌单内为随机播放当前歌单） |
| | `X` | 开关随机播放（在歌单页：连按两次删除歌单；在歌单曲目内：移出该曲） |
| | `Y` | 回到「正在播放」页（启动后未播放时按 `Y` 恢复上次断点续播） |
| **正在播放页** | `A` | 暂停 / 继续播放 |
| | `L1 / R1` | 上一曲 / 下一曲 |
| | `左 / 右` | 快退 / 快进 `±10 秒` |
| | `L2 / R2` | 切换可视化动效（`关闭` / `频谱` / `波形` / `圆环`） |
| | `X` / `Y` | 切换随机播放 / 切换循环模式（关闭 / 列表循环 / 单曲循环） |
| | `START` | 跳转至当前歌曲所属专辑目录 |
| | `B` | 返回曲库浏览 |
| **暗夜模式** | `双击 A` | 暂停 / 继续播放（防误触） |
| | `B` / `MENU` / `START` | 退出暗夜模式（并自动还原暗夜前 EQ 预设） |
| **两列式设置面板 (`MENU`)** | `上 / 下` | 在当前列内选择功能（左列：播放与曲库；右列：系统与硬件） |
| | `L1 / R1` | 在左列与右列之间快速切换 |
| | `左 / 右` / `A` | 调节档位/开关（语言、防休眠、息屏省电、亮屏 CPU、氛围灯光、暗夜模式）或执行操作 |
| | `B` / `MENU` | 关闭设置面板 |
| **USB 音频联动设置** | `上 / 下` | 选择联动项（DAC 硬件详情、联动开关、32-bit 浮点、原生采样率、热插拔、USB EQ 开关/预设、暗夜自动切 EQ） |
| | `左 / 右` / `A` | 切换配置，或在「USB DAC 硬件详情」按 `A` 查看全部 Altsets、位深与采样率 |
| | `B` | 返回上一界面 |
| **内置均衡器 (`EQ`)** | `左 / 右` / `上 / 下` | 选择频段（`31 Hz – 16 kHz`）/ 调节增益（`-12 ~ +12 dB`） |
| | `L1 / R1` / `X` | 切换 7 套内置预设 / 重置为平直 |
| **屏幕键盘**（搜索/歌单/标签） | `A` / `B` / `X` / `Y` | 输入 / 退格 / 空格 / 切换大小写与符号层 |
| | `L1 / R1` / `L2` / `START` | 移动光标 / 退出键盘 / 确认提交 |
| **后台播歌全局热键**（游戏中可用） | `MENU + START` | 暂停 / 继续播放（附系统 OSD 提示） |
| | `MENU + L1` / `MENU + R1` | 上一曲 / 下一曲（可在 `buttons.ini` 自定义，默认避让系统热键 `MENU+SELECT`） |

---

## ⚠️ 已知问题 (Known Issues)

- **USB 传歌模式（MTP）暂时无法使用**：菜单中的「USB 传歌模式」（`usbmusic.sh`）在当前 TrimUI Brick Stock OS 环境下暂时不可用，已标记为已知问题。传输音乐请暂用 TF 读卡器、无线 SSH 或系统自带 USB 存储功能。

---

## 📦 TrimUI Brick (Stock OS) 安装指南

1. **下载与安装**：下载 Release 压缩包 `SonataBrick_v1.1.0.zip`，解压得到 `SonataBrick` 文件夹，完整复制到 TF 卡的 `/mnt/SDCARD/Apps/SonataBrick/`。
2. **放入音乐**：将音乐文件放入 `/mnt/SDCARD/Music/`（支持多层子目录递归扫描）。若专辑音频未内嵌封面，在对应专辑文件夹内放入 `cover.jpg` / `folder.png` 等图片即可自动加载为封面。
3. **字库回退机制**：应用按以下顺序自动加载 CJK 中日韩字库（如系统自带 FileManager，可直接复用无需重复下载）：
   1. `./fonts/font.otf` / `./fonts/font.ttf`
   2. `/mnt/SDCARD/Apps/SonataBrick/fonts/font.otf`
   3. `/mnt/SDCARD/Apps/FileManager/res/DroidSansFallback.ttf`
4. **配置文件说明**：
   - `settings.cfg`：自动持久化语言、主题、均衡器、灯效、防休眠、息屏省电、亮屏 CPU 与 USB 音频联动配置；
   - `buttons.ini`：可自定义按键索引、后台热键、12/24 小时制、暗夜亮度（`dim_brightness` / `dim_overlay_alpha` / `led_dim_scale`）等高级参数。

---

## 🛠️ 交叉编译与无线部署

使用社区工具链镜像 `ghcr.io/loveretro/tg5040-toolchain:latest` 即可在 Docker 环境中一键完成静态 `zlib`、`FFmpeg 6.1.1` 与 `SonataBrick` 的 `aarch64` 交叉编译：

```bash
# 本地 Docker 构建
docker run --rm -v "$PWD:/work" ghcr.io/loveretro/tg5040-toolchain:latest bash /work/docker-build.sh
```

亦提供自动化远程脚本：
- **NAS Dockge 远程构建**：配置 `DOCKGE_URL` / `DOCKGE_USER` / `DOCKGE_PASS` / `NAS_SHARE` / `NAS_HOST_MOUNT` 后运行 `python scripts/dockge_build.py`；
- **Dropbear SSH 无线原子增量部署**：配置 `BRICK_HOST` / `BRICK_USER` / `BRICK_PASS` 后运行 `python scripts/deploy_ssh.py`（自动保留掌机上的配置、歌单与曲库缓存）。

---

## 🙏 致谢与第三方开源声明

详细许可声明与版权归属请参阅 [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md)：

- [Ponjen/Vibe](https://github.com/Ponjen/Vibe-A-Vibecoded-Music-Player-for-the-TrimUI-Brick)（GPL-3.0）— 上游基础架构、专辑网格 UI、标签编辑与下载器实现
- [FFmpeg](https://ffmpeg.org/) — 静态编译进程内音频与封面解码引擎
- [cJSON](https://github.com/DaveGamble/cJSON)（MIT）— 轻量级 JSON 解析（用于 `UsbAudioBrick` 状态同步）
- [SDL2 & SDL2_ttf](https://www.libsdl.org/)（zlib）— 图形渲染、音频输出与 CJK 字体排版
- [LoveRetro/tg5040-toolchain](https://github.com/LoveRetro/tg5040-toolchain) — AArch64 交叉编译容器环境
- [hugorosario/BrickTools](https://github.com/hugorosario/BrickTools) — Stock OS 灯光守护进程与 CPU 调频机制参考

---

## 🔗 TrimUI Brick 配套自制应用推荐

| 项目 | 简介 | 许可协议 |
| :--- | :--- | :--- |
| **[SonataBrick](https://github.com/Shizzle904/SonataBrick)** *(本项目)* | TrimUI Brick 原生高解析本地音乐播放器：中文化双列设置面板、UsbAudioBrick 32-bit/原生采样率直通、自适应响度 LED 律动、电源键防休眠接管、省电模式与文件夹封面回退 | GPL-3.0 |
| **[UsbAudioBrick](https://github.com/Shizzle904/UsbAudioBrick)** | TrimUI Brick Type-C / USB DAC 音频增强工具：事件驱动音量同步、无硬件音量小尾巴软件音量回退与系统级 10 段 ALSA GEQ/PEQ（与 SonataBrick 深度联动） | CC BY-NC-SA 4.0 |
| **[KikoeruBrick](https://github.com/Shizzle904/KikoeruBrick)** | TrimUI Brick 原生 Kikoeru (ASMR) 播放器：6 页签浏览、离线下载管理、LRC/VTT/SRT 双语字幕同步、暗夜床头模式与 VU 律动灯光 | GPL-3.0 |
| **[TailscaleBrick](https://github.com/Shizzle904/TailscaleBrick)** | TrimUI Brick 原生 Tailscale 异地组网客户端：离线二维码扫码登录、Headscale 支持、后台常驻与节点测速 | CC BY-NC-SA 4.0 |

---

## 📄 许可协议

本项目基于 **[GNU General Public License v3.0 (GNU GPL-3.0)](LICENSE)** 协议开源发布。任何修改版本与再分发产物均须保留原始版权与许可声明，并继续以 **GNU GPL-3.0**（或更高版本）协议开源发布。
