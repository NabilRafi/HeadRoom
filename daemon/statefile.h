/*
 * daemon/statefile.h: the original settings on disk, so that "headroomd --restore" can undo the
 * changes of a daemon that was killed (SPEC F5).
 *
 * Like a journal in a file system: the originals are written down before anything is changed. The
 * file is replaced as a whole, with a temporary file and rename(), so a crash never leaves half of
 * it.
 *
 * The directory also holds a lock (Ch6: mutual exclusion, here between processes): two daemons
 * would take the changes of each other for original settings.
 */
#ifndef HR_STATEFILE_H
#define HR_STATEFILE_H

#include "change.h"

/* /run/headroom for root, $XDG_RUNTIME_DIR/headroom for a user. Both are emptied at a restart, when
 * there is nothing left to restore. NULL (logged) if there is no such directory. */
const char *statefile_dir(void);

/*
 * Takes the lock and creates the directory if necessary. The lock is held as long as the returned
 * file is open, also if the daemon crashes. Returns -1 (logged) if another daemon has it.
 */
int statefile_lock(const char *dir);

/* Writes the records. Returns false (logged) if that fails; the old file is then still there. */
bool statefile_write(const char *dir, change_t *const *list, size_t n);

/*
 * Reads the records into a list on the heap; the caller calls change_free() for each and free() for
 * the list. No file is fine: *n is then 0. Returns false (logged) if the file makes no sense.
 */
bool statefile_read(const char *dir, change_t ***list, size_t *n);

/* Nothing is changed any more: removes the file. */
void statefile_remove(const char *dir);

#endif /* HR_STATEFILE_H */
