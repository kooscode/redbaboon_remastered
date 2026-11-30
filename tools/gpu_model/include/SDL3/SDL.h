// The few SDL3 calls the renderer makes, for the host GPU model (tools/gpu_model): a 1280 x 720 window that is never
// shown, a clock, and the swap, which ends the model's frame.
#pragma once

#include <stdint.h>

typedef struct SDL_Window SDL_Window;
typedef struct SDL_GLContextState* SDL_GLContext;
typedef uint32_t SDL_DisplayID;
typedef uint32_t SDL_PropertiesID;
typedef uint32_t SDL_InitFlags;
typedef uint64_t SDL_WindowFlags;

constexpr SDL_InitFlags SDL_INIT_VIDEO = 0x20u;
constexpr SDL_WindowFlags SDL_WINDOW_OPENGL = 0x2u;
constexpr const char* SDL_HINT_VIDEO_DOUBLE_BUFFER = "SDL_VIDEO_DOUBLE_BUFFER";

enum SDL_GLAttr {
    SDL_GL_RED_SIZE,
    SDL_GL_GREEN_SIZE,
    SDL_GL_BLUE_SIZE,
    SDL_GL_ALPHA_SIZE,
    SDL_GL_DEPTH_SIZE,
    SDL_GL_STENCIL_SIZE,
    SDL_GL_DOUBLEBUFFER,
};

bool SDL_InitSubSystem(SDL_InitFlags flags);
const char* SDL_GetError();
bool SDL_GL_SetAttribute(SDL_GLAttr attribute, int value);
bool SDL_SetHint(const char* name, const char* value);
SDL_Window* SDL_CreateWindow(const char* title, int width, int height, SDL_WindowFlags flags);
void SDL_DestroyWindow(SDL_Window* window);
SDL_GLContext SDL_GL_CreateContext(SDL_Window* window);
bool SDL_GL_SetSwapInterval(int interval);
bool SDL_GetWindowSizeInPixels(SDL_Window* window, int* width, int* height);
SDL_DisplayID SDL_GetPrimaryDisplay();
SDL_PropertiesID SDL_GetDisplayProperties(SDL_DisplayID display);
bool SDL_GetBooleanProperty(SDL_PropertiesID properties, const char* name, bool fallback);
bool SDL_GL_SwapWindow(SDL_Window* window);
uint64_t SDL_GetTicksNS();
