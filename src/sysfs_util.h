#ifndef SONATA_SYSFS_UTIL_H
#define SONATA_SYSFS_UTIL_H

#include <stddef.h>

/* Read first line from sysfs/text file, trimming trailing whitespace/CR/LF. Returns 1 on success. */
int   sysfs_read_str(const char *path, char *out, size_t n);
/* Write string to sysfs/text file. Returns 1 on success, 0 on failure. */
int   sysfs_write_str(const char *path, const char *val);
/* Write integer to sysfs/text file. Returns 1 on success, 0 on failure. */
int   sysfs_write_int(const char *path, int val);

/* Read entire file into NUL-terminated heap buffer (capped at max_bytes). Caller frees. */
char *file_read_all(const char *path, size_t max_bytes);
/* Atomically write content via <path>.tmp + fflush + optional fsync + rename. Returns 0 on success. */
int   file_write_atomic(const char *path, const char *data, size_t len, int do_fsync);

/* Trim any trailing incomplete multi-byte UTF-8 sequence in-place. Returns new byte length. */
size_t utf8_trim_incomplete(char *s, size_t len);

#endif /* SONATA_SYSFS_UTIL_H */
