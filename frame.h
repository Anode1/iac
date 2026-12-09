/* iac -- frame primitives: name/spec validation, addressing, path builders, and
 * the per-reader cursor. The frame itself is read and written by log.c.
 * Copyright (c) 2026 Vasili Gavrilov. ISC License; see LICENSE. */
#ifndef IAC_FRAME_H
#define IAC_FRAME_H

#include <stddef.h>

int  ok_name(const char *s);        /* one name: [A-Za-z0-9_-]+, bounded (IAC_NAME_MAX) */
int  ok_spec(const char *s);        /* recipient spec: "*", "?", or a comma-list of names */
int  to_me(const char *to, const char *me);   /* does spec TO address ME? */

int  p_log(char *b, size_t n, const char *room);
int  p_cur(char *b, size_t n, const char *room, const char *me);
int  p_ros(char *b, size_t n, const char *room, const char *me);

long read_cursor(const char *path);
int  write_cursor(const char *path, long c);    /* 0 on success; the old cursor survives a failure */
int  cursor_lock(const char *path);             /* an fd holding the cursor's lock (close it to release), or -1 */

#endif /* IAC_FRAME_H */
