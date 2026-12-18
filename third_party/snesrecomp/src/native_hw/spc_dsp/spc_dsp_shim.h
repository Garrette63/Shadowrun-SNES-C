#ifndef SNESRECOMP_SPC_DSP_SHIM_H
#define SNESRECOMP_SPC_DSP_SHIM_H
/* Minimal configuration object required by the in-tree SPC_DSP core. */
struct SpcDspShimConfig {
    struct { struct { bool cubic; } dsp; } hacks;
};
static struct SpcDspShimConfig configuration = { { { false } } };
#endif
