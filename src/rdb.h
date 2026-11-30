#ifndef HDPART_RDB_H
#define HDPART_RDB_H
#include <stdint.h>

#define RDB_BLOCK_BYTES 512
#define RDB_MAX_PARTS   32
#define RDB_NAME_LEN    32

typedef int (*BlockIO)(void *ctx, uint32_t block, uint8_t *buf, int write);

/* Checksum: sum of `summed_longs` big-endian longwords must equal 0.
   chk_off is the byte offset of the checksum field within the block. */
void     rdb_set_checksum(uint8_t *blk, uint32_t summed_longs, uint32_t chk_off);
int      rdb_checksum_ok(const uint8_t *blk, uint32_t summed_longs);
uint32_t rdb_sum_longs(const uint8_t *blk, uint32_t summed_longs);

/* MB<->cylinder conversions. 1 MB = 1024*1024 bytes.
   mb_to_cyls rounds UP (so the partition is at least the requested size).
   cyls_to_mb rounds DOWN (reported usable size). */
uint32_t rdb_mb_to_cyls(uint32_t mb, uint32_t cyl_blocks, uint32_t block_bytes);
uint32_t rdb_cyls_to_mb(uint32_t cyls, uint32_t cyl_blocks, uint32_t block_bytes);

/* Cylinders for a size picked in whole MB, given the current and largest possible
   extent. The MB figure is rounded, so the current figure means "leave it alone" and
   the largest means "fill the gap". */
uint32_t rdb_resize_cyls(uint32_t mb, uint32_t cur_cyls, uint32_t max_cyls,
                         uint32_t cyl_blocks, uint32_t block_bytes);

/* pb_Flags bit definitions (PartitionBlock) */
#define RDB_PBFF_BOOTABLE 1u   /* bit 0: partition is bootable */
#define RDB_PBFF_NOMOUNT  2u   /* bit 1: OS must NOT auto-mount this partition */

typedef struct {
    char     name[RDB_NAME_LEN]; /* NUL-terminated device name, e.g. "DH0" */
    uint32_t low_cyl;
    uint32_t high_cyl;
    uint32_t dos_type;           /* e.g. 0x444F5303 = DOS\3 (FFS Intl) */
    uint32_t num_buffers;
    uint32_t bufmemtype;         /* DOSEnvVec de_BufMemType */
    int32_t  boot_pri;
    uint8_t  bootable;           /* 0/1 — mirrors bit 0 of flags */
    uint32_t flags;              /* pb_Flags: bit0=BOOTABLE, bit1=NOMOUNT, ... */
    uint32_t maxtransfer;        /* DOSEnvVec de_MaxTransfer */
    uint32_t mask;               /* DOSEnvVec de_Mask */
} RdbPartition;

#define RDB_MAX_FS 8

/* Source of an embedded filesystem (display only). */
enum { RDB_FS_EMBEDDED = 0, RDB_FS_FILE = 1, RDB_FS_COPIED = 2 };

typedef struct {
    uint32_t dos_type;        /* fhb_DosType, e.g. 0x50465303 = PFS\3 */
    uint32_t version;         /* fhb_Version (ver<<16 | patch) */
    uint32_t patch_flags;     /* fhb_PatchFlags: which dn_* fields are valid */
    uint32_t dn_type, dn_task, dn_lock, dn_handler;
    uint32_t dn_stack, dn_pri, dn_startup, dn_globalvec;
    uint32_t seg_len;         /* bytes of the hunk image in seg_data */
    uint8_t *seg_data;        /* heap-owned hunk image (rdb_model_free releases) */
    char     name[RDB_NAME_LEN]; /* display name, e.g. "PFSFileSystem" */
    uint8_t  source;          /* RDB_FS_* */
} RdbFileSys;

typedef struct {
    uint32_t cylinders, heads, sectors;
    uint32_t block_bytes;
    uint32_t cyl_blocks;         /* heads*sectors */
    uint32_t lo_cyl, hi_cyl;     /* partitionable cylinder range */
    uint32_t rdb_blocks_lo, rdb_blocks_hi;
    int          num_parts;
    RdbPartition parts[RDB_MAX_PARTS];
    RdbFileSys   fs[RDB_MAX_FS];
    int          num_fs;
    uint8_t      setup_pending;  /* 0 none, else 0x80|mask: Quick setup marker in the RDSK block */
    uint32_t     rdsk_flags;     /* rdb_Flags kept across a re-save: RDB_RDSK_KEEP_FLAGS bits only */
    uint32_t     host_id;        /* rdb_HostID kept across a re-save (7 for a new table) */
} RdbModel;

