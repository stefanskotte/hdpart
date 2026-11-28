/* HDPart main: a command from the Shell (src/cli.c), else the window (src/gui.c),
 * on the Workbench screen or, when there is none, on its own screen. */
#include <exec/types.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <workbench/startup.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/dos.h>
#include <exec/execbase.h>
#include "rdb.h"
#include "device.h"
#include "discover.h"
#include "gui.h"
#include "cli.h"

struct IntuitionBase *IntuitionBase = 0;

int hdpart_main(struct WBStartup *wbmsg)
{
    if (!wbmsg) {
        /* From the Shell: a command (LIST, SET, ...) runs without the window.
           GetArgStr returns the arguments after the command name. */
        int rc = cli_main((const char *)GetArgStr());
        if (rc >= 0) return rc;
    }

    IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 37);
    if (!IntuitionBase)
        return 20;

    {
        int rc = gui_run();
        CloseLibrary((struct Library *)IntuitionBase);
        return rc;
    }
}
