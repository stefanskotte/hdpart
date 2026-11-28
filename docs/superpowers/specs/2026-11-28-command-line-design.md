# Command line: design

Date: 2026-11-28. Size: a project, shipped in two releases.

## Why

HDPart's window is for people. Scripts need the same features from the Shell. The first user is Pillock on the WifiFloppy / WifiRom Discord channel. He wants a startup script that sets boot priorities ("DH0 to 2, DH1 to 0") and reboots only when something changed. He had a separate tool written for it. The user's decision is that HDPart should do this itself, so nothing is duplicated, and that every feature of the window should eventually be scriptable.

Today the only command is `HDPart scan`, which prints the disks it finds. Any other argument opens the window.

## Goals

- Every feature of the window can be run from the Shell or a script, with the same safety rules as the window.
- Partitions are found by name (`DH0` or `DH0:`), so a script doesn't need to know the driver or unit.
- A command that finds nothing to change writes nothing, and a script can tell whether something changed.
- Output a person can read, with fixed columns a script can rely on.

## Non-goals

- No interactive prompts in the command line. Anything that would ask in the window either refuses or needs `FORCE`.
- No new features the window doesn't have, apart from the reboot.
- No host-side (macOS/Linux) command line. amitools' rdbtool already covers disk images.

## Anti-goals

- **A reboot loop.** A script that runs at every boot must reach a state where HDPart changes nothing and doesn't reboot.
- **Losing data in fields HDPart doesn't show.** Changing one setting must not rewrite or reset anything else on the disk.
- **Two behaviours for one feature.** If the window and the Shell handle the same operation, they must run the same code and the same checks.

## Scope and order (the user's decision)

1. **Release 1 (0.15):**
   - Pillock's case.
   - The read-only commands.
   - Every setting of an existing partition that doesn't move it.
2. **Release 2:** everything that changes the layout or erases data. That is:
   - init;
   - add, delete, resize and split partitions;
   - filesystems: add, remove, copy from another disk;
   - format;
   - load driver;
   - Quick setup.

The whole command set is designed now so the two releases stay consistent. The release 2 parts are only sketched here, and get their own plan later.

## Approaches considered (for how the commands look)

1. **A verb, then AmigaDOS arguments per verb**, for example `HDPart SET DH0 BOOTPRI=2`. HDPart reads the first word, then calls `ReadArgs` with that verb's template. `HDPart SET ?` prints that verb's template, as AmigaDOS commands do. **My pick:** it grows to release 2 without one huge template, and it matches what Amiga users know from `Assign`, `Info` and the like.
2. **One flat template**, for example `HDPart PART=DH0 BOOTPRI=2 ...`. Simple for release 1, but by release 2 every option of every operation shares one template, and options that don't belong together can be combined.
3. **A command file** that HDPart reads and runs (`HDPart RUN script`). Powerful, but it's a second scripting language next to AmigaDOS's own.

## The commands

Names are case-insensitive. A partition can be given as `DH0` or `DH0:`. `DRIVER/K` and `UNIT/K/N` (the unit as HDPart numbers it, e.g. `13` for SCSI ID 3, LUN 1) narrow the search to one disk. They're required when two disks hold a partition of the same name: HDPart then refuses and lists where it found the name.

### Release 1

- `HDPart LIST [DRIVER/K] [UNIT/K/N]`: every disk HDPart finds, then each disk's partitions. One line per partition: name, filesystem, start and end cylinder, size, bootable, boot priority. `HDPart scan` stays as a synonym, so old scripts keep working.
- `HDPart SHOW PART/A [DRIVER/K] [UNIT/K/N]`: everything the details panel and the Edit dialog show for one partition:
  - name and filesystem (DosType);
  - cylinders and size;
  - bootable and boot priority;
  - MaxTransfer, Mask, Buffers and buffer memory type;
  - whether it is mounted, and the live device name.
- `HDPart SET PART/A [DRIVER/K] [UNIT/K/N] [NAME/K] [FS/K] [BOOTABLE/K] [BOOTPRI/K/N] [MAXTRANSFER/K] [MASK/K] [BUFFERS/K/N] [BUFMEM/K] [REBOOT/S]`:
  - `FS` takes a DosType (`DOS3`, `0x444F5303`, `PFS3`) or the window's names (`FFS`, `FFS-INTL`, `FFS-INTL-DC`, `OFS`...).
  - `BOOTABLE` takes `YES`/`NO`.
  - `MAXTRANSFER`, `MASK` and `BUFMEM` take a number (hex with `0x`, or decimal) or the window's preset names (`IDE-SAFE`, `DEFAULT`, `ANY`...).
  - The checks are the window's own, for example the length of a name, an unknown DosType, or a name another partition already has.
