/* Classic DEVS:MountList entries. Pure, see mountlist.h. */
#include "mountlist.h"

typedef struct { char *p; int left; int bad; } Out;

static void put_s(Out *o, const char *s)
{
    while (*s) {
        if (o->left <= 1) { o->bad = 1; return; }
        *o->p++ = *s++; o->left--;
    }
}

static void put_u(Out *o, uint32_t v)
{
    char b[12];
    int i = 11;
    b[i] = 0;
    do { b[--i] = (char)('0' + v % 10u); v /= 10u; } while (v);
    put_s(o, b + i);
}

static void put_x(Out *o, uint32_t v)
{
    static const char h[] = "0123456789ABCDEF";
    char b[11];
    int i;
    b[0] = '0'; b[1] = 'x';
    for (i = 0; i < 8; i++) b[2 + i] = h[(v >> ((7 - i) * 4)) & 15u];
    b[10] = 0;
    put_s(o, b);
}

static void field_u(Out *o, const char *k, uint32_t v) { put_s(o, "    "); put_s(o, k); put_s(o, " = "); put_u(o, v); put_s(o, "\n"); }
static void field_x(Out *o, const char *k, uint32_t v) { put_s(o, "    "); put_s(o, k); put_s(o, " = "); put_x(o, v); put_s(o, "\n"); }
static void field_i(Out *o, const char *k, int32_t v)
{
    put_s(o, "    "); put_s(o, k); put_s(o, " = ");
    if (v < 0) { put_s(o, "-"); put_u(o, (uint32_t)0 - (uint32_t)v); } else put_u(o, (uint32_t)v);
    put_s(o, "\n");
}

/* A field of the DosEnvec, or the default rdb_parse reads when it is missing. */
static uint32_t ev(const uint32_t *env, uint32_t n, uint32_t i, uint32_t def)
{
    if (i >= n || i > env[0]) return def;
    return env[i];
}

int ml_entry(char *out, int outsz, const char *name, const char *driver, uint32_t unit,
             uint32_t flags, uint32_t devflags, const uint32_t *env, uint32_t n,
             const MlFsInfo *fs)
{
    Out o;
    uint32_t sb, spb, t, fam;
    o.p = out; o.left = outsz; o.bad = 0;
    if (outsz <= 0) return -1;

    sb  = ev(env, n, 1, 128);
    spb = ev(env, n, 4, 1);
    t   = ev(env, n, 16, 0x444F5303u);
    fam = t & 0xFFFFFF00u;

    put_s(&o, name); put_s(&o, ":\n");
    put_s(&o, "    Device = "); put_s(&o, driver); put_s(&o, "\n");
    field_u(&o, "Unit", unit);
    field_u(&o, "Flags", devflags);
    field_u(&o, "Surfaces", ev(env, n, 3, 0));
    field_u(&o, "BlocksPerTrack", ev(env, n, 5, 0));
    field_u(&o, "SectorSize", sb * 4u);
    if (spb != 1) field_u(&o, "SectorsPerBlock", spb);
    field_u(&o, "Reserved", ev(env, n, 6, 2));
    field_u(&o, "PreAlloc", ev(env, n, 7, 0));
    field_u(&o, "Interleave", ev(env, n, 8, 0));
    field_u(&o, "LowCyl", ev(env, n, 9, 0));
    field_u(&o, "HighCyl", ev(env, n, 10, 0));
    field_u(&o, "Buffers", ev(env, n, 11, 0));
    field_u(&o, "BufMemType", ev(env, n, 12, 0));
    field_x(&o, "MaxTransfer", ev(env, n, 13, 0x7FFFFFFFu));
    field_x(&o, "Mask", ev(env, n, 14, 0x7FFFFFFEu));
    field_i(&o, "BootPri", (int32_t)ev(env, n, 15, 0));
    field_x(&o, "DosType", t);
    field_u(&o, "StackSize", fs->known && fs->stack ? fs->stack : 4096u);
    field_i(&o, "Priority", fs->known && fs->pri ? (int32_t)fs->pri : 10);
    field_i(&o, "GlobVec", fs->known && fs->globvec ? (int32_t)fs->globvec : -1);
    if (fam == 0x444F5300u)
        put_s(&o, "    FileSystem = L:FastFileSystem\n");
    else {
        put_s(&o, "    /* This filesystem's driver is in the RDB. To mount from this list,\n"
                  "       point FileSystem at the handler on this machine: */\n");
        if (fam == 0x50465300u || fam == 0x50445300u) put_s(&o, "    /* FileSystem = L:pfs3aio */\n");
        else if (fam == 0x53465300u) put_s(&o, "    /* FileSystem = L:SmartFilesystem */\n");
        else put_s(&o, "    /* FileSystem = L: */\n");
    }
    if (!(flags & 2u))
        /* with FileSystem commented out, Mount = 1 would mount it with the ROM's FFS */
        put_s(&o, fam == 0x444F5300u ? "    Mount = 1\n" : "    /* Mount = 1 */\n");
    put_s(&o, "#\n");
    if (o.bad) { out[0] = 0; return -1; }
    *o.p = 0;
    return outsz - o.left;
}
