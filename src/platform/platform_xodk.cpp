// The console around the game on XODK (platform.h): the debug output and, in a trace build (make trace), its copy in a
// log file (log.txt in the game's folder of saves, E:\UDATA\<title ID>\, beside the saves; not a save itself, so the
// dashboard does not list it), the settings in a save the dashboard lists ("Settings", in that folder), the video modes the console offers (SDL's
// display modes) and launching.
#include "platform/platform.h"

#include <SDL3/SDL.h>
#include <xodk.hpp>

#include <stdio.h>
#include <string.h>

#ifdef REDBABOON_TRACE
#include <mutex>
#endif
#include <string>

namespace platform {

namespace {

// The save and the settings file in it (its bytes: settings_file.cpp).
constexpr const char* SAVE_NAME = "Settings";
constexpr const char* SETTINGS_FILE = "settings.bin";
// The game's own XBE, which a restart launches again.
constexpr const char* OWN_IMAGE = "D:\\default.xbe";

#ifdef REDBABOON_TRACE
// A trace build's log file, in the game's folder of saves: the latest run's debug output, for a run with no debugger
// attached (fetched over FTP from the dashboard). Made anew at each start and written up to this many bytes, then one
// line says it stopped: it never takes more of the disk. A release build writes no file.
constexpr const char* LOG_FILE = "log.txt";
constexpr long LOG_FILE_LIMIT = 4 * 1024 * 1024;

// The log file (null until the first line, or when it could not be made) and what guards it: lines come from the
// game's, the loader's and the sound's threads.
std::mutex logMutex;
FILE* logFile = nullptr;
bool logFileTried = false;
long logFileBytes = 0;
#endif

// The video modes' sizes, in VideoMode's order.
constexpr int MODE_WIDTHS[static_cast<int>(VideoMode::COUNT)] = {640, 1280, 1920};
constexpr int MODE_HEIGHTS[static_cast<int>(VideoMode::COUNT)] = {480, 720, 1080};

// The save's file path, or an empty string when the save could not be opened.
std::string SettingsPath()
{
    std::string folder;
    xodk::console::saves::SaveResult result = xodk::console::saves::OpenSave(SAVE_NAME, &folder);
    if (result != xodk::console::saves::SaveResult::SUCCESS) {
        char line[96];
        snprintf(line, sizeof(line), "RedBaboon: settings save: %s",
                 xodk::console::saves::DescribeSaveResult(result));
        Log(line);
        return std::string();
    }
    return folder + SETTINGS_FILE;
}

} // namespace

void Log(const char* text)
{
    xodk::debug::output::Print("%s\n", text);
#ifdef REDBABOON_TRACE
    std::lock_guard<std::mutex> lock(logMutex);
    if (!logFileTried) {
        // Once, at the first line (a failure here prints to the debug output only, as the file is not open).
        logFileTried = true;
        std::string folder;
        xodk::console::saves::SaveResult result = xodk::console::saves::PrepareTitleFolder(&folder);
        if (result == xodk::console::saves::SaveResult::SUCCESS)
            logFile = fopen((folder + LOG_FILE).c_str(), "w");
        if (logFile == nullptr)
            xodk::debug::output::Print("RedBaboon: no log file: %s\n",
                                       result == xodk::console::saves::SaveResult::SUCCESS
                                           ? "it could not be opened"
                                           : xodk::console::saves::DescribeSaveResult(result));
    }
    if (logFile == nullptr)
        return;
    long length = static_cast<long>(strlen(text)) + 1;
    if (logFileBytes + length > LOG_FILE_LIMIT) {
        fputs("RedBaboon: the log file is full\n", logFile);
        fclose(logFile);
        logFile = nullptr;
        return;
    }
    fputs(text, logFile);
    fputc('\n', logFile);
    // Each line reaches the disk at once, so a crash or a power-off keeps everything before it.
    fflush(logFile);
    logFileBytes += length;
#endif
}

Settings LoadSettings()
{
#ifdef REDBABOON_PROFILE
    // A profile build measures the same thing on every console and touches none of its saves.
    return Settings();
#endif
    std::string path = SettingsPath();
    if (path.empty())
        return Settings();
    FILE* file = fopen(path.c_str(), "rb");
    if (file == nullptr)
        return Settings();
    // One byte more than a file can hold, so a longer file does not read as a settings file.
    uint8_t bytes[SETTINGS_FILE_SIZE + 1] = {};
    int read = static_cast<int>(fread(bytes, 1, sizeof(bytes), file));
    fclose(file);
    Settings settings;
    static_cast<void>(DecodeSettings(bytes, read, settings));
    return settings;
}

bool SaveSettings(const Settings& settings)
{
#ifdef REDBABOON_PROFILE
    return true;
#endif
    std::string path = SettingsPath();
    if (path.empty())
        return false;
    FILE* file = fopen(path.c_str(), "wb");
    if (file == nullptr)
        return false;
    uint8_t bytes[SETTINGS_FILE_SIZE];
    EncodeSettings(settings, bytes);
    size_t written = fwrite(bytes, 1, sizeof(bytes), file);
    bool closed = fclose(file) == 0;
    return written == sizeof(bytes) && closed;
}

bool VideoModeOffered(VideoMode mode)
{
    if (mode == VideoMode::P480)
        return true;
    // 1080i does not fit: its framebuffers (12.7 MB at 16 bits, double buffered) leave too little of the 64 MB for the
    // game's textures and meshes, and the load runs out of memory. The game stays at 720p or below.
    if (mode == VideoMode::I1080)
        return false;
    int index = static_cast<int>(mode);
    int count = 0;
    SDL_DisplayMode** modes = SDL_GetFullscreenDisplayModes(SDL_GetPrimaryDisplay(), &count);
    bool offered = false;
    for (int i = 0; i < count && modes != nullptr; i++) {
        if (modes[i]->w == MODE_WIDTHS[index] && modes[i]->h == MODE_HEIGHTS[index])
            offered = true;
    }
    SDL_free(modes);
    return offered;
}

void RestartGame()
{
    if (!xodk::title::LaunchTitle(OWN_IMAGE, nullptr))
        Log("RedBaboon: the restart did not launch D:\\default.xbe");
}

void QuitToDashboard()
{
    xodk::title::LaunchDashboard(xodk::title::DashboardPage::MAIN);
}

} // namespace platform
