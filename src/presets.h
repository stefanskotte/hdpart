#ifndef HDPART_PRESETS_H
#define HDPART_PRESETS_H
/* Partition settings shared by the window's Edit dialog and the command line:
   the MaxTransfer / Mask / Buffers / Buffer memory presets, filesystem names and
   the parsers for them. Pure: host-testable. Values and wording come from
   disassembling the Kickstart ROMs, PFS3 and SFS:
   docs/reference/rom-findings-maxtransfer-mask-buffers.md. */
#include <stdint.h>

/* Each *Labels array ends with "Custom" and a NULL (it feeds a GadTools cycle);
   *Values has N_* entries, one per preset; *Help has N_*+1 (Custom last). */
extern const char *const kMaxTLabels[];
extern const uint32_t    kMaxTValues[];
extern const char *const kMaxTHelp[];
#define N_MAXT 3
extern const char *const kMaskLabels[];
extern const uint32_t    kMaskValues[];
extern const char *const kMaskHelp[];
#define N_MASK 4
extern const char *const kBufLabels[];
extern const uint32_t    kBufValues[];
extern const char *const kBufHelp[];
#define N_BUF 3
extern const char *const kMemLabels[];
extern const uint32_t    kMemValues[];
extern const char *const kMemHelp[];
#define N_MEM 2

enum { PRESET_MAXT = 0, PRESET_MASK, PRESET_BUF, PRESET_MEM };

/* The preset whose value is v, as its label ("IDE safe"), or 0 if none. */
const char *presets_name(int kind, uint32_t v);
/* A number (0x or $ for hex, else decimal, 32 bits) or a preset label, matched
   ignoring case with '-' or '_' standing for a space ("ide-safe"). 1 if parsed. */
int presets_parse(int kind, const char *s, uint32_t *out);
/* Just the number part of presets_parse. */
int presets_parse_number(const char *s, uint32_t *out);

/* A DosType from a name: FFS, OFS, with -INTL and/or -DC (DC implies Intl, as
   on the ROM); DOS3 or DOS\3 style (three characters and one hex digit: PFS3,
   SFS\0); or a number (0x444F5303). 1 if parsed. */
int presets_parse_fs(const char *s, uint32_t *out);
/* "DOS\3", "PFS\3", or "0x........" when not printable. out >= 12 bytes. */
void presets_dostype_label(char *out, uint32_t t);
/* "FFS Intl", "OFS", "FFS Intl DC" for ROM types, else presets_dostype_label.
   out >= 16 bytes. */
void presets_fs_label(char *out, uint32_t t);
/* 1 for the ROM filesystem's DosTypes, DOS\0 to DOS\7. */
int presets_is_rom_fs(uint32_t t);

/* What a partition's first block says it was formatted as. PRESETS_VOL_EMPTY when
   it is all one byte (zeros, or an erased card), the long itself when its first three
   bytes are printable ("DOS\3", "PFS\1", "SFS\0"), else PRESETS_VOL_UNKNOWN. */
#define PRESETS_VOL_EMPTY   0u
#define PRESETS_VOL_UNKNOWN 1u
uint32_t presets_volume_type(const uint8_t *blk512);
/* 1 when a volume's type disagrees with the table's DosType: another filesystem
   family, or for the ROM filesystem another DOS\x (FFS vs Intl vs DirCache). 0 for
   an empty or unknown volume, which says nothing either way. */
int presets_type_mismatch(uint32_t table, uint32_t volume);

#endif /* HDPART_PRESETS_H */
