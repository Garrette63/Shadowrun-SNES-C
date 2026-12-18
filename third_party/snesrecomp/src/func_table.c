/*
 * Recompiled function dispatch table.
 * Hash table mapping 24-bit SNES addresses to native C function pointers.
 */

#include "snesrecomp/func_table.h"
#include "snesrecomp/bus.h"
#include "snesrecomp/log.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define FUNC_TABLE_SIZE  4096  /* Must be power of 2 */

typedef struct FuncEntry {
    uint32_t    snes_addr;
    snes_func_t func;
    bool        occupied;
} FuncEntry;

static FuncEntry s_table[FUNC_TABLE_SIZE];

void func_table_init(void) {
    memset(s_table, 0, sizeof(s_table));
}

static uint32_t hash_addr(uint32_t addr) {
    addr = ((addr >> 16) ^ addr) * 0x45D9F3B;
    addr = ((addr >> 16) ^ addr) * 0x45D9F3B;
    addr = (addr >> 16) ^ addr;
    return addr & (FUNC_TABLE_SIZE - 1);
}

void func_table_register(uint32_t snes_addr, snes_func_t func) {
    uint32_t idx = hash_addr(snes_addr);
    for (uint32_t i = 0; i < FUNC_TABLE_SIZE; i++) {
        uint32_t slot = (idx + i) & (FUNC_TABLE_SIZE - 1);
        if (!s_table[slot].occupied || s_table[slot].snes_addr == snes_addr) {
            s_table[slot].snes_addr = snes_addr;
            s_table[slot].func = func;
            s_table[slot].occupied = true;
            return;
        }
    }
    SR_LOG_ERROR("func_table: table full, cannot register $%06X", snes_addr);
}

snes_func_t func_table_lookup(uint32_t snes_addr) {
    uint32_t idx = hash_addr(snes_addr);
    for (uint32_t i = 0; i < FUNC_TABLE_SIZE; i++) {
        uint32_t slot = (idx + i) & (FUNC_TABLE_SIZE - 1);
        if (!s_table[slot].occupied) return NULL;
        if (s_table[slot].snes_addr == snes_addr) return s_table[slot].func;
    }
    return NULL;
}

#if defined(__GNUC__)
extern bool sr_native_ui_fast_call(uint32_t snes_addr) __attribute__((weak));
#endif

static bool func_table_dispatch(uint32_t snes_addr, bool is_long) {
    (void)is_long;  /* strict native: RTS/RTL handled by generated continuation code */
#if defined(__GNUC__)
    /* Optional game-specific fast path for menu/UI VRAM uploads and fades.
     * Returns true when the hook has fully handled (skipped) the routine. */
    if (sr_native_ui_fast_call && sr_native_ui_fast_call(snes_addr)) return true;
#endif
    snes_func_t fn = func_table_lookup(snes_addr);
    if (!fn) {
        SR_LOG_FATAL("func_table: native runtime has no routine at $%06X",
                     snes_addr);
        return false;
    }
    fn();
    return true;
}

bool func_table_call(uint32_t snes_addr)     { return func_table_dispatch(snes_addr, true);  }
bool func_table_call_jsr(uint32_t snes_addr) { return func_table_dispatch(snes_addr, false); }
