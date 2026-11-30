/* HDPart's command line: LIST, SHOW, SET and BOOTPRI.
 * See docs/superpowers/specs/2026-11-28-command-line-design.md.
 *
 * A verb, then AmigaDOS arguments read with ReadArgs against that verb's
 * template. Settings change in place: only the PART block of each partition
 * being changed is written (rdb_patch_part), so fields HDPart does not model
 * survive, and nothing is written when nothing differs. */
#include <exec/types.h>
#include <exec/execbase.h>
#include <dos/dos.h>
#include <dos/rdargs.h>
#include <dos/dosextens.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include "cli.h"
#include "cliutil.h"
#include "presets.h"
#include "rdb.h"
#include "device.h"
#include "discover.h"
#include "safety.h"
#include "fsres.h"
#include "ops.h"
#include "format.h"
#include "fsload.h"
#include "driver.h"
#include "quick.h"
#include "gui.h"

#define RC_SAME    0
#define RC_WRITTEN 5
#define RC_REFUSED 10
#define RC_FAILED  20

/* ---- output ---- */
static BPTR g_out;
static int g_quiet;     /* QUIET: say nothing unless something goes wrong */
static int g_mute;      /* what o_s does right now */
static void o_s(const char *s) { long n = 0; if (g_mute) return; while (s[n]) n++; if (n) Write(g_out, (APTR)s, n); }
static void o_u(uint32_t v)
{
    char b[12]; int i = 11;
    b[i] = 0;
    do { b[--i] = (char)('0' + v % 10u); v /= 10u; } while (v);
    o_s(b + i);
}
static void o_i(int32_t v) { if (v < 0) { o_s("-"); o_u(0u - (uint32_t)v); } else o_u((uint32_t)v); }
static void o_hex(uint32_t v)
{
    static const char hx[] = "0123456789ABCDEF";
    char b[11]; int i;
    b[0] = '0'; b[1] = 'x';
    for (i = 0; i < 8; i++) b[2 + i] = hx[(v >> ((7 - i) * 4)) & 0xF];
    b[10] = 0;
    o_s(b);
}
static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static void o_sp(int n) { while (n-- > 0) o_s(" "); }
static void o_left(const char *s, int w) { o_s(s); o_sp(w - slen(s)); }
static int ulen(uint32_t v) { int n = 1; while (v >= 10u) { v /= 10u; n++; } return n; }
static void o_uright(uint32_t v, int w) { o_sp(w - ulen(v)); o_u(v); }
static void o_iright(int32_t v, int w) { o_sp(w - ulen(v < 0 ? 0u - (uint32_t)v : (uint32_t)v) - (v < 0)); o_i(v); }

static void o_disk(const char *drv, uint32_t unit)
{
    uint32_t id, lun;
    o_s(drv); o_s(" unit "); o_u(unit);
    disc_unit_decode(unit, &id, &lun);
    if (lun || id > 7u) {
        char lab[12];
        disc_unit_label(unit, lab, sizeof(lab));
        o_s(" (ID "); o_s(lab); o_s(")");
    }
}

/* ---- disks and tables ---- */
static RdbModel g_m;                 /* the table last read; static: keep off the stack */
static char     g_m_drv[40];
static uint32_t g_m_unit;
static int      g_m_ok;

static void scopy(char *d, const char *s, int n) { int i; for (i = 0; i < n - 1 && s[i]; i++) d[i] = s[i]; d[i] = 0; }

static int read_table(const char *drv, uint32_t unit)
{
    DeviceHandle *h;
    int r;
    rdb_model_free(&g_m);
    g_m_ok = 0;
    h = dev_open(drv, unit);
    if (!h) return RDB_ERR_IO;
    r = rdb_parse(&g_m, dev_block_io, h);
    dev_close(h);
    if (r != RDB_OK) { rdb_model_free(&g_m); return r; }
    scopy(g_m_drv, drv, sizeof(g_m_drv));
    g_m_unit = unit;
    g_m_ok = 1;
    return RDB_OK;
}

static DiscDisk g_disks[DISC_MAX];
static int g_ndisks = -1;
static int disks(void)
{
    if (g_ndisks < 0) g_ndisks = discover_disks(g_disks, DISC_MAX);
    return g_ndisks;
}

static int drv_eq(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        char x = *a, y = *b;
        if (x >= 'a' && x <= 'z') x -= 32;
        if (y >= 'a' && y <= 'z') y -= 32;
        if (x != y) return 0;
    }
    return *a == 0 && *b == 0;
}
static int disk_wanted(const DiscDisk *d, const char *drv, int32_t unit)
{
    if (drv && !drv_eq(d->driver, drv)) return 0;
    if (unit >= 0 && d->unit != (uint32_t)unit) return 0;
    return 1;
}

#define CANDS_MAX 64
static CliCand g_all[CANDS_MAX];     /* every table on every disk, read once */
static int g_nall = -1;
static CliCand g_one[RDB_MAX_PARTS];  /* one disk's table */

static int add_cands(CliCand *out, int n, int max)
{
    int i;
    for (i = 0; i < g_m.num_parts && n < max; i++, n++) {
        scopy(out[n].driver, g_m_drv, sizeof(out[n].driver));
        out[n].unit = g_m_unit;
        out[n].index = i;
        out[n].low_cyl = g_m.parts[i].low_cyl;
        out[n].high_cyl = g_m.parts[i].high_cyl;
        scopy(out[n].name, g_m.parts[i].name, RDB_NAME_LEN);
    }
    return n;
}

static void gather_all(void)
{
    int i, n;
    if (g_nall >= 0) return;
    g_nall = 0;
    n = disks();
    for (i = 0; i < n; i++) {
        if (g_disks[i].status != DST_RDB && g_disks[i].status != DST_MOUNTED) continue;
        if (read_table(g_disks[i].driver, g_disks[i].unit) != RDB_OK) continue;
        g_nall = add_cands(g_all, g_nall, CANDS_MAX);
    }
}

/* One partition a command acts on. */
typedef struct {
    char         driver[40];
    uint32_t     unit;
    int          index;
    RdbPartition part;          /* as read */
    char         mounted[8];    /* its live DOS name, or "" */
} Target;

/* Find `want`; on success t is filled and g_m holds its disk's table.
   Returns 0, or RC_REFUSED after saying why. */
static int resolve(const char *want, const char *drv, int32_t unit, Target *t)
{
    const MountedPart *mp;
    MountedPart mcopy[1];
    int nm = safety_live_list(&mp), pick = -1, mi = -1, r, nc;
    const CliCand *cands;

    r = cli_pick(want, drv, unit, mp, nm, g_one, 0, &pick, &mi);
    if (mi >= 0) {
        mcopy[0] = mp[mi];
        nc = 0;
        if (read_table(mcopy[0].driver, mcopy[0].unit) == RDB_OK) nc = add_cands(g_one, 0, RDB_MAX_PARTS);
        cands = g_one;
        r = cli_pick(want, drv, unit, mcopy, 1, g_one, nc, &pick, &mi);
    } else {
        gather_all();
        cands = g_all; nc = g_nall;
        r = cli_pick(want, drv, unit, mp, 0, g_all, g_nall, &pick, &mi);
    }
    if (r != CLI_FOUND) g_mute = 0;
    if (r == CLI_NOT_FOUND) {
        o_s("HDPart: no partition named "); o_s(want); o_s(" was found.\n");
        return RC_REFUSED;
    }
    if (r == CLI_MOUNT_NOT_IN_TABLE) {
        o_s("HDPart: "); o_s(want); o_s(" is mounted from "); o_disk(mcopy[0].driver, mcopy[0].unit);
        o_s(",\nbut that disk's partition table has no partition at its cylinders\n"
            "(it may be mounted from a Mountlist). Nothing was changed.\n");
        return RC_REFUSED;
    }
    if (r == CLI_AMBIGUOUS) {
        int i;
        o_s("HDPart: more than one disk has a partition named "); o_s(want); o_s(":\n");
        for (i = 0; i < nc; i++)
            if (cli_name_eq(cands[i].name, want)) { o_s("  "); o_disk(cands[i].driver, cands[i].unit); o_s("\n"); }
        o_s("Add DRIVER= and UNIT= to say which. Nothing was changed.\n");
        return RC_REFUSED;
    }
    scopy(t->driver, cands[pick].driver, sizeof(t->driver));
    t->unit = cands[pick].unit;
    t->index = cands[pick].index;
    if (!g_m_ok || !drv_eq(g_m_drv, t->driver) || g_m_unit != t->unit) {
        if (read_table(t->driver, t->unit) != RDB_OK) {
            g_mute = 0;
            o_s("HDPart: can't read the partition table of "); o_disk(t->driver, t->unit); o_s(".\n");
            return RC_REFUSED;
        }
    }
    if (t->index >= g_m.num_parts) { g_mute = 0; o_s("HDPart: the partition table changed while reading it.\n"); return RC_REFUSED; }
    t->part = g_m.parts[t->index];
    t->mounted[0] = 0;
    nm = safety_live_list(&mp);
    safety_part_conflict(t->driver, t->unit, t->part.low_cyl, t->part.high_cyl, mp, nm, t->mounted);
    return 0;
}

/* Apply pp to t. write 0: dry run. Returns an RDB_* code; *changed set. */
static int patch(const Target *t, const RdbPartPatch *pp, int write, int *changed)
{
    DeviceHandle *h = dev_open(t->driver, t->unit);
    int r;
    *changed = 0;
    if (!h) return RDB_ERR_IO;
    r = rdb_patch_part(dev_block_io, h, t->index, &t->part, pp, write, changed);
    if (write && r == RDB_OK && *changed) dev_update(h);
    dev_close(h);
    return r;
}

