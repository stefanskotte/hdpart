# Backups and MountList export: implementation plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking. The user said "proceed" after approving the design, so this runs natively, as the command line plans did.

**Goal:** back up, verify and restore a disk's partition table or one partition, and export a MountList, from both the window and the command line.

**Architecture:**
- **Pure logic** (file header, range rules, the restore decision, block naming, MountList text) goes in two new host-tested modules, `src/backup.c` and `src/mountlist.c`, plus one new reader in `src/rdb.c`.
- **OS work** (copying, inhibit, mount after restore) goes in `src/ops.c`, shared by `src/cli.c` and `src/gui.c`.
- **No code from AmiPart:** none is read or copied.

**Tech stack:** C, Bartman m68k-amiga-elf GCC, dos.library V37. Host tests use `tests/run-host-tests.sh`; WinUAE tests use `tests/target/cli.mjs` and `run.mjs`.

**Spec:** `docs/superpowers/specs/2026-11-30-backups-and-mountlist-design.md`.

## Global Constraints

- **Platform:** KS 2.04 (V37) and up, a freestanding 68000 build, no libc, nothing big on the stack.
- **Return codes:** 0 nothing changed / success, 5 written (with `TEST`: would be), 10 refused, 20 a write or read-back failed. `VERIFY`: 0 match, 5 differs, 10 can't compare, 20 read error.
- **Size limits:**
  - A partition that ends beyond 4 GB is refused (32-bit `io_Offset`).
  - A partition backup over 2 GB with its header is refused.
  - A table area is capped at 8192 blocks.
- **Copy buffers** use the partition's BufMemType and are checked against its Mask. Chunks are at most min(MaxTransfer, 64 KB) and whole 512-byte blocks.
- **Refusals:**
  - Backup and verify refuse the SYS: partition.
  - Restore refuses the boot disk, as FORMAT does.
  - Table restore refuses any mounted partition on that disk from the command line. The window uses Save's prompts.

## Review Focus

- **A backup file on the partition being backed up** would hang under Inhibit. It must be refused before Inhibit. Covered by an on-target refusal test.
- **Inhibit must always be released,** even after a read error or Stop. Covered by an on-target test that cancels mid-copy, then lists the volume.
- **A truncated or damaged backup file** must be refused before any disk write. Covered by the data-checksum pass, with a host test of corrupted headers and an on-target restore of a truncated file.
- **A replacement card that is slightly smaller** must refuse a table whose last partition doesn't fit. Covered by a host test of the capacity rule.
- **An FFS backup restored to a larger partition** is refused (FFS root position). Covered by a host test of the decision table.

---

### Task 1: The backup file and its rules (`src/backup.c`)

**Files:**
- Create: `src/backup.h`, `src/backup.c`, `tests/test_backup.c`
- Modify: `tests/run-host-tests.sh`, `Makefile` (object list)

**Interfaces (produces):**
```c
#define BK_MAGIC 0x48445042u   /* "HDPB" */
#define BK_VERSION 1u
enum { BK_TABLE = 1, BK_PART = 2 };
#define BK_TABLE_MAX_BLOCKS 8192u
#define BK_ENV_MAX 20           /* DosEnvec longs kept: de_TableSize..[19] */
typedef struct {
    uint32_t kind;
    uint32_t cylinders, heads, sectors, block_bytes;   /* RDSK geometry */
    uint32_t drive_blocks;                             /* the drive's reported total */
    uint32_t need_blocks;                              /* (last partition's hi_cyl+1) * cyl_blocks */
    char     model[40];
    uint32_t first_block, count;
    uint32_t data_sum;                                 /* 32-bit add of every data long */
    /* BK_PART only */
    char     part_name[32];
    uint32_t low_cyl, high_cyl;
    uint32_t env[BK_ENV_MAX];                          /* env[0] = de_TableSize */
} BkHeader;
void bk_encode(const BkHeader *h, uint8_t blk[512]);      /* sets the header checksum */
int  bk_decode(const uint8_t blk[512], BkHeader *h);       /* 0, or -1 bad magic/version/kind/checksum */
uint32_t bk_sum_add(uint32_t sum, const uint8_t *buf, uint32_t bytes);
/* Table area: block 0 .. max(rdb_blocks_hi, highest chain block). RDB_OK, RDB_ERR_NO_RDB,
   RDB_ERR_IO, or RDB_ERR_RANGE over BK_TABLE_MAX_BLOCKS. */
int  bk_table_range(BlockIO io, void *ctx, uint32_t *count);
/* Can a table backup go onto this drive? 0 ok; else BK_NO_* */
enum { BK_OK = 0, BK_NO_BLOCKSIZE, BK_NO_ROOM, BK_NO_SIZE, BK_NO_START, BK_NO_ENV, BK_NO_4G, BK_NO_2G };
int  bk_table_fits(const BkHeader *h, uint32_t drive_block_bytes, uint32_t drive_blocks);
/* Partition restore decision (the spec's table). target_env is the target's DosEnvec. */
int  bk_part_fits(const BkHeader *h, uint32_t tgt_first_block, uint32_t tgt_blocks,
                  const uint32_t *target_env, uint32_t target_env_longs, uint32_t *need_blocks);
int  bk_part_limits(uint32_t first_block, uint32_t blocks);  /* BK_OK, BK_NO_4G or BK_NO_2G */
/* Name a table block for a verify report: "RDSK", "PART DH0", "FSHD", "LSEG", "BADB" or "other". */
void bk_block_name(const uint8_t blk[512], char out[40]);
```

