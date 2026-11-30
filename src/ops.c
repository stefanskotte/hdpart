#include <exec/types.h>
#include <exec/memory.h>
#include <exec/execbase.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include "ops.h"
#include "device.h"
#include "safety.h"
#include "format.h"
#include "mountlist.h"
#include "endian.h"
#include <string.h>

/* The table read back. Static: keep off the stack. */
static RdbModel g_wv_chk;

const RdbModel *ops_readback(void) { return &g_wv_chk; }

int ops_write_verified(const char *driver, uint32_t unit, RdbModel *m, void (*written)(void))
{
    DeviceHandle *h = dev_open(driver, unit);
    int serr, rc = WV_WRITE_FAILED;

    if (!h) return WV_NO_DEVICE;
    serr = rdb_serialize(m, dev_block_io, h);
    if (serr == RDB_OK) {
        if (written) written();
        rc = WV_MISMATCH;
        /* read back and verify the partition count + first/last cylinders */
        if (rdb_parse(&g_wv_chk, dev_block_io, h) == RDB_OK &&
            g_wv_chk.num_parts == m->num_parts) {
            int i; rc = WV_OK;
            for (i = 0; i < g_wv_chk.num_parts; i++)
                if (g_wv_chk.parts[i].low_cyl  != m->parts[i].low_cyl ||
                    g_wv_chk.parts[i].high_cyl != m->parts[i].high_cyl) { rc = WV_MISMATCH; break; }
        }
        rdb_model_free(&g_wv_chk);
    } else if (serr == RDB_ERR_NO_RDB_SPACE) rc = WV_NO_SPACE;
    dev_close(h);
    return rc;
}

/* ======================================================================
   Backups and MountList export
   ====================================================================== */

static char g_why[200];
static RdbModel g_om;                 /* the disk's table, for these operations */
static uint8_t g_blk[512], g_blk2[512];

const char *ops_why(void) { return g_why; }

static int same512(const uint8_t *a, const uint8_t *b)
{
    int i;
    for (i = 0; i < 512; i++) if (a[i] != b[i]) return 0;
    return 1;
}
static uint32_t slen(const char *s) { uint32_t n = 0; while (s[n]) n++; return n; }

static void why_clear(void) { g_why[0] = 0; }
static void why_s(const char *a)
{
    int n = 0;
    while (g_why[n]) n++;
    while (*a && n < (int)sizeof g_why - 1) g_why[n++] = *a++;
    g_why[n] = 0;
}
static void why_u(uint32_t v)
{
    char b[12]; int i = 11;
    b[i] = 0;
    do { b[--i] = (char)('0' + v % 10u); v /= 10u; } while (v);
    why_s(b + i);
}
/* MB with one decimal, for sizes in messages. */
static void why_mb(uint32_t blocks)
{
    uint32_t tenths = (uint32_t)(((blocks / 2048u) * 10u) + ((blocks % 2048u) * 10u) / 2048u);
    why_u(tenths / 10u); why_s("."); why_u(tenths % 10u); why_s(" MB");
}
static int refused(const char *a) { why_clear(); why_s(a); return OB_REFUSED; }

/* Read exactly n bytes from fh; 0 ok, -1 short or failed. */
static int fread_all(BPTR fh, void *buf, uint32_t n)
{
    return Read(fh, buf, (LONG)n) == (LONG)n ? 0 : -1;
}
static int fwrite_all(BPTR fh, const void *buf, uint32_t n)
{
    return Write(fh, (APTR)buf, (LONG)n) == (LONG)n ? 0 : -1;
}

int ops_peek_kind(const char *path, BkHeader *h)
{
    BPTR fh = Open((STRPTR)path, MODE_OLDFILE);
    int r = -1;
    if (!fh) return -1;
    if (fread_all(fh, g_blk, 512) == 0 && bk_decode(g_blk, h) == 0) r = 0;
    Close(fh);
    return r;
}

/* A copy buffer: chunk bytes, twice (device side and file side), in memory the
   partition's controller can reach (BufMemType, Mask). */
typedef struct { uint8_t *a, *b; uint32_t size, chunk; } Buf;

static int buf_alloc(Buf *b, uint32_t chunk, uint32_t memtype, uint32_t mask)
{
    static const ULONG tries[3] = { 0, MEMF_24BITDMA, MEMF_CHIP };
    int i;
    b->chunk = chunk; b->size = chunk * 2u; b->a = 0;
    for (i = 0; i < 3; i++) {
        ULONG t = (i == 0 ? (ULONG)memtype : tries[i]) | MEMF_PUBLIC;
        uint8_t *p = (uint8_t *)AllocMem(b->size, t);
        if (!p) continue;
        if (bk_mask_ok((uint32_t)p, b->size, mask)) { b->a = p; b->b = p + chunk; return 0; }
        FreeMem(p, b->size);
    }
    return -1;
}
static void buf_free(Buf *b) { if (b->a) FreeMem(b->a, b->size); b->a = 0; }

