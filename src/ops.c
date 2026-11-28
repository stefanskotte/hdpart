#include "ops.h"
#include "device.h"

/* The table read back. Static: keep off the stack. */
static RdbModel g_wv_chk;

const RdbModel *ops_readback(void) { return &g_wv_chk; }

int ops_write_verified(const char *driver, uint32_t unit, RdbModel *m, void (*written)(void))
{
    DeviceHandle *h = dev_open(driver, unit);
    int serr, rc = WV_WRITE_FAILED;

    if (!h) return WV_NO_DEVICE;
    serr = rdb_serialize(m, dev_block_io, h);
    if (serr == RDB_OK) {
        if (written) written();
        rc = WV_MISMATCH;
        /* read back and verify the partition count + first/last cylinders */
        if (rdb_parse(&g_wv_chk, dev_block_io, h) == RDB_OK &&
            g_wv_chk.num_parts == m->num_parts) {
            int i; rc = WV_OK;
            for (i = 0; i < g_wv_chk.num_parts; i++)
                if (g_wv_chk.parts[i].low_cyl  != m->parts[i].low_cyl ||
                    g_wv_chk.parts[i].high_cyl != m->parts[i].high_cyl) { rc = WV_MISMATCH; break; }
        }
        rdb_model_free(&g_wv_chk);
    } else if (serr == RDB_ERR_NO_RDB_SPACE) rc = WV_NO_SPACE;
    dev_close(h);
    return rc;
}
