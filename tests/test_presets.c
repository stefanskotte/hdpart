/* Host tests for src/presets.c: preset names and filesystem names. */
#include <stdio.h>
#include <string.h>
#include "../src/presets.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail++; } } while (0)

int main(void)
{
    uint32_t v = 0;
    char b[16];

    /* numbers */
    CHECK(presets_parse_number("0x0001FE00", &v) && v == 0x1FE00u);
    CHECK(presets_parse_number("$FF", &v) && v == 0xFFu);
    CHECK(presets_parse_number("4294967295", &v) && v == 0xFFFFFFFFu);
    CHECK(!presets_parse_number("4294967296", &v));
    CHECK(!presets_parse_number("0x123456789", &v));
    CHECK(!presets_parse_number("", &v) && !presets_parse_number("0x", &v) && !presets_parse_number("12a", &v));

    /* presets by label, as the window names them */
    CHECK(presets_parse(PRESET_MAXT, "IDE-SAFE", &v) && v == 0x0001FE00u);
    CHECK(presets_parse(PRESET_MAXT, "ide safe", &v) && v == 0x0001FE00u);
    CHECK(presets_parse(PRESET_MAXT, "No_Limit", &v) && v == 0x7FFFFFFFu);
    CHECK(presets_parse(PRESET_MASK, "zorro-ii-dma", &v) && v == 0x00FFFFFEu);
    CHECK(presets_parse(PRESET_MASK, "long-aligned", &v) && v == 0xFFFFFFFCu);
    CHECK(presets_parse(PRESET_BUF, "MORE-CACHE", &v) && v == 100u);
    CHECK(presets_parse(PRESET_BUF, "50", &v) && v == 50u);
    CHECK(presets_parse(PRESET_MEM, "chip", &v) && v == 3u);
    CHECK(!presets_parse(PRESET_MEM, "custom", &v));
    CHECK(!presets_parse(PRESET_MAXT, "ide", &v));
    CHECK(strcmp(presets_name(PRESET_MASK, 0x7FFFFFFEu), "Default") == 0);
    CHECK(presets_name(PRESET_MASK, 0x12u) == 0);

    /* filesystems */
    CHECK(presets_parse_fs("FFS", &v) && v == 0x444F5301u);
    CHECK(presets_parse_fs("ofs", &v) && v == 0x444F5300u);
    CHECK(presets_parse_fs("FFS-INTL", &v) && v == 0x444F5303u);
    CHECK(presets_parse_fs("ffs+intl", &v) && v == 0x444F5303u);
    CHECK(presets_parse_fs("FFS-DC", &v) && v == 0x444F5305u);
    CHECK(presets_parse_fs("FFS-INTL-DC", &v) && v == 0x444F5305u);
    CHECK(presets_parse_fs("OFS-DC", &v) && v == 0x444F5304u);
    CHECK(presets_parse_fs("DOS3", &v) && v == 0x444F5303u);
    CHECK(presets_parse_fs("DOS\\7", &v) && v == 0x444F5307u);
    CHECK(presets_parse_fs("pfs3", &v) && v == 0x50465303u);
    CHECK(presets_parse_fs("SFS\\0", &v) && v == 0x53465300u);
    CHECK(presets_parse_fs("0x50445303", &v) && v == 0x50445303u);
    CHECK(!presets_parse_fs("FFS-FAST", &v));
    CHECK(!presets_parse_fs("DOS", &v));
    CHECK(!presets_parse_fs("0", &v));
    CHECK(!presets_parse_fs("PFS3X", &v));
    CHECK(presets_is_rom_fs(0x444F5307u) && !presets_is_rom_fs(0x444F5308u) && !presets_is_rom_fs(0x50465303u));
    presets_fs_label(b, 0x444F5303u); CHECK(strcmp(b, "FFS Intl") == 0);
    presets_fs_label(b, 0x50465303u); CHECK(strcmp(b, "PFS\\3") == 0);
    presets_dostype_label(b, 0x01020304u); CHECK(strcmp(b, "0x01020304") == 0);

    /* the type a volume was formatted with */
    { uint8_t blk[512];
      memset(blk, 0, 512);
      CHECK(presets_volume_type(blk) == PRESETS_VOL_EMPTY);
      memset(blk, 0xFF, 512);
      CHECK(presets_volume_type(blk) == PRESETS_VOL_EMPTY);
      memset(blk, 0, 512); blk[0] = 'D'; blk[1] = 'O'; blk[2] = 'S'; blk[3] = 3;
      CHECK(presets_volume_type(blk) == 0x444F5303u);
      blk[0] = 0x12;
      CHECK(presets_volume_type(blk) == PRESETS_VOL_UNKNOWN);
      CHECK(presets_type_mismatch(0x444F5301u, 0x444F5303u));        /* Pillock's case: table FFS, volume Intl */
      CHECK(!presets_type_mismatch(0x444F5303u, 0x444F5303u));
      CHECK(presets_type_mismatch(0x444F5303u, 0x50465301u));        /* table FFS, volume PFS */
      CHECK(!presets_type_mismatch(0x50465303u, 0x50465301u));       /* PFS3 writes PFS\1: same family */
      CHECK(!presets_type_mismatch(0x444F5301u, PRESETS_VOL_EMPTY));
      CHECK(!presets_type_mismatch(0x444F5301u, PRESETS_VOL_UNKNOWN));
    }

    if (g_fail) { printf("%d CHECK(s) FAILED\n", g_fail); return 1; }
    printf("PRESETS TESTS PASSED\n");
    return 0;
}
