# Stage 1 更新说明（止血与速赢：A2 / P1–P4 / R1–R3）

本阶段完成了 [SonataBrick_架构重构与性能优化方案.md](file:///D:/Antigravity%20Work/Retro/SonataBrick_%E6%9E%B6%E6%9E%84%E9%87%8D%E6%9E%84%E4%B8%8E%E6%80%A7%E8%83%BD%E4%BC%98%E5%8C%96%E6%96%B9%E6%A1%88.md) 阶段一的全部 8 项高收益修复与构建升级：

## 1. 构建系统升级（A2）
- `Makefile`：升级为 `build/obj/%.o` 增量并行编译，启用 `-MMD -MP` 自动头文件依赖、`-ffunction-sections -fdata-sections` 与 `-Wl,--gc-sections` 自动裁剪未用符号（含 `cJSON.c` 中 64 个未用函数），并自动收录 `src/*.c` 与 `src/*/*.c`。
- `docker-build.sh`：支持 `make -j"$(nproc)"` 多核编译，默认保留对象缓存（仅 `CLEAN=1` 时全清）。
- `scripts/dockge_build.py`：改为递归同步 `src/` 子目录、统一转 Unix LF，并在同步前镜像清理 NAS 端过期源码文件。

## 2. 性能与续航速赢（P1–P4）
- **P1**：`draw_now()` 仅在开启歌词视图或暗夜床头模式时才加载歌词（避免隐藏歌词时主渲染线程同步做磁盘+FFmpeg 探测）；`scan_cb()` 改为 120ms 时间节流（温缓存启动省去 ~1.7 秒多余 VSync）；`library.c:scan_dir()` 利用 `DT_REG` 跳过非音频文件的 `stat()`。
- **P2**：走马灯升级为 4 槽状态表 + 精确下一次唤醒时间戳（停顿期零 30fps 空转烧电，消除同屏多走马灯抖动）；`fav_is_song()` 升级为 $O(1)$ 位图查表（消除每帧数千次 `strcmp`）。
- **P3**：`icon_wifi()` 改为抗锯齿缓存纹理（省去每帧 90 线段 + 180 三角函数）；`draw_footer_pills_a()` 缓存已解析分段与宽度；`glow_tex` 升级为 2 槽缓存避免 Browse↔Search 来回重算。
- **P4**：`platform.c` 对 `frame_hex` 持有持久化 `O_WRONLY|O_CLOEXEC` fd（消除 25Hz `fopen/fclose`）、合并守护进程为单遍 `/proc` 扫描、缓存背光/电池 sysfs 路径、`cpufreq` 优先写 `policy0` 成功即止；`usbaudio_link.c` 对未安装 UsbAudio 探测退避至 30s 且在 PID 未变时轻量保活。

## 3. 健壮性与边界缺陷修复（R1–R3）
- **R1**：修复 `th_color()` 与 `draw_browse()` 对 `rep == -1` 的负下标越界；统一 `browse_visible_rows()` 修复迷你播放条翻页错位；新增 `close_all_modals_safe()` 修复息屏/长按关机中断主题预览导致主题卡死。
- **R2**：修复 `save_app_settings_and_shm()` 吞错假成功；`usbaudio_link.c` 升级纳秒/inode/size `FileStamp` 消除同秒写盘漏更；`platform.c` 引入 `cpu_hw_restored` 消除退出双次恢复 CPU 竞态；`library.c` 补齐 `tags_write()` `fsync()` 与 `lib_cache_update_song()` TSV 控制符清洗。
- **R3**：补齐 `q_kind == 5` 文件夹队列断点续播；`dl.c` 满 200 任务时自动淘汰最早已完成/失败项并启用 `search_gen` 防过期搜索覆盖；`lyrics.c` 改为堆分配（省 32KB 栈帧）、保留空时间戳间奏标记、剥离增强 LRC 内联时间标签并支持 UTF-16 LE/BE BOM；修正 `gfx_shutdown()` 循环上界并补齐 `cleanup()` 完整释放链。
