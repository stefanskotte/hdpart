#ifndef HDPART_OPS_H
#define HDPART_OPS_H
/* Disk operations shared by the window (src/gui.c) and the command line
   (src/cli.c), so both write a partition table the same way. Amiga only. */
#include <stdint.h>
#include "rdb.h"

enum { WV_OK = 0, WV_NO_DEVICE, WV_NO_SPACE, WV_WRITE_FAILED, WV_MISMATCH };

/* Write a whole table to one disk and read it back: the partition count and
   every partition's first and last cylinder must match. `written`, if given, is
   called between the write and the read-back. Leaves the model's setup_pending
   alone: each caller decides that for itself. Returns WV_*. */
int ops_write_verified(const char *driver, uint32_t unit, RdbModel *m, void (*written)(void));

/* The table the last ops_write_verified read back (its parts[]; no filesystems). */
const RdbModel *ops_readback(void);

/* ---- Backups and MountList export (docs/superpowers/specs/2026-11-30-backups-and-mountlist-design.md) ---- */
#include "backup.h"

typedef struct {
    int  (*progress)(uint32_t done, uint32_t total, void *ud);  /* nonzero = stop */
    void *ud;
} OpsProgress;

/* Results. On OB_REFUSED, OB_FILE, OB_READ and OB_WRITE, ops_why() says why in one
   or two lines. On OB_OK, ops_why() may hold a warning (else ""). */
enum { OB_OK = 0, OB_REFUSED, OB_FILE, OB_READ, OB_WRITE, OB_VERIFY, OB_STOPPED, OB_DIFFERS };
const char *ops_why(void);

/* Read a backup file's header: 0, or -1 when it is not an HDPart backup. */
int ops_peek_kind(const char *path, BkHeader *h);

int ops_backup_table (const char *drv, uint32_t unit, const char *path);
/* diff is called for each differing block (its number and what the file holds there). */
int ops_verify_table (const char *drv, uint32_t unit, const char *path,
                      void (*diff)(uint32_t blk, const char *name));
/* Refuses the boot disk; the caller checks mounted partitions (the window asks, the
   command line refuses). test: check everything, write nothing. */
int ops_restore_table(const char *drv, uint32_t unit, const char *path, int test);

/* index: chain order, as rdb_parse numbers the partitions. */
int ops_backup_part  (const char *drv, uint32_t unit, int index, const char *path, const OpsProgress *pr);
int ops_verify_part  (const char *drv, uint32_t unit, int index, const char *path, const OpsProgress *pr,
                      uint32_t *ndiff, uint32_t first_diffs[4]);
int ops_restore_part (const char *drv, uint32_t unit, int index, const char *path, int test,
                      const OpsProgress *pr);
/* index -1: every partition. */
int ops_mountlist    (const char *drv, uint32_t unit, int index, const char *path);

#endif /* HDPART_OPS_H */
