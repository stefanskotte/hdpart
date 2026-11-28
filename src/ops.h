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

#endif /* HDPART_OPS_H */