static void say_patch_error(const Target *t, int r)
{
    g_mute = 0;
    o_s("HDPart: "); o_s(t->part.name); o_s(": ");
    switch (r) {
        case RDB_ERR_CHANGED: o_s("the partition table changed on disk while HDPart was reading it."); break;
        case RDB_ERR_VERIFY:  o_s("the block read back differs from what was written. Check the disk."); break;
        case RDB_ERR_RANGE:   o_s("its partition block is in a form HDPart won't change."); break;
        case RDB_ERR_BAD_NAME: o_s("that name can't be written."); break;
        default:              o_s("the disk could not be read or written."); break;
    }
    o_s("\n");
}

static void reboot_now(void)
{
    o_s("Rebooting in 5 seconds...\n");
    Delay(250);                       /* let filesystems write out their buffers */
    ColdReboot();
}

/* ---- ReadArgs on the rest of the line ---- */
static char g_line[512];
static struct RDArgs *g_rda;

static int parse(const char *tmpl, LONG *argv, const char *rest)
{
    int n = 0;
    while (rest[n] && rest[n] != '\n' && n < (int)sizeof(g_line) - 2) { g_line[n] = rest[n]; n++; }
    g_line[n++] = '\n'; g_line[n] = 0;
    g_rda = (struct RDArgs *)AllocDosObject(DOS_RDARGS, 0);
    if (!g_rda) return 0;
    g_rda->RDA_Source.CS_Buffer = (UBYTE *)g_line;
    g_rda->RDA_Source.CS_Length = n;
    g_rda->RDA_Source.CS_CurChr = 0;
    g_rda->RDA_Flags |= RDAF_NOPROMPT;
    if (!ReadArgs((STRPTR)tmpl, argv, g_rda)) {
        g_mute = 0;
        PrintFault(IoErr(), (STRPTR)"HDPart");
        FreeDosObject(DOS_RDARGS, g_rda); g_rda = 0;
        return 0;
    }
    return 1;
}
static void parse_done(void)
{
    if (g_rda) { FreeArgs(g_rda); FreeDosObject(DOS_RDARGS, g_rda); g_rda = 0; }
}

/* ---- LIST ---- */
/* What partition p of g_m (on drv/unit) was formatted as: presets_volume_type of its
   first block, or PRESETS_VOL_UNKNOWN when it can't be read. */
static uint32_t volume_type(const char *drv, uint32_t unit, const RdbPartition *p)
{
    static uint8_t blk[512];
    DeviceHandle *h = dev_open(drv, unit);
    int r;
    if (!h) return PRESETS_VOL_UNKNOWN;
    r = dev_read_block(h, p->low_cyl * g_m.cyl_blocks, blk);
    dev_close(h);
    return r ? PRESETS_VOL_UNKNOWN : presets_volume_type(blk);
}

/* "DOS\3 (FFS Intl)", or the bare label for another family. */
static void o_voltype(uint32_t v)
{
    char a[16], b[16];
    if (v == PRESETS_VOL_EMPTY) { o_s("not formatted"); return; }
    if (v == PRESETS_VOL_UNKNOWN) { o_s("unknown"); return; }
    presets_dostype_label(a, v);
    o_s(a);
    if (presets_is_rom_fs(v)) { presets_fs_label(b, v); o_s(" ("); o_s(b); o_s(")"); }
}

static const char T_LIST[] = "DRIVER/K,UNIT/K/N";

static int g_list_check;    /* list_table also reads each volume's own type */
static void list_table(void)
{
    int i;
    o_s("  Name      Filesystem      Start      End      Size  Boot   Pri\n");
    for (i = 0; i < g_m.num_parts; i++) {
        const RdbPartition *p = &g_m.parts[i];
        char fs[16];
        presets_fs_label(fs, p->dos_type);
        o_s("  "); o_left(p->name, 9); o_s(" "); o_left(fs, 12);
        o_uright(p->low_cyl, 8); o_uright(p->high_cyl, 9);
        o_uright(rdb_cyls_to_mb(p->high_cyl - p->low_cyl + 1u, g_m.cyl_blocks, g_m.block_bytes), 7); o_s(" MB");
        o_s(p->bootable ? "  yes " : "  no  ");
        o_iright(p->boot_pri, 5);
        o_s("\n");
        if (g_list_check) {
            uint32_t v = volume_type(g_m_drv, g_m_unit, p);
            if (presets_type_mismatch(p->dos_type, v)) {
                char t[12];
                presets_dostype_label(t, p->dos_type);
                o_s("    ! formatted as "); o_voltype(v); o_s(", but the table says "); o_s(t); o_s("\n");
            }
        }
    }
    if (!g_m.num_parts) o_s("  (no partitions)\n");
}

static int cmd_list(const char *rest)
{
    LONG a[2] = { 0, 0 };
    int n, i, shown = 0;
    const char *drv;
    int32_t unit;
    if (!parse(T_LIST, a, rest)) return RC_REFUSED;
    drv = (const char *)a[0];
    unit = a[1] ? (int32_t)*(LONG *)a[1] : -1;
    n = disks();
    for (i = 0; i < n; i++) {
        const DiscDisk *d = &g_disks[i];
        if (!disk_wanted(d, drv, unit)) continue;
        if (shown++) o_s("\n");
        o_disk(d->driver, d->unit);
        o_s("  "); o_u(d->size_mb); o_s(" MB  ");
        switch (d->status) {
            case DST_NOMEDIA: o_s("no media"); break;
            case DST_BLANK:   o_s("no partition table"); break;
            case DST_RDB:     o_s("partition table"); break;
            case DST_MOUNTED: o_s("mounted"); break;
            default:          o_s("unknown"); break;
        }
        if (d->label[0]) { o_s("  "); o_s(d->label); }
        o_s("\n");
        if (d->status == DST_RDB || d->status == DST_MOUNTED) {
            int r = read_table(d->driver, d->unit);
            if (r == RDB_OK) { g_list_check = 1; list_table(); g_list_check = 0; }
            else if (r != RDB_ERR_NO_RDB && d->status == DST_RDB) o_s("  (the partition table can't be read)\n");
        }
    }
    parse_done();
    if (!shown) { o_s(drv || unit >= 0 ? "HDPart: no such disk.\n" : "(no block devices found)\n"); return drv || unit >= 0 ? RC_REFUSED : RC_SAME; }
    return RC_SAME;
}

/* ---- SHOW ---- */
static const char T_SHOW[] = "PART/A,DRIVER/K,UNIT/K/N";

static void o_preset(int kind, uint32_t v)
{
    const char *nm = presets_name(kind, v);
    o_hex(v);
    if (nm) { o_s(" ("); o_s(nm); o_s(")"); }
}

static int cmd_show(const char *rest)
{
    LONG a[3] = { 0, 0, 0 };
    Target t;
    char fs[16], dt[12];
    const char *bn;
    int rc;
    if (!parse(T_SHOW, a, rest)) return RC_REFUSED;
    rc = resolve((const char *)a[0], (const char *)a[1], a[2] ? (int32_t)*(LONG *)a[2] : -1, &t);
    parse_done();
    if (rc) return rc;
    presets_fs_label(fs, t.part.dos_type);
    presets_dostype_label(dt, t.part.dos_type);
    o_s("Name         "); o_s(t.part.name); o_s("\n");
    o_s("Disk         "); o_disk(t.driver, t.unit); o_s("\n");
    o_s("Filesystem   "); o_s(fs);
    if (presets_is_rom_fs(t.part.dos_type)) { o_s(" ("); o_s(dt); o_s(")"); }
    if (!presets_is_rom_fs(t.part.dos_type))
        o_s(fsres_find_embedded(&g_m, t.part.dos_type) ? " (embedded)" : " (not on this disk)");
    o_s("\n");
    {
        uint32_t v = volume_type(t.driver, t.unit, &t.part);
        o_s("Formatted    "); o_voltype(v); o_s("\n");
        if (presets_type_mismatch(t.part.dos_type, v))
            o_s("             ! that isn't what the table says. FORMAT it, or SET FS= to match.\n");
    }
    o_s("Cylinders    "); o_u(t.part.low_cyl); o_s(" to "); o_u(t.part.high_cyl); o_s("\n");
    o_s("Size         "); o_u(rdb_cyls_to_mb(t.part.high_cyl - t.part.low_cyl + 1u, g_m.cyl_blocks, g_m.block_bytes)); o_s(" MB\n");
    o_s("Bootable     "); o_s(t.part.bootable ? "yes" : "no"); o_s("\n");
    o_s("Boot pri     "); o_i(t.part.boot_pri); o_s("\n");
    o_s("MaxTransfer  "); o_preset(PRESET_MAXT, t.part.maxtransfer); o_s("\n");
    o_s("Mask         "); o_preset(PRESET_MASK, t.part.mask); o_s("\n");
    o_s("Buffers      "); o_u(t.part.num_buffers);
    bn = presets_name(PRESET_BUF, t.part.num_buffers);
    if (bn) { o_s(" ("); o_s(bn); o_s(")"); }
    o_s("\n");
    o_s("Buffer mem   "); o_preset(PRESET_MEM, t.part.bufmemtype); o_s("\n");
    o_s("Mounted      ");
    if (t.mounted[0]) { o_s(t.mounted); o_s(":"); } else o_s("no");
    o_s("\n");
    return RC_SAME;
}

/* ---- SET ---- */
static const char T_SET[] =
    "PART/A,DRIVER/K,UNIT/K/N,NAME/K,FS/K,BOOTABLE/K,BOOTPRI/K,MAXTRANSFER/K,MASK/K,BUFFERS/K,BUFMEM/K,FORCE/S,TEST/S,QUIET/S,REBOOT/S";
enum { S_PART, S_DRIVER, S_UNIT, S_NAME, S_FS, S_BOOTABLE, S_BOOTPRI, S_MAXT, S_MASK, S_BUF, S_MEM, S_FORCE, S_TEST, S_QUIET, S_REBOOT, S_N };

static int refuse(const char *a, const char *b, const char *c)
{
    g_mute = 0;
    o_s("HDPart: "); o_s(a); if (b) o_s(b); if (c) o_s(c); o_s(" Nothing was changed.\n");
    return RC_REFUSED;
}

