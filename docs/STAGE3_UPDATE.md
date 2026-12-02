# Stage 3 更新说明（核心子系统模块化拆分 + 热路径/并发加固：A3–A6 / P5–P6 / R4–R5）

本阶段完成了 [SonataBrick_架构重构与性能优化方案.md](file:///D:/Antigravity%20Work/Retro/SonataBrick_%E6%9E%B6%E6%9E%84%E9%87%8D%E6%9E%84%E4%B8%8E%E6%80%A7%E8%83%BD%E4%BC%98%E5%8C%96%E6%96%B9%E6%A1%88.md) 阶段三的全部 8 项任务，将 6 个外围单文件拆分为 **21 个高内聚子模块**（全部保持对外 `.h` 兼容并自动被 `Makefile` 发现）：

## 1. 超大文件模块化拆分（A3–A6）
- **A3（`platform.c` 1,073 行 → `src/platform/` 4 模块 + `platform_internal.h`）**：
  - `platform_display.c`、`platform_led.c`、`platform_cpu.c`（`sysconf(_SC_NPROCESSORS_CONF)` 动态核心数取代硬编码 `i < 4`）、`platform_power.c`（全路径补齐 `O_CLOEXEC`）。
- **A4（`usbaudio_link.c` 1,060 行 → `src/usbaudio/` 3 模块 + `usbaudio_internal.h`）**：
  - `usbaudio_procfs.c`（统一单一 `stream0` 解析器支持至 384kHz，消除 192k vs 384k 口径分歧）、`usbaudio_eq.c`（单一预设真源表）、`usbaudio_link.c`（新增 `usbaudio_link_shutdown()` 回收异步启动线程）。
- **A5（`library.c` / `browse.c` / `dl.c` → 7 模块）**：
  - `src/library/{library_scan.c, artwork.c, tag_editor.c}`：新增 `artwork_cache_clear()` 供重扫/切后台/退出释放 ~8MB 封面内存，消除非重入静态区并修复 `tags_read()` 双倍扫描。
  - `src/browse/{browse_internal.h, artist_credits.c, browse_index.c}`：`strtok_r` 安全化、`known[]` 排序去重。
  - `src/dl/{proc_spawn.h, proc_spawn.c, dl.c}`：隔离清洁环境 `fork/exec` + PGID 进程组管理与 `yt-dlp` 协议解析。
- **A6（`engine.c` 1,470 行 → `src/engine/` 5 模块 + `engine_internal.h`）**：
  - `audio_dsp.c`、`audio_ring.c`、`audio_decoder.c`、`audio_device.c`、`engine.c`，消除 7 个函数级 `static` 隐式 DSP 状态，统一纳入可重置的 `AudioDspState`。

## 2. 深层性能与并发加固（P5–P6 / R4–R5）
- **P5**：`audio_cb()` 实现单遍融合 `dsp_process_block()`（EQ + 主增益/ReplayGain 斜坡 + 立体声 VU 合并为一遍内存访问，带宽降 ~60%）；解码线程复用 `AVPacket`/`AVFrame`/重采样缓冲；暂停切采样率时阻塞等待 `cv_space` 零轮询。
- **P6**：`browse_list_dir()` 与 `browse_collect_dir_songs()` 改用 `g_by_path` 二分查找（$O(N \times D) \to O(\log N + K)$ + $O(1)$ 去重）；`browse_apply_sort()` 用索引重映射替代全量重建艺人表。
- **R4**：EQ 参数切换升级为 3 槽无锁三缓冲消除连按方向键 ABA 撕裂；`wait_space()` 绑定 `CLOCK_MONOTONIC` 免疫无 RTC 掌机 NTP 跳变；`AUDIODEV` 环境变量切换加专用锁串行化并即用即还原。
- **R5**：全仓跨线程标志（`g_tag_saving`、`dl_new_files`、`g_track_changed`、`sleep_stop_fired`、`g_ui_lang`）统一采用 ARM64 原子操作；`engine_reset()` 等待 `cv_dec_idle`；`cleanup()` 调用 `usbaudio_link_shutdown()` 与 `artwork_cache_clear()`。
