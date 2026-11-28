#ifndef HDPART_CLI_H
#define HDPART_CLI_H
/* HDPart's command line: LIST, SHOW, SET and BOOTPRI from the Shell.
   See docs/superpowers/specs/2026-11-28-command-line-design.md. */

/* Run the command in args (the Shell's argument line). Returns a DOS return code:
   0 nothing changed, 5 written, 10 refused, 20 a write failed. Returns -1 when
   args holds no command, so the window opens. */
int cli_main(const char *args);

#endif /* HDPART_CLI_H */