static int yesno(const char *s, uint8_t *out)
{
    static const char *const yes[] = { "YES", "ON", "1", 0 }, *const no[] = { "NO", "OFF", "0", 0 };
    int i;
    for (i = 0; yes[i]; i++) if (cli_name_eq(s, yes[i])) { *out = 1; return 1; }
    for (i = 0; no[i]; i++) if (cli_name_eq(s, no[i])) { *out = 0; return 1; }
    return 0;
}

/* The settings SET and ADD share, parsed into pp: BOOTABLE, BOOTPRI, MAXTRANSFER,
   MASK, BUFFERS, BUFMEM (each may be 0). Returns 0, or RC_REFUSED after saying why. */
static int settings(const char *bootable, const char *bootpri, const char *maxt, const char *mask,
                    const char *buf, const char *mem, RdbPartPatch *pp)
{
    uint32_t v;
    if (bootable) {
        if (!yesno(bootable, &pp->bootable)) return refuse("BOOTABLE takes YES or NO.", 0, 0);
        pp->set |= RDB_PP_BOOTABLE;
    }
    if (bootpri) {
        int32_t bp;
        if (!cli_parse_int(bootpri, &bp) || bp < -128 || bp > 127) return refuse("BOOTPRI takes a number from -128 to 127.", 0, 0);
        pp->set |= RDB_PP_BOOTPRI; pp->boot_pri = bp;
    }
    if (maxt) {
        if (!presets_parse(PRESET_MAXT, maxt, &v) || !v) return refuse("MAXTRANSFER takes a number, or IDE-SAFE, SCSI or NO-LIMIT.", 0, 0);
        pp->set |= RDB_PP_MAXTRANSFER; pp->maxtransfer = v;
    }
    if (mask) {
        if (!presets_parse(PRESET_MASK, mask, &v)) return refuse("MASK takes a number, or DEFAULT, ZORRO-II-DMA, NO-MASK or LONG-ALIGNED.", 0, 0);
        pp->set |= RDB_PP_MASK; pp->mask = v;
    }
    if (buf) {
        if (!presets_parse(PRESET_BUF, buf, &v) || v < 1u) return refuse("BUFFERS takes a number of 1 or more, or DEFAULT, LOW-MEMORY or MORE-CACHE.", 0, 0);
        pp->set |= RDB_PP_BUFFERS; pp->num_buffers = v;
    }
    if (mem) {
        if (!presets_parse(PRESET_MEM, mem, &v)) return refuse("BUFMEM takes a number, or ANY or CHIP.", 0, 0);
        pp->set |= RDB_PP_BUFMEM; pp->bufmemtype = v;
    }
    return 0;
}

/* Say what changed, one field at a time: "boot priority 0 -> 3". */
static int g_said;
static void said(const char *what)
{
    o_s(g_said++ ? ", " : " "); o_s(what); o_s(" ");
}
static void describe(const RdbPartition *o, const RdbPartPatch *pp)
{
    char a[16], b[16];
    g_said = 0;
    if (pp->set & RDB_PP_NAME) {
        int i, same = slen(o->name) == slen(pp->name);
        for (i = 0; same && o->name[i]; i++) if (o->name[i] != pp->name[i]) same = 0;
        if (!same) { said("name"); o_s(o->name); o_s(" -> "); o_s(pp->name); }
    }
    if ((pp->set & RDB_PP_DOSTYPE) && o->dos_type != pp->dos_type) {
        presets_fs_label(a, o->dos_type); presets_fs_label(b, pp->dos_type);
        said("filesystem"); o_s(a); o_s(" -> "); o_s(b);
    }
    if ((pp->set & RDB_PP_BOOTABLE) && o->bootable != pp->bootable) { said("bootable"); o_s(pp->bootable ? "no -> yes" : "yes -> no"); }
    if ((pp->set & RDB_PP_BOOTPRI) && o->boot_pri != pp->boot_pri) { said("boot priority"); o_i(o->boot_pri); o_s(" -> "); o_i(pp->boot_pri); }
    if ((pp->set & RDB_PP_MAXTRANSFER) && o->maxtransfer != pp->maxtransfer) { said("MaxTransfer"); o_hex(o->maxtransfer); o_s(" -> "); o_hex(pp->maxtransfer); }
    if ((pp->set & RDB_PP_MASK) && o->mask != pp->mask) { said("Mask"); o_hex(o->mask); o_s(" -> "); o_hex(pp->mask); }
    if ((pp->set & RDB_PP_BUFFERS) && o->num_buffers != pp->num_buffers) { said("buffers"); o_u(o->num_buffers); o_s(" -> "); o_u(pp->num_buffers); }
    if ((pp->set & RDB_PP_BUFMEM) && o->bufmemtype != pp->bufmemtype) { said("buffer memory"); o_hex(o->bufmemtype); o_s(" -> "); o_hex(pp->bufmemtype); }
    if (!g_said) o_s(" partition block updated");
}

static int cmd_set(const char *rest)
{
    LONG a[S_N];
    Target t;
    RdbPartPatch pp;
    int rc, i, r, changed;
    uint32_t v;
    for (i = 0; i < S_N; i++) a[i] = 0;
    for (i = 0; i < (int)sizeof(pp); i++) ((char *)&pp)[i] = 0;
    if (!parse(T_SET, a, rest)) return RC_REFUSED;
    g_quiet = g_mute = a[S_QUIET] != 0;
    rc = resolve((const char *)a[S_PART], (const char *)a[S_DRIVER], a[S_UNIT] ? (int32_t)*(LONG *)a[S_UNIT] : -1, &t);
    if (rc) { parse_done(); return rc; }

    if (a[S_NAME]) {
        const char *nm = (const char *)a[S_NAME];
        const MountedPart *mp;
        int nm_n;
        if (!cli_name_ok(nm)) { parse_done(); return refuse("a partition name is 1 to 31 characters, without : / or spaces.", 0, 0); }
        for (i = 0; i < g_m.num_parts; i++)
            if (i != t.index && cli_name_eq(g_m.parts[i].name, nm)) { rc = refuse("another partition on this disk is called ", nm, "."); break; }
        nm_n = safety_live_list(&mp);
        for (i = 0; !rc && i < nm_n; i++)
            if (cli_name_eq(mp[i].name, nm) && !(t.mounted[0] && cli_name_eq(mp[i].name, t.mounted)))
                rc = refuse("a mounted device is already called ", nm, ".");
        if (rc) { parse_done(); return rc; }
        pp.set |= RDB_PP_NAME;
        scopy(pp.name, nm, RDB_NAME_LEN);
    }
    if (a[S_FS]) {
        if (!presets_parse_fs((const char *)a[S_FS], &v)) { parse_done(); return refuse("unknown filesystem ", (const char *)a[S_FS], ". Use e.g. FFS-INTL, OFS, PFS3 or 0x444F5303."); }
        if (!a[S_FORCE] && !presets_is_rom_fs(v) && !fsres_find_embedded(&g_m, v)) {
            char dl[12]; presets_dostype_label(dl, v);
            parse_done();
            return refuse("there's no ", dl, " handler on this disk. Add it in the window's\nFilesystems dialog first, or add FORCE.");
        }
        if (!a[S_FORCE] && t.mounted[0] && v != t.part.dos_type) {
            parse_done();
            return refuse(t.part.name, " is mounted: with a new filesystem type its volume can't be\nread until it's formatted again. Add FORCE to change it anyway.", 0);
        }
        pp.set |= RDB_PP_DOSTYPE; pp.dos_type = v;
    }
    rc = settings((const char *)a[S_BOOTABLE], (const char *)a[S_BOOTPRI], (const char *)a[S_MAXT],
                  (const char *)a[S_MASK], (const char *)a[S_BUF], (const char *)a[S_MEM], &pp);
    if (rc) { parse_done(); return rc; }
    if (!pp.set) { parse_done(); return refuse("nothing to set. Try HDPart SET ? for the options.", 0, 0); }

    r = patch(&t, &pp, !a[S_TEST], &changed);
    if (r != RDB_OK) { say_patch_error(&t, r); parse_done(); return (r == RDB_ERR_VERIFY || r == RDB_ERR_IO) ? RC_FAILED : RC_REFUSED; }
    o_s(t.part.name); o_s(":");
    if (!changed) { o_s(" already set, nothing written.\n"); parse_done(); return RC_SAME; }
    if (a[S_TEST]) o_s(" would change:");
    describe(&t.part, &pp);
    if (a[S_TEST]) { o_s(".\nTEST: nothing was written.\n"); parse_done(); return RC_WRITTEN; }
    o_s(".\nWritten. It takes effect after a reboot.\n");
    if (a[S_REBOOT]) { parse_done(); reboot_now(); }
    parse_done();
    return RC_WRITTEN;
}

/* ---- BOOTPRI ---- */
static const char T_BOOTPRI[] = "PAIRS/M/A,DRIVER/K,UNIT/K/N,TEST/S,QUIET/S,REBOOT/S";
#define BP_MAX 16

static Target g_bt[BP_MAX];          /* static: Target holds a full RdbPartition */

