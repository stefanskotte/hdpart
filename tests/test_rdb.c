/* HDPart host unit tests. Assert-based, no framework.
 * Compiled with system cc; includes the engine source directly. */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "../src/endian.h"
#include "../src/rdb.h"
#include "../src/quick.h"

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); g_fail++; } } while (0)

typedef struct { FILE *f; } FileCtx;
static int file_io(void *ctx, uint32_t block, uint8_t *buf, int write)
{
    FileCtx *c = (FileCtx *)ctx;
    if (fseek(c->f, (long)block * RDB_BLOCK_BYTES, SEEK_SET)) return 1;
    if (write) { if (fwrite(buf, 1, RDB_BLOCK_BYTES, c->f) != RDB_BLOCK_BYTES) return 1; }
    else       { if (fread (buf, 1, RDB_BLOCK_BYTES, c->f) != RDB_BLOCK_BYTES) return 1; }
    return 0;
}

static void test_endian(void)
{
    uint8_t b[4];
    be_put32(b, 0x12345678u);
    CHECK(b[0]==0x12 && b[1]==0x34 && b[2]==0x56 && b[3]==0x78);
    CHECK(be_get32(b) == 0x12345678u);
}

static void test_checksum(void)
{
    uint8_t blk[RDB_BLOCK_BYTES];
    memset(blk, 0, sizeof(blk));
    be_put32(blk + 0, 0x5244534Bu); /* 'RDSK' */
    be_put32(blk + 4, 64);          /* summed longs */
    /* checksum field at offset 8 left zero, then computed */
    rdb_set_checksum(blk, 64, 8);
    CHECK(rdb_checksum_ok(blk, 64));
    /* corrupt a byte -> checksum must fail */
    blk[20] ^= 0xFF;
    CHECK(!rdb_checksum_ok(blk, 64));
}

static void test_geometry(void)
{
    /* 16 heads * 63 sectors = 1008 blocks/cyl; 512 b/blk => 504 KB/cyl
       => ~0.4922 MB/cyl. 200 MB -> ceil(200*1024*1024 / (1008*512)) cyls. */
    uint32_t cyl_blocks = 16u * 63u;            /* 1008 */
    uint32_t cyls = rdb_mb_to_cyls(200, cyl_blocks, RDB_BLOCK_BYTES);
    CHECK(cyls == 407);                         /* 200MB rounds up to 407 cyl */
    /* round-trip: cyls back to MB (floor) */
    uint32_t mb = rdb_cyls_to_mb(cyls, cyl_blocks, RDB_BLOCK_BYTES);
    CHECK(mb == 200);                           /* 407 cyl -> 200 MB (floor) */
}

static void test_init_model(void)
{
    RdbModel m;
    rdb_init_model(&m, /*cyl*/996, /*heads*/16, /*sectors*/63);
    CHECK(m.cylinders == 996);
    CHECK(m.heads == 16);
    CHECK(m.sectors == 63);
    CHECK(m.block_bytes == RDB_BLOCK_BYTES);
    CHECK(m.cyl_blocks == 16u * 63u);          /* 1008 */
    CHECK(m.lo_cyl == 2);                       /* reserve 2 cyl for RDB */
    CHECK(m.hi_cyl == 995);                     /* cylinders-1 */
    CHECK(m.rdb_blocks_lo == 0);
    CHECK(m.rdb_blocks_hi == 2u * 1008u - 1u);  /* 2015 */
    CHECK(m.num_parts == 0);
}

static void test_add_partition(void)
{
    RdbModel m;
    rdb_init_model(&m, 996, 16, 63);

    /* First partition: 200 MB -> 407 cyl, starts at lo_cyl=2 */
    int r = rdb_add_partition(&m, "DH0", 200, RDB_DOSTYPE_FFS_INTL);
    CHECK(r == RDB_OK);
    CHECK(m.num_parts == 1);
    CHECK(m.parts[0].low_cyl == 2);
    CHECK(m.parts[0].high_cyl == 2 + 407 - 1);          /* 408 */
    CHECK(strcmp(m.parts[0].name, "DH0") == 0);
    CHECK(m.parts[0].dos_type == RDB_DOSTYPE_FFS_INTL);

    /* Second partition follows immediately */
    r = rdb_add_partition(&m, "DH1", 200, RDB_DOSTYPE_FFS_INTL);
    CHECK(r == RDB_OK);
    CHECK(m.parts[1].low_cyl == 409);
    CHECK(m.parts[1].high_cyl == 409 + 407 - 1);        /* 815 */

    /* Duplicate name rejected */
    r = rdb_add_partition(&m, "DH0", 10, RDB_DOSTYPE_FFS_INTL);
    CHECK(r == RDB_ERR_DUP_NAME);

    /* Too big to fit (remaining cyls 816..995 = 180 cyl ~ 88 MB) */
    r = rdb_add_partition(&m, "DH2", 500, RDB_DOSTYPE_FFS_INTL);
    CHECK(r == RDB_ERR_NO_SPACE);

    /* validate passes on the good model */
    CHECK(rdb_validate(&m) == RDB_OK);
}

/* Simple RAM-backed BlockIO for tests: 4096 blocks * 512 bytes. */
#define RAMDISK_BLOCKS 4096
static uint8_t g_ram[RAMDISK_BLOCKS][RDB_BLOCK_BYTES];

static int ram_io(void *ctx, uint32_t block, uint8_t *buf, int write)
{
    (void)ctx;
    if (block >= RAMDISK_BLOCKS) return 1;
    if (write) memcpy(g_ram[block], buf, RDB_BLOCK_BYTES);
    else       memcpy(buf, g_ram[block], RDB_BLOCK_BYTES);
    return 0;
}

static void test_serialize_parse(void)
{
    RdbModel m, back;
    int r;
    memset(g_ram, 0, sizeof(g_ram));

    rdb_init_model(&m, 996, 16, 63);
    CHECK(rdb_add_partition(&m, "DH0", 200, RDB_DOSTYPE_FFS_INTL) == RDB_OK);
    CHECK(rdb_add_partition(&m, "DH1", 200, RDB_DOSTYPE_FFS_INTL) == RDB_OK);

    r = rdb_serialize(&m, ram_io, 0);
    CHECK(r == RDB_OK);

    /* RDSK lives at block 0 with a valid checksum */
    CHECK(be_get32(g_ram[0] + 0) == 0x5244534Bu);          /* 'RDSK' */
    CHECK(rdb_checksum_ok(g_ram[0], be_get32(g_ram[0] + 4)));

    /* Parse it back */
    r = rdb_parse(&back, ram_io, 0);
    CHECK(r == RDB_OK);
    CHECK(back.cylinders == 996);
    CHECK(back.heads == 16);
    CHECK(back.sectors == 63);
    CHECK(back.num_parts == 2);
    CHECK(strcmp(back.parts[0].name, "DH0") == 0);
    CHECK(back.parts[0].low_cyl == 2);
    CHECK(back.parts[0].high_cyl == 408);
    CHECK(strcmp(back.parts[1].name, "DH1") == 0);
    CHECK(back.parts[1].low_cyl == 409);
    CHECK(back.parts[1].dos_type == RDB_DOSTYPE_FFS_INTL);
}

static void test_geometry_large(void)
{
    /* Larger size must stay correct with 32-bit math (no overflow at these
       sizes) and round up. 1024 MB @ cyl_blocks=1008, 512 b/blk:
       blocks_per_mb=2048, total=2097152, ceil(2097152/1008)=2081. */
    CHECK(rdb_mb_to_cyls(1024, 1008, 512) == 2081);
    /* monotonic: bigger request -> at least as many cylinders */
    CHECK(rdb_mb_to_cyls(2048, 1008, 512) >= rdb_mb_to_cyls(1024, 1008, 512));
}

