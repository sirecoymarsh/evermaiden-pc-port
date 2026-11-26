#pragma once
#include "cpu.h"

// Entry of the v0 dialogue presentation routine. Only x3 (the borrowed speaker string) may change.
void evermaiden_localize_speaker(Cpu *c);
void evermaiden_localize_backlog(Cpu *c);
