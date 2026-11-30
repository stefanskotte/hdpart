/* HDPart backup files: header encode/decode and the restore rules. Pure, see backup.h. */
#include "backup.h"
#include "endian.h"

/* Header offsets (bytes). The 128 longs sum to 0, like an RDB block. */
#define H_MAGIC     0
#define H_VERSION   4
#define H_KIND      8
#define H_CHKSUM   12
#define H_CYL      16
#define H_HEADS    20
#define H_SECTORS  24
#define H_BBYTES   28
#define H_DRIVE    32
#define H_NEED     36
#define H_FIRST    40
#define H_COUNT    44
#define H_DSUM     48
#define H_LOWCYL   52
#define H_HIGHCYL  56
#define H_ENV      64                      /* BK_ENV_MAX longs */
#define H_MODEL   (H_ENV + BK_ENV_MAX * 4) /* 40 bytes */
#define H_PNAME   (H_MODEL + 40)           /* 32 bytes */

#define ID_RDSK 0x5244534Bu
#define ID_PART 0x50415254u
#define ID_FSHD 0x46534844u
#define ID_LSEG 0x4C534547u
#define ID_BADB 0x42414442u
#define NIL     0xFFFFFFFFu

static void put_str(uint8_t *p, const char *s, int n)
{
    int i;
    for (i = 0; i < n; i++) p[i] = 0;
    for (i = 0; i < n - 1 && s[i]; i++) p[i] = (uint8_t)s[i];
}

static void get_str(char *s, const uint8_t *p, int n)
{
    int i;
    for (i = 0; i < n - 1 && p[i]; i++) s[i] = (char)p[i];
    s[i] = 0;
}

void bk_encode(const BkHeader *h, uint8_t blk[512])
{
    uint32_t sum = 0;
    int i;
    for (i = 0; i < 512; i++) blk[i] = 0;
    be_put32(blk + H_MAGIC, BK_MAGIC);
    be_put32(blk + H_VERSION, BK_VERSION);
    be_put32(blk + H_KIND, h->kind);
    be_put32(blk + H_CYL, h->cylinders);
    be_put32(blk + H_HEADS, h->heads);
    be_put32(blk + H_SECTORS, h->sectors);
    be_put32(blk + H_BBYTES, h->block_bytes);
    be_put32(blk + H_DRIVE, h->drive_blocks);
    be_put32(blk + H_NEED, h->need_blocks);
    be_put32(blk + H_FIRST, h->first_block);
    be_put32(blk + H_COUNT, h->count);
    be_put32(blk + H_DSUM, h->data_sum);
    be_put32(blk + H_LOWCYL, h->low_cyl);
    be_put32(blk + H_HIGHCYL, h->high_cyl);
    for (i = 0; i < BK_ENV_MAX; i++) be_put32(blk + H_ENV + i * 4, h->env[i]);
    put_str(blk + H_MODEL, h->model, 40);
    put_str(blk + H_PNAME, h->part_name, 32);
    for (i = 0; i < 128; i++) sum += be_get32(blk + i * 4);
    be_put32(blk + H_CHKSUM, (uint32_t)(0u - sum));
}

int bk_decode(const uint8_t blk[512], BkHeader *h)
{
    uint32_t sum = 0;
    int i;
    for (i = 0; i < 128; i++) sum += be_get32(blk + i * 4);
    if (sum != 0 || be_get32(blk + H_MAGIC) != BK_MAGIC ||
        be_get32(blk + H_VERSION) != BK_VERSION) return -1;
    h->kind = be_get32(blk + H_KIND);
    if (h->kind != BK_TABLE && h->kind != BK_PART) return -1;
    h->cylinders    = be_get32(blk + H_CYL);
    h->heads        = be_get32(blk + H_HEADS);
    h->sectors      = be_get32(blk + H_SECTORS);
    h->block_bytes  = be_get32(blk + H_BBYTES);
    h->drive_blocks = be_get32(blk + H_DRIVE);
    h->need_blocks  = be_get32(blk + H_NEED);
    h->first_block  = be_get32(blk + H_FIRST);
    h->count        = be_get32(blk + H_COUNT);
    h->data_sum     = be_get32(blk + H_DSUM);
    h->low_cyl      = be_get32(blk + H_LOWCYL);
    h->high_cyl     = be_get32(blk + H_HIGHCYL);
    for (i = 0; i < BK_ENV_MAX; i++) h->env[i] = be_get32(blk + H_ENV + i * 4);
    get_str(h->model, blk + H_MODEL, 40);
    get_str(h->part_name, blk + H_PNAME, 32);
    return 0;
}