- [ ] **Step 1:** Write `tests/test_backup.c` with these tests:
  - `test_header_roundtrip`: encode a fully filled table header and a partition header, then decode them. Every field is equal and `bk_decode` returns 0.
  - `test_header_corrupt`: flip one byte of the checksummed area, then of the magic, then set kind 3. Each case gives -1.
  - `test_sum`: `bk_sum_add` over two halves equals the sum over the whole.
  - `test_table_range`: in-memory images built with `rdb_serialize`:
    - a plain table gives `rdb_blocks_hi + 1`;
    - an FSHD/LSEG chain placed past `rdb_blocks_hi` extends it;
    - a chain block at 9000 gives `RDB_ERR_RANGE`;
    - a blank image gives `RDB_ERR_NO_RDB`.
  - `test_table_fits`:
    - Same drive gives `BK_OK`.
    - Block bytes 1024 gives `BK_NO_BLOCKSIZE`.
    - A drive one block short of the last partition's end (`(hi_cyl+1)*heads*sectors`) gives `BK_NO_ROOM`. Exactly that many blocks gives `BK_OK`.
    - `need_blocks` is filled at backup time from the parsed model.
  - `test_part_fits`: one case per row of the spec's table.
    - **FFS:** the same size at another start gives `BK_OK`; one more block gives `BK_NO_SIZE`.
    - **PFS3:** larger gives `BK_OK`; smaller gives `BK_NO_SIZE`.
    - **SFS:** the same size at another start gives `BK_NO_START`.
    - **Unknown `0x12345678`:** larger gives `BK_NO_SIZE`.
    - **Settings:** a different `de_SizeBlock` (env[1]) or `de_Reserved` (env[6]) gives `BK_NO_ENV`. `need_blocks` is set.
  - `test_part_limits`:
    - first 0, blocks 4194303 (just under 2 GB with the header) gives `BK_OK`; 4194304 gives `BK_NO_2G`;
    - first 8388000 with blocks 1000 gives `BK_NO_4G`.
  - `test_block_name`: RDSK, PART "DH1", FSHD, LSEG, BADB and a zero block.
- [ ] **Step 2:** Add the test to `tests/run-host-tests.sh` and run it: `bash tests/run-host-tests.sh`. Expect a link failure for the `bk_*` functions.
- [ ] **Step 3:** Implement `src/backup.c`.
  - The header is big-endian at fixed offsets, with the checksum long set so the 128 longs sum to 0.
  - `bk_table_range` walks the RDSK, the PART chain, the FSHD chain with each LSEG chain, and the BADB chain, in the way `rdb_parse` does.
  - DosEnvec indexes: SizeBlock is 1, Reserved 6, LowCyl 9, HighCyl 10, DosType 16.
  - FS family comes from the top 3 bytes: `DOS`, `PFS`/`PDS`, `SFS`.
- [ ] **Step 4:** Run `bash tests/run-host-tests.sh`. All tests pass.
- [ ] **Step 5:** Commit: `feat: backup file format and restore rules`.

### Task 2: The MountList (`rdb_read_part_env`, `src/mountlist.c`)