static void test_validate_negative(void)
{
    RdbModel m;

    /* overlap */
    rdb_init_model(&m, 996, 16, 63);
    CHECK(rdb_add_partition(&m, "DH0", 200, RDB_DOSTYPE_FFS_INTL) == RDB_OK);
    CHECK(rdb_add_partition(&m, "DH1", 200, RDB_DOSTYPE_FFS_INTL) == RDB_OK);
    CHECK(rdb_validate(&m) == RDB_OK);
    m.parts[1].low_cyl = m.parts[0].high_cyl;      /* force overlap */
    CHECK(rdb_validate(&m) == RDB_ERR_OVERLAP);

    /* inverted range */
    rdb_init_model(&m, 996, 16, 63);
    CHECK(rdb_add_partition(&m, "DH0", 200, RDB_DOSTYPE_FFS_INTL) == RDB_OK);
    m.parts[0].high_cyl = m.parts[0].low_cyl - 1;  /* low > high */
    CHECK(rdb_validate(&m) == RDB_ERR_RANGE);

    /* out of bounds (beyond hi_cyl) */
    rdb_init_model(&m, 996, 16, 63);
    CHECK(rdb_add_partition(&m, "DH0", 200, RDB_DOSTYPE_FFS_INTL) == RDB_OK);
    m.parts[0].high_cyl = m.hi_cyl + 5;
    CHECK(rdb_validate(&m) == RDB_ERR_NO_SPACE);
}

static void test_add_at_and_set(void)
{
    RdbModel m;
    int r, idx;
    rdb_init_model(&m, 996, 16, 63);
    /* add at an explicit start cylinder */
    idx = rdb_add_partition_at(&m, "DH0", 100, 50, RDB_DOSTYPE_FFS_INTL);
    CHECK(idx == 0);
    CHECK(m.parts[0].low_cyl == 100);
    CHECK(m.parts[0].high_cyl == 100 + rdb_mb_to_cyls(50, m.cyl_blocks, m.block_bytes) - 1);
    /* resize partition 0 to 30 MB, keeping its start */
    r = rdb_set_partition(&m, 0, "WORK", 30, RDB_DOSTYPE_FFS_INTL);
    CHECK(r == RDB_OK);
    CHECK(m.parts[0].low_cyl == 100);
    CHECK(strcmp(m.parts[0].name, "WORK") == 0);
    CHECK(m.parts[0].high_cyl == 100 + rdb_mb_to_cyls(30, m.cyl_blocks, m.block_bytes) - 1);
    /* a resize that would overflow the disk is rejected, leaving the model valid */
    r = rdb_set_partition(&m, 0, "WORK", 100000, RDB_DOSTYPE_FFS_INTL);
    CHECK(r == RDB_ERR_NO_SPACE);
    CHECK(rdb_validate(&m) == RDB_OK);
    /* add_at that overlaps an existing partition is rejected */
    idx = rdb_add_partition_at(&m, "DH1", 100, 10, RDB_DOSTYPE_FFS_INTL);
    CHECK(idx == RDB_ERR_OVERLAP);
}

static void test_add_cyl_and_rename(void)
{
    RdbModel m;
    int idx, r;
    rdb_init_model(&m, 996, 16, 63);          /* lo_cyl=2, hi_cyl=995 */
    /* add an exact cylinder range (fills a gap with NO MB rounding loss) */
    idx = rdb_add_partition_cyl(&m, "DH0", 2, 500, RDB_DOSTYPE_FFS_INTL);
    CHECK(idx == 0);
    CHECK(m.parts[0].low_cyl == 2 && m.parts[0].high_cyl == 500);   /* exact, not MB-rounded */
    /* rename keeps the exact cylinder range untouched */
    r = rdb_rename_partition(&m, 0, "SYSTEM", RDB_DOSTYPE_FFS_INTL);
    CHECK(r == RDB_OK);
    CHECK(strcmp(m.parts[0].name, "SYSTEM") == 0);
    CHECK(m.parts[0].low_cyl == 2 && m.parts[0].high_cyl == 500);   /* unchanged */
    /* out-of-bounds / overlap rejected; model stays valid */
    CHECK(rdb_add_partition_cyl(&m, "X", 400, 600, RDB_DOSTYPE_FFS_INTL) == RDB_ERR_OVERLAP);
    CHECK(rdb_add_partition_cyl(&m, "Y", 900, 1000, RDB_DOSTYPE_FFS_INTL) == RDB_ERR_NO_SPACE);
    CHECK(rdb_rename_partition(&m, 0, "SYSTEM", RDB_DOSTYPE_FFS_INTL) == RDB_OK); /* self-rename ok */
    CHECK(rdb_validate(&m) == RDB_OK);
}

static void test_largest_free_gap(void)
{
    RdbModel m;
    uint32_t s = 0, e = 0;
    rdb_init_model(&m, 996, 16, 63);            /* lo_cyl=2, hi_cyl=995 */
    /* empty disk: whole partitionable area is the gap */
    CHECK(rdb_largest_free_gap(&m, &s, &e) == 1);
    CHECK(s == 2 && e == 995);
    /* one partition at the front leaves the tail as the gap */
    rdb_add_partition(&m, "DH0", 100, RDB_DOSTYPE_FFS_INTL);   /* 2..N */
    CHECK(rdb_largest_free_gap(&m, &s, &e) == 1);
    CHECK(s == m.parts[0].high_cyl + 1 && e == 995);
    /* tiny partitions at front and tail leave the big MIDDLE gap as the largest */
    {
        RdbModel m2;
        uint32_t s2 = 0, e2 = 0;
        rdb_init_model(&m2, 996, 16, 63);
        CHECK(rdb_add_partition_at(&m2, "A", 2,   1, RDB_DOSTYPE_FFS_INTL) == 0);
        CHECK(rdb_add_partition_at(&m2, "B", 990, 1, RDB_DOSTYPE_FFS_INTL) == 1);
        CHECK(rdb_largest_free_gap(&m2, &s2, &e2) == 1);
        CHECK(s2 == m2.parts[0].high_cyl + 1 && e2 == 989);
    }
    /* fill the rest; no gap remains — place DH1 directly to reach hi_cyl */
    {
        RdbPartition *p;
        if (m.num_parts < RDB_MAX_PARTS) {
            p = &m.parts[m.num_parts++];
            p->low_cyl  = m.parts[0].high_cyl + 1;
            p->high_cyl = m.hi_cyl;
            p->dos_type = RDB_DOSTYPE_FFS_INTL;
            p->num_buffers = 30; p->boot_pri = 0; p->bootable = 0;
            { int _i; for (_i=0;_i<RDB_NAME_LEN-1&&"DH1"[_i];_i++) p->name[_i]="DH1"[_i]; p->name[_i]=0; }
        }
    }
    CHECK(rdb_largest_free_gap(&m, &s, &e) == 0);
}

/* Partition flag fields: defaults on add, and maxtransfer/mask/bootable/boot_pri
   round-tripping through serialize -> parse. */