static int cmd_bootpri(const char *rest)
{
    LONG a[6] = { 0, 0, 0, 0, 0, 0 };
    char **pairs;
    int32_t pri[BP_MAX], ver[BP_MAX];
    int changed[BP_MAX];
    int at_mode = -1;                /* -1 not known yet, 0 NAME=PRI, 1 NAME@KICKSTART */
    int n = 0, i, k, r, rc = 0, wrote = 0;
    const char *drv;
    int32_t unit;
    if (!parse(T_BOOTPRI, a, rest)) return RC_REFUSED;
    g_quiet = g_mute = a[4] != 0;
    pairs = (char **)a[0];
    drv = (const char *)a[1];
    unit = a[2] ? (int32_t)*(LONG *)a[2] : -1;

    /* find and check everything before writing anything. ReadArgs splits
       DH0=2 at the '=', so a pair arrives as one item ("DH0=2") or as a name
       followed by its number ("DH0", "2"). */
    for (i = 0; pairs && pairs[i]; i++) {
        char nm[RDB_NAME_LEN];
        int j, has_eq = 0;
        if (n >= BP_MAX) { parse_done(); return refuse("at most 16 partitions at a time.", 0, 0); }
        for (j = 0; pairs[i][j]; j++) if (pairs[i][j] == '=') has_eq = 1;
        for (j = 0; pairs[i][j]; j++) if (pairs[i][j] == '@') has_eq = 2;
        if (at_mode >= 0 && at_mode != (has_eq == 2)) {
            parse_done(); return refuse("use either NAME=PRIORITY or NAME@KICKSTART, not both.", 0, 0);
        }
        at_mode = has_eq == 2;
        if (has_eq == 2) {
            if (!cli_parse_at(pairs[i], nm, sizeof(nm), &ver[n])) {
                parse_done(); return refuse("expected NAME@KICKSTART, like DH1@3.1 or DH1@40, not ", pairs[i], ".");
            }
            pri[n] = 0;
        } else if (has_eq) {
            if (!cli_parse_pair(pairs[i], nm, sizeof(nm), &pri[n])) { parse_done(); return refuse("expected NAME=PRIORITY, like DH0=2, not ", pairs[i], "."); }
        } else {
            for (j = 0; pairs[i][j] && j < RDB_NAME_LEN - 1; j++) nm[j] = pairs[i][j];
            nm[j] = 0;
            if (j && nm[j - 1] == ':') nm[j - 1] = 0;
            if (!pairs[i + 1] || !cli_parse_int(pairs[i + 1], &pri[n])) { parse_done(); return refuse("expected NAME=PRIORITY, like DH0=2, after ", pairs[i], "."); }
            i++;
        }
        if (!at_mode && (pri[n] < -128 || pri[n] > 127)) { parse_done(); return refuse("a boot priority is from -128 to 127, for ", nm, "."); }
        rc = resolve(nm, drv, unit, &g_bt[n]);
        if (rc) { parse_done(); o_s("Nothing was changed.\n"); return rc; }
        for (k = 0; k < n; k++)
            if (drv_eq(g_bt[k].driver, g_bt[n].driver) && g_bt[k].unit == g_bt[n].unit && g_bt[k].index == g_bt[n].index) {
                parse_done(); return refuse(g_bt[n].part.name, " is named twice.", 0);
            }
        n++;
    }
    /* NAME@KICKSTART: the partition for the running Kickstart gets 2, the rest 0 */
    if (at_mode == 1) {
        int32_t running = (int32_t)SysBase->LibNode.lib_Version;
        int win = cli_pick_version(ver, n, running);
        if (win == -1) {
            g_mute = 0;
            o_s("HDPart: Kickstart "); o_u((uint32_t)running);
            o_s(" is running, and every partition named is for a newer one. Nothing was changed.\n");
            parse_done(); return RC_REFUSED;
        }
        if (win == -2) { parse_done(); return refuse("two partitions are for the same Kickstart.", 0, 0); }
        for (i = 0; i < n; i++) pri[i] = i == win ? 2 : 0;
        o_s("Kickstart "); o_u((uint32_t)running); o_s(" is running: "); o_s(g_bt[win].part.name); o_s(" should boot.\n");
    }
    for (i = 0; i < n; i++) {
        RdbPartPatch pp;
        for (k = 0; k < (int)sizeof(pp); k++) ((char *)&pp)[k] = 0;
        pp.set = RDB_PP_BOOTPRI; pp.boot_pri = pri[i];
        r = patch(&g_bt[i], &pp, 0, &changed[i]);
        if (r != RDB_OK) { say_patch_error(&g_bt[i], r); parse_done(); o_s("Nothing was changed.\n"); return RC_REFUSED; }
    }
    /* write */
    for (i = 0; i < n; i++) {
        RdbPartPatch pp;
        int ch;
        o_s(g_bt[i].part.name); o_s(": ");
        if (!changed[i]) {
            o_s("boot priority already "); o_i(pri[i]); o_s(".\n");
        } else if (a[3]) {
            o_s("would change boot priority "); o_i(g_bt[i].part.boot_pri); o_s(" -> "); o_i(pri[i]); o_s(".\n");
            wrote++;
        } else {
            for (k = 0; k < (int)sizeof(pp); k++) ((char *)&pp)[k] = 0;
            pp.set = RDB_PP_BOOTPRI; pp.boot_pri = pri[i];
            r = patch(&g_bt[i], &pp, 1, &ch);
            if (r != RDB_OK) {
                say_patch_error(&g_bt[i], r);
                o_s("Written before this: "); o_u((uint32_t)wrote); o_s(" partition(s). Not written: the rest.\n");
                parse_done();
                return RC_FAILED;
            }
            o_s("boot priority "); o_i(g_bt[i].part.boot_pri); o_s(" -> "); o_i(pri[i]); o_s(".\n");
            wrote++;
        }
        if (!g_bt[i].part.bootable) {
            o_s("  "); o_s(g_bt[i].part.name); o_s(" isn't bootable, so its boot priority has no effect.\n");
            o_s("  HDPart SET "); o_s(g_bt[i].part.name); o_s(" BOOTABLE=YES makes it bootable.\n");
        }
    }
    if (!wrote) { parse_done(); return RC_SAME; }
    if (a[3]) { o_s("TEST: nothing was written.\n"); parse_done(); return RC_WRITTEN; }
    o_s("Written. It takes effect after a reboot.\n");
    if (a[5]) { parse_done(); reboot_now(); }
    parse_done();
    return RC_WRITTEN;
}

/* ==== Release 2: commands that change the layout ====
   Each reads the disk's table into g_m, changes it the way the window does, and
   writes it with ops_write_verified, the window's own Save path. Writing needs
   FORCE; TEST shows the result instead. The disk you booted from is refused, and
   so is a mounted partition that would be removed, moved or resized. */

/* Refuse the disk the system booted from. Returns 0 or RC_REFUSED. */
static int not_boot_disk(const char *drv, uint32_t unit)
{
    static char names[8][8];
    int n = 0;
    if (safety_classify(drv, unit, names, 8, &n) != DEV_BOOT) return 0;
    g_mute = 0;
    o_s("HDPart: you booted from "); o_disk(drv, unit);
    o_s(". Changing its partition layout\nfrom the command line is refused. Use the window, "
        "or boot from another disk.\nNothing was changed.\n");
    return RC_REFUSED;
}

/* Refuse a partition that is mounted. Returns 0 or RC_REFUSED. */
static int not_mounted(const char *drv, uint32_t unit, const RdbPartition *p, const char *doing)
{
    char live[8];
    if (!safety_partition_mounted(drv, unit, p->low_cyl, p->high_cyl, live)) return 0;
    g_mute = 0;
    o_s("HDPart: "); o_s(p->name); o_s(" is mounted as "); o_s(live); o_s(":, so it can't be ");
    o_s(doing); o_s(" from the\ncommand line. Use the window, or boot without it. Nothing was changed.\n");
    return RC_REFUSED;
}

/* Read a disk's table into g_m. A disk with no table gets an empty one from its
   geometry when blank_ok, as the window does. Returns 0 or RC_REFUSED. */
static int disk_model(const char *drv, uint32_t unit, int blank_ok)
{
    int r = read_table(drv, unit);
    if (r == RDB_OK) return 0;
    if (r == RDB_ERR_NO_RDB && blank_ok) {
        static DeviceInfo geo;
        DeviceHandle *h = dev_open(drv, unit);
        if (h) {
            geo.has_media = 0;
            dev_geometry(h, &geo);
            dev_close(h);
            if (geo.has_media && geo.cylinders > 0) {
                rdb_model_free(&g_m);
                rdb_init_model(&g_m, geo.cylinders, geo.heads, geo.sectors);
                scopy(g_m_drv, drv, sizeof(g_m_drv));
                g_m_unit = unit;
                g_m_ok = 1;
                return 0;
            }
        }
        g_mute = 0;
        o_s("HDPart: "); o_disk(drv, unit); o_s(" has no media, or no geometry.\n");
        return RC_REFUSED;
    }
    g_mute = 0;
    o_s("HDPart: "); o_disk(drv, unit);
    o_s(r == RDB_ERR_NO_RDB ? " has no partition table. HDPart INIT makes one.\n"
                            : ": its partition table can't be read.\n");
    return RC_REFUSED;
}

/* Write g_m to the disk, or with TEST show it. Returns the DOS return code. */
static int write_layout(const char *drv, uint32_t unit, int force, int test)
{
    int wv;
    g_m.setup_pending = 0;          /* edited by hand now, as the window's Save does */
    if (rdb_validate(&g_m) != RDB_OK) return refuse("the new layout isn't valid.", 0, 0);
    if (test) {
        o_s("TEST: "); o_disk(drv, unit); o_s(" would get this table, but nothing was written:\n");
        list_table();
        return RC_WRITTEN;
    }
    if (!force) return refuse("this rewrites the partition table: add FORCE to go ahead, or TEST to see the result.", 0, 0);
    wv = ops_write_verified(drv, unit, &g_m, 0);
    if (wv == WV_OK) {
        o_s("Written and verified: "); o_disk(drv, unit); o_s("\n");
        list_table();
        return RC_WRITTEN;
    }
    g_mute = 0;
    if (wv == WV_NO_DEVICE) { o_s("HDPart: could not open the device. Nothing was written.\n"); return RC_REFUSED; }
    if (wv == WV_NO_SPACE) { o_s("HDPart: the embedded filesystems don't fit the reserved area. Nothing was written.\n"); return RC_REFUSED; }
    o_s("HDPart: WRITE FAILED or the table read back differs. The disk's table may be inconsistent.\n");
    return RC_FAILED;
}

