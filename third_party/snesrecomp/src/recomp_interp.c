#define _GNU_SOURCE
/* Native-only execution driver for snesrecomp.
 * The 65816 game CPU is the recompiled C code; there is no fallback interpreter.
 */

#include "snesrecomp/func_table.h"
#include "snesrecomp/cpu.h"
#include "snesrecomp/bus.h"
#include "snesrecomp/log.h"

#include "snes.h"
#include "opcode_len.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>

extern Snes *g_snesrecomp_snes;
extern int g_recomp_clock_pause_depth;

static bool s_native_cpu = false;
static int s_timed_depth = 0;
static uint32_t s_current_insn_pc = 0;

/* Native execution contexts: main thread and NMI handler are separate logical
 * threads sharing the hardware state. Each thread is represented by
 * architectural CPU state, an exact instruction PC, and a symbolic continuation
 * stack; no host C stack or ucontext data is part of a save state. */
#define NATIVE_MAX_FRAMES 256

typedef struct NativeFrame {
    uint32_t caller_ctx;
    uint32_t cont_pc;
    uint32_t pop_bytes;
} NativeFrame;

typedef struct NativeThread {
    SnesCpu    saved_cpu;
    uint32_t   pc;          /* next architectural instruction to execute */
    uint32_t   cur_ctx;     /* active resumable routine context id */
    int        saved_depth;
    bool       base_vblank;
    uint32_t   base_frames;
    bool       started;
    bool       active;
    bool       suspended;
    bool       done;
    uint32_t   frame_sp;
    NativeFrame frames[NATIVE_MAX_FRAMES];
} NativeThread;
static NativeThread s_nt_main, s_nt_nmi;
static NativeThread *s_nt_cur = NULL;

/* Context id -> resumable routine body. Context ids are stable SNES entry
 * addresses (or the VM/helper ids in bus.h), never host code addresses. */
#define NATIVE_MAX_CONTEXTS 4096
typedef struct NativeCtxEntry {
    uint32_t ctx;
    recomp_native_body_fn fn;
} NativeCtxEntry;
static NativeCtxEntry s_ctx_table[NATIVE_MAX_CONTEXTS];
static int s_ctx_count = 0;

void recomp_native_register_context(uint32_t ctx, recomp_native_body_fn fn) {
    for (int i = 0; i < s_ctx_count; i++) {
        if (s_ctx_table[i].ctx == ctx) {
            s_ctx_table[i].fn = fn;
            return;
        }
    }
    if (s_ctx_count >= NATIVE_MAX_CONTEXTS) {
        SR_LOG_FATAL("native context table full at ctx $%08X", ctx);
        return;
    }
    s_ctx_table[s_ctx_count].ctx = ctx;
    s_ctx_table[s_ctx_count].fn = fn;
    s_ctx_count++;
}

static recomp_native_body_fn native_ctx_lookup(uint32_t ctx) {
    for (int i = 0; i < s_ctx_count; i++)
        if (s_ctx_table[i].ctx == ctx) return s_ctx_table[i].fn;
    return NULL;
}

void recomp_native_bad_pc(uint32_t pc) {
    SR_LOG_FATAL("native resume: no instruction at $%06X", pc & 0xFFFFFFu);
}

void recomp_native_set_pc(uint32_t pc) {
    if (!s_nt_cur) return;
    s_nt_cur->pc = pc & 0xFFFFFFu;
    if (!s_nt_cur->cur_ctx) s_nt_cur->cur_ctx = pc & 0xFFFFFFu;
}

uint32_t recomp_native_enter_ctx(uint32_t ctx) {
    if (!s_nt_cur) return 0;
    uint32_t prev = s_nt_cur->cur_ctx;
    s_nt_cur->cur_ctx = ctx;
    return prev;
}

void recomp_native_leave_ctx(uint32_t prev_ctx) {
    if (s_nt_cur) s_nt_cur->cur_ctx = prev_ctx;
}

uint32_t recomp_native_current_return_pc(void) {
    if (!s_nt_cur || s_nt_cur->frame_sp == 0) return 0;
    return s_nt_cur->frames[s_nt_cur->frame_sp - 1].cont_pc & 0xFFFFFFu;
}

