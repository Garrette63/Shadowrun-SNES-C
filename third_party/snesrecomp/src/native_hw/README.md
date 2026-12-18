# native_hw — in-tree SNES hardware layer

This directory replaces the external emulator library in the runtime. It owns
the SNES memory bus, WRAM, PPU (BG/OBJ/Mode7/windows/color math), VRAM/CGRAM/OAM,
DMA/HDMA, joypad and math registers, cartridge mapping, and the audio
coprocessor (SPC700/S-DSP) core, with deterministic cycle timing driven by the
recompiled 65816 native scheduler.

The 65816 game CPU is the recompiled C in `g_cpu` — there is no opcode
interpreter or CPU fallback in this layer. `cpu_state.c` only latches hardware
interrupt lines and preserves the serialized field layout for save slots.

The PPU/DMA/APU/SPC/Cart/Input/StateHandler code was adapted into this tree
from the MIT-licensed LakeSnes hardware model (see `LICENSE.native_hw.txt`),
and the S-DSP core in `spc_dsp/` is adapted from the snes_spc-derived DSP
implementation. Both are compiled directly into `libsnesrecomp.a`; no
emulator library, bsnes core, or LakeSnes target is linked by the runtime.
