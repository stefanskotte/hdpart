#!/bin/sh
# Compile and run HDPart host unit tests with the system compiler.
set -e
cd "$(dirname "$0")/.."
cc -std=c99 -Wall -Wextra -g -o /tmp/hdpart_tests tests/test_rdb.c src/rdb.c src/quick.c
/tmp/hdpart_tests
cc -std=c99 -Wall -Wextra -g -o /tmp/hdpart_fshd tests/test_fshd.c src/rdb.c src/fsload.c
/tmp/hdpart_fshd
cc -std=c99 -Wall -Wextra -g -o /tmp/hdpart_disc tests/test_discover.c src/discover.c
/tmp/hdpart_disc
cc -std=c99 -Wall -Wextra -g -o /tmp/hdpart_driver tests/test_driver.c src/driver.c
/tmp/hdpart_driver
cc -std=c99 -Wall -Wextra -g -o /tmp/hdpart_safety tests/test_safety.c src/safety.c
/tmp/hdpart_safety
cc -std=c99 -Wall -Wextra -g -o /tmp/hdpart_format tests/test_format.c src/format.c src/rdb.c
/tmp/hdpart_format
cc -std=c99 -Wall -Wextra -g -o /tmp/hdpart_fsres tests/test_fsres.c src/fsres.c
/tmp/hdpart_fsres
cc -std=c99 -Wall -Wextra -g -o /tmp/hdpart_quick tests/test_quick.c src/quick.c src/rdb.c
/tmp/hdpart_quick
cc -std=c99 -Wall -Wextra -g -o /tmp/hdpart_presets tests/test_presets.c src/presets.c
/tmp/hdpart_presets
cc -std=c99 -Wall -Wextra -g -o /tmp/hdpart_cli tests/test_cli.c src/cliutil.c
/tmp/hdpart_cli
cc -std=c99 -Wall -Wextra -g -o /tmp/hdpart_backup tests/test_backup.c src/backup.c src/rdb.c src/quick.c
/tmp/hdpart_backup
cc -std=c99 -Wall -Wextra -g -o /tmp/hdpart_mountlist tests/test_mountlist.c src/mountlist.c
/tmp/hdpart_mountlist
