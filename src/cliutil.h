#ifndef HDPART_CLIUTIL_H
#define HDPART_CLIUTIL_H
/* Pure helpers for the command line (src/cli.c): name matching, argument
   parsing and which partition a name means. Host-testable. */
#include <stdint.h>
#include "rdb.h"
#include "safety.h"

/* DOS-style name compare: ignores case and one trailing ':' on either side. */
int cli_name_eq(const char *a, const char *b);
/* A partition name HDPart will write: 1..31 characters, none of ':' '/' or a
   control character. */
int cli_name_ok(const char *s);
/* Signed decimal ("-3", "+2", "17"), 32 bits. 1 if parsed. */
int cli_parse_int(const char *s, int32_t *out);
/* "DH0=2" or "DH0:=-1": the name (no colon) into name[namesz] and the number.
   1 if parsed. */
int cli_parse_pair(const char *s, char *name, int namesz, int32_t *out);

/* A Kickstart version: an exec version number ("40") or a release ("1.3", "3.1",
   "3.1.4", "3.2"). 1 if parsed, with the exec version in *out. */
int cli_parse_ksver(const char *s, int32_t *out);
/* "DH0@3.1" or "DH0:@40": the name (no colon) and the Kickstart version. */
int cli_parse_at(const char *s, char *name, int namesz, int32_t *ver);
/* Which of n versions is for the running Kickstart: the highest at or below it.
   Returns its index, -1 if every one is newer, -2 if two share the winning one. */
int cli_pick_version(const int32_t vers[], int n, int32_t running);

/* One partition read from a disk's table. */
typedef struct {
    char     driver[40];
    uint32_t unit;
    int      index;              /* in the disk's table, chain order */
    uint32_t low_cyl, high_cyl;
    char     name[RDB_NAME_LEN];
} CliCand;

enum { CLI_FOUND = 0, CLI_NOT_FOUND, CLI_AMBIGUOUS, CLI_MOUNT_NOT_IN_TABLE };

/* Which partition does `want` mean? A mounted DOS device of that name wins: the
   candidate on its driver and unit with exactly its cylinders (none:
   CLI_MOUNT_NOT_IN_TABLE). Otherwise the candidates named `want`: one is
   CLI_FOUND, none CLI_NOT_FOUND, more CLI_AMBIGUOUS. driver (or 0) and unit
   (or -1) leave out mounts and candidates elsewhere. On CLI_FOUND *pick is the
   candidate's index in cands. *mount, if not 0, gets the mount's index or -1. */
int cli_pick(const char *want, const char *driver, int32_t unit,
             const MountedPart mounts[], int n_mounts,
             const CliCand cands[], int n_cands, int *pick, int *mount);

#endif /* HDPART_CLIUTIL_H */
