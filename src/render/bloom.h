// The light that bright things spill over what is around them, and the picture a little darker toward its corners: what
// the window holds is drawn small with only its bright parts kept, blurred, and added over the window. The overlay (the
// instruments, text) is drawn after it and stays crisp.
#pragma once

namespace render {

// Makes the targets for a window of width x height pixels (start-up only: making them takes a frame's time). False when
// the GL cannot; DrawBloom then does nothing.
bool CreateBloom(int width, int height);

// Draws `amount` (0 to 1) of it over the window. Expects the register combiners on, texture shaders off and texture
// units 1 to 3 off; leaves those so, the window bound, and its own vertex program, combiner stages, blend function and
// textures set (the caller forgets what it had set).
void DrawBloom(float amount);

} // namespace render