/* rdb_Flags bits (devices/hardblocks.h). The scan-control ones are kept on a re-save;
   DISKID/CTRLRID/SYNCH claim fields HDPart does not write, so they are dropped. */
#define RDB_RDBFF_LAST       0x01u   /* no disks beyond this one */
#define RDB_RDBFF_LASTLUN    0x02u   /* no LUNs beyond this one at this ID */
#define RDB_RDBFF_LASTTID    0x04u   /* no IDs beyond this one */
#define RDB_RDBFF_NORESELECT 0x08u   /* don't let the drive reselect */
#define RDB_RDSK_KEEP_FLAGS  0x0Fu

#define RDB_RESERVED_CYLS 2u          /* cylinders reserved for RDB metadata */
#define RDB_RESERVED_MIN_BLOCKS 1024u /* reserve >= this many metadata blocks (table + ~512KB embedded FS) */
#define RDB_DOSTYPE_FFS_INTL 0x444F5303u
/* New partitions: above this, FFS and SFS on onboard IDE before OS 3.1.4 can silently
   corrupt data. See docs/reference/rom-findings-maxtransfer-mask-buffers.md. */
#define RDB_DEFAULT_MAXTRANSFER 0x0001FE00u
/* A table too short to hold the field: the OS applies no limit, so show that. */
#define RDB_ABSENT_MAXTRANSFER  0x7FFFFFFFu
#define RDB_DEFAULT_MASK        0x7FFFFFFEu  /* DOSEnvVec de_Mask default */

void rdb_init_model(RdbModel *m, uint32_t cyl, uint32_t heads, uint32_t sectors);

/* Error codes are NEGATIVE so that functions returning a non-negative index on
   success (rdb_add_partition_at) can signal errors unambiguously via `< 0`.
   Status-returning functions still test `== RDB_OK` / `!= RDB_OK` correctly. */
enum {
    RDB_OK = 0,
    RDB_ERR_NO_SPACE = -1,
    RDB_ERR_DUP_NAME = -2,
    RDB_ERR_TOO_MANY = -3,
    RDB_ERR_BAD_NAME = -4,
    RDB_ERR_OVERLAP  = -5,
    RDB_ERR_IO       = -6,
    RDB_ERR_NO_RDB   = -7,
    RDB_ERR_RANGE    = -8,
    RDB_ERR_NO_RDB_SPACE = -9,
    RDB_ERR_CHANGED  = -10,  /* the disk no longer holds what was read */
    RDB_ERR_VERIFY   = -11   /* read back differs from what was written */
};

/* Find the largest unallocated cylinder range within [lo_cyl, hi_cyl].
   On success writes start/end (inclusive) and returns 1; returns 0 if the
   disk is full. Handles unsorted/overlapping partitions defensively. */
int rdb_largest_free_gap(const RdbModel *m, uint32_t *start, uint32_t *end);

/* Append a partition sized in MB, placed immediately after the last one
   (or at lo_cyl). Returns RDB_OK or an RDB_ERR_*. */
int rdb_add_partition(RdbModel *m, const char *name, uint32_t size_mb,
                      uint32_t dos_type);

/* Add a partition at an explicit start cylinder, size in MB. Returns the new
   index (>=0) or a negative RDB_ERR_* (e.g. RDB_ERR_OVERLAP / RDB_ERR_NO_SPACE
   / RDB_ERR_DUP_NAME / RDB_ERR_TOO_MANY). */
int rdb_add_partition_at(RdbModel *m, const char *name, uint32_t start_cyl,
                         uint32_t size_mb, uint32_t dos_type);

/* Update partition `index` in place: rename, set dos_type, and resize to
   size_mb keeping its low_cyl fixed (high_cyl recomputed). Validates the whole
   model afterward; on a validation failure the partition is restored and an
   RDB_ERR_* is returned. RDB_OK on success. */
int rdb_set_partition(RdbModel *m, int index, const char *name,
                      uint32_t size_mb, uint32_t dos_type);

/* Resize partition `index` to the cylinder range [low, high], keeping every
   other partition fixed. Validates the whole table (bounds / overlap / range /
   duplicate-name) via rdb_validate and rolls back to the prior extent on any
   error. Name, dos_type and flag fields are left untouched. Returns RDB_OK,
   RDB_ERR_RANGE (bad index or low > high), or rdb_validate's error. */
int rdb_resize_cyl(RdbModel *m, int index, uint32_t low, uint32_t high);

