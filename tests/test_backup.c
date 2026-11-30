/* Host tests for src/backup.c: the backup file header and the restore rules. */
#include <stdio.h>
#include <string.h>
#include "../src/backup.h"
#include "../src/endian.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail++; } } while (0)

#define DISK_BLOCKS 4096
static uint8_t g_disk[DISK_BLOCKS][512];
static int ram_io(void *ctx, uint32_t block, uint8_t *buf, int write)
{
    (void)ctx;
    if (block >= DISK_BLOCKS) return 1;
    if (write) memcpy(g_disk[block], buf, 512); else memcpy(buf, g_disk[block], 512);
    return 0;
}

static void fill_header(BkHeader *h, uint32_t kind)
{
    int i;
    memset(h, 0, sizeof *h);
    h->kind = kind;
    h->cylinders = 996; h->heads = 16; h->sectors = 63; h->block_bytes = 512;
    h->drive_blocks = 1003968; h->need_blocks = 1000000;
    strcpy(h->model, "SanDisk SDCFH-004G");
    h->first_block = 2016; h->count = 403200; h->data_sum = 0xDEADBEEFu;
    if (kind == BK_PART) {
        strcpy(h->part_name, "DH1");
        h->low_cyl = 2; h->high_cyl = 401;
        for (i = 0; i < BK_ENV_MAX; i++) h->env[i] = 0x100u + (uint32_t)i;
        h->env[0] = 16;
    }
}

static int same_header(const BkHeader *a, const BkHeader *b)
{
    return a->kind == b->kind && a->cylinders == b->cylinders && a->heads == b->heads &&
           a->sectors == b->sectors && a->block_bytes == b->block_bytes &&
           a->drive_blocks == b->drive_blocks && a->need_blocks == b->need_blocks &&
           strcmp(a->model, b->model) == 0 && a->first_block == b->first_block &&
           a->count == b->count && a->data_sum == b->data_sum &&
           strcmp(a->part_name, b->part_name) == 0 && a->low_cyl == b->low_cyl &&
           a->high_cyl == b->high_cyl && memcmp(a->env, b->env, sizeof a->env) == 0;
}

static void test_header_roundtrip(void)
{
    BkHeader h, back;
    uint8_t blk[512];
    uint32_t sum = 0;
    int i, k;
    for (k = BK_TABLE; k <= BK_PART; k++) {
        fill_header(&h, (uint32_t)k);
        bk_encode(&h, blk);
        for (i = 0; i < 128; i++) sum += be_get32(blk + i * 4);
        CHECK(sum == 0); sum = 0;
        CHECK(be_get32(blk) == BK_MAGIC);
        CHECK(bk_decode(blk, &back) == 0);
        CHECK(same_header(&h, &back));
    }
}

static void test_header_corrupt(void)
{
    BkHeader h, back;
    uint8_t blk[512], bad[512];
    fill_header(&h, BK_PART);
    bk_encode(&h, blk);

    memcpy(bad, blk, 512); bad[100] ^= 0x40;            /* inside the summed area */
    CHECK(bk_decode(bad, &back) == -1);
    memcpy(bad, blk, 512); bad[0] = 'X';                /* magic */
    CHECK(bk_decode(bad, &back) == -1);

    h.kind = 3; bk_encode(&h, bad);                     /* checksum valid, kind not */
    CHECK(bk_decode(bad, &back) == -1);
    fill_header(&h, BK_TABLE); bk_encode(&h, bad);
    be_put32(bad + 4, 2);                                /* version 2 */
    CHECK(bk_decode(bad, &back) == -1);
}

static void test_sum(void)
{
    uint8_t buf[1024];
    int i;
    for (i = 0; i < 1024; i++) buf[i] = (uint8_t)(i * 7 + 3);
    CHECK(bk_sum_add(bk_sum_add(0, buf, 512), buf + 512, 512) == bk_sum_add(0, buf, 1024));
    CHECK(bk_sum_add(0, buf, 1024) != bk_sum_add(0, buf, 1020));
}

static void reseal_rdsk(void)
{
    rdb_set_checksum(g_disk[0], be_get32(g_disk[0] + 4), 8);
}

