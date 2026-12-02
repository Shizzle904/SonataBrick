#define _GNU_SOURCE
#include "proc_spawn.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/wait.h>

extern char **environ;

static pthread_mutex_t proc_mu = PTHREAD_MUTEX_INITIALIZER;
static pid_t active_pgids[8];
static int proc_quitting;
static char proc_path_env[900] = "PATH=/usr/bin:/bin";

void dl_proc_set_path_env(const char *path_env) {
    pthread_mutex_lock(&proc_mu);
    if (path_env && path_env[0]) {
        snprintf(proc_path_env, sizeof proc_path_env, "%s", path_env);
    }
    proc_quitting = 0;
    pthread_mutex_unlock(&proc_mu);
}

static void pgid_track_add(pid_t pgid) {
    if (pgid <= 0) return;
    pthread_mutex_lock(&proc_mu);
    int q = proc_quitting;
    if (!q) {
        for (size_t i = 0; i < sizeof(active_pgids) / sizeof(active_pgids[0]); i++) {
            if (active_pgids[i] == 0) { active_pgids[i] = pgid; break; }
        }
    }
    pthread_mutex_unlock(&proc_mu);
    if (q) kill(-pgid, SIGTERM);
}

static void pgid_track_del(pid_t pgid) {
    if (pgid <= 0) return;
    pthread_mutex_lock(&proc_mu);
    for (size_t i = 0; i < sizeof(active_pgids) / sizeof(active_pgids[0]); i++) {
        if (active_pgids[i] == pgid) { active_pgids[i] = 0; break; }
    }
    pthread_mutex_unlock(&proc_mu);
}

/* Runs argv, calling cb for every output line (stdout+stderr). Returns the exit code, or -1. */
int dl_proc_spawn_lines(const char *const *argv, DlLineCB cb, void *ctx) {
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC)) return -1;

    char path_copy[900];
    pthread_mutex_lock(&proc_mu);
    snprintf(path_copy, sizeof path_copy, "%s", proc_path_env);
    pthread_mutex_unlock(&proc_mu);

    /* clean environment: no LD_LIBRARY_PATH (the stock libs must not shadow yt-dlp's bundled ones) */
    size_t ne = 0; while (environ[ne]) ne++;
    char **envp = malloc((ne + 6) * sizeof(char *));
    if (!envp) { close(pfd[0]); close(pfd[1]); return -1; }
    size_t k = 0;
    for (size_t i = 0; i < ne; i++) {
        if (strncmp(environ[i], "LD_LIBRARY_PATH=", 16) && strncmp(environ[i], "LD_PRELOAD=", 11) &&
            strncmp(environ[i], "PATH=", 5) && strncmp(environ[i], "TMPDIR=", 7) &&
            strncmp(environ[i], "PYTHONHOME=", 11)) {
            envp[k++] = environ[i];
        }
    }
    envp[k++] = path_copy;
    envp[k++] = "TMPDIR=/tmp";
    envp[k++] = "LANG=C.UTF-8";
    envp[k] = NULL;

    pid_t pid = fork();
    if (pid < 0) { close(pfd[0]); close(pfd[1]); free(envp); return -1; }
    if (pid == 0) {
        setsid();
        dup2(pfd[1], 1);
        dup2(pfd[1], 2);
        close(pfd[0]);
        close(pfd[1]);
        execve(argv[0], (char *const *)argv, envp);
        _exit(127);
    }
    close(pfd[1]);
    free(envp);

    pgid_track_add(pid);
    FILE *f = fdopen(pfd[0], "r");
    if (!f) close(pfd[0]);
    char buf[1200];
    while (f && fgets(buf, sizeof buf, f)) {
        buf[strcspn(buf, "\r\n")] = 0;
        if (cb) cb(buf, ctx);
    }
    if (f) fclose(f);
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    pgid_track_del(pid);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

void dl_proc_shutdown_all(void) {
    pid_t pgids[8];
    int n_pgids = 0;
    pthread_mutex_lock(&proc_mu);
    proc_quitting = 1;
    for (size_t i = 0; i < sizeof(active_pgids) / sizeof(active_pgids[0]); i++) {
        if (active_pgids[i] > 0) pgids[n_pgids++] = active_pgids[i];
    }
    pthread_mutex_unlock(&proc_mu);
    for (int i = 0; i < n_pgids; i++) kill(-pgids[i], SIGTERM);
    if (n_pgids > 0) {
        usleep(200000);
        for (int i = 0; i < n_pgids; i++) kill(-pgids[i], SIGKILL);
    }
}