static void test_part_flags(void)
{
    RdbModel m, back;
    memset(g_ram, 0, sizeof(g_ram));

    rdb_init_model(&m, 996, 16, 63);
    CHECK(rdb_add_partition(&m, "DH0", 200, RDB_DOSTYPE_FFS_INTL) == RDB_OK);

    /* defaults on a fresh partition */
    CHECK(m.parts[0].maxtransfer == 0x0001FE00u);
    CHECK(m.parts[0].bufmemtype == 0);
    CHECK(m.parts[0].mask        == 0x7FFFFFFEu);
    CHECK(m.parts[0].bootable    == 0);
    CHECK(m.parts[0].boot_pri    == 0);

    /* set custom flag values, serialize, parse back */
    m.parts[0].maxtransfer = 0x00FFFFFFu;
    m.parts[0].bufmemtype = 3;
    m.parts[0].mask        = 0xFFFFFFFEu;
    m.parts[0].bootable    = 1;
    m.parts[0].boot_pri    = 5;
    CHECK(rdb_serialize(&m, ram_io, 0) == RDB_OK);
    CHECK(rdb_parse(&back, ram_io, 0) == RDB_OK);
    CHECK(back.parts[0].maxtransfer == 0x00FFFFFFu);
    CHECK(back.parts[0].bufmemtype == 3);
    CHECK(back.parts[0].mask        == 0xFFFFFFFEu);
    CHECK(back.parts[0].bootable    == 1);
    CHECK(back.parts[0].boot_pri    == 5);
}

/* rdb_split_equal: N equal cylinder-slices covering the whole partitionable
   range, named DH0..DH(N-1), with error handling. */
static void test_split_equal(void)
{
    RdbModel m;
    int i;

    rdb_init_model(&m, 996, 16, 63);                 /* lo=2, hi=995, span=994 */
    CHECK(rdb_split_equal(&m, 4, RDB_DOSTYPE_FFS_INTL) == RDB_OK);
    CHECK(m.num_parts == 4);
    CHECK(m.parts[0].low_cyl == 2);                  /* starts at lo */
    CHECK(m.parts[3].high_cyl == 995);               /* last reaches hi exactly */
    for (i = 1; i < 4; i++)                           /* contiguous, no gaps */
        CHECK(m.parts[i].low_cyl == m.parts[i-1].high_cyl + 1);
    CHECK(strcmp(m.parts[0].name, "DH0") == 0);
    CHECK(strcmp(m.parts[3].name, "DH3") == 0);
    CHECK(rdb_validate(&m) == RDB_OK);

    /* N=1 covers the whole range */
    CHECK(rdb_split_equal(&m, 1, RDB_DOSTYPE_FFS_INTL) == RDB_OK);
    CHECK(m.num_parts == 1);
    CHECK(m.parts[0].low_cyl == 2 && m.parts[0].high_cyl == 995);

    /* errors: bad count */
    CHECK(rdb_split_equal(&m, 0, RDB_DOSTYPE_FFS_INTL) != RDB_OK);
    CHECK(rdb_split_equal(&m, RDB_MAX_PARTS + 1, RDB_DOSTYPE_FFS_INTL) != RDB_OK);

    /* error: more partitions than cylinders (span = 3, ask 4) */
    { RdbModel s; rdb_init_model(&s, 5, 1, 1);
      CHECK(rdb_split_equal(&s, 4, RDB_DOSTYPE_FFS_INTL) != RDB_OK); }
}

/* rdb_split_range: append N equal slices into a free gap, auto-named (lowest
   unused DH<n>), keeping existing partitions. */
static void test_split_range(void)
{
    RdbModel m;
    int i;

    rdb_init_model(&m, 996, 16, 63);                 /* lo=2, hi=995 */
    CHECK(rdb_add_partition_cyl(&m, "DH0", 2, 51, RDB_DOSTYPE_FFS_INTL) >= 0); /* boot */
    CHECK(rdb_split_range(&m, 52, 995, 3, RDB_DOSTYPE_FFS_INTL) == RDB_OK);
    CHECK(m.num_parts == 4);                          /* DH0 + 3 new */
    CHECK(strcmp(m.parts[0].name, "DH0") == 0);
    CHECK(strcmp(m.parts[1].name, "DH1") == 0);       /* auto-named, skips DH0 */
    CHECK(strcmp(m.parts[3].name, "DH3") == 0);
    CHECK(m.parts[1].low_cyl == 52);                  /* covers the gap exactly */
    CHECK(m.parts[3].high_cyl == 995);
    for (i = 2; i < 4; i++)
        CHECK(m.parts[i].low_cyl == m.parts[i-1].high_cyl + 1);   /* contiguous */
    CHECK(rdb_validate(&m) == RDB_OK);

    CHECK(rdb_split_range(&m, 52, 995, 0, RDB_DOSTYPE_FFS_INTL) != RDB_OK);  /* count<1 */
    { RdbModel s; rdb_init_model(&s, 996, 16, 63);
      CHECK(rdb_split_range(&s, 2, 4, 4, RDB_DOSTYPE_FFS_INTL) != RDB_OK); } /* 4 > span 3 */
}

/* B2: honor de_TableSize when reading DosEnvec (mounter finding B2).
 * Serialize a normal disk, then overwrite the PART block in RAM:
 *   - de_TableSize (env index 0, byte offset 128) set to 11
 *     => DE_NumBuffers(11) is the last valid index; DE_MaxTransfer(13),
 *        DE_Mask(14), DE_BootPri(15), DE_DosType(16) are all BEYOND the table.
 *   - Write 0xDEADBEEF into those four beyond-table slots.
 * Then fix the PART block checksum and re-parse.
 * Expected: rdb_parse uses safe defaults for all beyond-table fields:
 *   dos_type=RDB_DOSTYPE_FFS_INTL, maxtransfer=RDB_ABSENT_MAXTRANSFER,
 *   mask=RDB_DEFAULT_MASK, boot_pri=0.
 * Normal parse path (de_TableSize=16) must still read the real values. */
static void test_short_table_size(void)
{
    /* PART block structure constants (must match rdb.c internals): */
#define TEST_PART_o_Environment 128
#define TEST_PART_o_ChkSum       8
#define TEST_PART_SUMMEDLONGS   64u
    /* DosEnvec byte offsets within block = PART_o_Environment + index*4 */
#define TEST_env_off(idx) (TEST_PART_o_Environment + (idx) * 4)

    RdbModel m, back;
    uint8_t *part_blk;   /* g_ram[1] is the first PART block */
    int j;

    memset(g_ram, 0, sizeof(g_ram));
    rdb_init_model(&m, 996, 16, 63);
    CHECK(rdb_add_partition(&m, "DH0", 200, RDB_DOSTYPE_FFS_INTL) == RDB_OK);
    CHECK(rdb_serialize(&m, ram_io, 0) == RDB_OK);

    /* Sanity: normal parse works with de_TableSize=16 */
    CHECK(rdb_parse(&back, ram_io, 0) == RDB_OK);
    CHECK(back.parts[0].dos_type == RDB_DOSTYPE_FFS_INTL);
    CHECK(back.parts[0].maxtransfer == RDB_DEFAULT_MAXTRANSFER);
    CHECK(back.parts[0].mask        == RDB_DEFAULT_MASK);
    CHECK(back.parts[0].boot_pri    == 0);

    /* Mutate: shorten de_TableSize to 11 in the raw PART block (g_ram[1]),
     * then smear 0xDEADBEEF over the now-out-of-range env slots. */
    part_blk = g_ram[1];
    be_put32(part_blk + TEST_env_off(0),  11u);          /* DE_TableSize = 11 */
    be_put32(part_blk + TEST_env_off(13), 0xDEADBEEFu);  /* DE_MaxTransfer */
    be_put32(part_blk + TEST_env_off(14), 0xDEADBEEFu);  /* DE_Mask        */
    be_put32(part_blk + TEST_env_off(15), 0xDEADBEEFu);  /* DE_BootPri     */
    be_put32(part_blk + TEST_env_off(16), 0xDEADBEEFu);  /* DE_DosType     */

    /* Recompute PART block checksum (64 longwords summing to 0). */
    be_put32(part_blk + TEST_PART_o_ChkSum, 0u);
    { uint32_t sum = 0;
      for (j = 0; j < (int)TEST_PART_SUMMEDLONGS; j++)
          sum += be_get32(part_blk + j * 4);
      be_put32(part_blk + TEST_PART_o_ChkSum, (uint32_t)(0u - sum)); }

    /* Parse: beyond-table fields must use safe defaults, not 0xDEADBEEF. */
    CHECK(rdb_parse(&back, ram_io, 0) == RDB_OK);
    CHECK(back.num_parts == 1);
    CHECK(back.parts[0].dos_type    == RDB_DOSTYPE_FFS_INTL);    /* not 0xDEADBEEF */
    CHECK(back.parts[0].maxtransfer == RDB_ABSENT_MAXTRANSFER); /* not 0xDEADBEEF */
    CHECK(back.parts[0].mask        == RDB_DEFAULT_MASK);        /* not 0xDEADBEEF */
    CHECK(back.parts[0].boot_pri    == 0);                       /* not garbage    */

#undef TEST_PART_o_Environment
#undef TEST_PART_o_ChkSum
#undef TEST_PART_SUMMEDLONGS
#undef TEST_env_off
}

