// The console around the game for host tests (platform/platform.h): the log goes to stdout, settings are not saved,
// only 480p is offered, and restarting or quitting ends the test.
#include "platform/platform.h"

#include <stdio.h>
#include <stdlib.h>

namespace platform {

void Log(const char* text)
{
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
    return mode == VideoMode::P480;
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