void recomp_native_set_ctx(uint32_t ctx) {
    if (s_nt_cur) s_nt_cur->cur_ctx = ctx;
}

void recomp_native_frame_push(uint32_t cont_pc, uint32_t pop_bytes) {
    NativeThread *t = s_nt_cur;
    if (!t) return;
    if (t->frame_sp >= NATIVE_MAX_FRAMES) {
        SR_LOG_FATAL("native continuation stack overflow at $%06X", cont_pc);
        return;
    }
    NativeFrame *f = &t->frames[t->frame_sp++];
    f->caller_ctx = t->cur_ctx;
    f->cont_pc = cont_pc & 0xFFFFFFu;
    f->pop_bytes = pop_bytes;
}

void recomp_native_frame_pop(void) {
    if (s_nt_cur && s_nt_cur->frame_sp > 0) s_nt_cur->frame_sp--;
}

static bool opcode_is_one_byte(uint8_t op) {
    static const uint64_t masks[4] = {
        0x0D000D000D000D00ULL, 0x0D000D010D000D01ULL,
        0x0D000D000D000D00ULL, 0x0D000D000D000D00ULL
    };
    return ((masks[op >> 6] >> (op & 63)) & 1u) != 0;
}

static int opcode_total_bytes(uint8_t op) {
    unsigned char v = k_op_operand_size[op];
    int n = (v == 0x80) ? (g_cpu.flag_M ? 1 : 2)
          : (v == 0x81) ? (g_cpu.flag_X ? 1 : 2)
          : (int)v;
    return 1 + n;
}

static int branch_len(uint8_t op) {
    switch (op) {
        case 0x10: case 0x30: case 0x50: case 0x70:
        case 0x80: case 0x90: case 0xB0: case 0xD0: case 0xF0:
            return 2;
        case 0x82:
            return 3;
        default:
            return 0;
    }
}

/* Charge one instruction as the genuine CPU does: individual opcode/operand
 * fetch bus accesses first, then each 6-cycle internal idle. Data accesses in
 * the generated body charge themselves via g_rd/g_wr/g_push/g_pull. This keeps
 * DMA/HDMA sync points and NMI latch points on the same bus cadence as
 * the native hardware cycle model. */
static bool stack_op_self_check(uint8_t op) {
    switch (op) {
        case 0x08: case 0x0B: case 0x28: case 0x2B: case 0x48: case 0x4B:
        case 0x5A: case 0x68: case 0x7A: case 0x8B: case 0xAB: case 0xDA:
        case 0xFA:
            return true;
        default:
            return false;
    }
}

typedef struct { uint32_t key; uint8_t op; } OpCacheEntry;
#define OP_CACHE_SIZE 4096
static OpCacheEntry s_op_cache[OP_CACHE_SIZE];

static inline uint8_t recomp_fetch_opcode(Snes *sn, uint32_t pc) {
    uint32_t idx = ((pc * 2654435761u) >> 20) & (OP_CACHE_SIZE - 1);
    OpCacheEntry *e = &s_op_cache[idx];
    if (e->key == pc) return e->op;
    uint8_t op = bus_read8((uint8_t)(pc >> 16), (uint16_t)pc);
    e->key = pc;
    e->op = op;
    return op;
}

/* True when this instruction's fetch/idle cycles cannot contain any PPU/DMA/
 * IRQ/SuperScope event and start in ROM (so skipping the opcode read has no
 * mapping side effects). DMA must also be idle at entry: recomp_tick() services
 * its armed state machine on each call, and batching would defer the second
 * step to the next instruction (changing sync/cycle alignment). In that case
 * the timing can be charged in one step; intermediate state has no effect. */
