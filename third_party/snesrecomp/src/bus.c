/*
 * Memory bus adapter — routes recompiled code memory accesses to
 * the in-tree native SNES hardware layer (PPU, APU, DMA, cart, WRAM).
 *
 * Your recompiled code calls bus_read8/bus_write8 with a 24-bit
 * SNES address (bank:addr). We convert that to a flat 24-bit address
 * and hand it to native_hw's snes_read/snes_write, which routes it
 * to the correct hardware component.
 */

#include "snesrecomp/bus.h"
#include "snesrecomp/cpu.h"
#include "snes.h"
#include "cart.h"
#include "apu.h"

#include <string.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

/* Access to the native hardware instance (owned by snesrecomp.c) */
extern Snes *g_snesrecomp_snes;
int g_recomp_clock_pause_depth = 0;

/* Optional CPU clock multiplier (live-play full-speed mode). PPU/APU/NMI stay
 * on the native master clock; only CPU-charged cycles are scaled. */
static int s_cpu_speed_num = 1;
static int s_cpu_speed_den = 1;
static uint64_t s_cpu_speed_acc = 0;

void recomp_set_cpu_speed(int numerator, int denominator) {
    if (numerator < 1) numerator = 1;
    if (denominator < 1) denominator = 1;
    if (denominator > numerator) denominator = numerator;   /* never slow down */
    s_cpu_speed_num = numerator;
    s_cpu_speed_den = denominator;
    s_cpu_speed_acc = 0;
}

/* Scale a CPU-charged master-cycle amount. Master cycles advance in 2-cycle
 * steps (snes_runCycles rounds odd counts up), so keep emitted steps even and
 * carry the fractional remainder in the accumulator. */
static int recomp_scale_cpu_cycles(int cycles) {
    if (s_cpu_speed_num == s_cpu_speed_den || cycles <= 0) return cycles;
    uint64_t a = s_cpu_speed_acc +
                 (uint64_t)cycles * (uint64_t)s_cpu_speed_den;
    int adv = (int)(a / (uint64_t)s_cpu_speed_num);
    s_cpu_speed_acc = a % (uint64_t)s_cpu_speed_num;
    if (adv & 1) {
        adv--;
        s_cpu_speed_acc += (uint64_t)s_cpu_speed_num;
    }
    return adv;
}

/* Hot paths use the global directly; keep the callable getter for callers. */
void recomp_clock_pause(void) {
    g_recomp_clock_pause_depth++;
}

void recomp_clock_resume(void) {
    if (g_recomp_clock_pause_depth > 0) g_recomp_clock_pause_depth--;
}

bool recomp_clock_paused(void) {
    return g_recomp_clock_pause_depth > 0;
}

/* Cycle-accurate model: a recompiled function advances the master clock by its
 * real per-instruction cost (autogen emits recomp_tick() calls) so the PPU/APU/
 * auto-joypad stay in phase with genuine timing — fixing the instant-execution
 * skew that makes timing-sensitive / transition functions diverge. Mirrors
 * snes_cpuRead's per-access stepping (dma_handleDma + snes_runCycles). Runtime-
 * gated by SMK_RECOMP_CYCLEACCURATE so the same binary can A/B test instant vs
 * cycle-accurate. */
void recomp_tick(int cycles) {
    if (g_recomp_clock_pause_depth > 0) return;
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("SMK_RECOMP_CYCLEACCURATE");
        on = e ? atoi(e) : 1;   /* default ON: more correct (fixes timing-sensitive
                                 * funcs) and byte-identical for steady-state ones */
    }
    if (!on || cycles <= 0) return;
    Snes *snes = g_snesrecomp_snes;
    if (!snes) return;
    cycles = recomp_scale_cpu_cycles(cycles);
    if (cycles <= 0) return;
    if (snes->dma->hdmaInitRequested || snes->dma->hdmaRunRequested ||
        snes->dma->dmaState)
        dma_handleDma(snes->dma, cycles);
    snes_runCycles(snes, cycles);
}


uint8_t bus_read8(uint8_t bank, uint16_t addr) {
    Snes *snes = g_snesrecomp_snes;
    if (!snes) return 0;
    uint32_t flat = ((uint32_t)bank << 16) | addr;
    return snes_read(snes, flat);
}

static int s_dbg_cg = -1;
static int s_dbg_dmasetup = -1;

