/* Host tests for src/cliutil.c: names, arguments, which partition a name means. */
#include <stdio.h>
#include <string.h>
#include "../src/cliutil.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail++; } } while (0)

static CliCand cand(const char *drv, uint32_t unit, int idx, uint32_t lo, uint32_t hi, const char *name)
{
    CliCand c; memset(&c, 0, sizeof(c));
    strcpy(c.driver, drv); c.unit = unit; c.index = idx; c.low_cyl = lo; c.high_cyl = hi; strcpy(c.name, name);
    return c;
}
static MountedPart mnt(const char *drv, uint32_t unit, uint32_t lo, uint32_t hi, const char *name)
{
    MountedPart m; memset(&m, 0, sizeof(m));
    strcpy(m.driver, drv); m.unit = unit; m.low_cyl = lo; m.high_cyl = hi; strcpy(m.name, name);
    return m;
}

int main(void)
{
    int32_t v = 0;
    char n[32];
    int pick = -1, mi = -2;
    CliCand c[4];
    MountedPart m[3];

    CHECK(cli_name_eq("DH0", "dh0") && cli_name_eq("DH0:", "dh0") && cli_name_eq("dh0", "DH0:"));
    CHECK(!cli_name_eq("DH0", "DH01") && !cli_name_eq("DH0:x", "DH0") && !cli_name_eq("", "DH0"));
    CHECK(cli_name_ok("Work") && !cli_name_ok("") && !cli_name_ok("DH0:") && !cli_name_ok("a/b") && !cli_name_ok("a b"));
    CHECK(cli_name_ok("ABCDEFGHIJKLMNOPQRSTUVWXYZ12345") && !cli_name_ok("ABCDEFGHIJKLMNOPQRSTUVWXYZ123456"));

    CHECK(cli_parse_int("-3", &v) && v == -3);
    CHECK(cli_parse_int("+12", &v) && v == 12);
    CHECK(cli_parse_int("2147483647", &v) && v == 2147483647);
    CHECK(cli_parse_int("-2147483648", &v) && v == (int32_t)0x80000000u);
    CHECK(!cli_parse_int("2147483648", &v) && !cli_parse_int("4294967296", &v) && !cli_parse_int("-2147483649", &v) && !cli_parse_int("", &v) && !cli_parse_int("-", &v) && !cli_parse_int("1x", &v));
    CHECK(cli_parse_pair("DH0=2", n, 32, &v) && !strcmp(n, "DH0") && v == 2);
    CHECK(cli_parse_pair("dh1:=-1", n, 32, &v) && !strcmp(n, "dh1") && v == -1);
    CHECK(!cli_parse_pair("DH0", n, 32, &v) && !cli_parse_pair("=2", n, 32, &v) && !cli_parse_pair("DH0=", n, 32, &v));

    /* two disks, both with a DH1 in their table */
    c[0] = cand("uaehf.device", 0, 0, 2, 10, "DH0");
    c[1] = cand("uaehf.device", 0, 1, 11, 20, "DH1");
    c[2] = cand("scsi.device", 1, 0, 2, 50, "DH1");
    c[3] = cand("scsi.device", 1, 1, 51, 90, "Games");

    /* nothing mounted: table names */
    CHECK(cli_pick("dh0:", 0, -1, m, 0, c, 4, &pick, &mi) == CLI_FOUND && pick == 0 && mi == -1);
    CHECK(cli_pick("DH1", 0, -1, m, 0, c, 4, &pick, 0) == CLI_AMBIGUOUS);
    CHECK(cli_pick("DH1", "SCSI.device", -1, m, 0, c, 4, &pick, 0) == CLI_FOUND && pick == 2);
    CHECK(cli_pick("DH1", 0, 0, m, 0, c, 4, &pick, 0) == CLI_FOUND && pick == 1);
    CHECK(cli_pick("DH7", 0, -1, m, 0, c, 4, &pick, 0) == CLI_NOT_FOUND);

    /* the mounted DH1 is the scsi one: it wins over the other table's DH1 */
    m[0] = mnt("scsi.device", 1, 2, 50, "DH1");
    /* the uaehf disk's DH1 got mounted under another name */
    m[1] = mnt("uaehf.device", 0, 11, 20, "DH1_1");
    CHECK(cli_pick("DH1", 0, -1, m, 2, c, 4, &pick, &mi) == CLI_FOUND && pick == 2 && mi == 0);
    CHECK(cli_pick("dh1_1:", 0, -1, m, 2, c, 4, &pick, &mi) == CLI_FOUND && pick == 1 && mi == 1);
    /* a filter that leaves the mount out falls back to the tables */
    CHECK(cli_pick("DH1", "uaehf.device", -1, m, 2, c, 4, &pick, &mi) == CLI_FOUND && pick == 1 && mi == -1);

    /* mounted from a Mountlist, not from this table: refused */
    m[2] = mnt("scsi.device", 1, 91, 99, "DH9");
    CHECK(cli_pick("DH9", 0, -1, m, 3, c, 4, &pick, &mi) == CLI_MOUNT_NOT_IN_TABLE && mi == 2);

    /* partition@Kickstart */
    { int32_t vs[4];
      CHECK(cli_parse_ksver("1.3", &v) && v == 34);
      CHECK(cli_parse_ksver("3.1", &v) && v == 40);
      CHECK(cli_parse_ksver("3.1.4", &v) && v == 46);
      CHECK(cli_parse_ksver("3.2", &v) && v == 47);
      CHECK(cli_parse_ksver("40", &v) && v == 40);
      CHECK(!cli_parse_ksver("3.9", &v) && !cli_parse_ksver("0", &v) && !cli_parse_ksver("x", &v));
      CHECK(cli_parse_at("DH0@3.1", n, 32, &v) && !strcmp(n, "DH0") && v == 40);
      CHECK(cli_parse_at("dh2:@47", n, 32, &v) && !strcmp(n, "dh2") && v == 47);
      CHECK(!cli_parse_at("DH0=2", n, 32, &v) && !cli_parse_at("@40", n, 32, &v) && !cli_parse_at("DH0@", n, 32, &v));
      vs[0] = 34; vs[1] = 40; vs[2] = 47;
      CHECK(cli_pick_version(vs, 3, 40) == 1);       /* 3.1 ROM: the 3.1 install */
      CHECK(cli_pick_version(vs, 3, 39) == 0);       /* 3.0 ROM: nothing for 39, so the 1.3 one */
      CHECK(cli_pick_version(vs, 3, 46) == 1);       /* 3.1.4: still the 3.1 install */
      CHECK(cli_pick_version(vs, 3, 47) == 2);
      CHECK(cli_pick_version(vs, 3, 51) == 2);       /* newer than all: the newest */
      vs[0] = 40; vs[1] = 47;
      CHECK(cli_pick_version(vs, 2, 37) == -1);      /* 2.04: every one is newer */
      vs[0] = 40; vs[1] = 40; vs[2] = 34;
      CHECK(cli_pick_version(vs, 3, 40) == -2);      /* two for 3.1 */
      CHECK(cli_pick_version(vs, 3, 37) == 2);       /* a tie that doesn't win doesn't matter */
    }

    if (g_fail) { printf("%d CHECK(s) FAILED\n", g_fail); return 1; }
    printf("CLI TESTS PASSED\n");
    return 0;
}
