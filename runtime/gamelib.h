// The recompiled game code: generated from the player's own game files (gen/Run-Gen.ps1) and linked into the
// executable (build.py). Nothing from the game ships with the source.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cpu.h"

#define GAMELIB_NAME "lasgame.dll"  // (paths.c lists it among files the old start screen made)

typedef struct {
    const uint64_t *addrs;  // sorted guest addresses
    const GuestFn *fns;     // the functions at them
    const uint64_t *count;
} GameLibModule;

typedef struct {
    GameLibModule mod[3];  // main, subsdk0, sdk (the order of g_modules: runtime/loader.c)
} GameLibTables;

#ifdef __cplusplus
extern "C" {
#endif

// The generated function tables (runtime/gamelib.c).
const GameLibTables *gamelib_tables(void);

#ifdef __cplusplus
}
#endif
