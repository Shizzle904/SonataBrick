#define _GNU_SOURCE
#include "sysfs_util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int sysfs_read_str(const char *path, char *out, size_t n) {
    if (!path || !out || n == 0) return 0;
    FILE *f = fopen(path, "r");
    if (!f) {
        out[0] = '\0';
        return 0;
    }
    if (!fgets(out, (int)n, f)) {
        out[0] = '\0';
        fclose(f);
        return 0;
    }
    fclose(f);
    size_t l = strlen(out);
    while (l > 0 && (out[l - 1] == '\n' || out[l - 1] == '\r' ||
                     out[l - 1] == ' '  || out[l - 1] == '\t')) {
        out[--l] = '\0';
    }
    return 1;
}

int sysfs_write_str(const char *path, const char *val) {
    if (!path || !val) return 0;
    FILE *f = fopen(path, "w");
    if (!f) return 0;
    int ok = (fputs(val, f) != EOF);
    if (fclose(f) != 0) ok = 0;
    return ok;
}

int sysfs_write_int(const char *path, int val) {
    char b[32];
    snprintf(b, sizeof(b), "%d", val);
    return sysfs_write_str(path, b);
}

char *file_read_all(const char *path, size_t max_bytes) {
    if (!path) return NULL;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0 || (max_bytes > 0 && (size_t)sz > max_bytes)) { fclose(f); return NULL; }
    rewind(f);
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t nr = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[nr] = '\0';
    return buf;
}

int file_write_atomic(const char *path, const char *data, size_t len, int do_fsync) {
    if (!path || !data) return -1;
    char tmp[600];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return -1;
    size_t nw = len > 0 ? fwrite(data, 1, len, f) : 0;
    int err = (nw != len) || (fflush(f) != 0);
    if (!err && do_fsync) {
        (void)fsync(fileno(f));
    }
    if (fclose(f) != 0) err = 1;
    if (err || rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

size_t utf8_trim_incomplete(char *s, size_t len) {
    if (!s || len == 0) return 0;
    size_t end = len;
    while (end > 0 && (((unsigned char)s[end - 1]) & 0xC0u) == 0x80u) {
        end--;
    }
    if (end > 0) {
        unsigned char lead = (unsigned char)s[end - 1];
        size_t need = 1;
        if ((lead & 0x80u) == 0x00u) need = 1;
        else if ((lead & 0xE0u) == 0xC0u) need = 2;
        else if ((lead & 0xF0u) == 0xE0u) need = 3;
        else if ((lead & 0xF8u) == 0xF0u) need = 4;
        else { s[end - 1] = '\0'; return end - 1; }
        if (len - (end - 1) < need) {
            s[end - 1] = '\0';
            return end - 1;
        }
    }
    s[len] = '\0';
    return len;
}