uint32_t bk_sum_add(uint32_t sum, const uint8_t *buf, uint32_t bytes)
{
    uint32_t i;
    for (i = 0; i + 4 <= bytes; i += 4) sum += be_get32(buf + i);
    return sum;
}

/* ---- the table area ---- */

/* Note a block a chain uses; 0 if it is past the cap. */
static int note(uint32_t b, uint32_t *hi)
{
    if (b >= BK_TABLE_MAX_BLOCKS) return 0;
    if (b > *hi) *hi = b;
    return 1;
}

static int valid(const uint8_t *blk, uint32_t id)
{
    uint32_t sl = be_get32(blk + 4);
    return be_get32(blk) == id && sl >= 2 && sl <= 128 && rdb_checksum_ok(blk, sl);
}

/* Walk a chain whose next pointer is at offset 16 (PART, FSHD, LSEG, BADB); an
   FSHD's LSEG chain starts at offset 72. */
static int walk(BlockIO io, void *ctx, uint32_t b, uint32_t id, uint32_t *hi, int depth)
{
    uint8_t blk[512];
    int guard = 0;
    while (b != NIL && b != 0) {
        if (++guard > (int)BK_TABLE_MAX_BLOCKS) return RDB_ERR_RANGE;   /* a loop */
        if (!note(b, hi)) return RDB_ERR_RANGE;
        if (io(ctx, b, blk, 0)) return RDB_ERR_IO;
        if (!valid(blk, id)) break;             /* the chain ends where it stops being valid */
        if (id == ID_FSHD && depth == 0) {
            int r = walk(io, ctx, be_get32(blk + 72), ID_LSEG, hi, 1);
            if (r != RDB_OK) return r;
        }
        b = be_get32(blk + 16);
    }
    return RDB_OK;
}

int bk_table_range(BlockIO io, void *ctx, uint32_t *count)
{
    uint8_t blk[512];
    uint32_t b, hi = 0, blocks_hi, high_rdsk;
    int r;

    for (b = 0; b < 16; b++) {
        if (io(ctx, b, blk, 0)) return RDB_ERR_IO;
        if (valid(blk, ID_RDSK)) break;
    }
    if (b == 16) return RDB_ERR_NO_RDB;
    hi = b;
    blocks_hi = be_get32(blk + 132);
    high_rdsk = be_get32(blk + 152);
    if (high_rdsk < BK_TABLE_MAX_BLOCKS && high_rdsk > hi) hi = high_rdsk;
    {
        uint32_t bad = be_get32(blk + 24), part = be_get32(blk + 28), fshd = be_get32(blk + 32);
        if ((r = walk(io, ctx, part, ID_PART, &hi, 0)) != RDB_OK) return r;
        if ((r = walk(io, ctx, fshd, ID_FSHD, &hi, 0)) != RDB_OK) return r;
        if ((r = walk(io, ctx, bad,  ID_BADB, &hi, 0)) != RDB_OK) return r;
    }
    if (blocks_hi < BK_TABLE_MAX_BLOCKS && blocks_hi > hi) hi = blocks_hi;
    *count = hi + 1;
    return RDB_OK;
}

/* ---- restore rules ---- */

int bk_table_fits(const BkHeader *h, uint32_t drive_block_bytes, uint32_t drive_blocks)
{
    if (drive_block_bytes != h->block_bytes) return BK_NO_BLOCKSIZE;
    if (drive_blocks < h->need_blocks || drive_blocks < h->count) return BK_NO_ROOM;
    return BK_OK;
}

static uint32_t env_at(const uint32_t *env, uint32_t n, uint32_t i, uint32_t def)
{
    if (n == 0 || i >= n || i > env[0]) return def;
    return env[i];
}