static inline bool recomp_tick_span_clean(Snes *sn, uint32_t pc, int cycles) {
    if ((cycles & 1) || !(pc & 0x8000u)) return false;
    if (sn->palTiming || sn->hIrqEnabled || sn->vIrqEnabled ||
        sn->input2->type == inputDeviceSuperScope) return false;
    if (sn->dma->dmaState || sn->dma->hdmaInitRequested ||
        sn->dma->hdmaRunRequested) return false;
    int c = cycles;
    if (sn->hPos + c >= 536 && sn->hPos < 536) c += 40;
    int n = (c + 1) >> 1;
    int adv = n << 1;
    int hp = sn->hPos;
    if (hp == 0 || hp + adv >= 1360) return false;
    if ((hp <= 16   && 16   < hp + adv) ||
        (hp <= 512  && 512  < hp + adv) ||
        (hp <= 1104 && 1104 < hp + adv)) return false;
    return true;
}

static void recomp_tick_instruction(Snes *sn, uint32_t pc, int cycles) {
    if (!g_recomp_native_timed || cycles <= 0 || !sn) {
        recomp_tick(cycles);
        return;
    }
    uint8_t op;
    if (pc & 0x8000u)
        op = recomp_fetch_opcode(sn, pc);
    else
        op = bus_read8((uint8_t)(pc >> 16), (uint16_t)pc);
    /* Preserve the open-bus side effect of the opcode fetch. */
    sn->openBus = op;
    /* RMW bodies tick their own 6-cycle idle between read and write, so keep
     * the split path for them; everything else can use the one-shot fast path
     * when no event/DMA boundary can occur within the cycle span. */
    if (!k_op_rmw[op] && recomp_tick_span_clean(sn, pc, cycles)) {
        int osz = k_op_operand_size[op];
        bool needs_check = (osz == 0x80 || osz == 0x81) ||
                           op == 0x4C || op == 0x5C ||
                           op == 0x60 || op == 0x6B || op == 0x40 ||
                           branch_len(op) != 0 ||
                           (opcode_is_one_byte(op) && !stack_op_self_check(op));
        if (needs_check) recomp_cpu_check_int();
        recomp_tick(cycles);
        return;
    }
    int remain = cycles;
    if (k_op_operand_size[op] == 0x80 || k_op_operand_size[op] == 0x81) {
        int obytes = (k_op_operand_size[op] == 0x80)
                   ? (g_cpu.flag_M ? 1 : 2) : (g_cpu.flag_X ? 1 : 2);
        int a0 = recomp_access_cycles(pc);
        if (a0 > remain) a0 = remain;
        recomp_tick(a0);
        remain -= a0;
        if (obytes == 1) {
            recomp_cpu_check_int();
            int a1 = recomp_access_cycles((pc & 0xFF0000u) | (uint16_t)(pc + 1));
            if (a1 > remain) a1 = remain;
            recomp_tick(a1);
            remain -= a1;
        } else {
            for (int k = 0; k < 2; k++) {
                uint32_t pa = (pc & 0xFF0000u) | (uint16_t)(pc + 1 + k);
                int ak = recomp_access_cycles(pa);
                if (ak > remain) ak = remain;
                if (k == 1) recomp_cpu_check_int();
                recomp_tick(ak);
                remain -= ak;
            }
        }
        while (remain >= 6) { recomp_tick(6); remain -= 6; }
        if (remain > 0) recomp_tick(remain);
        return;
    }
    if (op == 0x4C || op == 0x5C) { /* JMP abs / JML long: check between operand reads */
        int nb = (op == 0x4C) ? 3 : 4;
        for (int i = 0; i < nb && remain > 0; i++) {
            uint32_t pa = (pc & 0xFF0000u) | (uint16_t)(pc + i);
            int acc = recomp_access_cycles(pa);
            if (acc > remain) acc = remain;
            if ((op == 0x4C && i == 2) || (op == 0x5C && i == 3))
                recomp_cpu_check_int();
            recomp_tick(acc);
            remain -= acc;
        }
        while (remain >= 6) { recomp_tick(6); remain -= 6; }
        if (remain > 0) recomp_tick(remain);
        return;
    }
    if (op == 0x60 || op == 0x6B || op == 0x40) {
        int fetch = recomp_access_cycles(pc);
        if (fetch > remain) fetch = remain;
        recomp_tick(fetch);
        remain -= fetch;
        for (int k = 0; k < 2 && remain >= 6; k++) {
            recomp_tick(6);
            remain -= 6;
        }
        if (op == 0x40) {           /* RTI: P, PC, check, K */
            if (remain >= 8) { recomp_tick(8); remain -= 8; }
            for (int k = 0; k < 2 && remain >= 8; k++) { recomp_tick(8); remain -= 8; }
            recomp_cpu_check_int();
            if (remain >= 8) { recomp_tick(8); remain -= 8; }
        } else {                    /* RTS/RTL: PC word, check, idle/K */
            for (int k = 0; k < 2 && remain >= 8; k++) { recomp_tick(8); remain -= 8; }
            recomp_cpu_check_int();
            if (op == 0x60) {
                if (remain >= 6) { recomp_tick(6); remain -= 6; }
            } else {
                if (remain >= 8) { recomp_tick(8); remain -= 8; }
            }
        }
        while (remain >= 6) { recomp_tick(6); remain -= 6; }
        if (remain > 0) recomp_tick(remain);
        return;
    }
    int nb = opcode_total_bytes(op);
    int blen = branch_len(op);
    int rmw = (k_op_rmw[op] != 0);
    for (int i = 0; i < nb && remain > 0; i++) {
        uint32_t pa = (pc & 0xFF0000u) | (uint16_t)(pc + i);
        int acc = recomp_access_cycles(pa);
        if (acc > remain) break;
        recomp_tick(acc);
        remain -= acc;
    }
    if (rmw) {
        /* RMW idle is emitted between the body's read and write. */
        if (remain >= 6) remain -= 6;
        else remain = 0;
    }
    if (blen) recomp_cpu_check_int();
    else if (opcode_is_one_byte(op) && !stack_op_self_check(op)) recomp_cpu_check_int();
    while (remain >= 6) { recomp_tick(6); remain -= 6; }
    if (remain > 0) recomp_tick(remain);
}