/* Lowest DH<n> not in this table and not mounted anywhere. */
static void auto_name(char *out)
{
    const MountedPart *mp;
    int nm = safety_live_list(&mp), n, i, taken;
    for (n = 0; n < 100; n++) {
        int p = 0;
        out[p++] = 'D'; out[p++] = 'H';
        if (n >= 10) out[p++] = (char)('0' + n / 10);
        out[p++] = (char)('0' + n % 10);
        out[p] = 0;
        taken = 0;
        for (i = 0; i < g_m.num_parts && !taken; i++) taken = cli_name_eq(g_m.parts[i].name, out);
        for (i = 0; i < nm && !taken; i++) taken = cli_name_eq(mp[i].name, out);
        if (!taken) return;
    }
}

/* A name for a new or renamed partition: valid, and not used in this table or by
   a mounted device. Returns 0 or RC_REFUSED. */
static int name_free(const char *nm, int skip)
{
    const MountedPart *mp;
    int nm_n, i;
    if (!cli_name_ok(nm)) return refuse("a partition name is 1 to 31 characters, without : / or spaces.", 0, 0);
    for (i = 0; i < g_m.num_parts; i++)
        if (i != skip && cli_name_eq(g_m.parts[i].name, nm)) return refuse("another partition on this disk is called ", nm, ".");
    nm_n = safety_live_list(&mp);
    for (i = 0; i < nm_n; i++)
        if (cli_name_eq(mp[i].name, nm)) return refuse("a mounted device is already called ", nm, ".");
    return 0;
}

/* A filesystem for a new partition: ROM, or embedded on this disk. */
static int fs_usable(const char *s, uint32_t *dt)
{
    if (!presets_parse_fs(s, dt)) return refuse("unknown filesystem ", s, ". Use e.g. FFS-INTL, OFS, PFS3 or 0x444F5303.");
    if (!presets_is_rom_fs(*dt) && !fsres_find_embedded(&g_m, *dt)) {
        char dl[12]; presets_dostype_label(dl, *dt);
        return refuse("there's no ", dl, " handler on this disk. Add it first with HDPart FILESYSTEM ADD.");
    }
    return 0;
}

static void apply_settings(RdbPartition *p, const RdbPartPatch *pp)
{
    if (pp->set & RDB_PP_BOOTABLE)    { p->bootable = pp->bootable; p->flags = (p->flags & ~RDB_PBFF_BOOTABLE) | (pp->bootable ? RDB_PBFF_BOOTABLE : 0u); }
    if (pp->set & RDB_PP_BOOTPRI)     p->boot_pri = pp->boot_pri;
    if (pp->set & RDB_PP_MAXTRANSFER) p->maxtransfer = pp->maxtransfer;
    if (pp->set & RDB_PP_MASK)        p->mask = pp->mask;
    if (pp->set & RDB_PP_BUFFERS)     p->num_buffers = pp->num_buffers;
    if (pp->set & RDB_PP_BUFMEM)      p->bufmemtype = pp->bufmemtype;
}

static int32_t opt_unit(LONG a) { return a ? (int32_t)*(LONG *)a : -1; }

/* ---- INIT ---- */
static const char T_INIT[] = "DRIVER/A/K,UNIT/A/K/N,FORCE/S,TEST/S";

static int cmd_init(const char *rest)
{
    LONG a[4] = { 0, 0, 0, 0 };
    static DeviceInfo geo;
    const char *drv;
    uint32_t unit;
    DeviceHandle *h;
    int rc, i;
    if (!parse(T_INIT, a, rest)) return RC_REFUSED;
    drv = (const char *)a[0]; unit = (uint32_t)*(LONG *)a[1];
    rc = not_boot_disk(drv, unit);
    if (!rc && read_table(drv, unit) == RDB_OK)
        for (i = 0; i < g_m.num_parts && !rc; i++) rc = not_mounted(drv, unit, &g_m.parts[i], "erased");
    if (rc) { parse_done(); return rc; }
    h = dev_open(drv, unit);
    geo.has_media = 0;
    if (h) { dev_geometry(h, &geo); dev_close(h); }
    if (!h || !geo.has_media || !geo.cylinders) { parse_done(); return refuse("that disk has no media, or no geometry.", 0, 0); }
    rdb_model_free(&g_m);
    rdb_init_model(&g_m, geo.cylinders, geo.heads, geo.sectors);
    scopy(g_m_drv, drv, sizeof(g_m_drv)); g_m_unit = unit; g_m_ok = 1;
    rc = write_layout(drv, unit, a[2] != 0, a[3] != 0);
    parse_done();
    return rc;
}

/* ---- ADD ---- */
static const char T_ADD[] =
    "DRIVER/A/K,UNIT/A/K/N,NAME/K,SIZE/K,FS/K,BOOTABLE/K,BOOTPRI/K,MAXTRANSFER/K,MASK/K,BUFFERS/K,BUFMEM/K,FORCE/S,TEST/S";
enum { A_DRIVER, A_UNIT, A_NAME, A_SIZE, A_FS, A_BOOTABLE, A_BOOTPRI, A_MAXT, A_MASK, A_BUF, A_MEM, A_FORCE, A_TEST, A_N };

static int cmd_add(const char *rest)
{
    LONG a[A_N];
    RdbPartPatch pp;
    char name[RDB_NAME_LEN];
    const char *drv;
    uint32_t unit, gs, ge, dt = RDB_DOSTYPE_FFS_INTL;
    int rc, i, idx;
    for (i = 0; i < A_N; i++) a[i] = 0;
    for (i = 0; i < (int)sizeof(pp); i++) ((char *)&pp)[i] = 0;
    if (!parse(T_ADD, a, rest)) return RC_REFUSED;
    drv = (const char *)a[A_DRIVER]; unit = (uint32_t)*(LONG *)a[A_UNIT];
    rc = not_boot_disk(drv, unit);
    if (!rc) rc = disk_model(drv, unit, 1);
    if (!rc && !rdb_largest_free_gap(&g_m, &gs, &ge)) rc = refuse("there's no free space on that disk.", 0, 0);
    if (!rc) {
        if (a[A_NAME]) { scopy(name, (const char *)a[A_NAME], sizeof(name)); rc = name_free(name, -1); }
        else auto_name(name);
    }
    if (!rc && a[A_FS]) rc = fs_usable((const char *)a[A_FS], &dt);
    if (!rc) rc = settings((const char *)a[A_BOOTABLE], (const char *)a[A_BOOTPRI], (const char *)a[A_MAXT],
                           (const char *)a[A_MASK], (const char *)a[A_BUF], (const char *)a[A_MEM], &pp);
    if (rc) { parse_done(); return rc; }
    if (a[A_SIZE]) {
        int32_t mb;
        if (!cli_parse_int((const char *)a[A_SIZE], &mb) || mb < 1) { parse_done(); return refuse("SIZE takes a number of MB, 1 or more.", 0, 0); }
        idx = rdb_add_partition_at(&g_m, name, gs, (uint32_t)mb, dt);
        if (idx >= 0 && g_m.parts[idx].high_cyl > ge) { rdb_delete_partition(&g_m, idx); idx = RDB_ERR_NO_SPACE; }
        if (idx < 0) {
            g_mute = 0;
            o_s("HDPart: "); o_u((uint32_t)mb); o_s(" MB doesn't fit: the largest free space is ");
            o_u(rdb_cyls_to_mb(ge - gs + 1u, g_m.cyl_blocks, g_m.block_bytes));
            o_s(" MB. Nothing was changed.\n");
            parse_done(); return RC_REFUSED;
        }
    } else {
        idx = rdb_add_partition_cyl(&g_m, name, gs, ge, dt);
        if (idx < 0) { parse_done(); return refuse("the partition could not be added.", 0, 0); }
    }
    apply_settings(&g_m.parts[idx], &pp);
    rc = write_layout(drv, unit, a[A_FORCE] != 0, a[A_TEST] != 0);
    if (rc == RC_WRITTEN && !a[A_TEST]) { o_s("Format it with HDPart FORMAT "); o_s(name); o_s(" FORCE.\n"); }
    parse_done();
    return rc;
}

/* ---- DELETE ---- */
static const char T_DELETE[] = "PART/A,DRIVER/K,UNIT/K/N,FORCE/S,TEST/S";

static int cmd_delete(const char *rest)
{
    LONG a[5] = { 0, 0, 0, 0, 0 };
    Target t;
    int rc;
    if (!parse(T_DELETE, a, rest)) return RC_REFUSED;
    rc = resolve((const char *)a[0], (const char *)a[1], opt_unit(a[2]), &t);
    if (!rc) rc = not_boot_disk(t.driver, t.unit);
    if (!rc) rc = not_mounted(t.driver, t.unit, &t.part, "deleted");
    if (!rc) {
        rdb_delete_partition(&g_m, t.index);
        rc = write_layout(t.driver, t.unit, a[3] != 0, a[4] != 0);
    }
    parse_done();
    return rc;
}

/* ---- RESIZE ---- */
static const char T_RESIZE[] = "PART/A,SIZE/A,DRIVER/K,UNIT/K/N,START/S,FORCE/S,TEST/S";