static uint32_t chunk_blocks(uint32_t maxtransfer)
{
    uint32_t c = maxtransfer;
    if (c > 65536u) c = 65536u;
    c /= 512u;
    return c ? c : 1u;
}

static int stop_asked(const OpsProgress *pr, uint32_t done, uint32_t total)
{
    return pr && pr->progress && pr->progress(done, total, pr->ud);
}

/* device → file, summing what is written. */
static int copy_out(DeviceHandle *h, uint32_t first, uint32_t count, BPTR fh, Buf *b,
                    uint32_t *sum, const OpsProgress *pr)
{
    uint32_t done = 0, s = 0;
    while (done < count) {
        uint32_t n = count - done;
        if (n > b->chunk / 512u) n = b->chunk / 512u;
        if (dev_read_blocks(h, first + done, n, b->a)) {
            why_clear(); why_s("couldn't read block "); why_u(first + done); why_s(" of the disk.");
            return OB_READ;
        }
        if (fwrite_all(fh, b->a, n * 512u)) {
            why_clear(); why_s("couldn't write the backup file (disk full?).");
            return OB_FILE;
        }
        s = bk_sum_add(s, b->a, n * 512u);
        done += n;
        if (stop_asked(pr, done, count)) return OB_STOPPED;
    }
    *sum = s;
    return OB_OK;
}

/* One full read of the file's data: its length and checksum must match the header.
   It reports progress as the first third of a restore (reading is about half the
   time of writing and reading back). */
static int short_file(void);
static int file_check(BPTR fh, const BkHeader *hd, Buf *b, const OpsProgress *pr)
{
    uint32_t done = 0, s = 0;
    if (Seek(fh, 512, OFFSET_BEGINNING) < 0) return OB_FILE;
    while (done < hd->count) {
        uint32_t n = hd->count - done;
        if (n > b->chunk / 512u) n = b->chunk / 512u;
        if (fread_all(fh, b->b, n * 512u)) return short_file();
        s = bk_sum_add(s, b->b, n * 512u);
        done += n;
        if (stop_asked(pr, done / 2u, hd->count + hd->count / 2u)) return OB_STOPPED;
    }
    if (s != hd->data_sum)
        return refused("the backup file's data doesn't match its checksum: it is damaged.\n"
                       "Nothing was written.");
    return OB_OK;
}

/* file → device, reading each chunk back. */
static int copy_in(DeviceHandle *h, uint32_t first, uint32_t count, BPTR fh, Buf *b,
                   const OpsProgress *pr, uint32_t base_done, uint32_t total)
{
    uint32_t done = 0, i;
    if (Seek(fh, 512, OFFSET_BEGINNING) < 0) return OB_FILE;
    while (done < count) {
        uint32_t n = count - done;
        if (n > b->chunk / 512u) n = b->chunk / 512u;
        if (fread_all(fh, b->b, n * 512u)) {
            why_clear(); why_s("the backup file couldn't be read at block "); why_u(done); why_s(".");
            return OB_FILE;
        }
        if (dev_write_blocks(h, first + done, n, b->b)) {
            why_clear(); why_s("writing block "); why_u(first + done); why_s(" failed.");
            return OB_WRITE;
        }
        if (dev_read_blocks(h, first + done, n, b->a)) {
            why_clear(); why_s("reading back block "); why_u(first + done); why_s(" failed.");
            return OB_WRITE;
        }
        {   /* a long at a time: the buffers are AllocMem'd, so long-aligned */
            const uint32_t *x = (const uint32_t *)b->a, *y = (const uint32_t *)b->b;
            for (i = 0; i < n * 128u; i++)
                if (x[i] != y[i]) {
                    why_clear(); why_s("block "); why_u(first + done + i / 128u);
                    why_s(" reads back different from what was written.");
                    return OB_VERIFY;
                }
        }
        done += n;
        if (stop_asked(pr, base_done + done, total)) return OB_STOPPED;
    }
    return OB_OK;
}

/* A backup is written to "<path>.tmp" and renamed over path only when complete, so
   a refused or failed backup never touches a file already at path. */
