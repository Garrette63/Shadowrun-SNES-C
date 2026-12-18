/*
 * cpu_state.c — host-side 65816 interrupt latch state for native_hw.
 *
 * The game CPU is recompiled C (g_cpu).  No opcode interpreter exists in the
 * native runtime; this module only latches NMI/IRQ lines from the native
 * hardware cycle model and preserves the serialized CPU field layout so old
 * save-state containers continue to validate.
 */

#include "cpu.h"

#include <stdlib.h>
#include <string.h>

Cpu* cpu_init(void* mem) {
  (void)mem;
  Cpu* cpu = (Cpu*)malloc(sizeof(Cpu));
  if (!cpu) return NULL;
  memset(cpu, 0, sizeof(*cpu));
  return cpu;
}

void cpu_free(Cpu* cpu) {
  free(cpu);
}

void cpu_reset(Cpu* cpu, bool hard) {
  if (!cpu) return;
  if (hard) memset(cpu, 0, sizeof(*cpu));
  cpu->waiting = false;
  cpu->stopped = false;
  cpu->nmiWanted = false;
  cpu->intWanted = false;
  cpu->resetWanted = true;
}

void cpu_handleState(Cpu* cpu, StateHandler* sh) {
  if (!cpu) return;
  sh_handleBools(sh,
    &cpu->c, &cpu->z, &cpu->v, &cpu->n, &cpu->i, &cpu->d,
    &cpu->xf, &cpu->mf, &cpu->e, &cpu->waiting, &cpu->stopped,
    &cpu->irqWanted, &cpu->nmiWanted, &cpu->intWanted, &cpu->resetWanted,
    NULL);
  sh_handleBytes(sh, &cpu->k, &cpu->db, NULL);
  sh_handleWords(sh, &cpu->a, &cpu->x, &cpu->y, &cpu->sp, &cpu->pc, &cpu->dp,
                 NULL);
}

void cpu_nmi(Cpu* cpu) {
  if (cpu) cpu->nmiWanted = true;
}

void cpu_setIrq(Cpu* cpu, bool state) {
  if (cpu) cpu->irqWanted = state;
}
