#ifndef HDPART_GUI_H
#define HDPART_GUI_H
/* Open the HDPart GUI. Returns a DOS return code. Opens on the Workbench
   public screen, or its own screen if none exists. */
int gui_run(void);

/* Quick setup from the command line, without windows. mask: QS_WORK|QS_GAMES|QS_DEMOS
   (quick.h). Returns a DOS return code; see src/gui.c. */
#include <stdint.h>
int gui_quick_cli(uint32_t mask, int force, int test);
#endif