**Files:**
- Modify: `src/rdb.h`, `src/rdb.c`, `tests/test_rdb.c`
- Create: `src/mountlist.h`, `src/mountlist.c`, `tests/test_mountlist.c`

**Interfaces (produces):**
```c
/* rdb.h: the PART block of partition `index` (chain order). env[0..n-1] as stored,
   *n = de_TableSize+1 capped at max; flags = pb_Flags. RDB_OK / NO_RDB / IO / RANGE. */
int rdb_read_part_env(BlockIO io, void *ctx, int index, uint32_t *env, uint32_t max,
                      uint32_t *n, uint32_t *flags, uint32_t *first_block);
/* mountlist.h: one entry. Returns chars written (excl. NUL), or -1 if out is too small. */
typedef struct { uint32_t stack, pri, globvec; int known; } MlFsInfo;  /* from the FSHD, known=0 → defaults */
int ml_entry(char *out, int outsz, const char *name, const char *driver, uint32_t unit,
             uint32_t flags, const uint32_t *env, uint32_t n, const MlFsInfo *fs);
```

- [ ] **Step 1:** Write the tests.
  - **`test_read_part_env` (in `test_rdb.c`):**
    - A serialized model returns the DosEnvec, `n == 17`, the flags and the PART block number.
    - A PART block hand-shortened to `de_TableSize` 11 gives `n == 12`.
    - Index 5 of 2 gives `RDB_ERR_RANGE`.
  - **`test_mountlist.c`:** golden text for three entries:
    - an FFS `DOS\3` partition (contains `FileSystem = L:FastFileSystem`);
    - a PFS3 one (contains `* FileSystem = L:pfs3aio` and the note line);
    - an SFS one (`* FileSystem = L:SmartFilesystem`).
  - **Every entry** has these fields in this order: `Device`, `Unit`, `Flags`, `Surfaces`, `BlocksPerTrack`, `SectorSize`, `Reserved`, `PreAlloc`, `Interleave`, `LowCyl`, `HighCyl`, `Buffers`, `BufMemType`, `MaxTransfer`, `Mask`, `BootPri`, `DosType`, `StackSize`, `Priority`, `GlobVec`, then `Mount = 1` unless `RDB_PBFF_NOMOUNT`, then `#`. The values are in hex where the MountList convention uses hex (`DosType`, `Mask`, `MaxTransfer`).
  - **Edge cases:**
    - a short env (n 12) uses the same defaults `rdb_parse` uses;
    - a too-small buffer returns -1.
- [ ] **Step 2:** Run the host tests. They fail to link.
- [ ] **Step 3:** Implement `rdb_read_part_env` by walking the chain the way `rdb_patch_part` does, then implement `ml_entry`.
  - Use the defaults when `known == 0`: stack 16384, pri 10, globvec -1. These are what `fsres.c` uses for a mount; check that file and use its constants.
- [ ] **Step 4:** Host tests pass.
- [ ] **Step 5:** Commit: `feat: read a partition's DosEnvec and write MountList entries`.

### Task 3: Copying, inhibit and mount (`src/device.c`, `src/ops.c`, `src/format.c`)

**Files:**
- Modify: `src/device.h/.c`, `src/ops.h/.c`, `src/format.h/.c`

**Interfaces (produces, Amiga only):**
```c
int dev_read_blocks (DeviceHandle *h, ULONG block, ULONG count, UBYTE *buf);   /* 0 or io_Error */
int dev_write_blocks(DeviceHandle *h, ULONG block, ULONG count, UBYTE *buf);
/* format.h: mount partition part_index live the way format_partition does for an
   unmounted partition, without formatting. FMT_OK or FMT_ERR_*. format_partition uses it. */
FmtResult format_mount_partition(const char *driver, uint32_t unit, const RdbModel *m, int part_index);

/* ops.h */
typedef struct {
    int  (*progress)(uint32_t done, uint32_t total, void *ud);  /* nonzero = stop */
    void *ud;
} OpsProgress;
enum { OB_OK = 0, OB_REFUSED, OB_FILE, OB_READ, OB_WRITE, OB_VERIFY, OB_STOPPED, OB_DIFFERS };
/* Each returns OB_*; on OB_REFUSED, ops_why() holds one line saying why. */
int ops_backup_table (const char *drv, uint32_t unit, const char *path);
int ops_verify_table (const char *drv, uint32_t unit, const char *path, void (*diff)(uint32_t blk, const char *name));
int ops_restore_table(const char *drv, uint32_t unit, const char *path, int test);
int ops_backup_part  (const char *drv, uint32_t unit, int index, const char *path, const OpsProgress *pr);
int ops_verify_part  (const char *drv, uint32_t unit, int index, const char *path, const OpsProgress *pr,
                      uint32_t *ndiff, uint32_t first_diffs[4]);
int ops_restore_part (const char *drv, uint32_t unit, int index, const char *path, int test, const OpsProgress *pr);
int ops_mountlist    (const char *drv, uint32_t unit, int index /* -1 all */, const char *path);
const char *ops_why(void);
int ops_peek_kind(const char *path, BkHeader *h);   /* 0 ok, -1 not an HDPart backup */
```