- `HDPart BOOTPRI PAIRS/M/A [REBOOT/S]`, for example `HDPart BOOTPRI DH0=2 DH1=0 REBOOT`. Pillock's case in one line: several partitions, possibly on several disks, with one reboot at most. *(My call. A script can't easily combine "did anything change?" across several SET calls in AmigaDOS, so the common job gets its own command.)*

### Release 2 (sketch)

- `INIT`, `ADD`, `DELETE`, `RESIZE`, `SPLIT`, `FORMAT`, `FILESYSTEM ADD|REMOVE|COPY`, `LOADDRIVER`, `QUICKSETUP`.
- All of them need `FORCE` to write, and use the same checks as the window, including refusing the disk you booted from for anything that moves or erases partitions.
- `QUICKSETUP` needs the same hardware checks as the wizard.

## How release 1 writes

- **Change in place.** SET and BOOTPRI read the partition's own PART block, change only the fields asked for, set the checksum and write that one block back. They don't rewrite the whole table: the Save path rewrites every block, which on a table another tool wrote would reset fields HDPart doesn't model (DevFlags, the other DosEnvec fields) and rewrite the embedded filesystems. Then they read the block back and compare.
- **Nothing to change means no write.** If every requested value already matches, nothing is written.
- **The disk you booted from is allowed.** These changes don't move any partition or touch any data, so they're allowed on the boot disk and on disks with mounted volumes, without `FORCE`. HDPart prints that the change takes effect after a reboot.
- **Partitions in a group write all or nothing.** For BOOTPRI with several partitions, every partition is found and every value checked before anything is written. On a write failure, HDPart stops and reports what it wrote and what it didn't.
- **Reboot.** With `REBOOT`, HDPart reboots only when something was written. Before `ColdReboot()` it waits a few seconds so filesystems can write their dirty buffers, and prints that it's rebooting.

## Return codes

| Code | Meaning |
|---|---|
| 0 | Done, nothing needed changing (or a read-only command). |
| 5 (WARN) | Done, and something was written. A script can test it with `IF WARN`. |
| 10 (ERROR) | Bad arguments; partition not found; ambiguous name; a value the window would refuse. Nothing was written. |
| 20 (FAIL) | A write or read-back failed. The message says which partitions were written. |

WARN on success is my call. The default `FAILAT 10` lets a script carry on, and it's the only return code an AmigaDOS script can test without extra tools.

## The engine side

- A new engine function finds a partition's PART block by name and patches named fields in place, with the checksum. It's host-testable with the test images.
- Finding partitions by name across disks uses Scan (`discover_disks`) and the table reader that already exist.
- **Shared code with the window.** Release 1 shares the value checks, the DosType and preset names, and the help text the Edit dialog uses. Those move out of `src/gui.c` into a module both use.
- **Before release 2:** the Save path's safety checks move out of `src/gui.c` the same way. That covers the boot-disk and mounted-volume checks, staging the embedded filesystems, and the write-and-verify. Format's checks and Quick setup's checks before erasing move too. The window then calls the moved code, so it behaves exactly as now.

## Testing

- **Host tests:**
  - the in-place patch: one field changed, every other byte of the block unchanged, valid checksum;
  - no write when the values already match;
  - parsing the FS names, preset names and numbers;
  - the not-found and ambiguous-name cases.
- **On-target (WinUAE, KS 2.04, 3.1, 3.2), using a script on the boot disk:**
  - `LIST` and `SHOW`;
  - `SET` on a partition of the disk you booted from;
  - `BOOTPRI DH0=2 DH1=0 REBOOT` reboots once, and on the next boot changes nothing and doesn't reboot;
  - the return codes;
  - checking with `rdbcheck.mjs` that only the intended fields changed.
- The window's suites (`make target-test`, `make target-quick`) still pass, since some code moves out of `src/gui.c`.

## Left to the builder

- Exact column layout of `LIST` and `SHOW`, as long as it's fixed and documented in the README.
- How long to wait before rebooting.
- How the on-target harness runs Shell commands (a generated startup-sequence is the obvious way).
- The module name for the code shared with the window.

## Decisions after the builder check

The user pre-approved the design and asked to build straight away, so these are my calls, settled from the reviewer's questions.