static void test_resize_cyl(void)
{
    RdbModel m;
    rdb_init_model(&m, 996, 16, 63);            /* lo_cyl=2, hi_cyl=995 */
    /* DH0 2..51, DH1 100..199, DH2 300..399 — gaps before/after DH1 */
    CHECK(rdb_add_partition_cyl(&m, "DH0",   2,  51, RDB_DOSTYPE_FFS_INTL) == 0);
    CHECK(rdb_add_partition_cyl(&m, "DH1", 100, 199, RDB_DOSTYPE_FFS_INTL) == 1);
    CHECK(rdb_add_partition_cyl(&m, "DH2", 300, 399, RDB_DOSTYPE_FFS_INTL) == 2);

    /* grow End edge into trailing gap: low fixed, high up */
    CHECK(rdb_resize_cyl(&m, 1, 100, 250) == RDB_OK);
    CHECK(m.parts[1].low_cyl == 100 && m.parts[1].high_cyl == 250);

    /* grow Start edge into leading gap: high fixed, low down */
    CHECK(rdb_resize_cyl(&m, 1, 60, 250) == RDB_OK);
    CHECK(m.parts[1].low_cyl == 60 && m.parts[1].high_cyl == 250);

    /* shrink End edge */
    CHECK(rdb_resize_cyl(&m, 1, 60, 120) == RDB_OK);
    CHECK(m.parts[1].low_cyl == 60 && m.parts[1].high_cyl == 120);

    /* shrink Start edge */
    CHECK(rdb_resize_cyl(&m, 1, 110, 120) == RDB_OK);
    CHECK(m.parts[1].low_cyl == 110 && m.parts[1].high_cyl == 120);

    /* overlap rejection -> model unchanged (rollback) */
    CHECK(rdb_resize_cyl(&m, 1, 110, 300) == RDB_ERR_OVERLAP);   /* hits DH2@300 */
    CHECK(m.parts[1].low_cyl == 110 && m.parts[1].high_cyl == 120);

    /* out-of-bounds rejection -> rollback */
    CHECK(rdb_resize_cyl(&m, 2, 300, 996) == RDB_ERR_NO_SPACE);  /* hi_cyl=995 */
    CHECK(m.parts[2].low_cyl == 300 && m.parts[2].high_cyl == 399);

    /* inverted range and bad index */
    CHECK(rdb_resize_cyl(&m, 1, 200, 199) == RDB_ERR_RANGE);
    CHECK(rdb_resize_cyl(&m, 99, 100, 200) == RDB_ERR_RANGE);

    /* 1-cylinder floor round-trips */
    CHECK(rdb_resize_cyl(&m, 1, 150, 150) == RDB_OK);
    CHECK(m.parts[1].low_cyl == 150 && m.parts[1].high_cyl == 150);
}

static void test_gap_helpers(void)
{
    RdbModel m;
    rdb_init_model(&m, 996, 16, 63);            /* lo_cyl=2, hi_cyl=995 */
    CHECK(rdb_add_partition_cyl(&m, "DH0",   2,  51, RDB_DOSTYPE_FFS_INTL) == 0);
    CHECK(rdb_add_partition_cyl(&m, "DH1", 100, 199, RDB_DOSTYPE_FFS_INTL) == 1);
    CHECK(rdb_add_partition_cyl(&m, "DH2", 300, 399, RDB_DOSTYPE_FFS_INTL) == 2);

    /* DH1 sits between DH0 (..51) and DH2 (300..) */
    CHECK(rdb_gap_end_after(&m, 1)    == 300);  /* next occupied cyl after high */
    CHECK(rdb_gap_start_before(&m, 1) == 52);   /* first free cyl before low   */

    /* DH0 is first: nothing before -> lo_cyl */
    CHECK(rdb_gap_start_before(&m, 0) == 2);
    /* DH2 is last: nothing after -> hi_cyl+1 */
    CHECK(rdb_gap_end_after(&m, 2)    == 996);

    CHECK(rdb_gap_end_after(&m, 0)    == 100);   /* DH0 last in gap: next is DH1@100 */
    CHECK(rdb_gap_start_before(&m, 2) == 200);   /* DH2: prev partition DH1 ends @199 */
    CHECK(rdb_gap_end_after(&m, 99)   == 996);   /* invalid index -> full-disk sentinel */
}

/* The Resize dialog works in whole MB, which rounds. Its numbers must not move the
   partition on their own. 1008-block cylinders: 4 cyls is 1.97 MB, shown as 1. */
static void test_resize_cyls(void)
{
    CHECK(rdb_resize_cyls(1, 4, 4, 1008, 512) == 4);      /* unchanged size is a no-op */
    CHECK(rdb_resize_cyls(1, 4, 40, 1008, 512) == 4);     /* still a no-op with room to grow */
    CHECK(rdb_resize_cyls(19, 40, 40, 1008, 512) == 40);  /* showing max keeps every cylinder */
    CHECK(rdb_resize_cyls(19, 4, 40, 1008, 512) == 40);   /* growing to max fills the gap */
    CHECK(rdb_resize_cyls(10, 4, 40, 1008, 512) == rdb_mb_to_cyls(10, 1008, 512));
    CHECK(rdb_resize_cyls(2, 40, 40, 1008, 512) == rdb_mb_to_cyls(2, 1008, 512));  /* shrink */
    CHECK(rdb_resize_cyls(1, 2, 2, 16, 512) == 2);        /* under 1 MB still shows as 1 */
}

