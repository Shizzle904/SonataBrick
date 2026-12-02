#pragma once

typedef void (*DlLineCB)(const char *line, void *ctx);

void dl_proc_set_path_env(const char *path_env);
int  dl_proc_spawn_lines(const char *const *argv, DlLineCB cb, void *ctx);
void dl_proc_shutdown_all(void);