void bus_write8(uint8_t bank, uint16_t addr, uint8_t val) {
    Snes *snes = g_snesrecomp_snes;
    if (!snes) return;
    uint32_t flat = ((uint32_t)bank << 16) | addr;
    snes_write(snes, flat, val);

    /* Diagnostic: count/trace ALL CGRAM-data writes (CPU interp + recompiled C
     * both pass through here), to find non-interpreter CGRAM writers. */
    if (addr == 0x2122) {
        if (s_dbg_cg < 0) s_dbg_cg = getenv("SMK_CG_DEBUG") != NULL;
        if (s_dbg_cg) {
            static int n = 0;
            fprintf(stderr, "[CG] #%d $2122 <- %02X (bank=%02X)\n", n++, val, bank);
        }
    }

    /* Diagnostic: trace the DMA channel-0 SETUP registers + trigger with the
     * CPU PC, to see whether the game performs per-DMA setup ($4302 srcL,
     * $4303 srcH, $4304 srcBank, $4305/6 size, $2121 CGADD) before each $420B,
     * or fires $420B with stale channel regs (race-start palette bug). */
    if (addr == 0x2121 || addr == 0x4300 || addr == 0x4301 ||
        addr == 0x4302 || addr == 0x4303 ||
        addr == 0x4304 || addr == 0x4305 || addr == 0x4306 ||
        addr == 0x420B) {
        if (s_dbg_dmasetup < 0)
            s_dbg_dmasetup = getenv("SMK_DMASETUP_DEBUG") != NULL;
        if (s_dbg_dmasetup) {
            uint16_t pc = (snes->cpu ? snes->cpu->pc : 0);
            uint8_t  k  = (snes->cpu ? snes->cpu->k : 0);
            fprintf(stderr, "[SET] $%04X <- %02X  pc=%02X:%04X\n",
                    addr, val, k, pc);
        }
    }

    /* DMA fix: the hardware DMA engine uses a 2-step state machine:
     *   Step 1: dmaState 1→2 (arm)
     *   Step 2: dmaState 2→0 (execute transfer)
     * Normally each step happens on successive CPU access cycles.
     * Since recompiled code bypasses the CPU, we call handleDma twice
     * to complete both steps immediately. */
    if ((addr == 0x420B || addr == 0x420C) && !g_recomp_native_timed) {
        /* Diagnostic: log GPDMA channel params (esp. CGRAM-targeting) so the
         * race-start palette-corrupting transfer can be identified. */
        if (addr == 0x420B && getenv("SMK_DMA_DEBUG")) {
            for (int c = 0; c < 8; c++) {
                if (!(val & (1 << c))) continue;
                fprintf(stderr, "[DMA] ch%d $420B=%02X -> $21%02X  src=%02X:%04X size=%04X mode=%d\n",
                        c, val, snes->dma->channel[c].bAdr,
                        snes->dma->channel[c].aBank, snes->dma->channel[c].aAdr,
                        snes->dma->channel[c].size, snes->dma->channel[c].mode);
            }
        }
        dma_handleDma(snes->dma, 8);  /* state 1→2 (arm) */
        dma_handleDma(snes->dma, 8);  /* state 2→0 (execute) */
    }
}

/* --- Exact cycle accounting helpers ---------------------------------------
 * Cycle rules mirror the SNES bus access timing. snes_cpuRead/cpuWrite charge
 * access_time master cycles per bus byte, and snes_cpuIdle charges 6 master
 * cycles per internal cycle. Autogen uses these helpers to emit the genuine
 * total for each translated instruction. */
static inline int recomp_access_cycles_inline(Snes *snes, uint32_t adr) {
    uint8_t bank = (uint8_t)(adr >> 16);
    uint16_t a = (uint16_t)adr;
    if ((bank < 0x40 || (bank >= 0x80 && bank < 0xC0)) && a < 0x8000) {
        if (a < 0x2000 || a >= 0x6000) return 8;
        if (a < 0x4000 || a >= 0x4200) return 6;
        return 12;
    }
    return (snes && snes->fastMem && bank >= 0x80) ? 6 : 8;
}

int recomp_access_cycles(uint32_t adr) {
    return recomp_access_cycles_inline(g_snesrecomp_snes, adr);
}

bool g_recomp_native_timed = false;

void recomp_cpu_check_int(void) {
    Snes *snes = g_snesrecomp_snes;
    if (!snes || !snes->cpu) return;
    snes->cpu->intWanted = snes->cpu->nmiWanted ||
                           (snes->cpu->irqWanted && !g_cpu.flag_I);
}

void recomp_tick_access(uint32_t adr) {
    if (!g_recomp_native_timed || g_recomp_clock_pause_depth > 0) return;
    Snes *snes = g_snesrecomp_snes;
    if (!snes) return;
    int cycles = recomp_access_cycles_inline(snes, adr);
    cycles = recomp_scale_cpu_cycles(cycles);
    if (cycles <= 0) return;
    if (snes->dma->hdmaInitRequested || snes->dma->hdmaRunRequested ||
        snes->dma->dmaState)
        dma_handleDma(snes->dma, cycles);
    snes_runCycles(snes, cycles);
}

int recomp_code_cycles(uint8_t bank, uint16_t pc, int bytes) {
    int total = 0;
    for (int i = 0; i < bytes; i++)
        total += recomp_access_cycles(((uint32_t)bank << 16) | (uint16_t)(pc + i));
    return total;
}

int recomp_data_cycles(uint32_t ea, int bytes) {
    int total = 0;
    for (int i = 0; i < bytes; i++)
        total += recomp_access_cycles((ea & 0xFF0000u) | (uint16_t)(ea + i));
    return total;
}