static void test_used_percent(void)
{
    FILE *f = tmpfile();
    static uint8_t z[RDB_BLOCK_BYTES];
    FileCtx c;
    RdbModel m;
    uint32_t i, pct = 999;
    CHECK(f != NULL);
    if (!f) return;
    for (i = 0; i < 64u * 4u * 32u; i++) fwrite(z, 1, RDB_BLOCK_BYTES, f);
    c.f = f;
    CHECK(rdb_used_percent(file_io, &c, &pct) == RDB_ERR_NO_RDB);
    rdb_init_model(&m, 64, 4, 32);
    CHECK(rdb_serialize(&m, file_io, &c) == RDB_OK);
    CHECK(rdb_used_percent(file_io, &c, &pct) == RDB_OK);
    CHECK(pct == 0);
    /* half of the partitionable range, in two partitions */
    { uint32_t span = m.hi_cyl - m.lo_cyl + 1u, q = span / 4u;
      CHECK(rdb_add_partition_cyl(&m, "A", m.lo_cyl, m.lo_cyl + q - 1u, RDB_DOSTYPE_FFS_INTL) == 0);
      CHECK(rdb_add_partition_cyl(&m, "B", m.lo_cyl + q, m.lo_cyl + 2u * q - 1u, RDB_DOSTYPE_FFS_INTL) == 1);
      CHECK(rdb_serialize(&m, file_io, &c) == RDB_OK);
      CHECK(rdb_used_percent(file_io, &c, &pct) == RDB_OK);
      CHECK(pct == (2u * q * 100u) / span); }
    fclose(f);
}

static void test_used_layout(void)
{
    FILE *f = tmpfile();
    static uint8_t z[RDB_BLOCK_BYTES];
    FileCtx c;
    RdbModel m;
    RdbLayout lay;
    uint32_t i, pct = 999;
    CHECK(rdb_permille(0, 0) == 0);
    CHECK(rdb_permille(64, 64) == 1000);
    CHECK(rdb_permille(2000000000u, 4000000000u) == 500);   /* divides first: no overflow */
    CHECK(f != NULL);
    if (!f) return;
    for (i = 0; i < 64u * 4u * 32u; i++) fwrite(z, 1, RDB_BLOCK_BYTES, f);
    c.f = f;
    lay.nseg = 99;
    CHECK(rdb_used_layout(file_io, &c, &pct, &lay) == RDB_ERR_NO_RDB);
    CHECK(lay.nseg == 0);
    rdb_init_model(&m, 64, 4, 32);
    { uint32_t span = m.hi_cyl - m.lo_cyl + 1u, q = span / 4u;
      CHECK(rdb_add_partition_cyl(&m, "A", m.lo_cyl, m.lo_cyl + q - 1u, RDB_DOSTYPE_FFS_INTL) == 0);
      CHECK(rdb_add_partition_cyl(&m, "B", m.lo_cyl + q, m.lo_cyl + 2u * q - 1u, 0x50465303u) == 1);
      CHECK(rdb_serialize(&m, file_io, &c) == RDB_OK);
      CHECK(rdb_used_layout(file_io, &c, &pct, &lay) == RDB_OK);
      CHECK(pct == (2u * q * 100u) / span);
      CHECK(lay.nseg == 2);
      CHECK(lay.seg[0].lo == 0);                 /* the RDB area is not part of the layout */
      CHECK(lay.seg[0].hi == lay.seg[1].lo);
      CHECK(lay.seg[1].hi == rdb_permille(2u * q, span));
      CHECK(rdb_span_permille(m.hi_cyl + 1u, m.lo_cyl, m.hi_cyl) == 1000);
      CHECK(rdb_span_permille(0, m.lo_cyl, m.hi_cyl) == 0);              /* clamped */
      CHECK(rdb_span_permille(m.hi_cyl + 99u, m.lo_cyl, m.hi_cyl) == 1000); /* clamped */
      CHECK(rdb_span_permille(5, 9, 3) == 0);                            /* empty range */
      CHECK(lay.seg[0].dos_type == RDB_DOSTYPE_FFS_INTL);
      CHECK(lay.seg[1].dos_type == 0x50465303u); }
    /* more partitions than the mini-map keeps: 16 segments, the percentage counts all */
    rdb_init_model(&m, 64, 4, 32);
    for (i = 0; i < 20u; i++) {
        char nm[4] = { 'P', (char)('A' + i), 0, 0 };
        CHECK(rdb_add_partition_cyl(&m, nm, m.lo_cyl + i, m.lo_cyl + i, RDB_DOSTYPE_FFS_INTL) == (int)i);
    }
    CHECK(rdb_serialize(&m, file_io, &c) == RDB_OK);
    CHECK(rdb_used_layout(file_io, &c, &pct, &lay) == RDB_OK);
    CHECK(lay.nseg == RDB_LAYOUT_MAX);
    CHECK(pct == (20u * 100u) / (m.hi_cyl - m.lo_cyl + 1u));
    fclose(f);
}

/* ---- Quick setup marker ---- */
static void marker_image(FileCtx *c, RdbModel *m)
{   /* 2000 blocks of zeros under a tiny table */
    static uint8_t z[RDB_BLOCK_BYTES];
    int i;
    c->f = tmpfile();
    for (i = 0; i < 2000; i++) fwrite(z, 1, RDB_BLOCK_BYTES, c->f);
    rdb_init_model(m, 100, 4, 5);
    rdb_add_partition_cyl(m, "DH0", m->lo_cyl, m->lo_cyl + 9, RDB_DOSTYPE_FFS_INTL);
    m->parts[0].bootable = 1; m->parts[0].flags |= RDB_PBFF_BOOTABLE;
}

static void test_setup_marker(void)
{
    FileCtx c; RdbModel m, r; uint8_t blk[RDB_BLOCK_BYTES]; int i, zero = 1;
    marker_image(&c, &m);

    /* no marker: bytes 188..215 are zero and nothing is pending */
    CHECK(rdb_serialize(&m, file_io, &c) == RDB_OK);
    file_io(&c, 0, blk, 0);
    for (i = 188; i < 216; i++) if (blk[i]) zero = 0;
    CHECK(zero);
    CHECK(rdb_parse(&r, file_io, &c) == RDB_OK && r.setup_pending == 0);

    /* round trip for every mask */
    for (i = 0; i < 8; i++) {
        m.setup_pending = (uint8_t)(0x80 | i);
        CHECK(rdb_serialize(&m, file_io, &c) == RDB_OK);
        CHECK(rdb_parse(&r, file_io, &c) == RDB_OK);
        CHECK(r.setup_pending == (uint8_t)(0x80 | i));
    }
    file_io(&c, 0, blk, 0);
    CHECK(memcmp(blk + 188, "HDPART  ", 8) == 0);
    CHECK(memcmp(blk + 196, "QUICKSETUP      ", 16) == 0);
    CHECK(blk[212] == '7' && memcmp(blk + 213, "   ", 3) == 0);

    /* read, clear, serialize (what the normal UI save does) drops it */
    CHECK(rdb_parse(&r, file_io, &c) == RDB_OK && r.setup_pending != 0);
    r.setup_pending = 0;
    CHECK(rdb_serialize(&r, file_io, &c) == RDB_OK);
    CHECK(rdb_parse(&r, file_io, &c) == RDB_OK && r.setup_pending == 0);
    fclose(c.f);
}

