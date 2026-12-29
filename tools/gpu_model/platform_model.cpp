// The console around the game for the GPU model (platform/platform.h): 720p offered as on an HDTV console, the log
// kept quiet unless asked for, settings at their defaults and never saved.
#include "platform/platform.h"
#include "render/bloom.h"

#include <stdio.h>
#include <stdlib.h>

namespace platform {

// Whether Log prints (the model's own report goes to stdout).
bool logToStdout = false;

void Log(const char* text)
{
    if (logToStdout)
        printf("%s\n", text);
}

Settings LoadSettings()
{
    return Settings();
}

bool SaveSettings(const Settings& settings)
{
    (void)settings;
    return true;
}

bool VideoModeOffered(VideoMode mode)
{
    return mode == VideoMode::P480 || mode == VideoMode::P720;
}

void RestartGame()
{
    exit(0);
}

void QuitToDashboard()
{
    exit(0);
}

} // namespace platform

// The model has no back buffer to read: no bloom.
namespace render {

bool CreateBloom(int width, int height)
{
    (void)width;
    (void)height;
    return false;
}

void DrawBloom(float amount)
{
    (void)amount;
}

} // namespace render