void recomp_tick_at(uint32_t pc, int cycles) {
    s_current_insn_pc = pc;
    recomp_native_tick(pc, cycles);
}

void recomp_block_move_begin_iteration(void) {
    uint32_t pc = s_current_insn_pc;
    int fetch = recomp_code_cycles((uint8_t)(pc >> 16), (uint16_t)pc, 3);
    recomp_tick_at(pc, fetch);
}

/* --- Native CPU-free frame driver ---------------------------------------- */
static recomp_native_entry_t s_native_main_fn = NULL;
static recomp_native_entry_t s_native_nmi_fn  = NULL;
static jmp_buf s_native_jmp;
static bool s_native_jmp_valid = false;

void recomp_native_set_entries(recomp_native_entry_t main_entry,
                               recomp_native_entry_t nmi_entry) {
    s_native_cpu = true;
    s_native_main_fn = main_entry;
    s_native_nmi_fn = nmi_entry;
    memset(&s_nt_main, 0, sizeof(s_nt_main));
    memset(&s_nt_nmi, 0, sizeof(s_nt_nmi));
    s_nt_cur = NULL;
}

bool recomp_native_mode(void) { return s_native_cpu; }

static uint8_t native_pack_p(const SnesCpu *c) {
    uint8_t p = 0;
    if (c->flag_C) p |= 0x01;
    if (c->flag_Z) p |= 0x02;
    if (c->flag_I) p |= 0x04;
    if (c->flag_D) p |= 0x08;
    if (c->flag_X) p |= 0x10;
    if (c->flag_M) p |= 0x20;
    if (c->flag_V) p |= 0x40;
    if (c->flag_N) p |= 0x80;
    return p;
}

/* Called by generated code at the start of every instruction. On a frame or
 * interrupt boundary the current C stack is unwound via longjmp to
 * native_resume_thread(), which records the portable continuation state. */