static char g_tmp[264];
static BPTR open_new(const char *path)
{
    int n = 0, k;
    while (path[n] && n < (int)sizeof g_tmp - 5) { g_tmp[n] = path[n]; n++; }
    for (k = 0; k < 4; k++) g_tmp[n + k] = ".tmp"[k];
    g_tmp[n + 4] = 0;
    return Open((STRPTR)g_tmp, MODE_NEWFILE);
}
/* Close the temp file; on OB_OK put it in place of path, else delete it. */
static int close_new(BPTR fh, const char *path, int r)
{
    Close(fh);
    if (r != OB_OK) { DeleteFile((STRPTR)g_tmp); return r; }
    DeleteFile((STRPTR)path);
    if (!Rename((STRPTR)g_tmp, (STRPTR)path)) {
        why_clear(); why_s("the backup was written, but couldn't be renamed: it is in "); why_s(g_tmp); why_s(".");
        return OB_FILE;
    }
    return OB_OK;
}

/* Does the file hold at least the header's blocks? (A quick check, no data read.) */
static int file_long_enough(BPTR fh, const BkHeader *hd)
{
    LONG end;
    if (Seek(fh, 0, OFFSET_END) < 0) return 0;
    end = Seek(fh, 0, OFFSET_CURRENT);
    Seek(fh, 512, OFFSET_BEGINNING);
    return end >= 0 && (uint32_t)end >= 512u + hd->count * 512u;
}
static int short_file(void)
{
    return refused("the backup file is shorter than its header says: it is damaged or\n"
                   "was cut short. Nothing was written.");
}

/* A copy buffer for the table area, within what every partition's controller settings allow. */
static int table_buf(Buf *b)
{
    uint32_t maxt, mask, mem;
    bk_strictest(&g_om, &maxt, &mask, &mem);
    return buf_alloc(b, chunk_blocks(maxt) * 512u, mem, mask);
}

static DeviceHandle *open_disk(const char *drv, uint32_t unit)
{
    DeviceHandle *h = dev_open(drv, unit);
    if (!h) { why_clear(); why_s("couldn't open "); why_s(drv); why_s(" unit "); why_u(unit); why_s("."); }
    return h;
}

/* Parse the table into g_om. */
static int read_om(DeviceHandle *h)
{
    int r;
    rdb_model_free(&g_om);
    r = rdb_parse(&g_om, dev_block_io, h);
    if (r == RDB_ERR_NO_RDB) return refused("the disk has no partition table.");
    if (r != RDB_OK) { why_clear(); why_s("couldn't read the partition table."); return OB_READ; }
    return OB_OK;
}

/* ---- table ---- */

int ops_backup_table(const char *drv, uint32_t unit, const char *path)
{
    static BkHeader hd;
    DeviceInfo di;
    DeviceHandle *h;
    BPTR fh;
    Buf b;
    uint32_t count = 0, sum = 0, last = 0;
    int i, r;

    why_clear();
    if (!(h = open_disk(drv, unit))) return OB_READ;
    if ((r = read_om(h)) != OB_OK) { dev_close(h); return r; }
    r = bk_table_range(dev_block_io, h, &count);
    if (r == RDB_ERR_RANGE) { dev_close(h); return refused("the partition table reaches past block 8191, more than a table backup holds."); }
    if (r != RDB_OK) { dev_close(h); why_s("couldn't read the partition table."); return OB_READ; }

    memset(&hd, 0, sizeof hd);
    memset(&di, 0, sizeof di);
    dev_geometry(h, &di);
    dev_inquiry_model(h, di.model);
    for (i = 0; i < g_om.num_parts; i++) if (g_om.parts[i].high_cyl + 1u > last) last = g_om.parts[i].high_cyl + 1u;
    hd.kind = BK_TABLE;
    hd.cylinders = g_om.cylinders; hd.heads = g_om.heads; hd.sectors = g_om.sectors;
    hd.block_bytes = g_om.block_bytes;
    hd.drive_blocks = di.total_blocks;
    hd.need_blocks = last * g_om.cyl_blocks;
    for (i = 0; i < 39 && di.model[i]; i++) hd.model[i] = di.model[i];
    hd.first_block = 0; hd.count = count;

    if (table_buf(&b)) { dev_close(h); return refused("not enough memory the controller can reach (BufMemType and Mask)."); }
    fh = open_new(path);
    if (!fh) { buf_free(&b); dev_close(h); why_s("couldn't create "); why_s(g_tmp); why_s("."); return OB_FILE; }
    bk_encode(&hd, g_blk);
    r = fwrite_all(fh, g_blk, 512) ? OB_FILE : copy_out(h, 0, count, fh, &b, &sum, 0);
    if (r == OB_OK) {
        hd.data_sum = sum;
        bk_encode(&hd, g_blk);
        if (Seek(fh, 0, OFFSET_BEGINNING) < 0 || fwrite_all(fh, g_blk, 512)) r = OB_FILE;
    }
    if (r == OB_FILE && !g_why[0]) why_s("couldn't write the backup file.");
    r = close_new(fh, path, r);
    buf_free(&b); dev_close(h);
    return r;
}