static int cmd_resize(const char *rest)
{
    LONG a[7] = { 0, 0, 0, 0, 0, 0, 0 };
    Target t;
    int32_t mb;
    uint32_t lo, hi, cur, maxc, cyls, nl, nh;
    int rc;
    if (!parse(T_RESIZE, a, rest)) return RC_REFUSED;
    if (!cli_parse_int((const char *)a[1], &mb) || mb < 1) { parse_done(); return refuse("SIZE takes a number of MB, 1 or more.", 0, 0); }
    rc = resolve((const char *)a[0], (const char *)a[2], opt_unit(a[3]), &t);
    if (!rc) rc = not_boot_disk(t.driver, t.unit);
    if (!rc) rc = not_mounted(t.driver, t.unit, &t.part, "resized");
    if (rc) { parse_done(); return rc; }
    lo = t.part.low_cyl; hi = t.part.high_cyl; cur = hi - lo + 1u;
    /* as the Resize dialog: the end edge moves into the gap after it, or with
       START the start edge moves into the gap before it */
    maxc = a[4] ? hi - rdb_gap_start_before(&g_m, t.index) + 1u : rdb_gap_end_after(&g_m, t.index) - lo;
    cyls = rdb_resize_cyls((uint32_t)mb, cur, maxc, g_m.cyl_blocks, g_m.block_bytes);
    if (a[4]) { nh = hi; nl = hi - cyls + 1u; } else { nl = lo; nh = lo + cyls - 1u; }
    if (nl == lo && nh == hi) {
        o_s(t.part.name); o_s(": already that size, nothing written.\n");
        parse_done(); return RC_SAME;
    }
    if (rdb_resize_cyl(&g_m, t.index, nl, nh) != RDB_OK) { parse_done(); return refuse("it can't be resized to that.", 0, 0); }
    rc = write_layout(t.driver, t.unit, a[5] != 0, a[6] != 0);
    if (rc == RC_WRITTEN) { o_s("Its data is lost: format "); o_s(t.part.name); o_s(" before using it.\n"); }
    parse_done();
    return rc;
}

/* ---- SPLIT ---- */
static const char T_SPLIT[] = "DRIVER/A/K,UNIT/A/K/N,COUNT/A/N,FS/K,FORCE/S,TEST/S";

static int cmd_split(const char *rest)
{
    LONG a[6] = { 0, 0, 0, 0, 0, 0 };
    const char *drv;
    uint32_t unit, gs, ge, dt = RDB_DOSTYPE_FFS_INTL;
    int32_t count;
    int rc, r;
    if (!parse(T_SPLIT, a, rest)) return RC_REFUSED;
    drv = (const char *)a[0]; unit = (uint32_t)*(LONG *)a[1]; count = (int32_t)*(LONG *)a[2];
    rc = not_boot_disk(drv, unit);
    if (!rc) rc = disk_model(drv, unit, 1);
    if (!rc && (count < 1 || count > RDB_MAX_PARTS)) rc = refuse("COUNT takes a number from 1 to 16.", 0, 0);
    if (!rc && !rdb_largest_free_gap(&g_m, &gs, &ge)) rc = refuse("there's no free space on that disk.", 0, 0);
    if (!rc && a[3]) rc = fs_usable((const char *)a[3], &dt);
    if (rc) { parse_done(); return rc; }
    r = rdb_split_range(&g_m, gs, ge, (int)count, dt);
    if (r != RDB_OK) {
        parse_done();
        return refuse(r == RDB_ERR_TOO_MANY ? "that would be more than 16 partitions." : "the free space is too small for that many.", 0, 0);
    }
    rc = write_layout(drv, unit, a[4] != 0, a[5] != 0);
    parse_done();
    return rc;
}

/* ---- FORMAT ---- */
static const char T_FORMAT[] = "PART/A,NAME/K,DRIVER/K,UNIT/K/N,FORCE/S,TEST/S";

static int cmd_format(const char *rest)
{
    LONG a[6] = { 0, 0, 0, 0, 0, 0 };
    Target t;
    const char *vol;
    int rc, i;
    if (!parse(T_FORMAT, a, rest)) return RC_REFUSED;
    rc = resolve((const char *)a[0], (const char *)a[2], opt_unit(a[3]), &t);
    if (!rc) {
        static char names[8][8];
        int n = 0;
        if (safety_classify(t.driver, t.unit, names, 8, &n) == DEV_BOOT)
            rc = refuse("you booted from this disk: formatting it now would corrupt the running\nsystem. Boot from another disk to format this one.", 0, 0);
    }
    if (rc) { parse_done(); return rc; }
    vol = a[1] ? (const char *)a[1] : t.part.name;
    for (i = 0; vol[i]; i++) if (vol[i] == ':' || vol[i] == '/') break;
    if (!vol[0] || vol[i] || i > 30) { parse_done(); return refuse("a volume name is 1 to 30 characters, without : or /.", 0, 0); }
    o_s(t.part.name); o_s(": ");
    if (t.mounted[0]) { o_s("mounted as "); o_s(t.mounted); o_s(":, its volume is reformatted. "); }
    o_s("All data on it is lost.\n");
    if (a[5]) { o_s("TEST: it would be formatted as "); o_s(vol); o_s(". Nothing was written.\n"); parse_done(); return RC_WRITTEN; }
    if (!a[4]) { parse_done(); return refuse("add FORCE to format it.", 0, 0); }
    switch (format_partition(t.driver, t.unit, &g_m, t.index, vol)) {
        case FMT_OK:
            o_s("Formatted "); o_s(t.part.name); o_s(": as "); o_s(vol); o_s(".\n");
            rc = RC_WRITTEN; break;
        case FMT_ERR_NO_HANDLER:
            rc = refuse("no filesystem handler for this type. Add it with HDPart FILESYSTEM ADD first.", 0, 0); break;
        default:
            g_mute = 0;
            o_s("HDPart: could not format the partition.\n");
            rc = RC_FAILED; break;
    }
    parse_done();
    return rc;
}

/* ---- FILESYSTEM ---- */
static const char T_FS[] = "ACTION/A,DRIVER/A/K,UNIT/A/K/N,FILE/K,DOSTYPE/K,FROMDRIVER/K,FROMUNIT/K/N,FORCE/S,TEST/S";
enum { F_ACTION, F_DRIVER, F_UNIT, F_FILE, F_DOSTYPE, F_FROMDRV, F_FROMUNIT, F_FORCE, F_TEST, F_N };
static RdbFileSys g_newfs;                  /* static: holds a whole handler */

static void list_fs(void)
{
    int i;
    if (!g_m.num_fs) { o_s("  (no embedded filesystems)\n"); return; }
    for (i = 0; i < g_m.num_fs; i++) {
        const RdbFileSys *f = &g_m.fs[i];
        char dl[12];
        int k, used = 0;
        presets_dostype_label(dl, f->dos_type);
        for (k = 0; k < g_m.num_parts; k++) if (g_m.parts[k].dos_type == f->dos_type) used++;
        o_s("  "); o_left(dl, 8); o_s(" v"); o_u(f->version >> 16); o_s("."); o_u(f->version & 0xFFFFu);
        o_s("  "); o_u(f->seg_len); o_s(" bytes  used by "); o_u((uint32_t)used); o_s(" partition(s)");
        if (f->name[0]) { o_s("  "); o_s(f->name); }
        o_s("\n");
    }
}

/* Put g_newfs into g_m, replacing one of the same DosType. g_m owns it after. */
static int fs_take(void)
{
    int i;
    for (i = 0; i < g_m.num_fs; i++)
        if (g_m.fs[i].dos_type == g_newfs.dos_type) {
            if (g_m.fs[i].seg_data) rdb_seg_free(g_m.fs[i].seg_data);
            g_m.fs[i] = g_newfs;
            g_newfs.seg_data = 0;
            return 1;
        }
    if (g_m.num_fs >= RDB_MAX_FS) return 0;
    g_m.fs[g_m.num_fs++] = g_newfs;
    g_newfs.seg_data = 0;
    return 1;
}

static int cmd_filesystem(const char *rest)
{
    LONG a[F_N];
    const char *act, *drv;
    uint32_t unit, dt = 0;
    int rc, i;
    for (i = 0; i < F_N; i++) a[i] = 0;
    if (!parse(T_FS, a, rest)) return RC_REFUSED;
    act = (const char *)a[F_ACTION]; drv = (const char *)a[F_DRIVER]; unit = (uint32_t)*(LONG *)a[F_UNIT];
    if (a[F_DOSTYPE] && !presets_parse_fs((const char *)a[F_DOSTYPE], &dt)) {
        parse_done(); return refuse("unknown DOSTYPE ", (const char *)a[F_DOSTYPE], ". Use e.g. PFS3, SFS0 or 0x50465303.");
    }
    if (cli_name_eq(act, "LIST")) {
        rc = disk_model(drv, unit, 0);
        if (!rc) { o_disk(drv, unit); o_s(":\n"); list_fs(); }
        parse_done();
        return rc;
    }
    if (!cli_name_eq(act, "ADD") && !cli_name_eq(act, "COPY") && !cli_name_eq(act, "REMOVE")) {
        parse_done(); return refuse("FILESYSTEM takes LIST, ADD, COPY or REMOVE, not ", act, ".");
    }
    rc = not_boot_disk(drv, unit);
    if (!rc) rc = disk_model(drv, unit, 1);
    if (rc) { parse_done(); return rc; }

    if (cli_name_eq(act, "REMOVE")) {
        int k;
        if (!a[F_DOSTYPE]) { parse_done(); return refuse("say which with DOSTYPE=.", 0, 0); }
        for (i = 0; i < g_m.num_fs && g_m.fs[i].dos_type != dt; i++) ;
        if (i >= g_m.num_fs) { parse_done(); return refuse("no filesystem of that DosType is embedded on this disk.", 0, 0); }
        for (k = 0; k < g_m.num_parts; k++)
            if (g_m.parts[k].dos_type == dt) { parse_done(); return refuse(g_m.parts[k].name, " uses that filesystem: change it first.", 0); }
        if (g_m.fs[i].seg_data) rdb_seg_free(g_m.fs[i].seg_data);
        for (k = i; k + 1 < g_m.num_fs; k++) g_m.fs[k] = g_m.fs[k + 1];
        g_m.num_fs--;
        g_m.fs[g_m.num_fs].seg_data = 0;
    } else {
        int r;
        for (i = 0; i < (int)sizeof(g_newfs); i++) ((char *)&g_newfs)[i] = 0;
        if (cli_name_eq(act, "ADD")) {
            if (!a[F_FILE]) { parse_done(); return refuse("say which file with FILE=.", 0, 0); }
            r = fsload_from_file((const char *)a[F_FILE], &g_newfs);
            if (r == FSL_OK && dt) g_newfs.dos_type = dt;
        } else {
            if (!a[F_FROMDRV] || !a[F_FROMUNIT]) { parse_done(); return refuse("say which disk to copy from with FROMDRIVER= and FROMUNIT=.", 0, 0); }
            r = FSL_ENOFS;
            for (i = 0; i < RDB_MAX_FS; i++) {
                r = fsload_from_disk((const char *)a[F_FROMDRV], (uint32_t)*(LONG *)a[F_FROMUNIT], i, &g_newfs);
                if (r != FSL_OK) break;
                if (!dt || g_newfs.dos_type == dt) break;
                if (g_newfs.seg_data) { rdb_seg_free(g_newfs.seg_data); g_newfs.seg_data = 0; }
                r = FSL_ENOFS;
            }
        }
        if (r != FSL_OK) {
            if (g_newfs.seg_data) { rdb_seg_free(g_newfs.seg_data); g_newfs.seg_data = 0; }
            parse_done(); return refuse(fsl_err_text(r), 0, 0);
        }
        if (!fs_take()) { rdb_seg_free(g_newfs.seg_data); g_newfs.seg_data = 0; parse_done(); return refuse(fsl_err_text(FSL_EFULL), 0, 0); }
    }
    rc = write_layout(drv, unit, a[F_FORCE] != 0, a[F_TEST] != 0);
    if (rc == RC_WRITTEN) list_fs();
    parse_done();
    return rc;
}