bool recomp_native_tick(uint32_t pc, int cycles) {
    if (g_recomp_clock_pause_depth > 0) return false;
    s_current_insn_pc = pc;
    Snes *sn = g_snesrecomp_snes;
    if (s_native_cpu && s_nt_cur && s_nt_cur->active) {
        NativeThread *t = s_nt_cur;
        bool boundary = sn && (sn->inVblank != t->base_vblank ||
                               sn->frames != t->base_frames);
        bool was_int = (t == &s_nt_main && sn && sn->cpu && sn->cpu->intWanted);
        if (was_int) boundary = true;
        if (boundary) {
            t->pc = pc & 0xFFFFFFu;
            t->saved_cpu = g_cpu;
            t->saved_depth = s_timed_depth;
            t->suspended = true;
            if (getenv("SMK_NATIVE_DBG"))
                fprintf(stderr, "[NATIVE] %s yield pc=$%06X cyc=%llu vpos=%u frames=%u vb=%d nmi=%d\n",
                        t == &s_nt_main ? "main" : "nmi",
                        pc, (unsigned long long)sn->cycles, sn->vPos, sn->frames,
                        (int)sn->inVblank, sn->cpu ? (int)sn->cpu->nmiWanted : 0);
            if (s_native_jmp_valid) longjmp(s_native_jmp, 1);
            return true;
        }
        recomp_tick_instruction(sn, pc, cycles);
        return false;
    }
    recomp_tick_instruction(sn, pc, cycles);
    return false;
}

static void native_resume_thread(Snes *sn, NativeThread *t) {
    if (t->done) return;
    bool prev_timed = g_recomp_native_timed;
    int prev_depth = s_timed_depth;
    if (!t->started) {
        t->base_vblank = sn ? sn->inVblank : false;
        t->base_frames = sn ? sn->frames : 0;
        t->started = true;
        t->suspended = false;
        t->active = true;
        t->frame_sp = 0;
        t->cur_ctx = 0;
        t->pc = 0;
        t->saved_depth = 1;
        s_nt_cur = t;
        s_timed_depth = 1;
        g_recomp_native_timed = true;
        if (t == &s_nt_main) {
            if (!s_native_main_fn) {
                SR_LOG_FATAL("native main entry not set");
                return;
            }
            s_native_main_fn();
        } else {
            if (!s_native_nmi_fn) {
                SR_LOG_FATAL("native NMI entry not set");
                return;
            }
            s_native_nmi_fn();
        }
        if (!t->pc) {
            SR_LOG_FATAL("native entry did not set a PC");
            return;
        }
    } else if (t->suspended) {
        g_cpu = t->saved_cpu;
        t->base_vblank = sn ? sn->inVblank : false;
        t->base_frames = sn ? sn->frames : 0;
        s_timed_depth = t->saved_depth ? t->saved_depth : 1;
        t->suspended = false;
        t->active = true;
        s_nt_cur = t;
    } else {
        return;
    }
    g_recomp_native_timed = true;
    s_native_jmp_valid = true;
    if (setjmp(s_native_jmp) == 0) {
        while (!t->done && !t->suspended) {
            recomp_native_body_fn fn = native_ctx_lookup(t->cur_ctx);
            if (!fn) {
                SR_LOG_FATAL("native resume: no routine for context $%08X (pc $%06X)",
                             t->cur_ctx, t->pc);
                t->done = true;
                break;
            }
            fn(t->pc);
            if (t->suspended || t->done) break;
            /* The resumable body returned normally (RTS/RTL/RTI). Resume the
             * saved caller continuation and apply the caller's stack pop that
             * the interrupted C call would have executed after the call. */
            if (t->frame_sp == 0) {
                t->done = true;
                break;
            }
            NativeFrame fr = t->frames[--t->frame_sp];
            g_cpu.S = (uint16_t)((g_cpu.S + fr.pop_bytes) & 0xFFFF);
            t->cur_ctx = fr.caller_ctx;
            t->pc = fr.cont_pc;
        }
    }
    s_native_jmp_valid = false;
    if (t->suspended) t->saved_cpu = g_cpu;
    s_nt_cur = NULL;
    t->active = false;
    g_recomp_native_timed = prev_timed;
    s_timed_depth = prev_depth;
}