static int open_backup(const char *path, uint32_t kind, BkHeader *hd, BPTR *fh)
{
    *fh = Open((STRPTR)path, MODE_OLDFILE);
    if (!*fh) { why_clear(); why_s("couldn't open "); why_s(path); why_s("."); return OB_REFUSED; }
    if (fread_all(*fh, g_blk, 512) || bk_decode(g_blk, hd)) {
        Close(*fh); *fh = 0; return refused("that file isn't an HDPart backup, or its header is damaged.");
    }
    if (hd->kind != kind) {
        Close(*fh); *fh = 0;
        return refused(kind == BK_TABLE ? "that file is a partition backup, not a table backup."
                                        : "that file is a table backup, not a partition backup.");
    }
    return OB_OK;
}

int ops_verify_table(const char *drv, uint32_t unit, const char *path,
                     void (*diff)(uint32_t blk, const char *name))
{
    static BkHeader hd;
    DeviceHandle *h;
    BPTR fh;
    uint32_t i;
    int r = OB_OK, differs = 0;
    char name[40];
    static DeviceInfo vi;

    why_clear();
    if ((r = open_backup(path, BK_TABLE, &hd, &fh)) != OB_OK) return r;
    if (!(h = open_disk(drv, unit))) { Close(fh); return OB_READ; }
    memset(&vi, 0, sizeof vi);
    if (dev_geometry(h, &vi) || !vi.has_media) { Close(fh); dev_close(h); return refused("the disk reports no size; is a card in the drive?"); }
    if ((vi.block_bytes ? vi.block_bytes : 512u) != hd.block_bytes) {
        Close(fh); dev_close(h); return refused("the disk's sector size differs from the backup's, so they can't be compared.");
    }
    if (vi.total_blocks < hd.count) {
        Close(fh); dev_close(h); return refused("the disk is smaller than the backup's table area, so they can't be compared.");
    }
    for (i = 0; i < hd.count && r == OB_OK; i++) {
        if (fread_all(fh, g_blk2, 512)) { r = refused("the backup file is shorter than its header says."); break; }
        if (dev_read_block(h, i, g_blk)) { why_s("couldn't read block "); why_u(i); why_s(" of the disk."); r = OB_READ; break; }
        if (!same512(g_blk, g_blk2)) {
            differs = 1;
            bk_block_name(g_blk2, name);
            if (diff) diff(i, name);
        }
    }
    Close(fh); dev_close(h);
    if (r == OB_OK && differs) r = OB_DIFFERS;
    return r;
}

/* A note when the disk's model differs from the one the table backup was made from. */
static void model_note(DeviceHandle *h, const BkHeader *hd)
{
    static DeviceInfo mi;
    int i;
    memset(&mi, 0, sizeof mi);
    dev_inquiry_model(h, mi.model);
    for (i = 0; i < 40 && (mi.model[i] || hd->model[i]); i++)
        if (mi.model[i] != hd->model[i]) {
            why_clear(); why_s("note: the backup was made from \""); why_s(hd->model);
            why_s("\", this disk is \""); why_s(mi.model); why_s("\".");
            break;
        }
}

int ops_restore_table(const char *drv, uint32_t unit, const char *path, int test)
{
    static BkHeader hd;
    static char names[8][8];
    DeviceInfo di;
    DeviceHandle *h;
    BPTR fh;
    Buf b;
    int r, n = 0, fit;

    why_clear();
    if ((r = open_backup(path, BK_TABLE, &hd, &fh)) != OB_OK) return r;
    if (safety_classify(drv, unit, names, 8, &n) == DEV_BOOT) {
        Close(fh); return refused("that is the disk you booted from. Boot from another disk to restore its table.");
    }
    if (!(h = open_disk(drv, unit))) { Close(fh); return OB_READ; }
    memset(&di, 0, sizeof di);
    if (dev_geometry(h, &di) || !di.has_media) { Close(fh); dev_close(h); return refused("the disk reports no size; is a card in the drive?"); }
    fit = bk_table_fits(&hd, di.block_bytes ? di.block_bytes : 512u, di.total_blocks);
    if (fit == BK_NO_BLOCKSIZE) { Close(fh); dev_close(h); return refused("the disk's sector size differs from the backup's."); }
    if (fit == BK_NO_ROOM) {
        Close(fh); dev_close(h); why_clear();
        why_s("the disk is too small for this table: it needs "); why_mb(hd.need_blocks > hd.count ? hd.need_blocks : hd.count);
        why_s(", the disk has "); why_mb(di.total_blocks); why_s(".");
        return OB_REFUSED;
    }
    if (!file_long_enough(fh, &hd)) { Close(fh); dev_close(h); return short_file(); }
    if (test) { model_note(h, &hd); Close(fh); dev_close(h); return OB_OK; }
    rdb_model_free(&g_om);
    if (rdb_parse(&g_om, dev_block_io, h) != RDB_OK) { rdb_model_free(&g_om); memset(&g_om, 0, sizeof g_om); }   /* no table: the safest settings */
    if (table_buf(&b)) { Close(fh); dev_close(h); return refused("not enough memory the controller can reach (BufMemType and Mask)."); }
    r = file_check(fh, &hd, &b, 0);
    if (r == OB_OK) r = copy_in(h, 0, hd.count, fh, &b, 0, 0, hd.count);
    Close(fh); buf_free(&b);
    if (r == OB_OK) model_note(h, &hd);
    dev_close(h);
    return r;
}