/* ---- LOADDRIVER ---- */
static const char T_LOADDRIVER[] = "FILE/A";

static int cmd_loaddriver(const char *rest)
{
    LONG a[1] = { 0 };
    char name[DRV_NAME_LEN];
    int r;
    if (!parse(T_LOADDRIVER, a, rest)) return RC_REFUSED;
    r = driver_load_file((const char *)a[0], name, sizeof(name));
    parse_done();
    if (r != DRVL_OK) {
        switch (r) {
            case DRVL_ELOAD:      return refuse("could not load that file as a driver.", 0, 0);
            case DRVL_ENOROMTAG:  return refuse("that file has no driver in it (no Resident tag).", 0, 0);
            case DRVL_ENOTDEVICE: return refuse("that file is not a .device driver.", 0, 0);
            default:              return refuse("the driver loaded but did not start.", 0, 0);
        }
    }
    o_s("Loaded "); o_s(name); o_s(". HDPart LIST DRIVER="); o_s(name); o_s(" shows its disks.\n");
    return RC_SAME;
}

/* ---- QUICKSETUP ---- */
static const char T_QUICK[] = "WORK/S,GAMES/S,DEMOS/S,FORCE/S,TEST/S";

static int cmd_quick(const char *rest)
{
    LONG a[5] = { 0, 0, 0, 0, 0 };
    uint32_t mask = 0;
    if (!parse(T_QUICK, a, rest)) return RC_REFUSED;
    if (a[0]) mask |= QS_WORK;
    if (a[1]) mask |= QS_GAMES;
    if (a[2]) mask |= QS_DEMOS;
    parse_done();
    g_mute = 0;
    return gui_quick_cli(mask, a[3] != 0, a[4] != 0);
}

/* ---- BACKUP, VERIFY, RESTORE, MOUNTLIST ---- */
static const char T_BACKUP[]    = "PART,DRIVER/K,UNIT/K/N,TO/A/K,QUIET/S";
static const char T_VERIFY[]    = "PART,DRIVER/K,UNIT/K/N,FROM/A/K,QUIET/S";
static const char T_RESTORE[]   = "PART,DRIVER/K,UNIT/K/N,FROM/A/K,FORCE/S,TEST/S,QUIET/S";
static const char T_MOUNTLIST[] = "PART,DRIVER/K,UNIT/K/N,TO/A/K";

