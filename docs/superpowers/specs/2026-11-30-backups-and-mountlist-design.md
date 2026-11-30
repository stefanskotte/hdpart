# Backups and MountList export: design

## Intent

Comparing HDPart with ChuckyGang's AmiPart (formerly DiskPart) showed where HDPart falls short. Three gaps are worth closing for HDPart's CF/SD audience:

1. Back up, restore and verify the partition table.
2. Export a MountList.
3. Back up one partition to a file and restore it.

The table backup is a cheap safety net before anyone presses Save or uses `FORCE`. The partition backup lets someone keep a known-good Workbench partition, or move one to a new card. The MountList helps people who mount partitions by hand, for example on another machine or under an emulator.

Each feature goes in both the window and the command line, matching how the command line work was done.

The user's rule: **no code is copied from AmiPart**. These features are built from HDPart's own engine, safety rules and workflow.

## Goals

- **Table:** back up the whole RDB area to a file, verify a disk against it, and restore it, with the same safety rules as any other table write.
- **MountList:** export a classic `DEVS:MountList` for one disk, either every partition or a single one.
- **Partition:** back up one partition's blocks to a file, verify against it, and restore it onto a partition that can hold it.
- **Both places:** everything works from the window and from the command line, with the existing return codes (0/5/10/20) and `FORCE`/`TEST`.

## Non-goals

- **Disk image (`.hdf`) files.** The user dropped these: images are many gigabytes and too slow to work with on an Amiga. That rules out opening images, imaging a whole disk and creating images.
- **Resizing a filesystem with its data** (grow or shrink), moving a partition's data, and rescuing a lost table. The user dropped all three.
- **Splitting a backup larger than 2 GB across several files.** It isn't needed now (see Constraints).
- **Compressing backups.**
- **Automatic backups before Save.** It isn't asked for. It's a possible follow-up once the backup exists.

## Anti-goals

- **A restore that damages a disk without telling you,** for example one that lands on a disk or partition it doesn't fit.
- **A partition backup that hangs the machine** by writing its file onto the partition being backed up while that partition is locked.
- **A "successful" backup that can't be restored,** for example a truncated file or an unchecked short read.

## Constraints

- **Platform:**
  - Kickstart 2.04 (V37) and up.
  - Freestanding 68000 build with no libc.
  - Nothing big on the stack.
  - Buffers allocated with the memory type the partition's settings require (BufMemType and Mask), because some controllers can only transfer to certain memory.
