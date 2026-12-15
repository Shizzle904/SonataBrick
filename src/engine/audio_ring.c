/*
 * 8 MB power-of-2 ring buffer, Track Mark FIFO, in-buffer 0ms seek, and visualizer peek.
 */
#define _GNU_SOURCE
#include "engine_internal.h"
#include <math.h>
#include <string.h>

int ring_write(int gen, const float *s, int frames) {
    /* Chunk mutex holds to <= 4096 frames (32 KB) so huge FFT/oversampler bursts
     * (e.g. 131k frames = 1 MB from Sinc16k 8x) never stall the SCHED_FIFO audio callback. */
    while (frames > 0) {
        pthread_mutex_lock(&g_eng.mu);
        if (gen != g_eng.generation || g_eng.quit || g_eng.audio_reopening) {
            pthread_mutex_unlock(&g_eng.mu);
            return 0;
        }
        int cap = g_eng.ring_cap_frames;
        int space = cap - RING_HISTORY - (int)(g_eng.wr_pos - g_eng.rd_pos);
        if (space <= 0) {
            while (gen == g_eng.generation && !g_eng.quit && !g_eng.audio_reopening &&
                   (g_eng.wr_pos - g_eng.rd_pos) >= g_eng.ring_wake_low) {
                engine_wait_space_locked(500);
            }
            pthread_mutex_unlock(&g_eng.mu);
            continue;
        }
        int n = space < frames ? space : frames;
        if (n > 4096) n = 4096;
        int idx = (int)(g_eng.wr_pos & (cap - 1));
        int first = cap - idx;
        if (first > n) first = n;
        memcpy(g_eng.ring_buf + (size_t)idx * 2u, s, (size_t)first * (size_t)RING_BPF);
        if (n > first) {
            memcpy(g_eng.ring_buf, s + (size_t)first * 2u, (size_t)(n - first) * (size_t)RING_BPF);
        }
        g_eng.wr_pos += n;
        pthread_mutex_unlock(&g_eng.mu);
        s += (size_t)n * 2u;
        frames -= n;
    }
    return 1;
}

/* g_eng.mu MUST be held */
int ring_read_locked(float *dst, int want_frames, int cap) {
    if (want_frames <= 0 || !g_eng.ring_buf) return 0;
    int idx = (int)(g_eng.rd_pos & (cap - 1));
    int first = cap - idx;
    if (first > want_frames) first = want_frames;
    memcpy(dst, g_eng.ring_buf + (size_t)idx * 2u, (size_t)first * (size_t)RING_BPF);
    if (want_frames > first) {
        memcpy(dst + (size_t)first * 2u, g_eng.ring_buf, (size_t)(want_frames - first) * (size_t)RING_BPF);
    }
    g_eng.rd_pos += want_frames;
    return want_frames;
}

int ring_push_mark(int gen, const Mark *m_in) {
    pthread_mutex_lock(&g_eng.mu);
    while (g_eng.nmarks >= MAXMARK && gen == g_eng.generation &&
           !g_eng.quit && !g_eng.audio_reopening) {
        engine_wait_space_locked(200);
    }
    if (gen != g_eng.generation || g_eng.quit || g_eng.audio_reopening) {
        pthread_mutex_unlock(&g_eng.mu);
        return 0;
    }
    g_eng.marks[g_eng.nmarks] = *m_in;
    g_eng.marks[g_eng.nmarks].frame = g_eng.wr_pos;
    g_eng.nmarks++;
    pthread_mutex_unlock(&g_eng.mu);
    return 1;
}

/* g_eng.mu MUST be held.
 * P3: 0ms instant in-buffer seek when target frame is inside current 8 MB ring
 * without crossing a Mark boundary. Returns 1 if handled in-buffer, 0 otherwise. */
int ring_try_seek_locked(double target_sec) {
    if (g_eng.audio_reopening || g_eng.req_pending || g_eng.out_rate <= 0) return 0;
    int64_t target_frame = g_eng.cur.frame +
                           (int64_t)llround((target_sec - g_eng.cur.offset) * (double)g_eng.out_rate);
    int64_t min_frame = g_eng.cur.frame;
    int64_t ring_floor = g_eng.wr_pos - (int64_t)(g_eng.ring_cap_frames - RING_HISTORY);
    if (ring_floor > min_frame) min_frame = ring_floor;
    if (min_frame < 0) min_frame = 0;
    int64_t max_frame = (g_eng.nmarks > 0) ? g_eng.marks[0].frame : g_eng.wr_pos;
    if (target_frame >= min_frame && target_frame < max_frame) {
        g_eng.rd_pos = target_frame;
        g_eng.cb_rd = g_eng.rd_pos;
        g_eng.cb_time_us = 0;
        g_eng.dbg_grace = 6;
        g_eng.ended = 0;
        if ((g_eng.wr_pos - g_eng.rd_pos) < g_eng.ring_wake_low) {
            pthread_cond_signal(&g_eng.cv_space);
        }
        return 1;
    }
    return 0;
}

void engine_set_vis_sync(int ms) {
    __atomic_store_n(&g_eng.vis_sync_ms, ms, __ATOMIC_RELAXED);
}

int engine_peek(int16_t *out, int frames) {
    if (!out || frames <= 0) return 0;
    if (frames > 1024) frames = 1024;
    float raw[1024 * 2];

    pthread_mutex_lock(&g_eng.mu);
    if (!g_eng.ring_buf || g_eng.audio_reopening || g_eng.out_native_dsd_fmt != 0u ||
        (g_eng.cur_valid && (g_eng.cur.is_dop || g_eng.cur.is_native_dsd))) {
        pthread_mutex_unlock(&g_eng.mu);
        return 0;
    }
    int rate = g_eng.out_rate;
    int cap = g_eng.ring_cap_frames;
    int vis_ms = __atomic_load_n(&g_eng.vis_sync_ms, __ATOMIC_RELAXED);

    int64_t pos = g_eng.rd_pos;
    if (!g_eng.paused && g_eng.cb_time_us) {
        int64_t el = (engine_now_us() - g_eng.cb_time_us) * rate / 1000000;
        if (el < 0) el = 0;
        if (el > 2 * g_eng.period_frames) el = 2 * g_eng.period_frames;
        pos = g_eng.cb_rd - 2 * g_eng.period_frames + el - (int64_t)vis_ms * rate / 1000;
    }
    if (pos < g_eng.rd_pos - (RING_HISTORY - 1024)) pos = g_eng.rd_pos - (RING_HISTORY - 1024);
    if (pos < 0) pos = 0;
    int64_t avail = g_eng.wr_pos - pos;
    int n = avail < frames ? (int)avail : frames;
    if (n > 0) {
        int idx = (int)(pos & (cap - 1));
        int first = cap - idx;
        if (first > n) first = n;
        memcpy(raw, g_eng.ring_buf + (size_t)idx * 2u, (size_t)first * (size_t)RING_BPF);
        if (n > first) {
            memcpy(raw + (size_t)first * 2u, g_eng.ring_buf, (size_t)(n - first) * (size_t)RING_BPF);
        }
    } else {
        n = 0;
    }
    pthread_mutex_unlock(&g_eng.mu);

    for (int i = 0; i < n; i++) {
        float l = raw[i * 2] * 32768.f, r = raw[i * 2 + 1] * 32768.f;
        out[i * 2]     = (int16_t)(l > 32767.f ? 32767 : l < -32768.f ? -32768 : (int)lrintf(l));
        out[i * 2 + 1] = (int16_t)(r > 32767.f ? 32767 : r < -32768.f ? -32768 : (int)lrintf(r));
    }
    return n;
}