static void test_setup_marker_rejects(void)
{
    FileCtx c; RdbModel m, r; uint8_t blk[RDB_BLOCK_BYTES], good[RDB_BLOCK_BYTES];
    marker_image(&c, &m);
    m.setup_pending = 0x80 | 3;
    CHECK(rdb_serialize(&m, file_io, &c) == RDB_OK);
    file_io(&c, 0, good, 0);

    /* marker text, bad checksum: the guard exercised is find_rdsk_block's checksum,
       so the block is not an RDB at all */
    memcpy(blk, good, sizeof blk); blk[20] ^= 0xFF;
    file_io(&c, 0, blk, 1);
    CHECK(rdb_parse(&r, file_io, &c) != RDB_OK && r.setup_pending == 0);

    /* mask digit outside '0'..'7', or short padding: valid checksum, no marker */
    { static const char *bad[] = { "8   ", ":   ", "/   ", "3  X", "3 X ", "3X  ", "3\0\0\0" };
      int k;
      for (k = 0; k < 7; k++) {
          memcpy(blk, good, sizeof blk);
          memcpy(blk + 212, bad[k], 4);
          rdb_set_checksum(blk, 64, 8);
          file_io(&c, 0, blk, 1);
          CHECK(rdb_parse(&r, file_io, &c) == RDB_OK && r.setup_pending == 0);
      } }
    /* valid checksum and marker text, but SummedLongs too short to cover it */
    { int sl;
      for (sl = 53; sl >= 8; sl -= 45) {
          memcpy(blk, good, sizeof blk);
          be_put32(blk + 4, (uint32_t)sl);
          rdb_set_checksum(blk, (uint32_t)sl, 8);
          file_io(&c, 0, blk, 1);
          CHECK(rdb_parse(&r, file_io, &c) == RDB_OK && r.setup_pending == 0);
      }
      memcpy(blk, good, sizeof blk); be_put32(blk + 4, 54); rdb_set_checksum(blk, 54, 8);
      file_io(&c, 0, blk, 1);
      CHECK(rdb_parse(&r, file_io, &c) == RDB_OK && r.setup_pending == (0x80 | 3)); }
    /* wrong vendor or product */
    memcpy(blk, good, sizeof blk); blk[188] = 'X'; rdb_set_checksum(blk, 64, 8);
    file_io(&c, 0, blk, 1);
    CHECK(rdb_parse(&r, file_io, &c) == RDB_OK && r.setup_pending == 0);
    memcpy(blk, good, sizeof blk); blk[200] = 'X'; rdb_set_checksum(blk, 64, 8);
    file_io(&c, 0, blk, 1);
    CHECK(rdb_parse(&r, file_io, &c) == RDB_OK && r.setup_pending == 0);

    /* a model reused for a second parse keeps no stale flag */
    file_io(&c, 0, good, 1);
    CHECK(rdb_parse(&r, file_io, &c) == RDB_OK && r.setup_pending == (0x80 | 3));
    memcpy(blk, good, sizeof blk); blk[188] = 'X'; rdb_set_checksum(blk, 64, 8);
    file_io(&c, 0, blk, 1);
    CHECK(rdb_parse(&r, file_io, &c) == RDB_OK && r.setup_pending == 0);   /* parsed, no match */
    r.setup_pending = 0x80 | 1;
    memset(blk, 0, sizeof blk); file_io(&c, 0, blk, 1);                     /* no RDSK left */
    CHECK(rdb_parse(&r, file_io, &c) == RDB_ERR_NO_RDB && r.setup_pending == 0);
    fclose(c.f);
}

static void test_geometry_agrees(void)
{
    /* Measured: 3.1 A1200 and 3.2 A4000 agree, 3.1 A4000 does not. */
    CHECK(quick_geometry_agrees(15500, 16, 63, 15624756));
    CHECK(quick_geometry_agrees(924, 9, 63, 524288));
    CHECK(!quick_geometry_agrees(924, 1, 63, 523907));
    CHECK(!quick_geometry_agrees(62003, 1, 63, 15624755));
    /* The limit, both ways: 6400 blocks allow a difference of 100. */
    CHECK(quick_geometry_agrees(6500, 1, 1, 6400));
    CHECK(!quick_geometry_agrees(6501, 1, 1, 6400));
    CHECK(quick_geometry_agrees(6300, 1, 1, 6400));
    CHECK(!quick_geometry_agrees(6299, 1, 1, 6400));
    /* Zeros, and products that don't fit 32 bits. */
    CHECK(!quick_geometry_agrees(0, 16, 63, 1000));
    CHECK(!quick_geometry_agrees(1000, 0, 63, 1000));
    CHECK(!quick_geometry_agrees(1000, 16, 0, 1000));
    CHECK(!quick_geometry_agrees(1000, 16, 63, 0));
    CHECK(!quick_geometry_agrees(0x10000000u, 0x100, 1, 16));
    CHECK(!quick_geometry_agrees(0x10000u, 0x10000u, 0x10000u, 16));
}

static void test_cap_cylinders(void)
{
    /* Agrees within total/64 but overstates: the review's example. */
    CHECK(quick_geometry_agrees(31250, 4, 63, 7812500));
    CHECK(quick_cap_cylinders(31250, 4, 63, 7812500) == 31001);
    CHECK(31001u * 4u * 63u <= 7812500u);
    /* Exact, and understating: left alone. */
    CHECK(quick_cap_cylinders(1000, 16, 63, 1008000) == 1000);
    CHECK(quick_cap_cylinders(15500, 16, 63, 15624756) == 15500);
    /* Figures with a zero have nothing to cap by. */
    CHECK(quick_cap_cylinders(1000, 0, 63, 1008000) == 1000);
    CHECK(quick_cap_cylinders(1000, 16, 0, 1008000) == 1000);
    /* A layout from capped figures ends on the drive. */
    {
        RdbModel m;
        rdb_init_model(&m, quick_cap_cylinders(31250, 4, 63, 7812500), 4, 63);
        CHECK(quick_layout(&m, QS_WORK | QS_GAMES | QS_DEMOS) == RDB_OK);
        CHECK((m.parts[m.num_parts - 1].high_cyl + 1u) * m.cyl_blocks <= 7812500u);
    }
}

static void test_pending_valid(void)
{
    RdbModel m;
    rdb_init_model(&m, 2000, 16, 63);
    CHECK(quick_layout(&m, QS_WORK | QS_GAMES) == RDB_OK);
    CHECK(!quick_pending_valid(&m));                     /* no flag */
    m.setup_pending = 0x80 | QS_WORK | QS_GAMES;
    CHECK(quick_pending_valid(&m));
    m.setup_pending = 0x80 | QS_WORK;                    /* count disagrees */
    CHECK(!quick_pending_valid(&m));
    m.setup_pending = 0x80 | QS_WORK | QS_GAMES;
    m.parts[2].name[2] = '5';                            /* name disagrees */
    CHECK(!quick_pending_valid(&m));
    m.parts[2].name[2] = '2';
    CHECK(quick_pending_valid(&m));
    m.parts[0].bootable = 0;
    CHECK(!quick_pending_valid(&m));
    m.parts[0].bootable = 1;
    m.parts[1].dos_type = 0x50465303u;
    CHECK(!quick_pending_valid(&m));
    m.parts[1].dos_type = RDB_DOSTYPE_FFS_INTL;
    m.setup_pending = 0x08;                              /* high bit missing */
    CHECK(!quick_pending_valid(&m));
}

