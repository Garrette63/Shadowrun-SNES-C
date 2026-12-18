#ifndef SNESRECOMP_FUNC_TABLE_H
#define SNESRECOMP_FUNC_TABLE_H

/*
 * Recompiled function dispatch table.
 *
 * Register your recompiled C functions at their original SNES 24-bit
 * addresses, then call them by address. All functions use the global
 * CPU state (g_cpu) and bus_read8/bus_write8 for memory access.
 *
 * Strict native runtime: there is no interpreter fallback. The address must
 * have a registered native function; missing entries are fatal.
 */

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* All recompiled functions: no args, no return, use globals */
typedef void (*snes_func_t)(void);

void func_table_init(void);
void func_table_register(uint32_t snes_addr, snes_func_t func);
snes_func_t func_table_lookup(uint32_t snes_addr);

bool func_table_call(uint32_t snes_addr);
bool func_table_call_jsr(uint32_t snes_addr);

/* Native CPU-free frame driver (strict native runtime). */
typedef void (*recomp_native_entry_t)(void);
typedef void (*recomp_native_body_fn)(uint32_t entry_pc);
void     recomp_native_set_entries(recomp_native_entry_t main_entry,
                                   recomp_native_entry_t nmi_entry);
void     recomp_native_set_pc(uint32_t pc);
void     recomp_native_bad_pc(uint32_t pc);
bool     recomp_native_tick(uint32_t pc, int cycles);
uint32_t recomp_native_enter_ctx(uint32_t ctx);
void     recomp_native_leave_ctx(uint32_t prev_ctx);
void     recomp_native_set_ctx(uint32_t ctx);
void     recomp_native_frame_push(uint32_t cont_pc, uint32_t pop_bytes);
void     recomp_native_frame_pop(void);
uint32_t recomp_native_current_return_pc(void);
bool     recomp_native_mode(void);
void     recomp_native_frame(void);

/* Portable native-context snapshots (save slots). */
bool     recomp_native_context_supported(void);
bool     recomp_native_context_save(uint8_t **out_buf, size_t *out_size);
bool     recomp_native_context_validate(const uint8_t *buf, size_t size);
bool     recomp_native_context_load(const uint8_t *buf, size_t size);

#endif /* SNESRECOMP_FUNC_TABLE_H */