/* Exclusive end of the free run that follows partition `index`: the low_cyl of
   the nearest partition starting after parts[index].high_cyl, or hi_cyl+1 if
   none follows. Use (return - 1) as the max high_cyl for an End-edge grow. */
uint32_t rdb_gap_end_after(const RdbModel *m, int index);
/* Inclusive start of the free run that precedes partition `index`: the
   high_cyl+1 of the nearest partition ending before parts[index].low_cyl, or
   lo_cyl if none precedes. Use as the min low_cyl for a Start-edge grow. */
uint32_t rdb_gap_start_before(const RdbModel *m, int index);

/* Add a partition spanning an exact cylinder range [start_cyl, end_cyl]
   (inclusive). Use this to fill a free gap precisely without MB rounding loss.
   Returns the new index (>=0) or a negative RDB_ERR_*. */
int rdb_add_partition_cyl(RdbModel *m, const char *name, uint32_t start_cyl,
                          uint32_t end_cyl, uint32_t dos_type);

/* Change only a partition's name + dos_type, leaving its cylinder range exactly
   as-is (so editing a gap-filling partition without changing its size does not
   re-round it). Returns RDB_OK or a negative RDB_ERR_*. */
int rdb_rename_partition(RdbModel *m, int index, const char *name, uint32_t dos_type);

/* Replace the whole partition table with `count` equal cylinder-slices spanning
   the partitionable range (lo_cyl..hi_cyl), named DH0..DH(count-1); the last
   slice absorbs any remainder cylinders so the disk is covered exactly. The
   model's geometry must already be set (rdb_init_model). Returns RDB_OK, or
   RDB_ERR_RANGE (count<1 or >RDB_MAX_PARTS) / RDB_ERR_NO_SPACE (fewer cylinders
   than partitions). */
int rdb_split_equal(RdbModel *m, int count, uint32_t dos_type);

/* Append `count` equal cylinder-slices over [lo, hi] (within lo_cyl..hi_cyl),
   auto-named with the lowest unused DH<n>, keeping existing partitions. The last
   slice absorbs remainder cylinders. Returns RDB_OK, RDB_ERR_RANGE (count<1 or
   bad range), RDB_ERR_TOO_MANY (would exceed RDB_MAX_PARTS), or RDB_ERR_NO_SPACE
   (fewer cylinders than partitions). Used to split a free gap. */
int rdb_split_range(RdbModel *m, uint32_t lo, uint32_t hi, int count,
                    uint32_t dos_type);

/* Remove partition by index, shifting the rest down. */
int rdb_delete_partition(RdbModel *m, int index);
/* Validate all partitions: bounds within [lo_cyl,hi_cyl], no overlaps,
   unique names. Returns RDB_OK or first error found. */
int rdb_validate(const RdbModel *m);

/* Serialize the model to disk via io: writes RDSK at block 0 and a PART
   chain in the reserved area. Returns RDB_OK or RDB_ERR_*. Validates first. */
int rdb_serialize(const RdbModel *m, BlockIO io, void *ctx);

/* Parse an existing RDB from disk via io: scans blocks 0..RDB_LOCATION_LIMIT
   for RDSK, reads geometry, walks the PART chain. Returns RDB_OK,
   RDB_ERR_NO_RDB, or RDB_ERR_IO. */
int rdb_parse(RdbModel *m, BlockIO io, void *ctx);

/* Lightweight presence check: scans blocks 0..RDB_LOCATION_LIMIT for a valid
   RDSK block WITHOUT reading the partition or filesystem-header chains. Returns
   RDB_OK, RDB_ERR_NO_RDB, or RDB_ERR_IO. Use for fast disk classification
   (discovery) where the partition table and embedded filesystem are not needed —
   avoids reading the (potentially ~120-block) embedded handler on every probe. */
int rdb_present(BlockIO io, void *ctx);

/* Partitioned share of a disk, in percent of its partitionable cylinders (0..100),
   for the Units list. Walks only the PART chain, so it does not read an embedded
   handler. Returns RDB_OK with *pct set, RDB_ERR_NO_RDB, or RDB_ERR_IO. */
int rdb_used_percent(BlockIO io, void *ctx, uint32_t *pct);

/* The partition layout of a disk for the Units list mini-map, read with the
   percentage on Scan. Like the disk map, it covers the partitionable cylinders
   lo_cyl..hi_cyl only (the RDB area is not drawn). Positions are in 1/1000 of that
   range, so they draw at any width; hi is exclusive. pad_ keeps seg at offset 4 on
   every compiler (tests/target/run.mjs reads it from guest memory). */
