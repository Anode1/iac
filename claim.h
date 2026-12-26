/* iac -- the "?" work queue: a job is won by one atomic link(2) of its claim file,
 * keyed on the log offset; an unacked claim past IAC_CLAIM_TTL is stolen and
 * re-delivered, so a crashed worker's task still runs, up to IAC_CLAIM_TRIES claims;
 * then it is dead and stays in the listing of iac tasks. Crash-recoverable, no coordinator.
 * Copyright (c) 2026 Vasili Gavrilov. ISC License; see LICENSE. */
#ifndef IAC_CLAIM_H
#define IAC_CLAIM_H

/* win a fresh "?" at offset ID: 1; 0 a peer has it; -1 the claim could not be written */
int claim_fresh(const char *room, long id, const char *me);
/* steal+redeliver one expired claim (1 if so, -1 if stdout failed, -2 if the claim could not be written);
 * *wait: seconds until the next may expire, -1 if none */
int recover_orphan(const char *room, const char *me, long *wait, int sep);
void claim_abandon(const char *room, long id, const char *me);  /* give a claim back: it is expired at once */
int cmd_ack(const char *room, const char *me, long id);        /* mark a claimed "?" done */
int cmd_renew(const char *room, const char *me, long id);      /* still working: restart the claim's clock */
int claim_done(const char *room, long id);                     /* has the "?" at offset ID been acked? */
int cmd_tasks(const char *room);                               /* list the "?" tasks and their state */

#endif /* IAC_CLAIM_H */