static void test_rdsk_flags_kept(void)
{
    RdbModel m, back;
    uint32_t f;
    memset(g_ram, 0, sizeof(g_ram));
    rdb_init_model(&m, 996, 16, 63);
    CHECK(m.host_id == 7u && m.rdsk_flags == 0u);
    CHECK(rdb_add_partition(&m, "DH0", 200, RDB_DOSTYPE_FFS_INTL) == RDB_OK);
    CHECK(rdb_serialize(&m, ram_io, 0) == RDB_OK);
    CHECK(be_get32(g_ram[0] + 12) == 7u);              /* HostID */
    CHECK(be_get32(g_ram[0] + 20) == 0u);              /* Flags */
    CHECK(rdb_disk_flags(ram_io, 0, &f) == RDB_OK && f == 0u);

    /* A table from another tool: LASTLUN|NORESELECT|DISKID, host at ID 6. */
    m.rdsk_flags = RDB_RDBFF_LASTLUN | RDB_RDBFF_NORESELECT | 0x10u;
    m.host_id = 6u;
    CHECK(rdb_serialize(&m, ram_io, 0) == RDB_OK);
    CHECK(be_get32(g_ram[0] + 20) == (RDB_RDBFF_LASTLUN | RDB_RDBFF_NORESELECT)); /* DISKID dropped */
    CHECK(be_get32(g_ram[0] + 12) == 6u);
    CHECK(rdb_disk_flags(ram_io, 0, &f) == RDB_OK && (f & RDB_RDBFF_LASTLUN));
    CHECK(rdb_parse(&back, ram_io, 0) == RDB_OK);
    CHECK(back.rdsk_flags == (RDB_RDBFF_LASTLUN | RDB_RDBFF_NORESELECT));
    CHECK(back.host_id == 6u);
    /* Re-save keeps them. */
    memset(g_ram, 0, sizeof(g_ram));
    CHECK(rdb_serialize(&back, ram_io, 0) == RDB_OK);
    CHECK(be_get32(g_ram[0] + 20) == (RDB_RDBFF_LASTLUN | RDB_RDBFF_NORESELECT));
    CHECK(be_get32(g_ram[0] + 12) == 6u);
    rdb_model_free(&back);
    memset(g_ram, 0, sizeof(g_ram));
    CHECK(rdb_disk_flags(ram_io, 0, &f) == RDB_ERR_NO_RDB && f == 0u);
}

/* In-place PART patch: only the named fields (and the checksum) change. */
static void test_patch_part(void)
{
    RdbModel m, back;
    RdbPartPatch pp;
    uint8_t blk[RDB_BLOCK_BYTES], orig[RDB_BLOCK_BYTES];
    uint32_t pb;
    int changed = -1, i, diff;
    memset(g_ram, 0, sizeof(g_ram));
    rdb_init_model(&m, 996, 16, 63);
    CHECK(rdb_add_partition(&m, "DH0", 100, RDB_DOSTYPE_FFS_INTL) == RDB_OK);
    CHECK(rdb_add_partition(&m, "DH1", 100, RDB_DOSTYPE_FFS_INTL) == RDB_OK);
    CHECK(rdb_serialize(&m, ram_io, 0) == RDB_OK);
    /* a field another tool wrote that HDPart doesn't model: it must survive */
    pb = be_get32(g_ram[0] + 28);                       /* first PART block */
    pb = be_get32(g_ram[pb] + 16);                      /* second: DH1 */
    be_put32(g_ram[pb] + 32, 0x12345678u);              /* pb_DevFlags */
    be_put32(g_ram[pb] + 128 + 8 * 4, 5u);              /* de_Interleave */
    rdb_set_checksum(g_ram[pb], be_get32(g_ram[pb] + 4), 8);
    memcpy(orig, g_ram[pb], RDB_BLOCK_BYTES);

    /* a dry run reports a change and writes nothing */
    memset(&pp, 0, sizeof(pp));
    pp.set = RDB_PP_BOOTPRI; pp.boot_pri = -3;
    CHECK(rdb_patch_part(ram_io, 0, 1, &m.parts[1], &pp, 0, &changed) == RDB_OK);
    CHECK(changed == 1);
    CHECK(memcmp(g_ram[pb], orig, RDB_BLOCK_BYTES) == 0);

    /* the write changes only de_BootPri and the checksum */
    CHECK(rdb_patch_part(ram_io, 0, 1, &m.parts[1], &pp, 1, &changed) == RDB_OK);
    CHECK(changed == 1);
    CHECK(rdb_checksum_ok(g_ram[pb], be_get32(g_ram[pb] + 4)));
    for (diff = 0, i = 0; i < RDB_BLOCK_BYTES; i++)
        if (g_ram[pb][i] != orig[i] && !(i >= 8 && i < 12) && !(i >= 128 + 15 * 4 && i < 128 + 16 * 4)) diff++;
    CHECK(diff == 0);
    CHECK(rdb_parse(&back, ram_io, 0) == RDB_OK);
    CHECK(back.parts[1].boot_pri == -3);
    CHECK(back.parts[0].boot_pri == 0);
    rdb_model_free(&back);

    /* the same again: no change, nothing written */
    memcpy(orig, g_ram[pb], RDB_BLOCK_BYTES);
    CHECK(rdb_patch_part(ram_io, 0, 1, &m.parts[1], &pp, 1, &changed) == RDB_OK);
    CHECK(changed == 0);
    CHECK(memcmp(g_ram[pb], orig, RDB_BLOCK_BYTES) == 0);

    /* every field at once, read back through rdb_parse */
    memset(&pp, 0, sizeof(pp));
    pp.set = RDB_PP_NAME | RDB_PP_BOOTABLE | RDB_PP_DOSTYPE | RDB_PP_MAXTRANSFER |
             RDB_PP_MASK | RDB_PP_BUFFERS | RDB_PP_BUFMEM;
    strcpy(pp.name, "Work");
    pp.bootable = 1; pp.dos_type = 0x50465303u; pp.maxtransfer = 0x00FFFFFFu;
    pp.mask = 0xFFFFFFFCu; pp.num_buffers = 77; pp.bufmemtype = 3;
    CHECK(rdb_patch_part(ram_io, 0, 1, &m.parts[1], &pp, 1, &changed) == RDB_OK);
    CHECK(changed == 1);
    CHECK(rdb_parse(&back, ram_io, 0) == RDB_OK);
    CHECK(strcmp(back.parts[1].name, "Work") == 0);
    CHECK(back.parts[1].bootable == 1 && back.parts[1].dos_type == 0x50465303u);
    CHECK(back.parts[1].maxtransfer == 0x00FFFFFFu && back.parts[1].mask == 0xFFFFFFFCu);
    CHECK(back.parts[1].num_buffers == 77 && back.parts[1].bufmemtype == 3);
    CHECK(back.parts[1].boot_pri == -3);
    CHECK(be_get32(g_ram[pb] + 32) == 0x12345678u);     /* still there */
    CHECK(be_get32(g_ram[pb] + 128 + 8 * 4) == 5u);
    rdb_model_free(&back);

    /* the expected partition must still be there */
    CHECK(rdb_patch_part(ram_io, 0, 1, &m.parts[1], &pp, 1, &changed) == RDB_ERR_CHANGED);
    CHECK(rdb_patch_part(ram_io, 0, 5, &m.parts[1], &pp, 1, &changed) == RDB_ERR_RANGE);

    /* names: empty and too long are refused, the block unchanged */
    memcpy(blk, g_ram[pb], RDB_BLOCK_BYTES);
    memset(&pp, 0, sizeof(pp)); pp.set = RDB_PP_NAME;
    CHECK(rdb_patch_part_block(blk, &pp, &changed) == RDB_ERR_BAD_NAME);
    for (i = 0; i < RDB_NAME_LEN - 1; i++) pp.name[i] = 'X';
    pp.name[RDB_NAME_LEN - 1] = 0;
    CHECK(rdb_patch_part_block(blk, &pp, &changed) == RDB_OK);   /* 31 fits */
    CHECK(blk[36] == 31);

    /* a short DosEnvec (table size 11: up to de_NumBuffers) grows to hold BootPri;
       the fields in between get the defaults rdb_parse reads for a missing field */
    memcpy(blk, g_ram[pb], RDB_BLOCK_BYTES);
    be_put32(blk + 128, 11);
    for (i = 12; i <= 16; i++) be_put32(blk + 128 + i * 4, 0xDEADBEEFu);
    rdb_set_checksum(blk, be_get32(blk + 4), 8);
    memset(&pp, 0, sizeof(pp)); pp.set = RDB_PP_BOOTPRI; pp.boot_pri = 2;
    CHECK(rdb_patch_part_block(blk, &pp, &changed) == RDB_OK && changed == 1);
    CHECK(be_get32(blk + 128) == 15);
    CHECK(be_get32(blk + 128 + 12 * 4) == 0);                    /* BufMemType */
    CHECK(be_get32(blk + 128 + 13 * 4) == RDB_ABSENT_MAXTRANSFER);
    CHECK(be_get32(blk + 128 + 14 * 4) == RDB_DEFAULT_MASK);
    CHECK(be_get32(blk + 128 + 15 * 4) == 2u);
    CHECK(be_get32(blk + 128 + 16 * 4) == 0xDEADBEEFu);          /* past the table: untouched */
    CHECK(rdb_checksum_ok(blk, be_get32(blk + 4)));
    /* below de_HighCyl the table can't be trusted: refused */
    be_put32(blk + 128, 9);
    rdb_set_checksum(blk, be_get32(blk + 4), 8);
    memcpy(orig, blk, RDB_BLOCK_BYTES);
    CHECK(rdb_patch_part_block(blk, &pp, &changed) == RDB_ERR_RANGE);
    CHECK(memcmp(blk, orig, RDB_BLOCK_BYTES) == 0);
    rdb_model_free(&m);
}

