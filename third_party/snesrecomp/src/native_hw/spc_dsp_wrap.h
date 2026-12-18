#ifndef SNESRECOMP_SPC_DSP_WRAP_H
#define SNESRECOMP_SPC_DSP_WRAP_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void *spc_dsp_create(void);
void  spc_dsp_destroy(void *handle);
void  spc_dsp_reset(void *handle, void *ram64k);
void  spc_dsp_set_mix_routing(void *handle, int music_mask, int music_gain,
                              int sound_gain, int mute_music);
void  spc_dsp_run32(void *handle, int16_t *left, int16_t *right);
uint8_t spc_dsp_read(void *handle, uint8_t addr);
void  spc_dsp_write(void *handle, uint8_t addr, uint8_t val);
void  spc_dsp_copy_state(void *handle, uint8_t *buf);
void  spc_dsp_load_state(void *handle, const uint8_t *buf);

#ifdef __cplusplus
}
#endif

#endif
