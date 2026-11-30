# HDPart

A modern AmigaOS **RDB hard-disk partition tool** for Kickstart 2.04+ (V37+) — a
usable HDToolBox replacement aimed at CF/SD-on-IDE retro setups. GadTools GUI,
single window, runs on a real Workbench or boots standalone from its own floppy.

- **Quick setup:** a guided path for first-timers that gets a CF or SD card ready
  for a Workbench install. See [below](#quick-setup).
- Pick a driver → scan its units → read the Rigid Disk Block → init / partition /
  resize / split → save.
- **SCSI IDs and LUNs:** units are scanned and numbered the way the A4091's
  [mounter](https://github.com/A4091/mounter) does it: `ID + LUN×10`, and the
  Phase V wide scheme (`LUN×10000 + ID×10 + 8`) for IDs 8–15 on wide drivers
  (`a4770.device`, `scsi770.device`, `cybppc.device`). A unit shows as `#ID` or
  `#ID.LUN`. LUNs 1–7 are only tried behind an ID whose LUN 0 answered; one that
  reports no device, or answers exactly like LUN 0, is left out. Saving keeps the
  RDB's last-disk, last-LUN, last-ID and no-reselect flags and its host ID. Tested
  in an emulator on the A3000's scsi.device and on an A4091 with a4091.device
  42.39; wide IDs and real LUNs are not yet tested on hardware.
- **Format** a partition into a ready, empty volume live — no reboot. Won't format
  the disk you booted from.
- **Filesystems:** the ROM ones (FFS/OFS, Intl, DirCache), plus PFS3 and SFS
  handlers embedded in the RDB, loaded from a file or copied from another disk.
- **Guided settings:** presets and help for MaxTransfer, Mask, Buffers and Buffer
  memory, based on what the Kickstart ROMs and PFS3 actually do with them.
- **Drive Bay GUI:** a map of the disk across the top, the partition table and a
  details panel below it, a screen-top Amiga menu bar and keyboard shortcuts. It
  opens on the Workbench screen.
- File pickers use `asl.library` when it's there, which the boot floppy doesn't
  include, and a typed path otherwise. *Load asl.library...* can bring one in from
  another disk.
- **Command line** for scripts: list disks and partitions, show one, change a
  partition's settings, and set boot priorities from the startup-sequence. See
  [below](#command-line).
- Freestanding 68000 build — runs on a stock A500+/A600/A1200/A4000.

![HDPart partitioning a disk](docs/screenshot.png)

## Quick setup

Quick setup is for someone with a new CF or SD card who just wants it ready for
Workbench, without learning what cylinders are. It asks what you want on the
card, shows you the result, erases the card, and makes a System partition and
your choice of Work, Games and Demos, formatted and ready.

| | |
|:---:|:---:|
| ![The Quick setup button in the main window](docs/quick-setup-1-start.png) | ![The card it found, and a warning that it will be erased](docs/quick-setup-2-card.png) |
| Click **Quick setup...** in the main window | It shows the card and warns before erasing |
| ![Work and Games ticked, with a map of the card](docs/quick-setup-3-partitions.png) | ![The last check before erasing](docs/quick-setup-4-ready.png) |
| Tick what you want, and the map follows | One last look before anything is erased |
| ![A checklist of each step as it runs](docs/quick-setup-5-working.png) | ![The finished screen with the next steps](docs/quick-setup-6-done.png) |
| Each step is ticked off as it runs | Then it tells you what to do next |

*Shown in an emulator with a 4 GB card, which is why it's called UAE-IDE.*

**It is for** an A600, A1200 or A4000 with a CF or SD card on the internal IDE
port, started from the HDPart floppy.

**It is not for** an A500, an A3000, SCSI drives, PCMCIA cards or Zorro
controllers, or for anything that needs PFS3 or larger partitions. It uses at
most the first 4 GB of a card and makes partitions of at most 2 GB. For anything
else, use HDPart's main window. On a machine or setup it can't confirm, it says
so and changes nothing.

**How far it has been tested:** in an emulator only. It has not yet been run on
real hardware, or with a real Workbench install. Keep a copy of anything you
care about on the card.

## Command line

With no arguments HDPart opens its window. From the Shell or a script, everything the
window does is a command. Add `?` after one for its template.

```
HDPart LIST [DRIVER=<device>] [UNIT=<n>]
HDPart SHOW <partition>
HDPart SET <partition> [NAME=] [FS=] [BOOTABLE=YES|NO] [BOOTPRI=] [MAXTRANSFER=]
           [MASK=] [BUFFERS=] [BUFMEM=] [FORCE] [TEST] [QUIET] [REBOOT]
HDPart BOOTPRI <partition>=<pri> ... [TEST] [QUIET] [REBOOT]
HDPart BOOTPRI <partition>@<kickstart> ... [TEST] [QUIET] [REBOOT]

HDPart INIT DRIVER=<device> UNIT=<n>
HDPart ADD DRIVER=<device> UNIT=<n> [NAME=] [SIZE=<MB>] [FS=] [the settings SET takes]
HDPart DELETE <partition>
HDPart RESIZE <partition> SIZE=<MB> [START]
HDPart SPLIT DRIVER=<device> UNIT=<n> COUNT=<n> [FS=]
HDPart FORMAT <partition> [NAME=<volume>]
HDPart FILESYSTEM LIST|ADD|COPY|REMOVE DRIVER=<device> UNIT=<n> [FILE=] [DOSTYPE=]
                  [FROMDRIVER=] [FROMUNIT=]
HDPart LOADDRIVER <file>
HDPart QUICKSETUP [WORK] [GAMES] [DEMOS]

HDPart BACKUP    [<partition>] [DRIVER=<device> UNIT=<n>] TO=<file>
HDPart VERIFY    [<partition>] [DRIVER=<device> UNIT=<n>] FROM=<file>
HDPart RESTORE   [<partition>] [DRIVER=<device> UNIT=<n>] FROM=<file> [FORCE] [TEST]
HDPart MOUNTLIST [<partition>] [DRIVER=<device> UNIT=<n>] TO=<file>
```

- **A partition** is named as you know it, `DH0` or `DH0:`. HDPart first looks for a
  mounted device of that name and finds its partition by cylinders, so it works even
  if AmigaDOS renamed the device. Otherwise it looks through every disk's partition
  table. If two disks have a partition of that name, add `DRIVER=` and `UNIT=`.
- **The formatted type.** `SHOW` prints what the volume itself was formatted as, read
  from its first block. `LIST` and the window's details panel flag a partition whose
  volume type differs from its table entry, for example a table that says `DOS\1`
  for a volume still formatted `DOS\3`. Kickstart 1.3 knows only OFS and FFS
  (`DOS\0`, `DOS\1`), so a partition it is to use must say so in both places.
- **Values** are the ones the window offers. `FS=` takes `FFS`, `OFS`, `FFS-INTL`,
  `FFS-DC`, `DOS3`, `PFS3` or a number like `0x444F5303`. `MAXTRANSFER=`, `MASK=`,
  `BUFFERS=` and `BUFMEM=` take a number or the Edit dialog's preset names
  (`IDE-SAFE`, `ZORRO-II-DMA`, `MORE-CACHE`, `CHIP`...). `SIZE=` is in MB.
- **`SET` and `BOOTPRI` only write what you change.** HDPart rewrites just that
  partition's block in the table and reads it back. If everything is already set,
  nothing is written. These don't move partitions or touch their data, so they work
  on the disk you booted from, and take effect after a reboot. Refused without
  `FORCE`: a filesystem with no handler on that disk, and changing the filesystem of a
  mounted partition.
- **Everything else writes only with `FORCE`.** `TEST` shows the result instead.
  - `INIT`, `ADD`, `DELETE`, `RESIZE`, `SPLIT` and `FILESYSTEM` rewrite the whole
    table and read it back, as the window's Save does.
  - `ADD` and `SPLIT` use the largest free space, as New and Split do. `ADD` without
    `SIZE` fills it.
  - `RESIZE` moves the end, or the start with `START`. The partition's data is lost.
  - On a disk with no table, `ADD` and `SPLIT` start from an empty one.
- **Always refused, even with `FORCE`:** changing the layout of the disk you booted
  from, or formatting it, and removing, moving or resizing a mounted partition. The
  window can do some of these, with a warning.
- `FORMAT` formats one partition into an empty volume, live. A mounted one is
  reformatted. A fresh partition is mounted under its name.
- `FILESYSTEM ADD` embeds a handler from a file, `COPY` from another disk's table, and
  `REMOVE` takes one out unless a partition uses it.
- `LOADDRIVER` loads a `.device`, so the other commands can reach its disks.
- `QUICKSETUP` is Quick setup without its window, with the same checks: an A600,
  A1200 or A4000 with one card on the internal IDE port. It makes System plus what
  you name, and formats them. If the card's old volumes were in use, it writes the
  table, and the same command after a restart finishes the card.
- `BACKUP`, `VERIFY`, `RESTORE` and `MOUNTLIST` work on one partition when you name
  it, else on the disk's partition table. See [Backups](#backups).
- `TEST` says what would happen and writes nothing. `QUIET` (on `SET` and `BOOTPRI`)
  prints only errors. `REBOOT` reboots after 5 seconds, and only when something was
  written.

Return codes:

| Code | Meaning |
|---|---|
| 0 | Nothing needed changing (or a command that only reads) |
| 5 (WARN) | Written. With `TEST`: would be written |
| 10 (ERROR) | Refused: bad arguments, partition not found or ambiguous, `FORCE` missing. Nothing written |
| 20 (FAIL) | A write or read-back failed |

Several OS installs on one disk, booting the one that matches the Kickstart:

```
C:Version >NIL: exec.library 47
IF WARN
   HDPart BOOTPRI DH0=2 DH1=0 QUIET REBOOT
ENDIF
```

On the next boot the priorities are already set, so nothing is written and it
doesn't reboot again.

With three or more installs, give each partition the Kickstart it's for instead, as
a release (`1.3`, `3.1`, `3.2`) or an exec version (`34`, `40`, `47`). HDPart gives
the partition for the running Kickstart priority 2 and the rest 0: the one for the
highest Kickstart at or below the running one. Every install's startup-sequence can
carry the same line:

```
HDPart BOOTPRI DH0@3.0 DH1@3.1 DH2@3.2 QUIET REBOOT
```

HDPart needs Kickstart 2.04 or later. With a 1.3 ROM it exits at once (return code
20) and changes nothing, so put `FailAt 21` before it in a startup-sequence that 1.3
also runs. To include a 1.3 install, keep its partition the one that boots by default,
and let the newer ROMs switch away from it and back:

- the 1.3 install's startup-sequence: `HDPart BOOTPRI DH0@1.3 DH1@3.1 QUIET REBOOT`.
  On a 1.3 ROM it does nothing. On a 3.1 ROM it switches to DH1 and reboots.
- the 3.1 install's startup-sequence: `HDPart BOOTPRI DH0=2 DH1=0 QUIET`, which puts
  1.3 back as the default for the next start, without a reboot.

A new card on a second controller, in one go:

```
HDPart SPLIT DRIVER=scsi.device UNIT=1 COUNT=2 FORCE
HDPart FORMAT DH0 NAME=Work FORCE
HDPart FORMAT DH1 NAME=Games FORCE
```

## Backups

HDPart can save a disk's **partition table**, or one **partition**, to a file, check a
disk against it, and put it back. In the window: *Disk > Back up table...*, *Restore
table...*, *Verify backup...*, and *Partition > Back up...*, *Restore...*. From the
Shell: `BACKUP`, `VERIFY` and `RESTORE` (above).

- **A table backup** holds the whole partition table area, filesystem drivers
  included, byte for byte. It restores onto a disk with the same sector size that is
  big enough for its partitions, so a replacement card of the same size works. HDPart
  notes when the card's model differs. Restoring changes the partitions, so reboot
  afterwards.
- **A partition backup** holds every block of the partition. A mounted partition is
  locked while it is copied, so the copy is consistent. Where it can go back:

  | Filesystem | The partition it restores onto |
  |---|---|
  | FFS, OFS (`DOS\x`) | Exactly the same size, anywhere |
  | PFS3 | The same size or larger (the rest stays unused) |
  | SFS | The one it was made from: same start, same size |
  | Others | Exactly the same size |

  Restoring sets the partition's filesystem type to the backup's. A partition that
  wasn't mounted is mounted afterwards, unless it is marked "don't mount".
- **`VERIFY`** returns 0 when the disk matches the backup and 5 when it differs, and
  names what differs. It returns 10 when they can't be compared (another sector size,
  a disk too small, or stopped with Ctrl-C).
- **Refused:**
  - backing up or verifying the partition you booted from;
  - restoring anything onto the disk you booted from (boot from the HDPart floppy);
  - a backup file on the partition being backed up;
  - a filesystem the disk has no driver for;
  - a partition mounted as another filesystem;
  - from the command line, a table restore while one of the disk's partitions is
    mounted.
- **Limits:** HDPart reaches the first 4 GB of a disk, and a backup file stops at
  2 GB, because AmigaOS 2.x and 3.x files do. A partition beyond either is refused
  before anything is read.
- A restore that is stopped or fails leaves that partition damaged. Restore it again.

**MountList:** *Disk > Export MountList...* (every partition), *Partition > Export
MountList...* (the selected one) or `HDPart MOUNTLIST` writes a classic
`DEVS:MountList` entry for each, with all its settings.
FFS partitions get `FileSystem = L:FastFileSystem`. For PFS3 and SFS the driver is in
the partition table, so the entry has a commented-out `FileSystem` line to point at
the handler on the machine that mounts it; their `Mount = 1` is commented out too,
so the entry isn't mounted with the wrong filesystem before you do.

## Credits & attribution

HDPart's RDB handling is **based on `rdbtool`** (part of **amitools**) by
**Christian Vogelgsang, © 2020–2023**. The engine's on-disk RDB layout follows
rdbtool, and the host test suite cross-checks HDPart's output **byte-for-byte
against `rdbtool`** (`tests/verify-rdbtool.sh`). With thanks.

- Docs: https://amitools.readthedocs.io/en/latest/tools/rdbtool.html
- Source: https://github.com/cnvogelg/amitools

Built entirely with **Bartman's `vscode-amiga-debug`** C/C++ toolchain &
extension (m68k-amiga-elf GCC, `elf2hunk`, and the Amiga SDK) — thank you.

- Source: https://github.com/BartmanAbyss/vscode-amiga-debug

## Building

Supports **Bartman's `amiga-debug`** GCC cross-toolchain (`m68k-amiga-elf-gcc` +
`elf2hunk`) as well as **AmigaPorts `m68k-amigaos-gcc`** (on `PATH` or installed
under `/opt/amiga*`):

```sh
# Bartman's VSCode amiga-debug toolchain:
export AMIGA_BIN="$HOME/.vscode/extensions/bartmanabyss.amiga-debug-1.8.2/bin/darwin"  # or .../linux
export PATH="$AMIGA_BIN/opt/bin:$AMIGA_BIN:$PATH"

# Or AmigaPorts m68k-amigaos-gcc (auto-detected on PATH or in /opt/amiga*/bin):
export PATH="/opt/amiga/bin:$PATH"

make            # -> out/HDPart.exe (AmigaDOS hunk) + out/HDPart.elf or .debug (symbols)
make adf        # -> out/HDPart-<ver>.adf  (bootable 880K OFS floppy; needs amitools' xdftool)
```

Host-side RDB engine tests (system `cc`, no toolchain needed):

```sh
./tests/run-host-tests.sh       # unit tests for the RDB engine
./tests/verify-rdbtool.sh       # byte-for-byte cross-check vs amitools rdbtool
```

On-target suite, which drives the real GUI in WinUAE on Kickstart 2.04, 3.1 and
3.2 (needs your own ROMs and a filesystem handler; see
[`tests/target/README.md`](tests/target/README.md)):

```sh
make target-test    # the normal UI, on those three Kickstarts
make target-quick   # Quick setup, on emulated IDE, for every machine whose ROM you set
make target-cli     # the command line, on those three Kickstarts
```

## License

HDPart's own source is released under the **MIT License** — see [`LICENSE`](LICENSE).

amitools / rdbtool are © Christian Vogelgsang and the Bartman toolchain is © its
authors, each under their own license; **HDPart bundles no amitools, Bartman,
Commodore, or Amiga files** (the toolchain, Kickstart ROM, and Workbench fonts are
all external to this repo).

