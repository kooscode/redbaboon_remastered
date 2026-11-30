// The audio device on the host (mixer.h's Device* functions) for the audio tools: no voices of its own (the mixer
// plays every effect, the apes' calls and the radio squelch on its radio bus), the sound bank built in place, and a
// model of the APU's DSP chain so the WAV files sound like the console with its effects on: the scene's reverb (a
// feedback delay network with early reflections, from the same I3DL2 numbers), the canyon's echo, the radio's
// distortion and equaliser, the master equaliser and compressor. It is a model with the same settings, not the APU's
// own algorithms.
#pragma once

#include "audio/mixer.h"

#include <stdint.h>

namespace audio::host {

// Mixes `frames` stereo frames into `out` (interleaved) through the DSP model (or dry, with SetDsp(false)).
void Render(int16_t* out, int frames);

// Effects on (the default) or off (the three buses summed dry, as a console without the DSP program).
void SetDsp(bool on);

// Prints DeviceLog's lines (off by default).
void SetLogging(bool on);

} // namespace audio::host