/* ---- partition ---- */

typedef struct {
    int      index;
    uint32_t env[BK_ENV_MAX], n, flags, devflags, pblock;
    uint32_t first, count;            /* the partition's span, in 512-byte blocks */
    char     live[8];                 /* its mounted DOS name, or "" */
    char     colon[10];
} PartInfo;
static PartInfo g_pi;

static int part_info(DeviceHandle *h, const char *drv, uint32_t unit, int index, PartInfo *pi)
{
    const RdbPartition *p;
    uint32_t cylb;
    int r, k;
    if ((r = read_om(h)) != OB_OK) return r;
    if (index < 0 || index >= g_om.num_parts) return refused("no such partition.");
    p = &g_om.parts[index];
    memset(pi, 0, sizeof *pi);
    pi->index = index;
    if (rdb_read_part_env(dev_block_io, h, index, pi->env, BK_ENV_MAX, &pi->n, &pi->flags,
                          &pi->devflags, &pi->pblock) != RDB_OK) {
        why_clear(); why_s("couldn't read the partition's settings."); return OB_READ;
    }
    if (pi->n < 11 || pi->env[1] != 128u || (pi->n > 4 && pi->env[4] > 1u))
        return refused("this partition's settings use a block size other than 512 bytes, which\n"
                       "HDPart can't back up.");
    cylb = pi->env[3] * pi->env[5];
    pi->first = p->low_cyl * cylb;
    pi->count = (p->high_cyl - p->low_cyl + 1u) * cylb;
    if (safety_partition_mounted(drv, unit, p->low_cyl, p->high_cyl, pi->live)) {
        for (k = 0; k < 7 && pi->live[k]; k++) pi->colon[k] = pi->live[k];
        pi->colon[k++] = ':'; pi->colon[k] = 0;
    }
    return OB_OK;
}

static int too_far(uint32_t first, uint32_t count, int check_2g)
{
    int l = bk_part_limits(first, count);
    if (l == BK_NO_4G) return refused("this partition ends past the first 4 GB of the disk, which HDPart\n"
                                      "can't reach yet.");
    if (l == BK_NO_2G && check_2g) {
        why_clear(); why_s("this partition is "); why_mb(count);
        why_s("; a backup file stops at 2 GB on AmigaOS 2.x and 3.x.");
        return OB_REFUSED;
    }
    return OB_OK;
}

/* Backup and verify read a mounted partition while it is inhibited. Not the one
   the system runs from. */
static int not_sys(const PartInfo *pi)
{
    void *bp, *pp;
    if (!pi->live[0]) return OB_OK;
    bp = safety_boot_port();
    pp = safety_device_port(pi->live);
    if (bp && pp == bp) return refused("that is the partition you booted from (SYS:). Boot from another disk\n"
                                       "to back it up or verify it.");
    return OB_OK;
}

/* The file must not be on the partition about to be inhibited: the write would wait forever. */
static int file_not_on(BPTR fh, const PartInfo *pi)
{
    void *pp;
    if (!pi->live[0]) return OB_OK;
    pp = safety_device_port(pi->live);
    if (pp && ((struct FileHandle *)BADDR(fh))->fh_Type == (struct MsgPort *)pp)
        return refused("the backup file is on the partition itself. Put it on another disk.");
    return OB_OK;
}

/* A volume just uninhibited may still be busy (revalidating, writing out), so
   locking it is retried for up to about 5 seconds. On failure ops_why() gets the
   DOS error through busy_why(). */
static LONG g_inhibit_err;
/* The same check before the file exists: the volume the path names. */
static int path_not_on(const char *path, const PartInfo *pi)
{
    struct DevProc *dp;
    void *pp;
    int on = 0;
    if (!pi->live[0]) return OB_OK;
    pp = safety_device_port(pi->live);
    dp = GetDeviceProc((STRPTR)path, 0);
    if (dp) { on = pp && dp->dvp_Port == (struct MsgPort *)pp; FreeDeviceProc(dp); }
    if (on) return refused("the backup file would be on the partition itself. Put it on another disk.");
    return OB_OK;
}