- **The 4 GB limit (user's decision):** HDPart's block I/O uses a 32-bit byte offset (`dev_rw` in `src/device.c`), so it reaches only the first 4 GB of a disk. A partition that ends beyond 4 GB is refused for backup, verify and restore, with a clear message. 64-bit access (TD64/NSD) is later, separate work.
- **The 2 GB limit:** dos.library V37 file offsets and sizes are signed 32-bit, so a file stops at 2 GB. A partition backup larger than that is refused before anything is read, with the size stated.
- **Testing:**
  - Pure logic lives in host-testable modules, as `presets.c`, `cliutil.c` and `rdb.c` do today.
  - Every feature is checked in the emulator on KS 2.04, 3.1 and 3.2 before release (`make target-test` plus the `target-cli` scenarios).
- **Return codes, as today:** 0 nothing changed, 5 written (or would be with `TEST`), 10 refused, 20 a write or read-back failed.

## Approaches considered

1. **One generic block-range backup with a kind field in the header (chosen).** A table backup and a partition backup share one file layout. Each is a header followed by raw 512-byte blocks.
   - The header records the kind, the geometry and the disk model, plus the partition's settings for a partition backup.
   - The same reader, verifier and writer serve both kinds. `VERIFY` and `RESTORE` read the header to see which kind a file is.
2. **A table backup that stores the parsed model** (for example as text), not raw blocks. It would be easy to read, but it can't bring back blocks HDPart doesn't parse: bad-block lists, other tools' extensions, unknown LSEG content. Rejected, because a backup must restore exactly what was there.
3. **Separate file formats and verbs for table and partition.** These would be more verbs, with code doing the same job twice. Rejected.

## Design

### File layout (both kinds)

Block 0 of the file is a 512-byte header, big-endian. The rest of the file is the raw blocks in order.

| Field | Contents |
|---|---|
| Magic | `HDPB` (4 bytes) and a format version (1) |
| Kind | 1 = table, 2 = partition |
| Source | Disk geometry (cylinders, heads, sectors, block bytes) and the disk model string as HDPart shows it |
| Range | The first disk block saved and the block count |
| Partition only | The partition's name, its cylinder range, and its whole DosEnvec as it was in its PART block, from `de_TableSize` through the last field present |
| Data checksum | A 32-bit sum of the data blocks, so a damaged file is caught before it is written anywhere |
| Header checksum | Same rule as an RDB block: the header's longs sum to zero |

The exact offsets are left to the builder. They are pinned by a host test.

### Table backup

- **What it saves:** disk blocks 0 through the RDB area's end (`rdb_blocks_hi` from the RDSK block).
  - The area is extended to the highest block any RDB chain actually uses, if that is higher.
  - It is capped at 8192 blocks, so a nonsense value can't produce a huge file. A table that exceeds the cap is refused, with the reason.
  - This takes in the RDSK, PART, FSHD, LSEG and bad-block blocks, and anything else in the reserved area, byte for byte.
- **No table on the disk:** refused, because there is nothing to back up.
- **Restore checks (my call, after the builder check):**
  - The header records the geometry stored in the RDSK block (cylinders, heads, sectors, block bytes) and the drive's reported block count.
  - Restore requires the same block size, and a drive large enough to hold the restored table's last cylinder. The capacity reported by the target drive is what counts, because the RDSK geometry of the same card can differ by adapter. Otherwise it's refused, and `FORCE` doesn't change that.
  - A different model only prints a warning, so a table can go onto a replacement card of the same size.
  - Blocks are written back, then read back and compared byte for byte (20 if they differ).
- **Restore safety:** the same as any layout write today.
  - Command line: it needs `FORCE`, `TEST` shows what would change, the boot disk is refused, and it's refused if any partition on the disk is mounted.
  - Window: the same checks and prompts as Save.
- **After a restore:**
  - The window reloads the table from the disk. Unsaved edits get the existing prompt first.
  - The table's partitions get mounted the same way as after a Save that changes the layout. (Today that means a reboot, and the message says so.)
- **Verify:** compares the disk's blocks with the file and lists what differs, naming each block as RDSK, PART (with its name), FSHD, LSEG or other.

### Partition backup

- **What it saves:** every block of the partition, from its first cylinder to its last.
- **Copying:**
  - Reads go in chunks of up to the partition's MaxTransfer (64 KB at most).
  - The buffer is allocated with the partition's BufMemType and within its Mask.
- **A mounted partition** is inhibited for the backup, so the copy is consistent, and uninhibited afterwards, even after a failure or a cancel.
  - Before inhibiting, HDPart checks that the target file isn't on that partition. If it is, the backup is refused: the write would hang.
  - The check compares the file's handler with the partition's handler.
- **Boot partition:** backing it up is refused, because it can't be inhibited safely while the system runs from it.
- **Size:** a partition over 2 GB (with the header) is refused before anything is read.
- **Cancel and failure:**
  - The window shows progress with a Stop button. The command line checks Ctrl-C.
  - After a cancel or a failure, the partial file is deleted.
- **Restore: what the target must match.** The filesystem decides this, because some filesystems store their size or position:

  | Filesystem in the backup | Target partition |
  |---|---|
  | FFS/OFS (`DOS\x`) | Exactly the same size in blocks; any start. FFS puts its root block from the size. |
  | PFS3 (`PFS\x`, `PDS\x`) | The same size or larger. PFS3 records its own size, and the space beyond is left unused. |
  | SFS (`SFS\x`) | The same start block and the same size. SFS stores absolute positions. In practice this means restoring to where it came from. |
  | Anything else | Exactly the same size. |

  - **Settings:** block size and Reserved blocks must also match the backup's DosEnvec.
  - **What the restore changes:** the target's DosType is set to the backup's, using the in-place PART patch that `SET` uses. The target keeps its own name, position, boot priority and other settings.
  - **The filesystem's driver (my call):** if the backup's DosType is not a ROM type and the target disk's RDB has no driver for it, the restore is refused. The message points to `FILESYSTEM COPY` / Filesystems... to bring the driver across first.
  - **A mounted target of another type (my call):** if the target is mounted with a different DosType than the backup's, it's refused. Inhibiting would leave the old handler reading the new blocks. Restore it unmounted, or after a reboot.
  - **A mismatch** is refused, with a line saying what the target needs, for example "needs exactly 409,600 blocks; DH2 has 512,000".
- **Which partitions are refused (my call):**
  - Backup and verify refuse only the partition holding SYS:. Any other partition, even on the boot disk, is inhibited and is safe.
  - Restore refuses the whole boot disk, as `FORMAT` does today. To restore a Workbench partition, boot from the HDPart floppy or another disk.
- **Restore safety:**
  - The command line needs `FORCE`, and `TEST` shows the checks without writing.
  - A mounted target is inhibited for the write and uninhibited afterwards, so its filesystem rereads it. This is how Format reformats a mounted partition today.
  - An unmounted target is mounted afterwards the way Format mounts a fresh partition. That code is factored out of `format.c`, not duplicated.
  - Before writing, the file's data checksum is checked in a full read pass.
  - A restore that fails or is cancelled partway leaves the partition damaged. The confirmation says so beforehand, and the result says so if it happens.
- **Verify:** inhibits a mounted partition exactly as backup does (my call), so a live filesystem's writes don't show up as differences. It compares the partition's blocks with the file. It reports the count of differing blocks and the first few block numbers.

### MountList export

- **Format:** a classic `DEVS:MountList`, with one entry per partition (or the one named). It can be read by `Mount` on 2.04 and up.
- **Each entry** carries every field from the PART block:
  - `Device`, `Unit`, `Flags`, `Surfaces`, `BlocksPerTrack`, `SectorSize`, `Reserved`, `PreAlloc`, `Interleave`, `LowCyl`, `HighCyl`, `Buffers`, `BufMemType`, `MaxTransfer`, `Mask`, `BootPri`, `DosType`;
  - plus `StackSize`, `Priority` and `GlobVec` taken from the matching FSHD (or the usual defaults);
  - plus `Mount = 1` when the partition isn't marked "don't mount".
- **The FileSystem line:**
  - The `DOS\x` types get `FileSystem = L:FastFileSystem`, which every Workbench 2.x and 3.x disk has.
  - Others get a commented-out guess, for example `* FileSystem = L:pfs3aio` or `L:SmartFilesystem`. A comment above it says the driver is in the RDB and the line needs to point at the handler on that machine.
- **Read-only:** the disk isn't touched, so it never needs `FORCE`.

### Command line

There are three new verbs. A file's header tells `VERIFY` and `RESTORE` what kind it is.

```
HDPart BACKUP   [PART] DRIVER/K UNIT/K/N TO/A/K
HDPart VERIFY   [PART] DRIVER/K UNIT/K/N FROM/A/K
HDPart RESTORE  [PART] DRIVER/K UNIT/K/N FROM/A/K FORCE/S TEST/S
HDPart MOUNTLIST [PART] DRIVER/K UNIT/K/N TO/A/K
```

- **With `PART`** (for example `DH1`), the verb works on that partition. The partition is resolved the way `SET` resolves it.
- **Without `PART`,** it works on the table of the disk given by `DRIVER`/`UNIT`.
- **`RESTORE` of a partition backup** needs `PART`, the target. `RESTORE` of a table backup needs `DRIVER`/`UNIT` and refuses a `PART`.
- **`VERIFY` return codes:** 0 matches, 5 differs, 10 can't be compared (bad file, or a different geometry or size), 20 a read error.
- **`BACKUP` and `MOUNTLIST`** write only a file. They return 0 on success, and 20 if the file couldn't be written.
- **Templates** follow the existing style. The exact keywords are left to the builder.
- **The usage text and README** get a section for the new verbs.

### Window

- **Disk menu:** Back up table..., Restore table..., Verify backup..., and Export MountList.... Verify takes either kind of file and says which it found.
- **Partition menu:** Back up..., Restore.... Both act on the selected partition.
- **Choosing files:**
  - Saving uses an asl save requester (save mode), falling back to the existing typed-path dialog.
  - Opening uses `gui_pick_file`.
- **Long copies:** the partition backup and restore show a progress window with Stop.
- **Refusals and checks** use the same wording as the command line.

### Code layout (proposed)

- **`src/backup.c/.h` (pure, host-tested):**
  - encode and decode the header;
  - the data checksum;
  - the table range rule;
  - the restore-target decision table for a partition;
  - naming a block in a verify report.
- **`src/mountlist.c/.h` (pure, host-tested):** build the MountList text from an `RdbModel` plus the raw DosEnvec values.
- **`src/device.c`:** a multi-block read and write (`dev_read_blocks` / `dev_write_blocks`) for the partition copy.
- **`src/ops.c`:** the OS parts shared by the window and the command line:
  - copying with a progress callback and a cancel flag;
  - inhibit and uninhibit;
  - the "file on that partition" check;
  - the mount after a restore.
- **`src/cli.c` and `src/gui.c`:** the verbs and the menu items, calling `ops.c`.

## Tests

- **Host tests:**
  - header round trip and corruption detection;
  - the table range rule, including the cap and chains beyond `rdb_blocks_hi`;
  - every row of the partition restore table, for FFS, PFS3, SFS and another type;
  - the block naming in verify reports;
  - a MountList golden-text test for FFS, PFS3 and SFS partitions.
- **On target:** a new `target-cli` scenario on KS 2.04, 3.1 and 3.2.
  - Back up a table, change it with `SET`, verify (rc 5), restore with `FORCE`, then verify (rc 0). The card is diffed with the host reader.
  - Back up a partition with files on it, restore it onto a second partition of the same size, mount it, and compare the files.
  - Check the refusals:
    - the boot disk;
    - a geometry mismatch;
    - a target too small;
    - an SFS backup restored to another start;
    - a backup file on the partition being backed up;
    - a partition over 2 GB.
  - Export a MountList and mount a partition from it with `Mount`.
- **Window:** the existing `target-test` suite still passes, with checks of the new menu items.

## Left to the builder

- Exact header offsets, keyword spellings, the menu shortcut letters, and the wording of messages, within the rules above.
- How the progress window is built (reuse the Quick setup working window if it fits).
- The multi-block read and write use `CMD_READ`/`CMD_WRITE` with a length, keeping the 32-bit offset (see the 4 GB limit).
