# SonataBrick

专为 **TrimUI Brick (`TG3040`)** 深度定制的原生高解析音乐播放器，基于开源项目 [`Ponjen/Vibe-A-Vibecoded-Music-Player-for-the-TrimUI-Brick`](https://github.com/Ponjen/Vibe-A-Vibecoded-Music-Player-for-the-TrimUI-Brick) 打造。

在完整保留原版无逢播放（Gapless）、专辑封面光晕、主题系统、内置 10 段均衡器、标签编辑、歌单、后台游戏内播歌与 YouTube Music 下载器的基础上，深度整合了 **`KikoeruBrick`** 的硬件控制体系、**`UsbAudioBrick`** 高解析 USB DAC 直通与全面中文化交互。

---

## 对比原版 Vibe 的主要更新与新增功能

| 功能模块 | 原版 Vibe | SonataBrick（本项目） |
| :--- | :--- | :--- |
| **界面语言** | 仅英文 | **全面简体中文化** + 设置面板一键热切换 `简体中文 / English` |
| **设置与菜单架构** | 单列两层嵌套弹窗（`Options -> Settings`） | **两列式分区设置面板**（左列「播放与曲库」/ 右列「系统与硬件」），支持 `L1/R1` 快捷切列与 `左右/A` 即时调节 |
| **USB DAC 高解析直通** | 固定 `44.1 kHz / 16-bit` 走内置混音 | **深度联动 `UsbAudioBrick`**：8 MB 多格式环形缓冲、`32-bit Float / S32 / S16` 高位深直通、原生采样率自适应匹配（同频无缝 Gapless）、热插拔自动切换与拔出防社死自动暂停、专属 `USB 音频设置` 与 `USB DAC 硬件详情` 页、播放页实时音频链路徽章 |
| **电源键接管与防休眠** | 依赖系统休眠（短按电源或空闲会触发 S3 断流） | **`EVIOCGRAB` 独占机身电源键 + 防系统 S3 挂起**：短按安全息屏/毫秒级瞬时唤醒（仅用 `/dev/disp` 绝不破坏系统 OSD），长按 `1.5s` 唤醒并弹出「保存进度并关机」确认弹窗；切后台打游戏时自动礼让释放 |
| **RGB 氛围灯响应** | 4 区静态颜色跟随 | **23 槽位立体声自适应响度音频律动**：实时追踪每首曲目的 dBFS 动态范围与峰值，结合感知 Gamma 曲线驱动机身 14 颗物理灯珠随左右声道鼓点大幅律动；支持「音频律动 / 静态跟随 / 关闭」三档与低电量自动礼让 |
| **省电与 CPU 调频** | 无内置调频与息屏核控 | **4 档息屏省电**（`关闭` / `轻度 816M·4核` / `均衡 600M·3核` / `极致 408M·双核·关灯`）+ **5 档亮屏 CPU DVFS** + **暗夜低亮度遮罩模式**（支持防误触锁与联动 `UsbAudioBrick` 自动切暗夜 EQ） |
| **外部文件夹封面** | 仅读取音频文件内嵌封面 | **新增文件夹封面智能回退**：无内嵌封面时自动扫描同目录外部图片，优先匹配 `cover` / `folder` / `front` / `album` / `artwork` 等常见命名，支持 `JPG / JPEG / PNG / WebP / BMP` |
| **Stock OS 稳定性** | `launch.sh` 硬编码依赖缺失的 `setsid` | 修复 BusyBox `setsid` 兼容降级、增加 512 KB 日志轮转、`/proc/cmdline` 精准启停系统守护进程与异常崩溃硬件兜底恢复 |

---

## 快捷操作一览

- **曲库浏览**：`A` 打开/播放 · `B` 返回 · `L1/R1` 切换标签（专辑 / 艺人 / 歌曲 / 歌单 / 下载）· `START` 全部随机 · `X` 随机开关 / 删除 · `Y` 回到正在播放 · `SELECT` 安全息屏 · `MENU` 两列式功能与硬件设置面板
- **正在播放**：`A` 播放/暂停 · `L1/R1` 上/下一曲 · `左/右` 快退/快进 10 秒 · `L2/R2` 切换可视化（关闭 / 频谱 / 波形 / 圆环）· `X` 随机 · `Y` 循环 · `START` 跳转所属专辑 · `SELECT` 或短按**机身电源键**安全息屏
- **暗夜模式**：双击 `A` 暂停/继续 · `B` / `MENU` / `START` 退出暗夜模式
- **后台播放热键**：`MENU + START` 暂停/继续 · `MENU + L1` 上一曲 · `MENU + R1` 下一曲

---

## 安装、构建与部署

- **掌机目录**：`/mnt/SDCARD/Apps/SonataBrick/`（音乐默认读取 `/mnt/SDCARD/Music`）
- **交叉编译**：基于 `ghcr.io/loveretro/tg5040-toolchain:latest`，支持通过 `scripts/dockge_build.py`（NAS Dockge）或 `./build.sh`（本地 Docker）构建 `aarch64` 产物。
- **无线部署**：配置 `BRICK_HOST`、`BRICK_USER`、`BRICK_PASS` 后运行 `python scripts/deploy_ssh.py` 即可通过 Dropbear SSH 原子增量部署至 `/mnt/SDCARD/Apps/SonataBrick`。

---

## 致谢与许可

- 上游项目：[Ponjen/Vibe-A-Vibecoded-Music-Player-for-the-TrimUI-Brick](https://github.com/Ponjen/Vibe-A-Vibecoded-Music-Player-for-the-TrimUI-Brick)
- 遵循原仓库 `LICENSE`（GPL-3.0）开源发布。
