
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "dsp.h"
#include "apu.h"
#include "statehandler.h"
#include "spc_dsp_wrap.h"

Dsp* dsp_init(Apu* apu) {
  Dsp* dsp = malloc(sizeof(Dsp));
  memset(dsp, 0, sizeof(Dsp));
  dsp->apu = apu;
  dsp->musicVolume = 100;
  dsp->soundVolume = 100;
  dsp->spc_dsp = spc_dsp_create();
  return dsp;
}

void dsp_free(Dsp* dsp) {
  spc_dsp_destroy(dsp->spc_dsp);
  free(dsp);
}

void dsp_reset(Dsp* dsp) {
  spc_dsp_reset(dsp->spc_dsp, dsp->apu->ram);
  memset(dsp->sampleBuffer, 0, sizeof(dsp->sampleBuffer));
  dsp->sampleTotal = 0;
  dsp->sampleFrameStart = 0;
}

void dsp_handleState(Dsp* dsp, StateHandler* sh) {
  if (sh->saving)
    spc_dsp_copy_state(dsp->spc_dsp, dsp->spc_dsp_state);
  sh_handleByteArray(sh, dsp->spc_dsp_state, (int)sizeof(dsp->spc_dsp_state));
  if (!sh->saving)
    spc_dsp_load_state(dsp->spc_dsp, dsp->spc_dsp_state);
  sh_handleInts(sh, &dsp->sampleTotal, &dsp->sampleFrameStart, NULL);
  sh_handleWordArray(sh, (uint16_t *)dsp->sampleBuffer, 0x400 * 2);
}

void dsp_set_music_mute(Dsp* dsp, bool enabled) {
  if (!dsp) return;
  dsp->muteMusicVoices = enabled;
}

void dsp_set_audio_volumes(Dsp* dsp, int music_percent, int sound_percent) {
  if (!dsp) return;
  if (music_percent < 0) music_percent = 0;
  if (music_percent > 100) music_percent = 100;
  if (sound_percent < 0) sound_percent = 0;
  if (sound_percent > 100) sound_percent = 100;
  dsp->musicVolume = music_percent;
  dsp->soundVolume = sound_percent;
}

void dsp_cycle(Dsp* dsp) {
  int music_gain = (dsp->musicVolume * 256 + 50) / 100;
  int sound_gain = (dsp->soundVolume * 256 + 50) / 100;
  /* The SPC driver keeps its music voice-ownership mask in APU RAM $71:
   * a set bit means the channel belongs to the music engine, a clear bit
   * means it is owned by a sound effect.  Apply it every sample so music and
   * SFX can be balanced independently, and the enhanced-music path can mute
   * only game music while cutscene effects/SFX stay audible. */
  spc_dsp_set_mix_routing(dsp->spc_dsp,
                          dsp->apu ? (int)(dsp->apu->ram[0x71] & 0xFF) : 0,
                          music_gain, sound_gain,
                          dsp->muteMusicVoices ? 1 : 0);
  int16_t l = 0, r = 0;
  spc_dsp_run32(dsp->spc_dsp, &l, &r);
  dsp->sampleBuffer[(dsp->sampleTotal & 0x3ff) * 2] = l;
  dsp->sampleBuffer[(dsp->sampleTotal & 0x3ff) * 2 + 1] = r;
  dsp->sampleTotal++;
}

uint8_t dsp_read(Dsp* dsp, uint8_t adr) {
  return spc_dsp_read(dsp->spc_dsp, adr);
}

void dsp_write(Dsp* dsp, uint8_t adr, uint8_t val) {
  spc_dsp_write(dsp->spc_dsp, adr, val);
}

static int16_t dsp_ringSample(Dsp* dsp, int32_t idx, int ch) {
  return dsp->sampleBuffer[((uint32_t)idx & 0x3ff) * 2 + ch];
}

void dsp_getSamples(Dsp* dsp, int16_t* sampleData, int samplesPerFrame) {
  /* Continuous cubic resampler over the exact samples produced in this frame.
   * The APU/master clock ratio gives ~533.125 DSP samples per 357368-cycle
   * frame, so mapping [frameStart, sampleTotal) onto samplesPerFrame avoids
   * the overlap/skip artifact of the old fixed-534 window. */
  int32_t start = (int32_t)dsp->sampleFrameStart;
  int32_t end = (int32_t)dsp->sampleTotal;
  double delta = (double)(end - start);
  if (samplesPerFrame <= 0) return;
  if (delta <= 0.0) {
    for (int i = 0; i < samplesPerFrame * 2; i++) sampleData[i] = 0;
    return;
  }
  double step = delta / (double)samplesPerFrame;
  double base = (double)start - 2.0;
  for (int i = 0; i < samplesPerFrame; i++) {
    double pos = base + (double)i * step;
    int32_t ip = (int32_t)pos;
    if ((double)ip > pos) ip--;
    double mu = pos - (double)ip;
    for (int ch = 0; ch < 2; ch++) {
      double s0 = dsp_ringSample(dsp, ip - 1, ch);
      double s1 = dsp_ringSample(dsp, ip,     ch);
      double s2 = dsp_ringSample(dsp, ip + 1, ch);
      double s3 = dsp_ringSample(dsp, ip + 2, ch);
      double A = s3 - s2 - s0 + s1;
      double B = s0 - s1 - A;
      double C = s2 - s0;
      double D = s1;
      double v = A * mu * mu * mu + B * mu * mu + C * mu + D;
      int iv = (int)(v + (v >= 0.0 ? 0.5 : -0.5));
      if (iv > 32767) iv = 32767;
      if (iv < -32768) iv = -32768;
      sampleData[i * 2 + ch] = (int16_t)iv;
    }
  }
  dsp->sampleFrameStart = dsp->sampleTotal;
}

/* Legacy approximate DSP implementation removed; the in-tree SPC_DSP core is used. */
