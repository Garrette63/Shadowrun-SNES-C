#ifndef SNESRECOMP_BUS_H
#define SNESRECOMP_BUS_H

/*
 * Memory bus — the bridge between your recompiled code and real SNES hardware.
 *
 * When your recompiled function does:
 *   STA $2118    (write to PPU VRAM data port)
 *
 * It becomes:
 *   bus_write8(g_cpu.DB, 0x2118, CPU_A8());
 *
 * That write goes through the in-tree native hardware memory bus to the PPU,
 * which updates VRAM exactly like the original hardware would.
 *
 * Same for reads — LDA $4210 (read NMI status) becomes:
 *   CPU_SET_A8(bus_read8(0x00, 0x4210));
 *
 * You get cycle-accurate hardware behavior for free.
 */

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* 24-bit address space reads/writes (bank:addr) */
uint8_t  bus_read8(uint8_t bank, uint16_t addr);
void     bus_write8(uint8_t bank, uint16_t addr, uint8_t val);
uint16_t bus_read16(uint8_t bank, uint16_t addr);
void     bus_write16(uint8_t bank, uint16_t addr, uint16_t val);

/* Cycle-accurate model: advance the master clock by `cycles` (no-op unless
 * SMK_RECOMP_CYCLEACCURATE is set). Autogen emits one call per recompiled
 * instruction with that instruction's real master-cycle cost. */
void     recomp_tick(int cycles);
/* Instruction-start timing with architectural PC (0xBBPPPP). Enables
 * frame-aware suspension of native bodies at vblank/frame boundaries. */
void     recomp_tick_at(uint32_t pc, int cycles);
/* Per-byte boundary check + fetch timing for MVN/MVP native loops. */
void     recomp_block_move_begin_iteration(void);

/* CPU speed scaling. Master cycles charged to recompiled CPU instructions are
 * scaled by `denominator / numerator` while the PPU/APU frame clock stays at
 * its native rate (2/1 = 2x CPU clock). 1/1 is the default cycle-exact
 * behavior. Fractional cycles carry across ticks so the average stays exact
 * and master-cycle steps remain even. Used by the live-play full-speed mode. */
void     recomp_set_cpu_speed(int numerator, int denominator);

/* Native CPU-free frame driving (Phase 9). The application supplies a reset/
 * main-entry C function and an NMI-entry C function; the runtime runs the main
 * coroutine, advances PPU/APU via translated-code timing, and dispatches the
 * NMI handler at each vblank; no 65816 interpreter is executed. */
typedef void (*recomp_native_entry_t)(void);
void     recomp_native_set_entries(recomp_native_entry_t main_entry,
                                   recomp_native_entry_t nmi_entry);
bool     recomp_native_mode(void);
void     recomp_native_frame(void);

/* Native execution-context snapshot (portable architectural state + symbolic
 * continuation frames). Used by the save-slot system so strict-native saves
 * can resume at the exact instruction in any later build of the same ROM.
 * Only valid when no native coroutine is active. */
bool     recomp_native_context_supported(void);
bool     recomp_native_context_save(uint8_t **out_buf, size_t *out_size);
bool     recomp_native_context_validate(const uint8_t *buf, size_t size);
bool     recomp_native_context_load(const uint8_t *buf, size_t size);

/* Portable/resumable native execution.
 *
 * Generated routines are emitted as resumable bodies registered under a stable
 * context id (the SNES entry address, or one of the VM context ids below). The
 * scheduler invokes a body at an exact instruction PC; the body returns on a
 * frame-boundary yield or a C-return. Native calls push a symbolic frame
 * (caller context, continuation PC, caller stack-pop size) so a suspended
 * execution graph can be serialized and resumed by a later build without any
 * host C stack or ucontext data. */
