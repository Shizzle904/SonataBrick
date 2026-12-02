# Stage 2 更新说明（举证清理与底盘抽取：C1–C6 / A1）

本阶段完成了 [SonataBrick_架构重构与性能优化方案.md](file:///D:/Antigravity%20Work/Retro/SonataBrick_%E6%9E%B6%E6%9E%84%E9%87%8D%E6%9E%84%E4%B8%8E%E6%80%A7%E8%83%BD%E4%BC%98%E5%8C%96%E6%96%B9%E6%A1%88.md) 阶段二的全部 7 项任务（全量基于删前举证清单执行，零盲删）：

## 1. 失效文件与冗余测试清理（C1–C2）
- **C1**：删除已损坏/零引用的 3 个仓库根文件：`build.sh`（缺 `#` Shebang 且指向已废弃的 `dist/Vibe`）、`Dockerfile`（零引用）、`Claude's README.md`（零引用旧版文档）。
- **C2**：删除失实的单方法测试脚本 `pkg/screentest.sh` 与 `main.c` 中的 `--screentest` 分支，并同步清理 `launch.sh`、`docker-build.sh`、`scripts/dockge_build.py`、`scripts/deploy_ssh.py` 与 `pkg/buttons.ini` 残留引用。

## 2. 死配置、零调用 API、死代码与品牌残影清理（C3–C6）
- **C3**：移除 `pkg/buttons.ini` 中已禁用的 `screen_off_cmd`/`screen_on_cmd`/`screen_blank` 及 `platform_set_display_opts()` 两个死参数，修正 `led_screen_off` 与 `vis_sync_ms` 说明。
- **C4**：删除零调用导出函数 `usbaudio_link_launch_daemon()`（41 行）、`usbaudio_link_preset_id()`、`engine_get_master_gain()`；将 `img_load_file()`、`platform_led_init()`、`platform_cpu_init()` 收敛为内部 `static`；下沉 `USBLINK_MAX_BANDS`/`BUILTIN_N`/`CUSTOM_N`/`MAX_PRESETS` 至 `usbaudio_link.c`。
- **C5**：清理 `View.ox`、`KR_LEFT`、`#ifndef NO_USB`、`seek_commit_if_due` 死 `force` 参数、重复 `draw_footer` 声明、6 个 `load_buttons()` 局部化变量、`dl.c:cacert_p`、`engine.c:eq_rate` 与不可达 `else` 分支，以及 5 处多余 `#include`（`<sys/ioctl.h>`、`<library.h>`、`<math.h>`、`<errno.h>`、`<strings.h>`）。
- **C6**：将窗口名、崩溃日志前缀与字体回退路径中的 Vibe 残影更新为 `SonataBrick`，并同步更新 `README.md` 6 页签及新特性列表（完整保留 `/tmp/vibe.*` 活 IPC 契约与 `jsev.time` 内核 ABI）。

## 3. 共享底层工具抽取与去重（A1）
- 新增 `src/sysfs_util.c/.h`，统一 `sysfs_read_str`、`sysfs_write_str`、`sysfs_write_int`、`file_read_all`、`file_write_atomic`、`utf8_trim_incomplete`，替换 `platform.c`、`usbaudio_link.c`、`main.c` 中的重复实现。
- `library.c:art_extract()` 改为直接复用 `frame_to_square()`，消除 22 行逐字复制的图像缩放裁剪逻辑。
