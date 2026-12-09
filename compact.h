/* iac -- log: print the room log (optionally the last K frames). compact:
 * reclaim space by dropping the frames every reader has passed. The log's tail
 * is copied to a new file that replaces the old one in a single rename, so a
 * kill at any point leaves a whole log; offsets are logical (see log.h), so
 * cursors and claim ids are untouched.
 * Copyright (c) 2026 Vasili Gavrilov. ISC License; see LICENSE. */
#ifndef IAC_COMPACT_H
#define IAC_COMPACT_H

int cmd_log(const char *room, long tail);
int cmd_compact(const char *room);

#endif /* IAC_COMPACT_H */
