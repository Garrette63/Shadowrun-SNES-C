#ifndef NATIVE_HW_CPU_H
#define NATIVE_HW_CPU_H

/*
 * Host CPU interrupt/scheduler state for the native hardware layer.
 *
 * The 65816 itself is the recompiled native C code (g_cpu).  This structure
 * only carries the hardware-latched interrupt lines and the legacy state
 * layout needed to keep save-state serialization compatible; there is no
 * instruction interpreter here.
 */

#include <stdint.h>
#include <stdbool.h>

#include "statehandler.h"

typedef struct Cpu Cpu;

struct Cpu {
  uint16_t a, x, y, sp, pc, dp;
  uint8_t k, db;
  bool c, z, v, n, i, d, xf, mf, e;
  bool waiting, stopped;
  bool irqWanted, nmiWanted, intWanted, resetWanted;
};

Cpu* cpu_init(void* mem);
void cpu_free(Cpu* cpu);
void cpu_reset(Cpu* cpu, bool hard);
void cpu_handleState(Cpu* cpu, StateHandler* sh);
void cpu_nmi(Cpu* cpu);
void cpu_setIrq(Cpu* cpu, bool state);

#endif