static void native_start_nmi(Snes *sn) {
    NativeThread *mt = &s_nt_main;
    NativeThread *nt = &s_nt_nmi;
    SnesCpu main_cpu = mt->saved_cpu;
    uint32_t pc = mt->pc;

    /* Interrupt entry, matching cpu_runOpcode + cpu_doInterrupt:
     * interrupted opcode fetch, idle, push K/PC/P (4 stack writes), then fetch
     * the two NMI vector bytes at $00:FFEA/$00:FFEB. */
    int entry_cycles = recomp_access_cycles(pc) + 6 +
                       4 * recomp_access_cycles(0x000100u) +
                       recomp_access_cycles(0x00FFEAu) +
                       recomp_access_cycles(0x00FFEBu);
    recomp_tick(entry_cycles);
    uint8_t p = native_pack_p(&main_cpu);
    uint16_t sp = main_cpu.S;
    uint8_t old_k = (uint8_t)(pc >> 16);
    bus_write8(0, sp, old_k); sp--;
    bus_write8(0, sp, (uint8_t)(pc >> 8)); sp--;
    bus_write8(0, sp, (uint8_t)pc); sp--;
    bus_write8(0, sp, p); sp--;

    SnesCpu nmi_cpu = main_cpu;
    nmi_cpu.S = sp;
    nmi_cpu.flag_I = true;
    nmi_cpu.flag_D = false;
    nmi_cpu.PB = 0;
    sn->cpu->nmiWanted = false;
    sn->cpu->intWanted = false;
    sn->cpu->waiting = false;
    if (getenv("SMK_NATIVE_DBG"))
        fprintf(stderr, "[NATIVE] NMI enter pc=$%06X cyc=%llu vpos=%u frames=%u\n",
                pc, (unsigned long long)sn->cycles, sn->vPos, sn->frames);
    g_cpu = nmi_cpu;
    nt->started = false;
    nt->done = false;
    nt->suspended = false;
    nt->active = false;
    nt->frame_sp = 0;
    nt->cur_ctx = 0;
    nt->pc = 0;
    nt->saved_cpu = nmi_cpu;
    native_resume_thread(sn, nt);
    if (nt->done) {
        nt->started = false;
        nt->done = false;
        nt->suspended = false;
        g_cpu = main_cpu;
    }
}

static void native_step_cpu(Snes *sn) {
    if (s_nt_nmi.started && !s_nt_nmi.done) {
        native_resume_thread(sn, &s_nt_nmi);
        if (s_nt_nmi.done) {
            s_nt_nmi.started = false;
            s_nt_nmi.done = false;
            s_nt_nmi.suspended = false;
            g_cpu = s_nt_main.saved_cpu;
        }
        return;
    }
    if (sn->cpu && sn->cpu->intWanted && s_nt_main.started &&
        s_nt_main.suspended && !s_nt_main.done) {
        native_start_nmi(sn);
        return;
    }
    native_resume_thread(sn, &s_nt_main);
}

void recomp_native_frame(void) {
    Snes *sn = g_snesrecomp_snes;
    if (!sn || !s_native_cpu) return;
    while (sn->inVblank) {
        if (s_nt_main.done) return;
        native_step_cpu(sn);
    }
    uint32_t frame = sn->frames;
    while (!sn->inVblank && frame == sn->frames) {
        if (s_nt_main.done) return;
        native_step_cpu(sn);
    }
    /* Match snes_runFrame's per-frame APU catch-up. APU catch-up batches on
     * SPC opcode boundaries, so changing when we flush accumulated APU cycles
     * shifts SPC/DSP state relative to the genuine frame loop. */
    if (sn->apu && s_timed_depth == 0) snes_catchupApu(sn);
}

/* --- Native context snapshots (portable; for save slots) ---------------- */
#define NATIVE_CTX_MAGIC    0x3243544Eu  /* "NTC2" */
#define NATIVE_CTX_VERSION  2u
#define NT_CTX_STARTED      (1u << 0)
#define NT_CTX_SUSPENDED    (1u << 1)
#define NT_CTX_DONE         (1u << 2)
#define NT_CTX_ACTIVE       (1u << 3)
#define NATIVE_CPU_FORMAT   1u

typedef struct NativeCpuImage {
    uint16_t C, X, Y, S, DP;
    uint8_t  DB, PB;
    uint8_t  flags;
} NativeCpuImage;

typedef struct NativeFrameImage {
    uint32_t caller_ctx;
    uint32_t cont_pc;
    uint32_t pop_bytes;
} NativeFrameImage;

