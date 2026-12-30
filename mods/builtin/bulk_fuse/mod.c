/* The port owns the original quest list, item rolls and save transaction. */
#define C2R_BUILTIN_ID bulk_fuse
#include "../../api/chroisen2r_mod.h"

int chroisen2r_mod_init(const C2rModApi *host) {
    return !host || host->version != CHROISEN2R_MOD_API_VERSION;
}