static int inhibit(const PartInfo *pi, int on)
{
    int tries;
    if (!pi->live[0]) return 1;
    if (!on) {
        for (tries = 0; tries < 10; tries++) {
            if (Inhibit((STRPTR)pi->colon, DOSFALSE)) return 1;
            Delay(25);
        }
        if (g_why[0]) why_s("\n");
        why_s("note: "); why_s(pi->live); why_s(" is still locked; reboot to use it again.");
        return 0;
    }
    for (tries = 0; tries < 10; tries++) {
        if (Inhibit((STRPTR)pi->colon, DOSTRUE)) return 1;
        g_inhibit_err = IoErr();
        Delay(25);
    }
    return 0;
}
static int busy_why(const char *doing)
{
    why_clear(); why_s("the partition couldn't be locked for the "); why_s(doing);
    why_s(" (DOS error "); why_u((uint32_t)g_inhibit_err);
    why_s("). Close any files or windows on it and try again.");
    return OB_REFUSED;
}

int ops_backup_part(const char *drv, uint32_t unit, int index, const char *path, const OpsProgress *pr)
{
    static BkHeader hd;
    DeviceInfo di;
    DeviceHandle *h;
    BPTR fh;
    Buf b;
    uint32_t sum = 0;
    int r, i, inh = 0;
    PartInfo *pi = &g_pi;

    why_clear();
    if (!(h = open_disk(drv, unit))) return OB_READ;
    if ((r = part_info(h, drv, unit, index, pi)) != OB_OK ||
        (r = too_far(pi->first, pi->count, 1)) != OB_OK || (r = not_sys(pi)) != OB_OK) { dev_close(h); return r; }
    if (buf_alloc(&b, chunk_blocks(g_om.parts[index].maxtransfer) * 512u,
                  g_om.parts[index].bufmemtype, g_om.parts[index].mask)) {
        dev_close(h); return refused("not enough memory the controller can reach (BufMemType and Mask).");
    }
    if ((r = path_not_on(path, pi)) != OB_OK) { buf_free(&b); dev_close(h); return r; }
    fh = open_new(path);
    if (!fh) { buf_free(&b); dev_close(h); why_s("couldn't create "); why_s(g_tmp); why_s("."); return OB_FILE; }
    if ((r = file_not_on(fh, pi)) != OB_OK) { close_new(fh, path, r); buf_free(&b); dev_close(h); return r; }

    memset(&hd, 0, sizeof hd);
    memset(&di, 0, sizeof di);
    dev_geometry(h, &di);
    dev_inquiry_model(h, di.model);
    hd.kind = BK_PART;
    hd.cylinders = g_om.cylinders; hd.heads = g_om.heads; hd.sectors = g_om.sectors;
    hd.block_bytes = g_om.block_bytes; hd.drive_blocks = di.total_blocks;
    for (i = 0; i < 39 && di.model[i]; i++) hd.model[i] = di.model[i];
    for (i = 0; i < 31 && g_om.parts[index].name[i]; i++) hd.part_name[i] = g_om.parts[index].name[i];
    hd.low_cyl = g_om.parts[index].low_cyl; hd.high_cyl = g_om.parts[index].high_cyl;
    for (i = 0; i < (int)pi->n; i++) hd.env[i] = pi->env[i];
    hd.first_block = pi->first; hd.count = pi->count;

    bk_encode(&hd, g_blk);
    if (fwrite_all(fh, g_blk, 512)) r = OB_FILE;
    else {
        if (!inhibit(pi, 1)) r = busy_why("copy");
        else {
            inh = 1;
            r = copy_out(h, pi->first, pi->count, fh, &b, &sum, pr);
        }
    }
    if (inh) inhibit(pi, 0);
    if (r == OB_OK) {
        hd.data_sum = sum;
        bk_encode(&hd, g_blk);
        if (Seek(fh, 0, OFFSET_BEGINNING) < 0 || fwrite_all(fh, g_blk, 512)) r = OB_FILE;
    }
    if (r == OB_FILE && !g_why[0]) why_s("couldn't write the backup file (disk full?).");
    r = close_new(fh, path, r);
    buf_free(&b); dev_close(h);
    return r;
}

