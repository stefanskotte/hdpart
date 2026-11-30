#ifndef HDPART_BACKUP_H
#define HDPART_BACKUP_H
/* HDPart backup files: a table backup (the RDB area) or a partition backup (its
   blocks). Block 0 of the file is a header, the rest raw 512-byte blocks.
   Pure: no OS calls, host-tested in tests/test_backup.c. */
#include <stdint.h>
#include "rdb.h"

#define BK_MAGIC   0x48445042u      /* "HDPB" */
#define BK_VERSION 1u
enum { BK_TABLE = 1, BK_PART = 2 };
#define BK_TABLE_MAX_BLOCKS 8192u
#define BK_ENV_MAX 20               /* DosEnvec longs kept: de_TableSize..[19] */
#define BK_DISK_LIMIT 8388608u      /* blocks reachable with a 32-bit byte offset (4 GB) */
#define BK_FILE_LIMIT 4194304u      /* blocks in 2^31 bytes; the file stays below it */

typedef struct {
    uint32_t kind;
    uint32_t cylinders, heads, sectors, block_bytes;   /* the RDSK geometry */
    uint32_t drive_blocks;                             /* the drive's reported total */
    uint32_t need_blocks;                              /* (last partition's hi_cyl+1) * cyl_blocks */
    char     model[40];
    uint32_t first_block, count;
    uint32_t data_sum;                                 /* bk_sum_add over the data */
    /* BK_PART only */
    char     part_name[32];
    uint32_t low_cyl, high_cyl;
    uint32_t env[BK_ENV_MAX];                          /* env[0] = de_TableSize */
} BkHeader;

void bk_encode(const BkHeader *h, uint8_t blk[512]);   /* sets the header checksum */
int  bk_decode(const uint8_t blk[512], BkHeader *h);    /* 0, or -1: bad magic/version/kind/checksum */
uint32_t bk_sum_add(uint32_t sum, const uint8_t *buf, uint32_t bytes);  /* bytes: a multiple of 4 */

/* The table area to back up: block 0 through the highest block any RDB chain
   (PART, FSHD and its LSEGs, BADB) or HighRDSKBlock uses, extended to
   rdb_blocks_hi when that is within the cap. RDB_OK, RDB_ERR_NO_RDB, RDB_ERR_IO,
   or RDB_ERR_RANGE when a chain reaches beyond BK_TABLE_MAX_BLOCKS. */
int bk_table_range(BlockIO io, void *ctx, uint32_t *count);

enum { BK_OK = 0, BK_NO_BLOCKSIZE, BK_NO_ROOM, BK_NO_SIZE, BK_NO_START, BK_NO_ENV, BK_NO_4G, BK_NO_2G };
/* Can a table backup go onto a drive of this block size and capacity? */
int bk_table_fits(const BkHeader *h, uint32_t drive_block_bytes, uint32_t drive_blocks);
/* Can a partition backup go onto this target? tgt_first_block/tgt_blocks are the
   target's span, target_env its DosEnvec (n longs). *need_blocks = the backup's size. */
int bk_part_fits(const BkHeader *h, uint32_t tgt_first_block, uint32_t tgt_blocks,
                 const uint32_t *target_env, uint32_t target_env_longs, uint32_t *need_blocks);
/* A partition span HDPart can copy to a file: BK_OK, BK_NO_4G or BK_NO_2G. */
int bk_part_limits(uint32_t first_block, uint32_t blocks);

/* Can a controller with this Mask transfer to [addr, addr+bytes)? The start must
   be aligned as the Mask's low bits say, and the whole buffer below its top. */
int bk_mask_ok(uint32_t addr, uint32_t bytes, uint32_t mask);

/* For copying the table area: the smallest MaxTransfer, the Mask every partition
   allows, and the BufMemType bits any partition asks for. No partitions: 0xFE00,
   0x00FFFFFE (Zorro II DMA) and 0. */
void bk_strictest(const RdbModel *m, uint32_t *maxtransfer, uint32_t *mask, uint32_t *memtype);

/* Does a Kickstart whose exec is this version have a driver for this DosType in
   ROM? DOS\\0-3 from V36, DOS\\4-5 (DirCache) from V39, DOS\\6-7 (long names) from
   V46 (3.1.4). Anything else needs a driver in the table. */
int bk_rom_has(uint32_t dostype, uint32_t exec_version);

/* Name a table block for a verify report: "RDSK", "PART DH0", "FSHD", "LSEG", "BADB" or "other". */
void bk_block_name(const uint8_t blk[512], char out[40]);

#endif /* HDPART_BACKUP_H */