static void test_table_range(void)
{
    RdbModel m;
    uint32_t count = 0;

    memset(g_disk, 0, sizeof g_disk);
    CHECK(bk_table_range(ram_io, 0, &count) == RDB_ERR_NO_RDB);

    rdb_init_model(&m, 200, 16, 4);            /* 64 blocks a cylinder: RDB area 0..127 */
    CHECK(rdb_add_partition(&m, "DH0", 1, RDB_DOSTYPE_FFS_INTL) == RDB_OK);
    CHECK(rdb_serialize(&m, ram_io, 0) == RDB_OK);
    CHECK(bk_table_range(ram_io, 0, &count) == RDB_OK);
    CHECK(count == be_get32(g_disk[0] + 132) + 1);

    /* rdb_blocks_hi says 1, but the PART chain sits higher: the chain wins */
    be_put32(g_disk[0] + 132, 1); reseal_rdsk();
    CHECK(bk_table_range(ram_io, 0, &count) == RDB_OK);
    CHECK(count == be_get32(g_disk[0] + 28) + 1);

    /* rdb_blocks_hi beyond the cap is ignored, not refused: the chains decide */
    be_put32(g_disk[0] + 132, 20000); reseal_rdsk();
    CHECK(bk_table_range(ram_io, 0, &count) == RDB_OK);
    CHECK(count == be_get32(g_disk[0] + 28) + 1);

    /* a chain that points beyond the cap is refused */
    be_put32(g_disk[0] + 24, 9000); reseal_rdsk();     /* bad block list */
    CHECK(bk_table_range(ram_io, 0, &count) == RDB_ERR_RANGE);
    rdb_model_free(&m);
}

static void test_table_fits(void)
{
    BkHeader h;
    fill_header(&h, BK_TABLE);
    CHECK(bk_table_fits(&h, 512, 1003968) == BK_OK);
    CHECK(bk_table_fits(&h, 1024, 1003968) == BK_NO_BLOCKSIZE);
    CHECK(bk_table_fits(&h, 512, 999999) == BK_NO_ROOM);
    CHECK(bk_table_fits(&h, 512, 1000000) == BK_OK);
}

static void part_header(BkHeader *h, uint32_t dostype, uint32_t first, uint32_t count)
{
    fill_header(h, BK_PART);
    memset(h->env, 0, sizeof h->env);
    h->env[0] = 16; h->env[1] = 128; h->env[4] = 1; h->env[6] = 2; h->env[16] = dostype;
    h->first_block = first; h->count = count;
}