int ops_verify_part(const char *drv, uint32_t unit, int index, const char *path, const OpsProgress *pr,
                    uint32_t *ndiff, uint32_t first_diffs[4])
{
    static BkHeader hd;
    DeviceHandle *h;
    BPTR fh;
    Buf b;
    uint32_t done = 0, i;
    int r, inh = 0;
    PartInfo *pi = &g_pi;

    why_clear();
    *ndiff = 0;
    if ((r = open_backup(path, BK_PART, &hd, &fh)) != OB_OK) return r;
    if (!(h = open_disk(drv, unit))) { Close(fh); return OB_READ; }
    if ((r = part_info(h, drv, unit, index, pi)) != OB_OK || (r = not_sys(pi)) != OB_OK ||
        (r = too_far(pi->first, hd.count, 0)) != OB_OK) { Close(fh); dev_close(h); return r; }
    if (pi->count < hd.count) { Close(fh); dev_close(h); return refused("the partition is smaller than the backup, so they can't match."); }
    if ((r = file_not_on(fh, pi)) != OB_OK) { Close(fh); dev_close(h); return r; }
    if (buf_alloc(&b, chunk_blocks(g_om.parts[index].maxtransfer) * 512u,
                  g_om.parts[index].bufmemtype, g_om.parts[index].mask)) {
        Close(fh); dev_close(h); return refused("not enough memory the controller can reach (BufMemType and Mask).");
    }
    if (!inhibit(pi, 1)) r = busy_why("compare");
    else {
        inh = 1;
        while (done < hd.count && r == OB_OK) {
            uint32_t n = hd.count - done;
            if (n > b.chunk / 512u) n = b.chunk / 512u;
            if (fread_all(fh, b.b, n * 512u)) { r = refused("the backup file is shorter than its header says."); break; }
            if (dev_read_blocks(h, pi->first + done, n, b.a)) { why_s("couldn't read the disk."); r = OB_READ; break; }
            for (i = 0; i < n; i++)
                if (!same512(b.a + i * 512u, b.b + i * 512u)) {
                    if (*ndiff < 4) first_diffs[*ndiff] = done + i;
                    (*ndiff)++;
                }
            done += n;
            if (stop_asked(pr, done, hd.count)) r = OB_STOPPED;
        }
    }
    if (inh) inhibit(pi, 0);
    Close(fh); buf_free(&b); dev_close(h);
    if (r == OB_OK && *ndiff) r = OB_DIFFERS;
    return r;
}

static int has_driver(uint32_t dostype)
{
    int i;
    if (bk_rom_has(dostype, SysBase->LibNode.lib_Version)) return 1;   /* this Kickstart's ROM has it */
    for (i = 0; i < g_om.num_fs; i++)
        if ((g_om.fs[i].dos_type & 0xFFFFFF00u) == (dostype & 0xFFFFFF00u)) return 1;
    return 0;
}

int ops_restore_part(const char *drv, uint32_t unit, int index, const char *path, int test,
                     const OpsProgress *pr)
{
    static BkHeader hd;
    static char names[8][8];
    DeviceHandle *h;
    BPTR fh;
    Buf b;
    uint32_t need = 0, dt;
    int r, n = 0, fit, inh = 0, i;
    PartInfo *pi = &g_pi;
    const MountedPart *mp;

    why_clear();
    if ((r = open_backup(path, BK_PART, &hd, &fh)) != OB_OK) return r;
    if (safety_classify(drv, unit, names, 8, &n) == DEV_BOOT) {
        Close(fh); return refused("that partition is on the disk you booted from. Boot from another disk\n"
                                  "(the HDPart floppy will do) to restore it.");
    }
    if (!(h = open_disk(drv, unit))) { Close(fh); return OB_READ; }
    if ((r = part_info(h, drv, unit, index, pi)) != OB_OK ||
        (r = too_far(pi->first, hd.count, 0)) != OB_OK) { Close(fh); dev_close(h); return r; }

    fit = bk_part_fits(&hd, pi->first, pi->count, pi->env, pi->n, &need);
    if (fit != BK_OK) {
        Close(fh); dev_close(h); why_clear();
        if (fit == BK_NO_ENV) why_s("the partition's block size or reserved blocks differ from the backup's.");
        else if (fit == BK_NO_START) why_s("an SFS backup restores only to where it was made: SFS records where on\nthe disk it lives.");
        else {
            why_s("it needs ");
            why_s((hd.env[16] & 0xFFFFFF00u) == 0x50465300u || (hd.env[16] & 0xFFFFFF00u) == 0x50445300u
                  ? "at least " : "exactly ");
            why_u(need); why_s(" blocks; "); why_s(g_om.parts[index].name); why_s(" has "); why_u(pi->count); why_s(".");
        }
        return OB_REFUSED;
    }
    dt = hd.env[0] >= 16u ? hd.env[16] : RDB_DOSTYPE_FFS_INTL;
    if (!has_driver(dt)) {
        Close(fh); dev_close(h);
        return refused("this disk's table has no driver for the backup's filesystem. Copy one\n"
                       "across first (Filesystems..., or FILESYSTEM COPY).");
    }
    if (pi->live[0]) {
        int nm = safety_live_list(&mp);
        for (i = 0; i < nm; i++)
            if (safety_part_conflict(drv, unit, g_om.parts[index].low_cyl, g_om.parts[index].high_cyl, &mp[i], 1, 0) &&
                mp[i].dos_type != dt) {
                Close(fh); dev_close(h);
                return refused("the partition is mounted as another filesystem than the backup's.\n"
                               "Restore it when it isn't mounted (after a reboot without it).");
            }
    }
    if ((r = file_not_on(fh, pi)) != OB_OK) { Close(fh); dev_close(h); return r; }
    if (!file_long_enough(fh, &hd)) { Close(fh); dev_close(h); return short_file(); }
    if (test) { Close(fh); dev_close(h); return OB_OK; }
    if (buf_alloc(&b, chunk_blocks(g_om.parts[index].maxtransfer) * 512u,
                  g_om.parts[index].bufmemtype, g_om.parts[index].mask)) {
        Close(fh); dev_close(h); return refused("not enough memory the controller can reach (BufMemType and Mask).");
    }
    r = file_check(fh, &hd, &b, pr);
    if (r == OB_OK) {
        if (g_om.parts[index].dos_type != dt) {
            RdbPartPatch pp; int changed = 0;
            memset(&pp, 0, sizeof pp);
            pp.set = RDB_PP_DOSTYPE; pp.dos_type = dt;
            if (rdb_patch_part(dev_block_io, h, index, &g_om.parts[index], &pp, 1, &changed) != RDB_OK) {
                why_s("couldn't set the partition's filesystem type."); r = OB_WRITE;
            } else g_om.parts[index].dos_type = dt;
        }
        if (r == OB_OK) {
            if (!inhibit(pi, 1)) r = busy_why("restore");
            else {
                inh = 1;
                r = copy_in(h, pi->first, hd.count, fh, &b, pr, hd.count / 2u, hd.count + hd.count / 2u);
            }
            if (inh) inhibit(pi, 0);
        }
        if (r == OB_OK && !pi->live[0] && !(pi->flags & 2u)) {   /* not if marked "don't mount" */
            /* mount it the way Format mounts a fresh partition; a failure here is only a note */
            if (format_mount_partition(drv, unit, &g_om, index) != FMT_OK) {
                why_clear(); why_s("note: restored, but it couldn't be mounted now; it mounts after a reboot.");
            }
        }
    }
    Close(fh); buf_free(&b); dev_close(h);
    return r;
}