int bk_part_fits(const BkHeader *h, uint32_t tgt_first_block, uint32_t tgt_blocks,
                 const uint32_t *target_env, uint32_t target_env_longs, uint32_t *need_blocks)
{
    uint32_t n = BK_ENV_MAX, t, fam;
    *need_blocks = h->count;
    /* block size (longs), sectors per block, reserved blocks */
    if (env_at(h->env, n, 1, 128) != env_at(target_env, target_env_longs, 1, 128) ||
        env_at(h->env, n, 4, 1)   != env_at(target_env, target_env_longs, 4, 1) ||
        env_at(h->env, n, 6, 2)   != env_at(target_env, target_env_longs, 6, 2))
        return BK_NO_ENV;
    t = env_at(h->env, n, 16, RDB_DOSTYPE_FFS_INTL);
    fam = t & 0xFFFFFF00u;
    if (fam == 0x50465300u || fam == 0x50445300u)            /* PFS, PDS: records its own size */
        return tgt_blocks >= h->count ? BK_OK : BK_NO_SIZE;
    if (tgt_blocks != h->count) return BK_NO_SIZE;
    if (fam == 0x53465300u && tgt_first_block != h->first_block)   /* SFS: absolute positions */
        return BK_NO_START;
    return BK_OK;                                            /* DOS (root from the size), others */
}

int bk_part_limits(uint32_t first_block, uint32_t blocks)
{
    if (first_block >= BK_DISK_LIMIT || blocks > BK_DISK_LIMIT - first_block) return BK_NO_4G;
    if (blocks >= BK_FILE_LIMIT - 1u) return BK_NO_2G;      /* + the header block */
    return BK_OK;
}

void bk_block_name(const uint8_t blk[512], char out[40])
{
    uint32_t id = be_get32(blk);
    const char *s = "other";
    int i = 0, n, k;
    if (id == ID_RDSK) s = "RDSK";
    else if (id == ID_FSHD) s = "FSHD";
    else if (id == ID_LSEG) s = "LSEG";
    else if (id == ID_BADB) s = "BADB";
    else if (id == ID_PART) {
        out[0] = 'P'; out[1] = 'A'; out[2] = 'R'; out[3] = 'T'; out[4] = ' ';
        n = blk[36]; if (n > 31) n = 31;
        for (k = 0; k < n; k++) out[5 + k] = (char)blk[37 + k];
        out[5 + n] = 0;
        return;
    }
    while (s[i]) { out[i] = s[i]; i++; }
    out[i] = 0;
}

int bk_mask_ok(uint32_t addr, uint32_t bytes, uint32_t mask)
{
    uint32_t align, top, last;
    if (bytes == 0 || mask == 0) return 0;
    align = (mask & (0u - mask)) - 1u;      /* the bits below the Mask's lowest set bit */
    top = mask | align;
    last = addr + bytes - 1u;
    if (last < addr) return 0;              /* wraps */
    return (addr & align) == 0 && (addr & ~top) == 0 && (last & ~top) == 0;
}

void bk_strictest(const RdbModel *m, uint32_t *maxtransfer, uint32_t *mask, uint32_t *memtype)
{
    int i;
    if (m->num_parts <= 0) { *maxtransfer = 0xFE00u; *mask = 0x00FFFFFEu; *memtype = 0; return; }
    *maxtransfer = 0xFFFFFFFFu; *mask = 0xFFFFFFFFu; *memtype = 0;
    for (i = 0; i < m->num_parts; i++) {
        const RdbPartition *p = &m->parts[i];
        if (p->maxtransfer < *maxtransfer) *maxtransfer = p->maxtransfer;
        *mask &= p->mask;
        *memtype |= p->bufmemtype;
    }
}

int bk_rom_has(uint32_t dostype, uint32_t exec_version)
{
    uint32_t v = dostype & 0xFFu;
    if ((dostype & 0xFFFFFF00u) != 0x444F5300u || v > 7u) return 0;
    if (v >= 6u) return exec_version >= 46u;
    if (v >= 4u) return exec_version >= 39u;
    return exec_version >= 36u;
}