1. **Which `DH0`.** A name is first looked up among the mounted DOS devices. A mounted name is unique, so this is the name the running system uses, and it costs no disk scan. HDPart finds the device's driver, unit and cylinders, and picks the partition with those cylinders in that disk's table. If nothing is mounted by that name, HDPart scans the disks' tables. More than one match is an error that lists them. `DRIVER/K` and `UNIT/K/N` narrow the table search, and `BOOTPRI` takes them too.
2. **Window and Shell write differently, for now.** The window's Save keeps rewriting the whole table. Moving it to in-place writes for settings-only edits is a change to the window, left out of release 1. This is a deliberate exception to "two behaviours for one feature", for writes only. The value checks and the names are shared.
3. **`FS=`.**
   - ROM types (`DOS\0`..`DOS\7`) are always accepted.
   - Any other DosType needs a handler of that family embedded on the same disk, as in the window, where non-ROM types come from the disk's filesystems. Otherwise HDPart refuses, unless `FORCE` is given.
   - Changing the filesystem of a mounted partition also needs `FORCE`, because its volume won't be readable as the new type until it's reformatted.
   - "Unknown DosType" means one that can't be parsed.
4. **`BOOTPRI` leaves the Bootable flag alone.** If a partition isn't bootable, HDPart prints a note saying the priority won't matter until it is, and how to make it bootable (`SET <name> BOOTABLE=YES`).
5. **Name clashes.** `NAME=` refuses a name another partition on the same disk has, and a name a different mounted device already has.
6. **A field past the end of a short DosEnvec.** If a table's DosEnvec is too short to hold a field being set, the table size is raised to cover it. The fields in between get the values HDPart already reads for a missing field, so their meaning doesn't change.

## Release 2 in detail (2026-11-28)

The user asked for the second half straight after release 1, under the same pre-approval, so these are my calls.

**Commands.**

| Command | What it does |
|---|---|
| `INIT DRIVER/A/K UNIT/A/K/N` | A new, empty table from the disk's geometry. |
| `ADD DRIVER/A/K UNIT/A/K/N [NAME] [SIZE] [FS] [BOOTABLE] [BOOTPRI] [MAXTRANSFER] [MASK] [BUFFERS] [BUFMEM]` | A new partition at the start of the largest free gap. `SIZE` is in MB; leave it out to fill the gap, as the window's New does. The name defaults to the lowest free `DH<n>`. |
| `DELETE <part>` | Removes a partition. |
| `RESIZE <part> SIZE=<MB> [START]` | Moves the end edge, or the start edge with `START`, as the Resize dialog does. |
| `SPLIT DRIVER/A/K UNIT/A/K/N COUNT/A/N [FS]` | Splits the largest free gap into equal partitions, as the Split dialog does. A disk with no table starts from an empty one. |
| `FILESYSTEM LIST\|ADD\|COPY\|REMOVE DRIVER/A/K UNIT/A/K/N [FILE] [DOSTYPE] [FROMDRIVER] [FROMUNIT]` | The Filesystems dialog. See below for the details. |
| `FORMAT <part> [NAME=<volume>]` | Formats the partition into an empty volume, live, through `format_partition` as the window does. |
| `LOADDRIVER FILE/A` | Loads a `.device` so `LIST` and the rest can reach it. |
| `QUICKSETUP [WORK] [GAMES] [DEMOS]` | Quick setup without its window. See below for the details. |

**`FILESYSTEM` details:**
- `ADD` reads a handler file. The DosType is detected, or given with `DOSTYPE`. It replaces an embedded filesystem of the same DosType.
- `COPY` takes one from another disk's table (`FROMDRIVER`, `FROMUNIT`, and `DOSTYPE` to pick one).
- `REMOVE` is refused while a partition uses the filesystem.
- Unlike the window's Save, an embedded filesystem no partition uses yet is kept, so `SET FS=` can use it next.

**`QUICKSETUP` details:**
- With no extras, only System is made.
- It runs the wizard's own code: the same refusals, the same re-checks, the same steps.
- A card whose old volumes were mounted gets the table with the marker, as in the wizard. Then the same command, after a restart, finishes the card.
- A marked card is always finished as its marker says.

**Rules for every command here:**
- Writing needs `FORCE`. `TEST` shows the result and writes nothing (return code 5, meaning it would write).
- The disk you booted from is refused, even with `FORCE`. Use the window, which warns and lets you override.
- A mounted partition that would be removed, moved or resized is refused, even with `FORCE`. That includes every partition, for `INIT`.
- `FORMAT` refuses the boot disk, as the window does. On a mounted partition it reformats the volume, as the window does after its confirmation, and needs `FORCE` like every write.
- Every table write goes through one shared write-and-verify function (`src/ops.c`, moved from the window's Save path), which the window's Save and Quick setup also use.

**Testing:** `make target-cli` gains three scenarios:
- `layout` covers every command on a blank card, including formatting a fresh FFS and a fresh PFS3 partition. It also covers the refusals for mounted partitions.
- `quick` runs `QUICKSETUP` on emulated IDE, and on KS 2.04 checks that an A500+ is refused.
- `reboot` checks that layout commands on the disk you booted from are refused.
