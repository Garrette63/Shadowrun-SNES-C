// In-tree S-DSP core wrapper (vendored implementation, no external emulator library).
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "spc_dsp/SPC_DSP.h"
#include "spc_dsp_wrap.h"

struct SpcDspHandle {
    SPC_DSP core;
    int16_t out[8];
};

static void state_copy_save(unsigned char **io, void *state, size_t size) {
    memcpy(*io, state, size);
    *io += size;
}

static void state_copy_load(unsigned char **io, void *state, size_t size) {
    memcpy(state, *io, size);
    *io += size;
}

extern "C" {

void *spc_dsp_create(void) {
    SpcDspHandle *h = (SpcDspHandle *)calloc(1, sizeof(SpcDspHandle));
    return h;
}

void spc_dsp_destroy(void *handle) {
    free(handle);
}

void spc_dsp_reset(void *handle, void *ram64k) {
    SpcDspHandle *h = (SpcDspHandle *)handle;
    if (!h) return;
    h->core.init(ram64k, ram64k);
    h->core.set_output(h->out, 8);
    h->core.reset();
}

void spc_dsp_set_mix_routing(void *handle, int music_mask, int music_gain,
                             int sound_gain, int mute_music) {
    SpcDspHandle *h = (SpcDspHandle *)handle;
    if (!h) return;
    h->core.set_mix_routing(music_mask, music_gain, sound_gain, mute_music);
}

void spc_dsp_run32(void *handle, int16_t *left, int16_t *right) {
    SpcDspHandle *h = (SpcDspHandle *)handle;
    if (!h) { *left = 0; *right = 0; return; }
    h->out[0] = h->out[1] = 0;
    h->core.set_output(h->out, 8);
    h->core.run(32);
    *left = h->out[0];
    *right = h->out[1];
}

uint8_t spc_dsp_read(void *handle, uint8_t addr) {
    SpcDspHandle *h = (SpcDspHandle *)handle;
    if (!h) return 0;
    return (uint8_t)h->core.read(addr & 0x7f);
}

void spc_dsp_write(void *handle, uint8_t addr, uint8_t val) {
    SpcDspHandle *h = (SpcDspHandle *)handle;
    if (!h) return;
    h->core.write(addr & 0x7f, val);
}

void spc_dsp_copy_state(void *handle, uint8_t *buf) {
    SpcDspHandle *h = (SpcDspHandle *)handle;
    if (!h || !buf) return;
    unsigned char *io = buf;
    h->core.copy_state(&io, state_copy_save);
}

void spc_dsp_load_state(void *handle, const uint8_t *buf) {
    SpcDspHandle *h = (SpcDspHandle *)handle;
    if (!h || !buf) return;
    unsigned char *io = (unsigned char *)buf;
    h->core.copy_state(&io, state_copy_load);
}

}
