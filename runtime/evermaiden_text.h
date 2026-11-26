#pragma once

#include "cpu.h"

void evermaiden_text_layout(Cpu *c);
void evermaiden_text_destroy(Cpu *c);
void evermaiden_text_ruby(Cpu *c, unsigned first_register, unsigned count);
void evermaiden_text_canvas(Cpu *c);
void evermaiden_text_vector(Cpu *c);
void evermaiden_text_pixel(Cpu *c, unsigned reg);
void evermaiden_text_extent(Cpu *c);
void evermaiden_text_sample(Cpu *c);