These are the rules to implement, each from the spec:

- **`dev_rw` gains a length:**
  - `dev_read_block` and `dev_write_block` stay single-block.
  - The byte offset is computed 32-bit, and `block + count` must not pass 8388608 (4 GB): return `IOERR_BADLENGTH`.
- **Table backup:**
  - reads `bk_table_range` blocks;
  - fills the header from `rdb_parse` and `dev_geometry`, including `need_blocks` and `model`;
  - writes header + blocks;
  - deletes the file on any failure.
- **Table restore:**
  - `ops_peek_kind`;
  - a full read pass checking `data_sum` and the length;
  - then `bk_table_fits` against `dev_geometry`;
  - then the refusals (boot disk; any partition on the disk mounted, via `safety_live_list`);
  - with `test` set, stop here and return `OB_OK`;
  - then write the blocks and read each chunk back to compare (`OB_VERIFY` on a difference).
  - The model-differs warning goes through `ops_why()` with `OB_OK`. The callers print it.
- **Partition backup:**
  - `bk_part_limits`;
  - refuse the SYS: partition (the lock of the `SYS` assign, as `safety.c` finds the boot port, compared with the partition's DOS port);
  - open the file, then compare `((struct FileHandle *)BADDR(fh))->fh_Type` with the partition's handler port (`DeviceProc` of its live name). If they're equal, refuse;
  - `Inhibit(name, DOSTRUE)`;
  - copy in chunks with `AllocMem(chunk, bufmemtype)`. if the buffer's last byte address `& ~mask` is nonzero, free it and try `MEMF_24BITDMA`, then `MEMF_CHIP`;
  - call `progress` each chunk;
  - `Inhibit(name, DOSFALSE)` on every exit path;
  - delete the file on failure or stop.
- **Partition verify:** the same refusals and inhibit as backup. It counts differing blocks and keeps the first four.
- **Partition restore:**
  - `ops_peek_kind` must give `BK_PART`;
  - `bk_part_limits` on the target;
  - refuse the boot disk;
  - `bk_part_fits` against the target's env from `rdb_read_part_env`;
  - refuse a non-ROM DosType with no FSHD for it in the target's table;
  - refuse a target mounted with a different DosType (`MountedPart.dos_type`);
  - a full checksum pass over the file;
  - with `test` set, return `OB_OK`;
  - patch DosType through `rdb_patch_part` if it differs;
  - inhibit if mounted, write chunks with read-back compare, uninhibit;
  - if it was not mounted, `format_mount_partition`.
- **`ops_mountlist`:** one `ml_entry` per partition (or just `index`), with `MlFsInfo` from the matching FSHD in the parsed model. A header comment names the disk.

- [ ] **Step 1:** Refactor the mount half of `format_partition` into `format_mount_partition`, with no change in behaviour.
- [ ] **Step 2:** Run `make` and `make hd`, then `make target-test` on KS 3.1. Format and the fresh-mount test still pass.
- [ ] **Step 3:** Add `dev_read_blocks` and `dev_write_blocks`, and the `ops_*` functions above.
- [ ] **Step 4:** Run `make`. It builds with no warnings.
- [ ] **Step 5:** Commit: `feat: back up, verify and restore a table or a partition; MountList export`.

### Task 4: The command line verbs (`src/cli.c`)

**Interfaces (consumes):** Task 3's `ops_*` functions, `resolve()`, `not_boot_disk()`, `o_*`/`refuse()` output, `RC_*`.

The templates:
```
T_BACKUP    "PART,DRIVER/K,UNIT/K/N,TO/A/K"
T_VERIFY    "PART,DRIVER/K,UNIT/K/N,FROM/A/K"
T_RESTORE   "PART,DRIVER/K,UNIT/K/N,FROM/A/K,FORCE/S,TEST/S"
T_MOUNTLIST "PART,DRIVER/K,UNIT/K/N,TO/A/K"
```

- **With `PART`,** resolve it as `SET` does.
- **Without `PART`,** `DRIVER` and `UNIT` are required: refuse with the template.
- **`RESTORE`** reads the kind first. A table file with `PART`, or a partition file without `PART`, is refused with a line saying which it is.
- **Without `FORCE` and `TEST`,** `RESTORE` prints what would happen and returns 10, as the layout verbs do.
- **Ctrl-C** goes through the progress callback (`SetSignal(0, SIGBREAKF_CTRL_C)`). The command line prints dots every 5%, which `QUIET` drops.
- **Usage text and dispatcher** get the four verbs.

- [ ] **Step 1:** Implement, then run `make obj/cli.o`. It compiles.
- [ ] **Step 2:** Commit: `feat: BACKUP, VERIFY, RESTORE and MOUNTLIST on the command line`.

### Task 5: The window (`src/gui.c`)

- **Disk menu:** after Quick setup..., a bar, then Back up table..., Restore table..., Verify backup..., Export MountList....
- **Partition menu:** after Format..., Back up..., Restore....
- **Enabling:**
  - The table items need a loaded table.
  - Export needs a loaded table with partitions.
  - The partition items need a selection.
  - Verify needs a selected disk. It takes either kind: a partition file verifies the partition with the backup's name on this disk; if there's none, the selected one, after asking.
- **Save requester:** `gui_pick_save()`, which opens asl with `ASLFR_DoSaveMode` and falls back to the typed-path dialog `gui_pick_file` uses. Opening uses `gui_pick_file`.
- **Confirmations:**
  - Restore table goes through the same unsaved-edit prompt and mounted/boot-disk confirmation as Save.
  - Restore partition gets a confirmation naming the target, its size and "if stopped or failed, DH1 is left damaged".
- **Progress:** the partition copies show the Quick setup working window, or a small window in the same style, with a percent line and Stop.
- **After a table restore,** the window refreshes from the disk, as Refresh does.
- **Results** use `gui_request`, with the same wording as the command line.

- [ ] **Step 1:** Implement, then run `make` and `make hd`.
- [ ] **Step 2:** Do a quick manual pass in WinUAE (KS 3.1): open each menu item once.
- [ ] **Step 3:** Commit: `feat: backups and MountList export in the window`.

### Task 6: On-target tests and docs

- **New `cli.mjs` scenario `backup`** on KS 2.04, 3.1 and 3.2. It boots from the directory, with the card as before.
  1. `BACKUP DRIVER UNIT TO=` to a host directory, then `SET DH1 BOOTPRI=3 FORCE`, then `VERIFY` (rc 5). Then `RESTORE FORCE` (rc 5), and `VERIFY` again (rc 0). Check that the card's table blocks are byte-equal to the backup file, from the host.
  2. Copy files onto DH1, `BACKUP DH1 TO=`, `RESTORE DH2 FROM= FORCE` (DH2 the same size, unmounted), then `Mount`/`List DH2:`. The files are there.
  3. The refusals:
     - restore to a smaller partition (10);
     - an SFS backup to another start (10);
     - `BACKUP DH1 TO=DH1:x` (10, with no hang);
     - `RESTORE` without `FORCE` (10);
     - a truncated file (10, the card unchanged);
     - `BACKUP` of SYS: in the reboot scenario (10).
  4. `MOUNTLIST DRIVER UNIT TO=`: the host checks the text, then the guest runs `Mount DH1: FROM=` on an unmounted partition and lists it.
  5. Ctrl-C during `BACKUP DH1` (a `Break` from another CLI), then `Info` shows DH1 is no longer inhibited.
- **`run.mjs`** gets a check that the new menu items exist and are enabled or disabled as specified.
- **`README.md`** gets a "Backups" section and the four verbs in the command line section. **`tests/target/README.md`** documents the new scenario.

- [ ] **Step 1:** Write the scenario and run `make target-cli` on all three Kickstarts. All pass.
- [ ] **Step 2:** Run `make target-test` and `make target-quick` on all three. All pass.
- [ ] **Step 3:** Update the docs, then commit: `test: backup scenario; docs: backups and MountList`.