#define RDB_LAYOUT_MAX 16
typedef struct { uint16_t lo, hi; uint32_t dos_type; } RdbLayoutSeg;
typedef struct { uint8_t nseg; uint8_t pad_[3]; RdbLayoutSeg seg[RDB_LAYOUT_MAX]; } RdbLayout;
int rdb_used_layout(BlockIO io, void *ctx, uint32_t *pct, RdbLayout *lay);
uint16_t rdb_permille(uint32_t cyl, uint32_t cylinders);
/* Where cylinder cyl sits in lo..hi, in 1/1000 (cyl is clamped to lo..hi+1). */
uint16_t rdb_span_permille(uint32_t cyl, uint32_t lo, uint32_t hi);

/* Change settings of one existing partition in place: only its PART block is
   rewritten, and only the fields named in `set` change (plus the checksum), so
   fields HDPart does not model survive. Used by the command line's SET/BOOTPRI. */
#define RDB_PP_NAME        0x01u
#define RDB_PP_BOOTABLE    0x02u
#define RDB_PP_BOOTPRI     0x04u
#define RDB_PP_DOSTYPE     0x08u
#define RDB_PP_MAXTRANSFER 0x10u
#define RDB_PP_MASK        0x20u
#define RDB_PP_BUFFERS     0x40u
#define RDB_PP_BUFMEM      0x80u
typedef struct {
    uint32_t set;                /* RDB_PP_* bits */
    char     name[RDB_NAME_LEN];
    uint8_t  bootable;
    int32_t  boot_pri;
    uint32_t dos_type, maxtransfer, mask, num_buffers, bufmemtype;
} RdbPartPatch;
/* Pure: apply pp to a PART block in memory. *changed is 1 if any byte would
   differ. A DosEnvec too short for a field is extended, the fields in between
   getting the defaults rdb_parse reads for a missing field. Returns RDB_OK, or
   RDB_ERR_RANGE (not a PART block, table too short to extend, checksum area too
   small) or RDB_ERR_BAD_NAME (empty or longer than 31). The block is changed
   only when RDB_OK is returned; its checksum is set. */
int rdb_patch_part_block(uint8_t *blk, const RdbPartPatch *pp, int *changed);
/* Apply pp to partition `index` (chain order, as rdb_parse numbers them). The
   block must still hold expect's name and cylinders, else RDB_ERR_CHANGED. With
   write == 0 nothing is written (a dry run). After writing, reads the block back
   and compares: RDB_ERR_VERIFY on a difference. Nothing is written when
   *changed is 0. Returns RDB_OK, RDB_ERR_NO_RDB, RDB_ERR_IO, RDB_ERR_RANGE,
   RDB_ERR_BAD_NAME, RDB_ERR_CHANGED or RDB_ERR_VERIFY. */
int rdb_patch_part(BlockIO io, void *ctx, int index, const RdbPartition *expect,
                   const RdbPartPatch *pp, int write, int *changed);

/* Read partition `index`'s PART block (chain order, as rdb_parse numbers them).
   env[0..*n-1] as stored, *n = de_TableSize+1 capped at max; *flags = pb_Flags,
   *devflags = pb_DevFlags, *first_block = the PART block's number.
   Returns RDB_OK, RDB_ERR_NO_RDB, RDB_ERR_IO or RDB_ERR_RANGE. */
int rdb_read_part_env(BlockIO io, void *ctx, int index, uint32_t *env, uint32_t max,
                      uint32_t *n, uint32_t *flags, uint32_t *devflags, uint32_t *first_block);

/* rdb_Flags of the disk's RDSK block (all bits, as stored). Returns RDB_OK,
   RDB_ERR_NO_RDB or RDB_ERR_IO; *flags is 0 unless RDB_OK. */
int rdb_disk_flags(BlockIO io, void *ctx, uint32_t *flags);

/* Release all heap owned by the model (each fs[].seg_data) and zero num_fs.
   Safe to call repeatedly and on a zero-initialized model. */
void rdb_model_free(RdbModel *m);

/* Allocate/free seg_data with the sized-header convention used by rdb.c
   (Amiga: AllocMem(n+4) with size in first longword; host: calloc/free).
   Use these in any code that hands a buffer to RdbFileSys.seg_data so that
   rdb_model_free can release it correctly. */
void *rdb_seg_alloc(uint32_t n);
void  rdb_seg_free(void *p);

/* Number of 512-byte LSEG blocks needed to store seg_len bytes
   (492 payload bytes per LSEG block; 0 bytes -> 0 blocks). */
uint32_t rdb_lseg_block_count(uint32_t seg_len);

#endif
