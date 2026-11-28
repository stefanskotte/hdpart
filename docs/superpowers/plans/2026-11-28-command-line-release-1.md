# Command line, release 1: implementation plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans. The user pre-approved the design and asked to build directly, so this runs natively.

**Goal:** `HDPart LIST`, `SHOW`, `SET` and `BOOTPRI` from the Shell, with in-place PART block writes, return codes 0/5/10/20 and an optional reboot.

**Architecture:** the engine (`src/rdb.c`) gains an in-place PART patch. Pure helpers (preset tables and names, filesystem names, partition-name matching, the resolve decision) live in host-testable modules shared with the window. `src/cli.c` (Amiga only) parses with `ReadArgs` per verb and drives everything.

**Tech Stack:** C, Bartman m68k-amiga-elf GCC, dos.library V37 `ReadArgs`; host tests via `tests/run-host-tests.sh`; WinUAE via a new `tests/target/cli.mjs`.

**Spec:** `docs/superpowers/specs/2026-11-28-command-line-design.md`, including "Decisions after the builder check".

## Global Constraints

- KS 2.04 (V37) and up. There's no libc in the Amiga build. Nothing large goes on the stack: the 4 KB Shell stack is swapped for 64 KB at startup, but keep big tables static anyway.
- Return codes: 0 means nothing changed; 5 means written; 10 means refused, nothing written; 20 means a write or read-back failed.
- Only the PART blocks of the partitions being changed are ever written.

## Review Focus

- **A table written by another tool.** Every byte of the PART block except the fields being set, and the checksum, must stay as it was. A host test compares the whole block.
- **A short DosEnvec** (`de_TableSize` < 16). The size is raised, and the fields in between are filled with the read defaults. Host test.
- **The reboot loop.** On the second boot nothing changes and there's no reboot. Covered by an on-target test that boots from the card it changes.
- **A name mounted under one disk and listed in another disk's table.** The mounted one wins. Covered by a host test of the resolve decision.
- **A name the mount list has, but in a table with different cylinders** (a Mountlist entry, not from an RDB). HDPart refuses with an explanation. Host test.

### Task 1: In-place PART patch (engine)

- Produces in `src/rdb.h`:
  - `RDB_PP_NAME|BOOTABLE|BOOTPRI|DOSTYPE|MAXTRANSFER|MASK|BUFFERS|BUFMEM` bits;
  - `RdbPartPatch {uint32_t set; char name[RDB_NAME_LEN]; uint8_t bootable; int32_t boot_pri; uint32_t dos_type, maxtransfer, mask, num_buffers, bufmemtype;}`;
  - `int rdb_patch_part_block(uint8_t *blk, const RdbPartPatch *pp, int *changed)`, which is pure: it returns `RDB_OK` or `RDB_ERR_RANGE` for a table too short to extend or a name too long;
  - `int rdb_patch_part(BlockIO io, void *ctx, int index, const RdbPartition *expect, const RdbPartPatch *pp, int write, int *changed)`, which returns `RDB_ERR_CHANGED` if the block at `index` no longer matches the expected name and cylinders, and `RDB_ERR_VERIFY` if the read-back differs.
- Tests in `tests/test_rdb.c`:
  - one field changed and every other byte the same;
  - no change gives `changed == 0`;
  - extending a short DosEnvec;
  - a rename;
  - patching through an image and parsing it back;
  - a dry run doesn't write.

### Task 2: Shared presets and names

- `src/presets.c/.h` (pure). The preset tables move here from `src/gui.c` (`kMaxT*`, `kMask*`, `kBuf*`, `kMem*`), along with the DosType and filesystem label functions (`dostype_label`, `fstype_label`).
- Parsers:
  - `presets_parse(kind, const char *s, uint32_t *out)`: a number (`0x`/`$` hex, or decimal) or a preset label, matched case-insensitively with spaces written as `-`.
  - `presets_parse_fs(const char *s, uint32_t *out)`: `FFS`, `OFS`, `-INTL`, `-DC`, `DOS3`, `DOS\3`, `PFS3`, `PFS\3`, `SFS0`, `0x...`.
- The window uses the moved tables, with no change in behaviour.
- Host tests in `tests/test_presets.c`.

### Task 3: Command-line helpers and resolve decision

- `src/cliutil.c/.h` (pure):
  - `cli_name_eq` ignores case and a trailing colon;
  - `cli_parse_pair` reads `DH0=2`;
  - `cli_parse_int`;
  - `cli_resolve`: from the mounted entries and the table candidates, return the one target, `CLI_NOT_FOUND`, `CLI_AMBIGUOUS` or `CLI_MOUNT_NOT_IN_TABLE`.
- Host tests in `tests/test_cli.c`.
- `src/safety.h` gains `int safety_live_list(const MountedPart **out)` (OS) for the command line.

### Task 4: The verbs (`src/cli.c`, `src/main.c`)

- `int cli_main(const char *args)` returns a DOS return code, or -1 when `args` names no verb (the window opens).
- `scan` stays as a synonym for `LIST`.
- A Shell line with an unknown first word prints the usage and returns 10.
- Templates are as in the spec: `SET` adds `FORCE/S`, and `BOOTPRI` adds `DRIVER/K,UNIT/K/N`. `?` prints the template.
- The reboot is `Delay(250)` then `ColdReboot()`.

### Task 5: On-target test and docs

- `tests/target/cli.mjs` and `make target-cli`, on KS 2.04, 3.1 and 3.2:
  - Scenario A boots from a directory with an rdbtool card, then runs `LIST`, `SHOW`, `SET` twice, the refusals and `BOOTPRI` from a startup-sequence. Logs and return codes go to a host directory. The card is diffed byte by byte against the expected changes.
  - Scenario B boots from the card's DH0, runs `BOOTPRI DH0=2 DH1=0 REBOOT`, and checks for exactly one reboot.
- Update `README.md` (a command-line section) and `tests/target/README.md`.
- Then run `make target-test` and `target-quick` for the moved code, release 0.15, and message Pillock.