/* Dots every 5%, and Ctrl-C stops. */
static int g_dots;
static int cli_progress(uint32_t done, uint32_t total, void *ud)
{
    int want = total ? (int)((done / (total / 20u + 1u))) : 20;
    (void)ud;
    while (g_dots < want && g_dots < 20) { o_s("."); g_dots++; }
    if (SetSignal(0, SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C) return 1;
    return 0;
}
static int g_open;   /* "Backing up DH1 " is waiting for its dots and newline */
static void dots_end(void) { if (g_dots || g_open) o_s("\n"); g_dots = 0; g_open = 0; }

/* The disk or partition a backup verb names: PART, else DRIVER and UNIT. */
static int bk_target(LONG part, LONG drv, LONG unit, const char *tmpl, Target *t)
{
    if (part) return resolve((const char *)part, (const char *)drv, opt_unit(unit), t);
    if (!drv || !unit) {
        g_mute = 0;
        o_s("HDPart: name a partition, or a disk with DRIVER= and UNIT=.\n"); o_s(tmpl); o_s("\n");
        return RC_REFUSED;
    }
    scopy(t->driver, (const char *)drv, sizeof(t->driver));
    t->unit = (uint32_t)*(LONG *)unit;
    t->index = -1;
    return 0;
}

static int ob_fail(int r, int rc_file)
{
    g_mute = 0;
    dots_end();
    if (r == OB_STOPPED) { o_s("HDPart: stopped.\n"); return RC_FAILED; }
    o_s("HDPart: "); o_s(ops_why()); o_s("\n");
    if (r == OB_REFUSED) return RC_REFUSED;
    if (r == OB_FILE) return rc_file;
    return RC_FAILED;
}

static void o_note(void) { if (ops_why()[0]) { o_s(ops_why()); o_s("\n"); } }

static int cmd_backup(const char *rest)
{
    LONG a[5] = { 0, 0, 0, 0, 0 };
    Target t;
    OpsProgress pr;
    int rc, r;
    if (!parse(T_BACKUP, a, rest)) return RC_REFUSED;
    if ((rc = bk_target(a[0], a[1], a[2], T_BACKUP, &t)) != 0) { parse_done(); return rc; }
    g_quiet = a[4] != 0; g_mute = g_quiet; g_dots = 0;
    pr.progress = cli_progress; pr.ud = 0;
    if (t.index < 0) {
        r = ops_backup_table(t.driver, t.unit, (const char *)a[3]);
        if (r == OB_OK) { o_s("Saved the partition table of "); o_disk(t.driver, t.unit); o_s(" to "); o_s((const char *)a[3]); o_s(".\n"); }
    } else {
        o_s("Backing up "); o_s(t.part.name); o_s(" "); g_open = !g_mute;
        r = ops_backup_part(t.driver, t.unit, t.index, (const char *)a[3], &pr);
        if (r == OB_OK) { dots_end(); o_s("Saved "); o_s(t.part.name); o_s(" to "); o_s((const char *)a[3]); o_s(".\n"); o_note(); }
    }
    rc = r == OB_OK ? RC_SAME : ob_fail(r, RC_FAILED);
    parse_done();
    return rc;
}

static uint32_t g_vdiffs;
static void vdiff(uint32_t blk, const char *name)
{
    if (g_vdiffs++ < 16) { o_s("  block "); o_u(blk); o_s(" differs ("); o_s(name); o_s(" in the backup)\n"); }
}

static int cmd_verify(const char *rest)
{
    LONG a[5] = { 0, 0, 0, 0, 0 };
    Target t;
    OpsProgress pr;
    BkHeader hd;
    uint32_t nd = 0, fd[4];
    int rc, r, i;
    if (!parse(T_VERIFY, a, rest)) return RC_REFUSED;
    if (ops_peek_kind((const char *)a[3], &hd) != 0) { parse_done(); return refuse("that file isn't an HDPart backup, or it can't be read.", 0, 0); }
    if (hd.kind == BK_PART && !a[0]) { parse_done(); return refuse("that is a partition backup: name the partition to compare it with.", 0, 0); }
    if (hd.kind == BK_TABLE && a[0]) { parse_done(); return refuse("that is a table backup: name the disk with DRIVER= and UNIT=, not a partition.", 0, 0); }
    if ((rc = bk_target(a[0], a[1], a[2], T_VERIFY, &t)) != 0) { parse_done(); return rc; }
    g_quiet = a[4] != 0; g_mute = g_quiet; g_dots = 0; g_vdiffs = 0;
    pr.progress = cli_progress; pr.ud = 0;
    if (t.index < 0) {
        r = ops_verify_table(t.driver, t.unit, (const char *)a[3], vdiff);
        if (r == OB_DIFFERS) { g_mute = 0; o_s("The partition table of "); o_disk(t.driver, t.unit); o_s(" differs from the backup ("); o_u(g_vdiffs); o_s(" blocks).\n"); }
    } else {
        o_s("Comparing "); o_s(t.part.name); o_s(" "); g_open = !g_mute;
        r = ops_verify_part(t.driver, t.unit, t.index, (const char *)a[3], &pr, &nd, fd);
        dots_end();
        if (r == OB_DIFFERS) {
            g_mute = 0;
            o_s(t.part.name); o_s(" differs from the backup in "); o_u(nd); o_s(" blocks, first at");
            for (i = 0; i < 4 && i < (int)nd; i++) { o_s(" "); o_u(fd[i]); }
            o_s(" (counted from the partition's start).\n");
        }
    }
    if (r == OB_OK) { o_s("It matches the backup.\n"); o_note(); rc = RC_SAME; }
    else if (r == OB_DIFFERS) { o_note(); rc = RC_WRITTEN; }
    else if (r == OB_STOPPED) { ob_fail(r, RC_REFUSED); rc = RC_REFUSED; }   /* not compared */
    else rc = ob_fail(r, RC_REFUSED);
    parse_done();
    return rc;
}

static int cmd_restore(const char *rest)
{
    LONG a[7] = { 0, 0, 0, 0, 0, 0, 0 };
    Target t;
    OpsProgress pr;
    BkHeader hd;
    int rc, r, i, test;
    if (!parse(T_RESTORE, a, rest)) return RC_REFUSED;
    if (ops_peek_kind((const char *)a[3], &hd) != 0) { parse_done(); return refuse("that file isn't an HDPart backup, or it can't be read.", 0, 0); }
    if (hd.kind == BK_PART && !a[0]) { parse_done(); return refuse("that is a partition backup: name the partition to restore it onto.", 0, 0); }
    if (hd.kind == BK_TABLE && a[0]) { parse_done(); return refuse("that is a table backup: name the disk with DRIVER= and UNIT=, not a partition.", 0, 0); }
    if ((rc = bk_target(a[0], a[1], a[2], T_RESTORE, &t)) != 0) { parse_done(); return rc; }
    test = a[5] != 0;
    if (t.index < 0) {
        rc = not_boot_disk(t.driver, t.unit);
        if (!rc && read_table(t.driver, t.unit) == RDB_OK)
            for (i = 0; i < g_m.num_parts && !rc; i++) rc = not_mounted(t.driver, t.unit, &g_m.parts[i], "replaced by a table restore");
        if (rc) { parse_done(); return rc; }
    }
    /* Everything is checked (TEST mode) before anything is said about writing. */
    r = t.index < 0 ? ops_restore_table(t.driver, t.unit, (const char *)a[3], 1)
                    : ops_restore_part(t.driver, t.unit, t.index, (const char *)a[3], 1, 0);
    if (r != OB_OK) { rc = ob_fail(r, RC_REFUSED); parse_done(); return rc; }
    if (t.index < 0) { o_s("The partition table of "); o_disk(t.driver, t.unit); o_s(" would be replaced by the one in the backup.\n"); o_note(); }
    else { o_s(t.part.name); o_s(" would be overwritten with "); o_s(hd.part_name); o_s(" from the backup. All data on it now is lost,\nand if the restore is stopped or fails, the partition is left damaged.\n"); }
    if (test) { o_s("TEST: nothing was written.\n"); parse_done(); return RC_WRITTEN; }
    if (!a[4]) { parse_done(); return refuse("add FORCE to restore it.", 0, 0); }
    g_quiet = a[6] != 0; g_mute = g_quiet; g_dots = 0;
    pr.progress = cli_progress; pr.ud = 0;
    if (t.index < 0) {
        r = ops_restore_table(t.driver, t.unit, (const char *)a[3], 0);
        if (r == OB_OK) { o_s("Restored. "); o_note(); o_s("Reboot so the partitions mount as restored.\n"); }
    } else {
        o_s("Restoring "); o_s(t.part.name); o_s(" "); g_open = !g_mute;
        r = ops_restore_part(t.driver, t.unit, t.index, (const char *)a[3], 0, &pr);
        if (r == OB_OK) { dots_end(); o_s("Restored "); o_s(t.part.name); o_s(".\n"); o_note(); }
    }
    if (r == OB_OK) rc = RC_WRITTEN;
    else {
        rc = ob_fail(r, RC_FAILED);
        if (t.index >= 0 && r != OB_REFUSED) o_s("The partition may be left damaged: restore it again.\n");
    }
    parse_done();
    return rc;
}

static int cmd_mountlist(const char *rest)
{
    LONG a[4] = { 0, 0, 0, 0 };
    Target t;
    int rc, r;
    if (!parse(T_MOUNTLIST, a, rest)) return RC_REFUSED;
    if ((rc = bk_target(a[0], a[1], a[2], T_MOUNTLIST, &t)) != 0) { parse_done(); return rc; }
    r = ops_mountlist(t.driver, t.unit, t.index, (const char *)a[3]);
    if (r == OB_OK) { o_s("Wrote "); o_s((const char *)a[3]); o_s(".\n"); rc = RC_SAME; }
    else rc = ob_fail(r, RC_FAILED);
    parse_done();
    return rc;
}

/* ---- dispatch ---- */
static void usage(void)
{
    o_s("HDPart: an RDB partition tool. With no arguments it opens its window.\n"
        "  LIST [DRIVER=] [UNIT=]              disks and their partitions\n"
        "  SHOW <part>                         one partition's settings\n"
        "  SET <part> [NAME=] [FS=] [BOOTABLE=] [BOOTPRI=] [MAXTRANSFER=] [MASK=]\n"
        "      [BUFFERS=] [BUFMEM=] [FORCE] [TEST] [QUIET] [REBOOT]\n"
        "  BOOTPRI <part>=<pri> ... | <part>@<kickstart> ... [TEST] [QUIET] [REBOOT]\n"
        "  INIT DRIVER= UNIT=                  a new, empty partition table\n"
        "  ADD DRIVER= UNIT= [NAME=] [SIZE=<MB>] [FS=] [settings as SET]\n"
        "  DELETE <part>    RESIZE <part> SIZE=<MB> [START]\n"
        "  SPLIT DRIVER= UNIT= COUNT=<n> [FS=]  the largest free space, equally\n"
        "  FORMAT <part> [NAME=<volume>]\n"
        "  FILESYSTEM LIST|ADD|COPY|REMOVE DRIVER= UNIT= [FILE=] [DOSTYPE=]\n"
        "      [FROMDRIVER=] [FROMUNIT=]\n"
        "  LOADDRIVER <file>   QUICKSETUP [WORK] [GAMES] [DEMOS]\n"
        "  BACKUP [<part>] [DRIVER= UNIT=] TO=<file>   a partition, or the disk's table\n"
        "  VERIFY [<part>] [DRIVER= UNIT=] FROM=<file>   0 matches, 5 differs\n"
        "  RESTORE [<part>] [DRIVER= UNIT=] FROM=<file>\n"
        "  MOUNTLIST [<part>] [DRIVER= UNIT=] TO=<file>\n"
        "Commands that rewrite the table, FORMAT, RESTORE and QUICKSETUP need FORCE;\n"
        "TEST shows what would happen. Add ? after a command for its template.\n"
        "Return codes: 0 nothing changed, 5 written (with TEST: would be),\n"
        "10 refused (nothing written), 20 a write failed.\n");
}

static int word_is(const char *w, int n, const char *verb)
{
    int i;
    for (i = 0; i < n; i++) {
        char c = w[i];
        if (c >= 'a' && c <= 'z') c -= 32;
        if (c != verb[i]) return 0;
    }
    return verb[n] == 0;
}

int cli_main(const char *args)
{
    const char *w, *rest;
    const char *tmpl = 0;
    int n = 0, rc;
    g_out = Output();
    g_quiet = g_mute = 0;
    if (!args) return -1;
    while (*args == ' ' || *args == '\t') args++;
    if (*args == 0 || *args == '\n') return -1;
    w = args;
    while (w[n] && w[n] != ' ' && w[n] != '\t' && w[n] != '\n') n++;
    rest = w + n;
    while (*rest == ' ' || *rest == '\t') rest++;

    if (word_is(w, n, "LIST") || word_is(w, n, "SCAN")) tmpl = T_LIST;
    else if (word_is(w, n, "SHOW")) tmpl = T_SHOW;
    else if (word_is(w, n, "SET")) tmpl = T_SET;
    else if (word_is(w, n, "BOOTPRI")) tmpl = T_BOOTPRI;
    else if (word_is(w, n, "INIT")) tmpl = T_INIT;
    else if (word_is(w, n, "ADD")) tmpl = T_ADD;
    else if (word_is(w, n, "DELETE")) tmpl = T_DELETE;
    else if (word_is(w, n, "RESIZE")) tmpl = T_RESIZE;
    else if (word_is(w, n, "SPLIT")) tmpl = T_SPLIT;
    else if (word_is(w, n, "FORMAT")) tmpl = T_FORMAT;
    else if (word_is(w, n, "FILESYSTEM")) tmpl = T_FS;
    else if (word_is(w, n, "LOADDRIVER")) tmpl = T_LOADDRIVER;
    else if (word_is(w, n, "QUICKSETUP")) tmpl = T_QUICK;
    else if (word_is(w, n, "BACKUP")) tmpl = T_BACKUP;
    else if (word_is(w, n, "VERIFY")) tmpl = T_VERIFY;
    else if (word_is(w, n, "RESTORE")) tmpl = T_RESTORE;
    else if (word_is(w, n, "MOUNTLIST")) tmpl = T_MOUNTLIST;
    else if (word_is(w, n, "?") || word_is(w, n, "HELP")) { usage(); return RC_SAME; }
    else { usage(); return RC_REFUSED; }

    if (rest[0] == '?' && (rest[1] == 0 || rest[1] == '\n' || rest[1] == ' ')) { o_s(tmpl); o_s("\n"); return RC_SAME; }

    if (tmpl == T_LIST) rc = cmd_list(rest);
    else if (tmpl == T_SHOW) rc = cmd_show(rest);
    else if (tmpl == T_SET) rc = cmd_set(rest);
    else if (tmpl == T_BOOTPRI) rc = cmd_bootpri(rest);
    else if (tmpl == T_INIT) rc = cmd_init(rest);
    else if (tmpl == T_ADD) rc = cmd_add(rest);
    else if (tmpl == T_DELETE) rc = cmd_delete(rest);
    else if (tmpl == T_RESIZE) rc = cmd_resize(rest);
    else if (tmpl == T_SPLIT) rc = cmd_split(rest);
    else if (tmpl == T_FORMAT) rc = cmd_format(rest);
    else if (tmpl == T_FS) rc = cmd_filesystem(rest);
    else if (tmpl == T_LOADDRIVER) rc = cmd_loaddriver(rest);
    else if (tmpl == T_QUICK) rc = cmd_quick(rest);
    else if (tmpl == T_BACKUP) rc = cmd_backup(rest);
    else if (tmpl == T_VERIFY) rc = cmd_verify(rest);
    else if (tmpl == T_RESTORE) rc = cmd_restore(rest);
    else rc = cmd_mountlist(rest);
    rdb_model_free(&g_m);
    return rc;
}