typedef struct NativeThreadImage {
    uint32_t flags;
    uint32_t pc;
    uint32_t cur_ctx;
    int32_t  saved_depth;
    uint32_t base_frames;
    uint32_t base_vblank;
    NativeCpuImage saved_cpu;
    uint32_t frame_sp;
    NativeFrameImage frames[NATIVE_MAX_FRAMES];
} NativeThreadImage;

typedef struct NativeCtxImage {
    uint32_t magic;
    uint32_t version;
    uint32_t header_size;
    uint32_t cpu_format;
    uint32_t max_frames;
    uint32_t reserved[3];
    NativeCpuImage global_cpu;
    NativeThreadImage threads[2];
} NativeCtxImage;

static void native_cpu_to_img(const SnesCpu *c, NativeCpuImage *o) {
    memset(o, 0, sizeof(*o));
    o->C = c->C; o->X = c->X; o->Y = c->Y; o->S = c->S; o->DP = c->DP;
    o->DB = c->DB; o->PB = c->PB;
    uint8_t f = 0;
    if (c->flag_C) f |= 0x01;
    if (c->flag_Z) f |= 0x02;
    if (c->flag_I) f |= 0x04;
    if (c->flag_D) f |= 0x08;
    if (c->flag_X) f |= 0x10;
    if (c->flag_M) f |= 0x20;
    if (c->flag_V) f |= 0x40;
    if (c->flag_N) f |= 0x80;
    o->flags = f;
}

static void native_cpu_from_img(const NativeCpuImage *i, SnesCpu *c) {
    memset(c, 0, sizeof(*c));
    c->C = i->C; c->X = i->X; c->Y = i->Y; c->S = i->S; c->DP = i->DP;
    c->DB = i->DB; c->PB = i->PB;
    uint8_t f = i->flags;
    c->flag_C = (f & 0x01) != 0;
    c->flag_Z = (f & 0x02) != 0;
    c->flag_I = (f & 0x04) != 0;
    c->flag_D = (f & 0x08) != 0;
    c->flag_X = (f & 0x10) != 0;
    c->flag_M = (f & 0x20) != 0;
    c->flag_V = (f & 0x40) != 0;
    c->flag_N = (f & 0x80) != 0;
}

bool recomp_native_context_supported(void) {
    /* Architectural state + symbolic continuation frames are host-layout
     * independent, so slots are portable across rebuilds of the same ROM. */
    return true;
}

static uint32_t native_ctx_thread_flags(const NativeThread *t) {
    uint32_t f = 0;
    if (t->started) f |= NT_CTX_STARTED;
    if (t->suspended) f |= NT_CTX_SUSPENDED;
    if (t->done) f |= NT_CTX_DONE;
    if (t->active) f |= NT_CTX_ACTIVE;
    return f;
}

static bool native_ctx_validate_image(const NativeCtxImage *img, size_t size) {
    if (size != sizeof(NativeCtxImage)) return false;
    if (img->magic != NATIVE_CTX_MAGIC || img->version != NATIVE_CTX_VERSION ||
        img->header_size != sizeof(NativeCtxImage) ||
        img->cpu_format != NATIVE_CPU_FORMAT ||
        img->max_frames != NATIVE_MAX_FRAMES)
        return false;
    for (int i = 0; i < 2; i++) {
        const NativeThreadImage *im = &img->threads[i];
        if (im->flags & NT_CTX_ACTIVE) return false;
        if (im->frame_sp > NATIVE_MAX_FRAMES) return false;
        if ((im->flags & NT_CTX_STARTED) && !(im->flags & NT_CTX_DONE)) {
            if (!(im->flags & NT_CTX_SUSPENDED)) return false;
            if (!im->pc) return false;
            if (!im->cur_ctx) return false;
        }
        for (uint32_t j = 0; j < im->frame_sp; j++) {
            if (!im->frames[j].caller_ctx || !im->frames[j].cont_pc)
                return false;
        }
    }
    return true;
}

