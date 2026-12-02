# Stage 4 更新说明（`main.c` 手术式模块化拆分 + P7 / P8：A7–A8 / P7–P8）

本阶段完成了 [SonataBrick_架构重构与性能优化方案.md](file:///D:/Antigravity%20Work/Retro/SonataBrick_%E6%9E%B6%E6%9E%84%E9%87%8D%E6%9E%84%E4%B8%8E%E6%80%A7%E8%83%BD%E4%BC%98%E5%8C%96%E6%96%B9%E6%A1%88.md) 最终阶段的全部 4 项核心任务，将原本 **6,123 行** 的巨型 `src/main.c` 彻底拆解为 **1 个共享架构契约头 + 17 个高内聚模块 + ~355 行精简协调入口**（体积削减 **94%**），至此全方案 **27 / 27 项全部落地**。

## 1. 共享契约与基础设施层抽取（A7）
- **`src/app_state.h`**：统一声明全局枚举、结构体（`Theme`/`View`/`Kbd`/`ScreenOps`/`ModalKind`）、共享状态与跨层接口，建立严格无环分层依赖。
- **`src/ui/`（4 模块）**：
  - `ui_gfx.c`（924 行）：字体回退链、512 槽 Hash LRU 文本缓存、128 槽宽度缓存、4 槽低功耗走马灯、9-Slice SDF 抗锯齿圆角纹理池、主题与霓虹流光。
  - `ui_widgets.c`（301 行）：Toast、滚动条、缓存化底栏胶囊、顶栏、胶囊徽章、卡片外框、屏幕键盘 `Kbd`。
  - `visualizer.c`（136 行）：预计算 LUT 的 Radix-2 FFT 与 3 种音频可视化。
  - `art_loader.c`（569 行）：异步封面加载线程与 40MB zlib 磁盘缓存（见下方 **P7**）。
- **`src/app/`（5 模块）**：
  - `playlist.c`（200 行）：歌单 CRUD 与 $O(1)$ 红心收藏位图。
  - `config.c`（222 行）：`buttons.ini`/`settings.cfg`/`resume.cfg` 统一持久化。
  - `sys_status.c`（260 行）：电池/Wi-Fi/蓝牙状态栏（含缓存 Wi-Fi 纹理）、诊断日志 `alog` 与 LED 节拍。
  - `input_ctl.c`（355 行）：方向键连发、SDL 映射、FIFO 控制线程与 `/dev/input/js0` 后台热键线程。
  - `app_actions.c`（397 行）：打破页面循环依赖的中介层（含非阻塞 USB 切换、睡眠定时、歌词同步、文件夹缓存、USB 音频路由）。

## 2. 独立页面模块与 `ScreenOps` 表驱动状态机（A8）
- **`src/screens/`（8 模块）**：
  - `scr_browse.c`（646 行）、`scr_now.c`（545 行）、`scr_dl.c`（192 行）、`scr_search.c`（139 行）、`scr_eq.c`（119 行）、`scr_tags.c`（185 行）、`scr_usb.c`（382 行）、`ui_menu.c`（922 行）。
- 在 `ui_menu.c` 注册统一的 `const ScreenOps *const g_screens[SCR_COUNT]` 虚表，`main.c` 渲染与 `input_ctl.c` 按键均通过表驱动分发，新增页面只需新增单文件并注册一项。
- **`src/main.c`（~355 行）**：仅保留共享状态定义、信号处理、初始化装配、自适应休眠主循环与对称清理 `cleanup()`。

## 3. 封面管线与主循环响应性能升级（P7–P8）
- **P7（`src/ui/art_loader.c`）**：
  - `round_corners()`/`round_corners_r()`、`neon_color()` 与 64×64 3-pass `make_blur()` 全部下沉至 `loader_main()` 后台工作线程执行，主线程 `art_loader_poll()` 仅执行轻量纹理上传并限制**每帧最多上传 4 张**；
  - 维护长度为 `THUMB_CAP`（150）的紧凑 `th_lru[]` 索引表，淘汰从 $O(N)$ 降至 $O(150)$。
- **P8（`src/app/app_actions.c`、`src/screens/scr_search.c`、`src/main.c`）**：
  - `usb_toggle()` 彻底移除 25 秒同步 `SDL_Delay(100)` 阻塞循环，改为后台脚本启动 + 主循环非阻塞 `usb_toggle_poll(now)`；
  - `scr_search.c` 输入防抖 80ms（`search_poll_debounce(now)`），消除每次按键同步遍历全曲库 `strcasestr`；
  - 放宽 `keep_awake` 模式下息屏/静止待机轮询间隔（`60ms/80ms → 200ms/250ms`），主循环空闲唤醒频率降低 >70%。