static void test_read_part_env(void)
{
    RdbModel m;
    uint32_t env[20], n = 0, flags = 0, devflags = 9, first = 0, pb;
    memset(g_ram, 0, sizeof(g_ram));
    rdb_init_model(&m, 996, 16, 63);
    CHECK(rdb_add_partition(&m, "DH0", 50, RDB_DOSTYPE_FFS_INTL) == RDB_OK);
    CHECK(rdb_add_partition(&m, "DH1", 50, 0x50465303u) == RDB_OK);
    m.parts[1].bootable = 0; m.parts[1].flags = RDB_PBFF_NOMOUNT;
    CHECK(rdb_serialize(&m, ram_io, 0) == RDB_OK);

    CHECK(rdb_read_part_env(ram_io, 0, 1, env, 20, &n, &flags, &devflags, &first) == RDB_OK);
    CHECK(n == 17 && env[0] == 16);
    CHECK(env[9] == m.parts[1].low_cyl && env[10] == m.parts[1].high_cyl && env[16] == 0x50465303u);
    CHECK((flags & RDB_PBFF_NOMOUNT) != 0 && devflags == 0);
    CHECK(be_get32(g_ram[first]) == 0x50415254u);          /* 'PART' */
    pb = first;

    /* a table written short by another tool: de_TableSize 11 */
    be_put32(g_ram[pb] + 128, 11);
    rdb_set_checksum(g_ram[pb], be_get32(g_ram[pb] + 4), 8);
    CHECK(rdb_read_part_env(ram_io, 0, 1, env, 20, &n, &flags, &devflags, &first) == RDB_OK);
    CHECK(n == 12);
    CHECK(rdb_read_part_env(ram_io, 0, 1, env, 5, &n, &flags, &devflags, &first) == RDB_OK);
    CHECK(n == 5);
    CHECK(rdb_read_part_env(ram_io, 0, 5, env, 20, &n, &flags, &devflags, &first) == RDB_ERR_RANGE);
    rdb_model_free(&m);
}

int main(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "--emit") == 0) {
        /* Small, self-consistent geometry so the image is only a few MB and
           its size matches the geometry declared in the RDB (keeps rdbtool
           happy): 64 cyl * 4 heads * 32 sec = 8192 blocks = 4 MB.
           Output path is fixed to /tmp to avoid path-traversal concerns. */
        const char *outpath = "/tmp/hdpart_test.img";
        FILE *f = fopen(outpath, "wb+");
        static uint8_t z[RDB_BLOCK_BYTES];
        uint32_t i, total = 64u * 4u * 32u;   /* cylinders * cyl_blocks */
        FileCtx c;
        RdbModel m;
        if (!f) { perror("fopen"); return 2; }
        for (i = 0; i < total; i++) fwrite(z, 1, RDB_BLOCK_BYTES, f);
        c.f = f;
        rdb_init_model(&m, 64, 4, 32);
        rdb_add_partition(&m, "DH0", 1, RDB_DOSTYPE_FFS_INTL);
        rdb_add_partition(&m, "DH1", 1, RDB_DOSTYPE_FFS_INTL);
        if (rdb_serialize(&m, file_io, &c) != RDB_OK) { fclose(f); return 3; }
        fclose(f);
        printf("wrote %s (%u blocks)\n", outpath, total);
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "--emit-fs") == 0) {
        /* Like --emit but embeds a fake PFS\3 filesystem in the RDB so that
           rdbtool can independently verify the FSHD/LSEG chain.
           Same geometry: 64 cyl * 4 heads * 32 sec = 8192 blocks = 4 MB. */
        const char *outpath = "/tmp/hdpart_test_fs.img";
        FILE *f = fopen(outpath, "wb+");
        static uint8_t z2[RDB_BLOCK_BYTES];
        /* Fake hunk image: HUNK_HEADER magic + filler, 984 bytes (2 LSEG blocks). */
        static uint8_t fake_hunk[984];
        uint32_t i2, total2 = 64u * 4u * 32u;
        FileCtx c2;
        RdbModel m2;
        if (!f) { perror("fopen"); return 2; }
        for (i2 = 0; i2 < total2; i2++) fwrite(z2, 1, RDB_BLOCK_BYTES, f);
        c2.f = f;
        fake_hunk[0]=0x00; fake_hunk[1]=0x00; fake_hunk[2]=0x03; fake_hunk[3]=0xF3;
        for (i2 = 4; i2 < 984; i2++) fake_hunk[i2] = (uint8_t)(i2 * 7u + 1u);
        rdb_init_model(&m2, 64, 4, 32);
        rdb_add_partition(&m2, "DH0", 1, RDB_DOSTYPE_FFS_INTL);
        m2.num_fs = 1;
        m2.fs[0].dos_type = 0x50465303u;   /* PFS\3 */
        m2.fs[0].version  = (53u << 16) | 3u;
        m2.fs[0].seg_len  = 984;
        m2.fs[0].seg_data = fake_hunk;
        if (rdb_serialize(&m2, file_io, &c2) != RDB_OK) { fclose(f); return 3; }
        m2.fs[0].seg_data = 0;             /* not heap-owned; prevent free */
        fclose(f);
        printf("wrote %s (%u blocks, embedded PFS\\3 FS)\n", outpath, total2);
        return 0;
    }

    test_endian();
    test_checksum();
    test_geometry();
    test_geometry_large();
    test_init_model();
    test_add_partition();
    test_serialize_parse();
    test_validate_negative();
    test_add_at_and_set();
    test_resize_cyl();
    test_gap_helpers();
    test_add_cyl_and_rename();
    test_largest_free_gap();
    test_part_flags();
    test_split_equal();
    test_split_range();
    test_short_table_size();
    test_used_percent();
    test_used_layout();
    test_resize_cyls();
    test_setup_marker();
    test_setup_marker_rejects();
    test_pending_valid();
    test_rdsk_flags_kept();
    test_geometry_agrees();
    test_cap_cylinders();
    test_patch_part();
    test_read_part_env();
    if (g_fail) { printf("%d CHECK(s) FAILED\n", g_fail); return 1; }
    printf("ALL TESTS PASSED\n");
    return 0;
}
