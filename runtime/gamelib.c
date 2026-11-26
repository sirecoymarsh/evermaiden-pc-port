// The generated function tables (gen.py writes <module>_fn_addrs / _fn_ptrs / _fn_count in <module>_table.c).
#include "gamelib.h"

extern const uint64_t main_fn_addrs[], subsdk0_fn_addrs[], sdk_fn_addrs[];
extern const GuestFn main_fn_ptrs[], subsdk0_fn_ptrs[], sdk_fn_ptrs[];
extern const uint64_t main_fn_count, subsdk0_fn_count, sdk_fn_count;

static const GameLibTables g_tables = {{
    {main_fn_addrs, main_fn_ptrs, &main_fn_count},
    {subsdk0_fn_addrs, subsdk0_fn_ptrs, &subsdk0_fn_count},
    {sdk_fn_addrs, sdk_fn_ptrs, &sdk_fn_count},
}};

const GameLibTables *gamelib_tables(void) { return &g_tables; }