static void test_part_fits(void)
{
    BkHeader h;
    uint32_t env[17] = { 16, 128, 0, 16, 1, 63, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    uint32_t need = 0;

    part_header(&h, 0x444F5303u, 2016, 100000);              /* FFS */
    CHECK(bk_part_fits(&h, 50000, 100000, env, 17, &need) == BK_OK);
    CHECK(need == 100000);
    CHECK(bk_part_fits(&h, 2016, 100001, env, 17, &need) == BK_NO_SIZE);

    part_header(&h, 0x50465303u, 2016, 100000);              /* PFS3 */
    CHECK(bk_part_fits(&h, 50000, 200000, env, 17, &need) == BK_OK);
    CHECK(bk_part_fits(&h, 50000, 99999, env, 17, &need) == BK_NO_SIZE);

    part_header(&h, 0x53465300u, 2016, 100000);              /* SFS */
    CHECK(bk_part_fits(&h, 2016, 100000, env, 17, &need) == BK_OK);
    CHECK(bk_part_fits(&h, 4032, 100000, env, 17, &need) == BK_NO_START);
    CHECK(bk_part_fits(&h, 2016, 100100, env, 17, &need) == BK_NO_SIZE);

    part_header(&h, 0x12345678u, 2016, 100000);              /* unknown */
    CHECK(bk_part_fits(&h, 2016, 100100, env, 17, &need) == BK_NO_SIZE);
    CHECK(bk_part_fits(&h, 9000, 100000, env, 17, &need) == BK_OK);

    part_header(&h, 0x50465303u, 2016, 100000);
    env[1] = 256;                                            /* 1 KB blocks */
    CHECK(bk_part_fits(&h, 2016, 100000, env, 17, &need) == BK_NO_ENV);
    env[1] = 128; env[6] = 4;                                /* reserved */
    CHECK(bk_part_fits(&h, 2016, 100000, env, 17, &need) == BK_NO_ENV);
    env[6] = 2; env[4] = 2;                                  /* sectors per block */
    CHECK(bk_part_fits(&h, 2016, 100000, env, 17, &need) == BK_NO_ENV);
}

static void test_part_limits(void)
{
    /* the file holds a header block too, and dos.library stops below 2^31 bytes */
    CHECK(bk_part_limits(0, 4194302) == BK_OK);
    CHECK(bk_part_limits(0, 4194303) == BK_NO_2G);
    CHECK(bk_part_limits(8388000, 1000) == BK_NO_4G);
    CHECK(bk_part_limits(8388000, 608) == BK_OK);
    CHECK(bk_part_limits(0xFFFFFF00u, 0x200) == BK_NO_4G);  /* wraps */
}

static void test_block_name(void)
{
    uint8_t b[512];
    char out[40];
    memset(b, 0, sizeof b);
    bk_block_name(b, out); CHECK(strcmp(out, "other") == 0);
    memcpy(b, "RDSK", 4); bk_block_name(b, out); CHECK(strcmp(out, "RDSK") == 0);
    memcpy(b, "PART", 4); b[36] = 3; memcpy(b + 37, "DH1", 3);
    bk_block_name(b, out); CHECK(strcmp(out, "PART DH1") == 0);
    memcpy(b, "FSHD", 4); bk_block_name(b, out); CHECK(strcmp(out, "FSHD") == 0);
    memcpy(b, "LSEG", 4); bk_block_name(b, out); CHECK(strcmp(out, "LSEG") == 0);
    memcpy(b, "BADB", 4); bk_block_name(b, out); CHECK(strcmp(out, "BADB") == 0);
}

static void test_mask_ok(void)
{
    /* the usual Mask: word-aligned, below 2 GB */
    CHECK(bk_mask_ok(0x00200000u, 131072u, 0x7FFFFFFEu));
    CHECK(!bk_mask_ok(0x00200001u, 131072u, 0x7FFFFFFEu));     /* odd start */
    CHECK(!bk_mask_ok(0x80000000u, 512u, 0x7FFFFFFEu));        /* above the range */
    /* Zorro II DMA: the whole buffer within 24 bits */
    CHECK(bk_mask_ok(0x00F00000u, 65536u, 0x00FFFFFEu));
    CHECK(!bk_mask_ok(0x00FF8000u, 65536u, 0x00FFFFFEu));      /* runs past 16 MB */
    CHECK(!bk_mask_ok(0x07000000u, 512u, 0x00FFFFFEu));
    /* long-aligned */
    CHECK(bk_mask_ok(0x00200004u, 1024u, 0xFFFFFFFCu));
    CHECK(!bk_mask_ok(0x00200002u, 1024u, 0xFFFFFFFCu));
}

static void test_strictest(void)
{
    RdbModel m;
    uint32_t maxt, mask, mem;
    memset(&m, 0, sizeof m);
    bk_strictest(&m, &maxt, &mask, &mem);                  /* no partitions: conservative */
    CHECK(maxt == 0xFE00u && mask == 0x00FFFFFEu && mem == 0);
    m.num_parts = 2;
    m.parts[0].maxtransfer = 0x1FE00u; m.parts[0].mask = 0x7FFFFFFEu; m.parts[0].bufmemtype = 0;
    m.parts[1].maxtransfer = 0xFE00u;  m.parts[1].mask = 0x00FFFFFEu; m.parts[1].bufmemtype = 3;
    bk_strictest(&m, &maxt, &mask, &mem);
    CHECK(maxt == 0xFE00u);                                 /* the smallest */
    CHECK(mask == 0x00FFFFFEu);                             /* every Mask at once */
    CHECK(mem == 3u);                                       /* any partition's memory needs */
}

static void test_rom_has(void)
{
    CHECK(bk_rom_has(0x444F5301u, 37) == 1);   /* FFS on 2.04 */
    CHECK(bk_rom_has(0x444F5303u, 37) == 1);   /* FFS Intl on 2.04 */
    CHECK(bk_rom_has(0x444F5305u, 37) == 0);   /* DirCache needs 3.0 */
    CHECK(bk_rom_has(0x444F5305u, 39) == 1);
    CHECK(bk_rom_has(0x444F5307u, 40) == 0);   /* long names need 3.1.4 */
    CHECK(bk_rom_has(0x444F5306u, 46) == 1);
    CHECK(bk_rom_has(0x444F5307u, 47) == 1);
    CHECK(bk_rom_has(0x444F5308u, 47) == 0);   /* no such ROM type */
    CHECK(bk_rom_has(0x50465303u, 47) == 0);   /* PFS3 is never in ROM */
}

int main(void)
{
    test_rom_has();
    test_mask_ok();
    test_strictest();
    test_header_roundtrip();
    test_header_corrupt();
    test_sum();
    test_table_range();
    test_table_fits();
    test_part_fits();
    test_part_limits();
    test_block_name();
    if (g_fail) { printf("test_backup: %d FAILED\n", g_fail); return 1; }
    printf("test_backup: all passed\n");
    return 0;
}