typedef void (*recomp_native_body_fn)(uint32_t entry_pc);
void     recomp_native_register_context(uint32_t ctx, recomp_native_body_fn fn);
void     recomp_native_set_pc(uint32_t pc);
void     recomp_native_bad_pc(uint32_t pc);
bool     recomp_native_tick(uint32_t pc, int cycles);
uint32_t recomp_native_enter_ctx(uint32_t ctx);
void     recomp_native_leave_ctx(uint32_t prev_ctx);
void     recomp_native_set_ctx(uint32_t ctx);
void     recomp_native_frame_push(uint32_t cont_pc, uint32_t pop_bytes);
void     recomp_native_frame_pop(void);

/* Stable context ids for the shared script-VM state machine and its custom
 * lifted helpers. These live outside the 24-bit SNES address space. */
#define RECOMP_NATIVE_CTX_VM            0x01000000u
#define RECOMP_NATIVE_CTX_VM_B8AF       0x01000001u
#define RECOMP_NATIVE_CTX_VM_C43E       0x01000002u
#define RECOMP_NATIVE_CTX_VM_D156       0x01000003u
#define RECOMP_NATIVE_CTX_VM_8691       0x01000004u
#define RECOMP_NATIVE_CTX_VM_B8AF_TAIL  0x01000005u

/* Exact instruction-cycle helpers. These mirror SNES bus-access timing
 * (fast/slow ROM, WRAM, I/O, stack) so generated C can charge the genuine
 * instruction total instead of a static estimate. */
int      recomp_access_cycles(uint32_t adr);
int      recomp_code_cycles(uint8_t bank, uint16_t pc, int bytes);
int      recomp_data_cycles(uint32_t ea, int bytes);
int      recomp_stack_cycles(uint16_t sp, int bytes, bool push);
uint16_t recomp_peek16(uint32_t ea);
uint32_t recomp_peek24(uint32_t ea);
int      recomp_block_move_cycles(uint8_t dst, uint8_t src, uint16_t x, uint16_t y,
                                  uint16_t count, bool x8, int step, int fetch_cycles);

/* Temporarily suppress emulated master-clock advancement for host-side helper
 * work (e.g. an extra target scan that must not consume the game's frame
 * budget). Calls nest and must be balanced. */
void     recomp_clock_pause(void);
void     recomp_clock_resume(void);
bool     recomp_clock_paused(void);

/* Access-ordered timing: when a native body runs in the timed loop, advance the
 * clock by the genuine bus-access cost immediately around each generated memory
 * or stack access. Validation and untimed paths leave this off. */
extern bool g_recomp_native_timed;
/* Latch pending NMI/IRQ into intWanted at the instruction's check point. */
void recomp_cpu_check_int(void);
void     recomp_tick_access(uint32_t adr);

/* Direct WRAM access (faster than bus routing for stack/DP operations) */
uint8_t  bus_wram_read8(uint32_t offset);
void     bus_wram_write8(uint32_t offset, uint8_t val);
uint16_t bus_wram_read16(uint32_t offset);
void     bus_wram_write16(uint32_t offset, uint16_t val);

/* Get pointer to WRAM (128KB) for bulk access */
uint8_t *bus_get_wram(void);

/* Get pointer to ROM data */
const uint8_t *bus_get_rom(uint32_t *size_out);

/*
 * Direct SPC700 RAM access — for fast bulk uploads that bypass the
 * polled transfer protocol. Use this instead of the byte-by-byte
 * echo handshake when uploading large blocks to the audio CPU.
 */
void     bus_apu_write_ram(uint16_t spc_addr, uint8_t val);
uint8_t  bus_apu_read_ram(uint16_t spc_addr);

/*
 * Advance SNES master cycles — runs the SPC700 (and timers) forward.
 *
 * Recompiled code bypasses the normal CPU cycle counting, so polling loops
 * that wait on APU port responses (e.g., the SPC700 IPL upload protocol)
 * will deadlock unless you explicitly advance time.
 *
 * Call this inside tight polling loops that read APU ports ($2140-$2143).
 * A reasonable value is 8-64 master cycles per iteration (one 65816
 * instruction is typically 6-8 master cycles).
 */
void bus_run_cycles(int master_cycles);

#endif /* SNESRECOMP_BUS_H */
