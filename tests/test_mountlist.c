/* Host tests for src/mountlist.c: MountList entries from a partition's DosEnvec. */
#include <stdio.h>
#include <string.h>
#include "../src/mountlist.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail++; } } while (0)

static const char ffs_want[] =
    "DH0:\n"
    "    Device = scsi.device\n"
    "    Unit = 0\n"
    "    Flags = 0\n"
    "    Surfaces = 16\n"
    "    BlocksPerTrack = 63\n"
    "    SectorSize = 512\n"
    "    Reserved = 2\n"
    "    PreAlloc = 0\n"
    "    Interleave = 0\n"
    "    LowCyl = 2\n"
    "    HighCyl = 203\n"
    "    Buffers = 30\n"
    "    BufMemType = 0\n"
    "    MaxTransfer = 0x0001FE00\n"
    "    Mask = 0x7FFFFFFE\n"
    "    BootPri = 0\n"
    "    DosType = 0x444F5303\n"
    "    StackSize = 4096\n"
    "    Priority = 10\n"
    "    GlobVec = -1\n"
    "    FileSystem = L:FastFileSystem\n"
    "    Mount = 1\n"
    "#\n";

static void env_ffs(uint32_t env[17])
{
    static const uint32_t e[17] = { 16, 128, 0, 16, 1, 63, 2, 0, 0, 2, 203, 30, 0,
                                    0x1FE00u, 0x7FFFFFFEu, 0, 0x444F5303u };
    memcpy(env, e, sizeof e);
}

static void test_ffs(void)
{
    char out[2048];
    uint32_t env[17];
    MlFsInfo fs = { 0, 0, 0, 0 };
    int n;
    env_ffs(env);
    n = ml_entry(out, sizeof out, "DH0", "scsi.device", 0, 0, 0, env, 17, &fs);
    CHECK(n == (int)strlen(ffs_want));
    CHECK(strcmp(out, ffs_want) == 0);
    if (strcmp(out, ffs_want) != 0) printf("%s", out);
}

static void test_pfs3(void)
{
    char out[2048];
    uint32_t env[17];
    MlFsInfo fs = { 16384, 5, 0xFFFFFFFFu, 1 };
    env_ffs(env);
    env[16] = 0x50465303u;
    CHECK(ml_entry(out, sizeof out, "DH1", "a4091.device", 3, 2 /* NOMOUNT */, 1, env, 17, &fs) > 0);
    CHECK(strstr(out, "DH1:\n    Device = a4091.device\n    Unit = 3\n    Flags = 1\n") == out);
    CHECK(strstr(out, "    DosType = 0x50465303\n    StackSize = 16384\n    Priority = 5\n    GlobVec = -1\n") != 0);
    CHECK(strstr(out, "/* FileSystem = L:pfs3aio */") != 0);
    CHECK(strstr(out, "driver is in the RDB") != 0);
    CHECK(strstr(out, "Mount = 1") == 0);              /* marked "don't mount" */
    CHECK(strstr(out, "FileSystem = L:FastFileSystem") == 0);
}

static void test_sfs_and_short(void)
{
    char out[2048];
    uint32_t env[17];
    MlFsInfo fs = { 0, 0, 0, 0 };
    env_ffs(env);
    env[16] = 0x53465300u;
    CHECK(ml_entry(out, sizeof out, "DH2", "scsi.device", 0, 0, 0, env, 17, &fs) > 0);
    CHECK(strstr(out, "/* FileSystem = L:SmartFilesystem */") != 0);
    /* FileSystem is commented out, so Mount = 1 would mount it with the ROM's FFS */
    CHECK(strstr(out, "\n    Mount = 1") == 0);
    CHECK(strstr(out, "/* Mount = 1 */") != 0);

    /* de_TableSize 11: the fields after Buffers take the defaults rdb_parse reads */
    env_ffs(env); env[0] = 11;
    CHECK(ml_entry(out, sizeof out, "DH3", "scsi.device", 0, 0, 0, env, 12, &fs) > 0);
    CHECK(strstr(out, "    MaxTransfer = 0x7FFFFFFF\n    Mask = 0x7FFFFFFE\n    BootPri = 0\n    DosType = 0x444F5303\n") != 0);

    /* 1 KB blocks: SectorSize follows SizeBlock, SectorsPerBlock only when not 1 */
    env_ffs(env); env[1] = 256; env[4] = 2;
    CHECK(ml_entry(out, sizeof out, "DH4", "scsi.device", 0, 0, 0, env, 17, &fs) > 0);
    CHECK(strstr(out, "    SectorSize = 1024\n    SectorsPerBlock = 2\n") != 0);

    /* too small */
    env_ffs(env);
    CHECK(ml_entry(out, 100, "DH0", "scsi.device", 0, 0, 0, env, 17, &fs) == -1);
}

int main(void)
{
    test_ffs();
    test_pfs3();
    test_sfs_and_short();
    if (g_fail) { printf("test_mountlist: %d FAILED\n", g_fail); return 1; }
    printf("test_mountlist: all passed\n");
    return 0;
}