bool recomp_native_context_save(uint8_t **out_buf, size_t *out_size) {
    if (out_buf) *out_buf = NULL;
    if (out_size) *out_size = 0;
    if (!s_native_cpu || !recomp_native_context_supported()) return false;
    if (s_nt_cur || s_nt_main.active || s_nt_nmi.active) {
        SR_LOG_ERROR("native context save: native thread is active");
        return false;
    }
    NativeThread *ts[2] = { &s_nt_main, &s_nt_nmi };
    NativeCtxImage img;
    memset(&img, 0, sizeof(img));
    img.magic = NATIVE_CTX_MAGIC;
    img.version = NATIVE_CTX_VERSION;
    img.header_size = sizeof(NativeCtxImage);
    img.cpu_format = NATIVE_CPU_FORMAT;
    img.max_frames = NATIVE_MAX_FRAMES;
    native_cpu_to_img(&g_cpu, &img.global_cpu);
    for (int i = 0; i < 2; i++) {
        NativeThread *t = ts[i];
        NativeThreadImage *im = &img.threads[i];
        im->flags = native_ctx_thread_flags(t);
        im->pc = t->pc;
        im->cur_ctx = t->cur_ctx;
        im->saved_depth = (int32_t)t->saved_depth;
        im->base_frames = t->base_frames;
        im->base_vblank = t->base_vblank ? 1u : 0u;
        native_cpu_to_img(&t->saved_cpu, &im->saved_cpu);
        im->frame_sp = t->frame_sp;
        for (uint32_t j = 0; j < t->frame_sp; j++) {
            im->frames[j].caller_ctx = t->frames[j].caller_ctx;
            im->frames[j].cont_pc = t->frames[j].cont_pc;
            im->frames[j].pop_bytes = t->frames[j].pop_bytes;
        }
    }
    uint8_t *buf = (uint8_t *)malloc(sizeof(img));
    if (!buf) return false;
    memcpy(buf, &img, sizeof(img));
    if (out_buf) *out_buf = buf;
    else free(buf);
    if (out_size) *out_size = sizeof(img);
    return true;
}

bool recomp_native_context_validate(const uint8_t *buf, size_t size) {
    if (!buf || size < sizeof(NativeCtxImage)) return false;
    NativeCtxImage img;
    memcpy(&img, buf, sizeof(img));
    return native_ctx_validate_image(&img, size);
}

bool recomp_native_context_load(const uint8_t *buf, size_t size) {
    if (!s_native_cpu || !recomp_native_context_supported()) return false;
    if (!buf || size < sizeof(NativeCtxImage)) return false;
    NativeCtxImage img;
    memcpy(&img, buf, sizeof(img));
    if (!native_ctx_validate_image(&img, size)) return false;
    if (s_nt_cur || s_nt_main.active || s_nt_nmi.active) {
        SR_LOG_ERROR("native context load: native thread is active");
        return false;
    }
    NativeThread *ts[2] = { &s_nt_main, &s_nt_nmi };
    for (int i = 0; i < 2; i++) {
        NativeThread *t = ts[i];
        const NativeThreadImage *im = &img.threads[i];
        memset(t, 0, sizeof(*t));
        t->started = (im->flags & NT_CTX_STARTED) != 0;
        t->suspended = (im->flags & NT_CTX_SUSPENDED) != 0;
        t->done = (im->flags & NT_CTX_DONE) != 0;
        t->active = false;
        t->pc = im->pc;
        t->cur_ctx = im->cur_ctx;
        t->saved_depth = im->saved_depth;
        t->base_frames = im->base_frames;
        t->base_vblank = im->base_vblank != 0;
        native_cpu_from_img(&im->saved_cpu, &t->saved_cpu);
        t->frame_sp = im->frame_sp;
        for (uint32_t j = 0; j < im->frame_sp; j++) {
            t->frames[j].caller_ctx = im->frames[j].caller_ctx;
            t->frames[j].cont_pc = im->frames[j].cont_pc;
            t->frames[j].pop_bytes = im->frames[j].pop_bytes;
        }
    }
    s_nt_cur = NULL;
    native_cpu_from_img(&img.global_cpu, &g_cpu);
    s_current_insn_pc = 0;
    s_timed_depth = 0;
    g_recomp_native_timed = false;
    return true;
}

