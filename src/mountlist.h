#ifndef HDPART_MOUNTLIST_H
#define HDPART_MOUNTLIST_H
/* Classic DEVS:MountList entries, from a partition's PART block. Pure. */
#include <stdint.h>

/* The handler settings from the disk's FSHD for this DosType; known = 0 → defaults
   (stack 4096, priority 10, GlobVec -1, as format.c mounts with). */
typedef struct { uint32_t stack, pri, globvec; int known; } MlFsInfo;

/* One entry, "NAME:" through "#". flags = pb_Flags (RDB_PBFF_NOMOUNT drops
   "Mount = 1"), devflags = pb_DevFlags (the MountList's Flags). env holds n longs
   of the DosEnvec; missing fields take the defaults rdb_parse reads. Returns the
   characters written (not counting the NUL), or -1 if out is too small. */
int ml_entry(char *out, int outsz, const char *name, const char *driver, uint32_t unit,
             uint32_t flags, uint32_t devflags, const uint32_t *env, uint32_t n,
             const MlFsInfo *fs);

#endif /* HDPART_MOUNTLIST_H */