int recomp_stack_cycles(uint16_t sp, int bytes, bool push) {
    int total = 0;
    for (int i = 0; i < bytes; i++) {
        uint16_t a = push ? (uint16_t)(sp - i) : (uint16_t)(sp + 1 + i);
        total += recomp_access_cycles(a);   /* stack is bank $00 */
    }
    return total;
}

uint16_t recomp_peek16(uint32_t ea) {
    Snes *snes = g_snesrecomp_snes;
    if (!snes) return 0;
    uint8_t lo = snes_read(snes, ea);
    uint8_t hi = snes_read(snes, (ea & 0xFF0000u) | (uint16_t)(ea + 1));
    return (uint16_t)(lo | (hi << 8));
}

uint32_t recomp_peek24(uint32_t ea) {
    return (uint32_t)recomp_peek16(ea) |
           ((uint32_t)snes_read(g_snesrecomp_snes,
                                (ea & 0xFF0000u) | (uint16_t)(ea + 2)) << 16);
}

int recomp_block_move_cycles(uint8_t dst, uint8_t src, uint16_t x, uint16_t y,
                             uint16_t count, bool x8, int step, int fetch_cycles) {
    int total = 0;
    uint32_t n = (uint32_t)count + 1;
    for (uint32_t i = 0; i < n; i++) {
        int radr = recomp_access_cycles(((uint32_t)src << 16) | x);
        int wadr = recomp_access_cycles(((uint32_t)dst << 16) | y);
        total += fetch_cycles + 12 + radr + wadr;   /* fetch + two idles + R/W */
        if (x8) {
            x = (uint16_t)((x + step) & 0xFF);
            y = (uint16_t)((y + step) & 0xFF);
        } else {
            x = (uint16_t)(x + step);
            y = (uint16_t)(y + step);
        }
    }
    return total;
}

uint16_t bus_read16(uint8_t bank, uint16_t addr) {
    uint8_t lo = bus_read8(bank, addr);
    uint16_t next_addr = addr + 1;
    uint8_t next_bank = bank;
    if (next_addr == 0x0000) {
        next_bank++;
    }
    uint8_t hi = bus_read8(next_bank, next_addr);
    return (uint16_t)(lo | (hi << 8));
}

void bus_write16(uint8_t bank, uint16_t addr, uint16_t val) {
    bus_write8(bank, addr, (uint8_t)(val & 0xFF));
    uint16_t next_addr = addr + 1;
    uint8_t next_bank = bank;
    if (next_addr == 0x0000) {
        next_bank++;
    }
    bus_write8(next_bank, next_addr, (uint8_t)(val >> 8));
}

/* --- Direct WRAM access (bypass bus for speed) --- */

uint8_t bus_wram_read8(uint32_t offset) {
    Snes *snes = g_snesrecomp_snes;
    if (!snes) return 0;
    return snes->ram[offset & 0x1FFFF];
}

void bus_wram_write8(uint32_t offset, uint8_t val) {
    Snes *snes = g_snesrecomp_snes;
    if (!snes) return;
    snes->ram[offset & 0x1FFFF] = val;
}

uint16_t bus_wram_read16(uint32_t offset) {
    uint8_t lo = bus_wram_read8(offset);
    uint8_t hi = bus_wram_read8(offset + 1);
    return (uint16_t)(lo | (hi << 8));
}

void bus_wram_write16(uint32_t offset, uint16_t val) {
    bus_wram_write8(offset, (uint8_t)(val & 0xFF));
    bus_wram_write8(offset + 1, (uint8_t)(val >> 8));
}

uint8_t *bus_get_wram(void) {
    Snes *snes = g_snesrecomp_snes;
    if (!snes) return NULL;
    return snes->ram;
}

const uint8_t *bus_get_rom(uint32_t *size_out) {
    Snes *snes = g_snesrecomp_snes;
    if (!snes || !snes->cart) return NULL;
    if (size_out) *size_out = snes->cart->romSize;
    return snes->cart->rom;
}

void bus_apu_write_ram(uint16_t spc_addr, uint8_t val) {
    Snes *snes = g_snesrecomp_snes;
    if (!snes || !snes->apu) return;
    snes->apu->ram[spc_addr] = val;
}

uint8_t bus_apu_read_ram(uint16_t spc_addr) {
    Snes *snes = g_snesrecomp_snes;
    if (!snes || !snes->apu) return 0;
    return snes->apu->ram[spc_addr];
}

void bus_run_cycles(int master_cycles) {
    Snes *snes = g_snesrecomp_snes;
    if (!snes || !snes->apu) return;
    /* Convert master cycles to APU cycles.
     * NTSC: APU runs at ~1.024 MHz, master clock ~21.477 MHz.
     * Ratio is roughly 1 APU cycle per 21 master cycles,
     * the hardware layer uses exact fractional accumulation internally.
     * We directly run the APU for an equivalent number of cycles. */
    int apu_cycles = master_cycles;  /* 1:1 works — apu_runCycles counts SPC clocks */
    apu_runCycles(snes->apu, apu_cycles);
}