/* ---- MountList ---- */

int ops_mountlist(const char *drv, uint32_t unit, int index, const char *path)
{
    static char text[2048];
    static uint32_t env[BK_ENV_MAX];
    DeviceHandle *h;
    BPTR fh;
    uint32_t n, flags, devflags, pb;
    int r, i, j, len;

    why_clear();
    if (!(h = open_disk(drv, unit))) return OB_READ;
    if ((r = read_om(h)) != OB_OK) { dev_close(h); return r; }
    if (index >= g_om.num_parts) { dev_close(h); return refused("no such partition."); }
    fh = Open((STRPTR)path, MODE_NEWFILE);
    if (!fh) { dev_close(h); why_s("couldn't create "); why_s(path); why_s("."); return OB_FILE; }
    why_clear();
    why_s("/* MountList written by HDPart from the partition table of "); why_s(drv);
    why_s(" unit "); why_u(unit); why_s(" */\n\n");
    r = fwrite_all(fh, g_why, slen(g_why)) ? OB_FILE : OB_OK;
    why_clear();
    for (i = 0; i < g_om.num_parts && r == OB_OK; i++) {
        MlFsInfo fs;
        if (index >= 0 && i != index) continue;
        if (rdb_read_part_env(dev_block_io, h, i, env, BK_ENV_MAX, &n, &flags, &devflags, &pb) != RDB_OK) {
            why_s("couldn't read the settings of "); why_s(g_om.parts[i].name); why_s("."); r = OB_READ; break;
        }
        memset(&fs, 0, sizeof fs);
        for (j = 0; j < g_om.num_fs; j++)
            if (g_om.fs[j].dos_type == g_om.parts[i].dos_type) {
                fs.stack = g_om.fs[j].dn_stack; fs.pri = g_om.fs[j].dn_pri;
                fs.globvec = g_om.fs[j].dn_globalvec; fs.known = 1; break;
            }
        len = ml_entry(text, sizeof text, g_om.parts[i].name, drv, unit, flags, devflags, env, n, &fs);
        if (len < 0 || fwrite_all(fh, text, (uint32_t)len) || fwrite_all(fh, "\n", 1)) r = OB_FILE;
    }
    if (r == OB_FILE && !g_why[0]) why_s("couldn't write the MountList file.");
    Close(fh);
    if (r != OB_OK) DeleteFile((STRPTR)path);
    dev_close(h);
    return r;
}
