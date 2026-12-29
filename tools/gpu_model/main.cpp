// The GPU model (docs/design.md §9): the game's autoplay mission on the host, drawn by the real renderer into the
// model of the NV2A (gl_model.cpp), with a report of what each stage asks of the GPU and how long that takes.
//
// usage: gpu_model [--seed N] [--sky KEY=VALUE]... [--every N] [--seconds S] [--from S] [--csv FILE] [--log]
//   --seed       the mission's seed (default 7, as autoplay.txt's seed=7)
//   --sky        an autoplay.txt line: weather=storm, time=90, terrainviews=1, difficulty=easy, ...
//   --every      model one frame in N (default 10); the others are drawn and counted by the renderer only
//   --from       start modelling S seconds into the mission (default 0); --seconds: stop there (default the mission)
//   --csv        a line per modelled frame: mission time, each stage's GPU ms and a hash of the depth buffer (the same
//                for occlusion=0: what the island hides is all that is left out)
//   --log        the game's debug log on stdout too
#include "gpu_model.h"

#include "game/game.h"
#include "render/render.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <string>

namespace platform {
extern bool logToStdout;
}

namespace {

constexpr int STEPS_PER_SECOND = 60;

struct Options {
    uint32_t seed = 7;
    std::string autoplay;
    int every = 10;
    float from = 0.0f;
    float seconds = 15.0f * 60.0f;
    const char* csv = nullptr;
};

// The program names in the order the renderer loads them (render::Init).
constexpr const char* PROGRAM_NAMES[] = {"lit", "unlit", "screen", "sea", "bump", "terrain", "rain", "lens", "prop",
                                         "reflected terrain"};
constexpr int PROGRAM_NAME_COUNT = sizeof(PROGRAM_NAMES) / sizeof(PROGRAM_NAMES[0]);

// Sums of the modelled frames, and the frame with the most GPU time.
gpu_model::FrameWork sum;
gpu_model::FrameWork heaviest;
double heaviestMs = 0.0;
float heaviestTime = 0.0f;
int modelled = 0;
// The renderer's own counters over the same frames (its vertex estimate, from the chunks' cache counts).
render::FrameStats rendererSum;

double FrameMs(const gpu_model::FrameWork& f)
{
    double ms = f.clearBytes / gpu_model::BYTES_PER_MS;
    for (const gpu_model::StageWork& stage : f.stages)
        ms += stage.gpuMs;
    return ms;
}

void Add(gpu_model::StageWork& to, const gpu_model::StageWork& from)
{
    to.draws += from.draws;
    to.triangles += from.triangles;
    to.trianglesDrawn += from.trianglesDrawn;
    to.trianglesOutside += from.trianglesOutside;
    to.trianglesBack += from.trianglesBack;
    to.trianglesTiny += from.trianglesTiny;
    for (int band = 0; band < 6; band++)
        to.byDepth[band] += from.byDepth[band];
    to.indices += from.indices;
    to.vertices += from.vertices;
    to.instructions += from.instructions;
    to.pixels += from.pixels;
    to.pixelsPassed += from.pixelsPassed;
    to.pixelClocks += from.pixelClocks;
    to.bytes += from.bytes;
    to.vertexMs += from.vertexMs;
    to.pixelMs += from.pixelMs;
    to.gpuMs += from.gpuMs;
    to.longestProgram = std::max(to.longestProgram, from.longestProgram);
}

// One table: a row per stage that drew, each value divided by `frames`.
void Report(const char* title, const gpu_model::FrameWork& f, int frames)
{
    printf("\n%s\n", title);
    printf("%-12s %5s %7s %7s %5s %5s %5s %7s %7s %5s %7s %7s %6s %6s %6s\n", "stage", "draws", "ktris", "kdrawn",
           "%out", "%back", "%tiny", "kindex", "kverts", "prog", "kpixels", "passed", "vtx ms", "pix ms", "gpu ms");
    gpu_model::StageWork total;
    for (int i = 0; i < render::STAGE_COUNT; i++) {
        const gpu_model::StageWork& s = f.stages[i];
        if (s.draws == 0)
            continue;
        Add(total, s);
        double share = 100.0 / std::max(s.triangles, 1);
        printf("%-12s %5.1f %7.1f %7.1f %5.0f %5.0f %5.0f %7.1f %7.1f %5d %7.0f %6.2fx %6.2f %6.2f %6.2f\n",
               render::StageName(static_cast<render::Stage>(i)), s.draws / static_cast<double>(frames),
               s.triangles / 1000.0 / frames, s.trianglesDrawn / 1000.0 / frames, s.trianglesOutside * share,
               s.trianglesBack * share, s.trianglesTiny * share, s.indices / 1000.0 / frames,
               s.vertices / 1000.0 / frames, s.longestProgram, s.pixelsPassed / 1000.0 / frames,
               s.pixelsPassed / (1280.0 * 720.0) / frames, s.vertexMs / frames, s.pixelMs / frames, s.gpuMs / frames);
    }
    printf("thousands of triangles by view depth: <150 m, <300, <600, <1200, <2400, beyond\n");
    for (int i = 0; i < render::STAGE_COUNT; i++) {
        const gpu_model::StageWork& s = f.stages[i];
        if (s.triangles < 1000 * frames)
            continue;
        printf("  %-12s", render::StageName(static_cast<render::Stage>(i)));
        for (int band = 0; band < 6; band++)
            printf(" %6.1f", s.byDepth[band] / 1000.0 / frames);
        printf("\n");
    }
    double clearMs = f.clearBytes / gpu_model::BYTES_PER_MS / frames;
    double share = 100.0 / std::max(total.triangles, 1);
    printf("%-12s %5.1f %7.1f %7.1f %5.0f %5.0f %5.0f %7.1f %7.1f %5s %7.0f %6.2fx %6.2f %6.2f %6.2f"
           "  (clears %.2f ms)\n", "total", total.draws / static_cast<double>(frames), total.triangles / 1000.0 / frames,
           total.trianglesDrawn / 1000.0 / frames, total.trianglesOutside * share, total.trianglesBack * share,
           total.trianglesTiny * share, total.indices / 1000.0 / frames, total.vertices / 1000.0 / frames,
           "", total.pixelsPassed / 1000.0 / frames, total.pixelsPassed / (1280.0 * 720.0) / frames,
           total.vertexMs / frames, total.pixelMs / frames, total.gpuMs / frames + clearMs, clearMs);
}

bool ParseOptions(int argc, char** argv, Options& options)
{
    for (int i = 1; i < argc; i++) {
        const char* a = argv[i];
        bool hasValue = i + 1 < argc;
        if (strcmp(a, "--seed") == 0 && hasValue) {
            options.seed = static_cast<uint32_t>(strtoul(argv[++i], nullptr, 0));
        } else if (strcmp(a, "--sky") == 0 && hasValue) {
            options.autoplay += argv[++i];
            options.autoplay += "\n";
        } else if (strcmp(a, "--every") == 0 && hasValue) {
            options.every = std::max(1, atoi(argv[++i]));
        } else if (strcmp(a, "--from") == 0 && hasValue) {
            options.from = static_cast<float>(atof(argv[++i]));
        } else if (strcmp(a, "--seconds") == 0 && hasValue) {
            options.seconds = static_cast<float>(atof(argv[++i]));
        } else if (strcmp(a, "--csv") == 0 && hasValue) {
            options.csv = argv[++i];
        } else if (strcmp(a, "--log") == 0) {
            platform::logToStdout = true;
        } else {
            fprintf(stderr, "usage: gpu_model [--seed N] [--sky KEY=VALUE]... [--every N] [--from S] [--seconds S] "
                            "[--csv FILE] [--log]\n");
            return false;
        }
    }
    return true;
}

} // namespace

int main(int argc, char** argv)
{
    Options options;
    if (!ParseOptions(argc, argv, options))
        return 2;
    platform::Settings settings;
    if (!render::Init(settings))
        return 1;
    game::LoadLogo();
    if (!game::LoadAssets(nullptr))
        return 1;
    game::ApplySettings(settings);
    game::AutoplaySettings autoplay =
        game::ParseAutoplaySettings(options.autoplay.c_str(), static_cast<int>(options.autoplay.size()));
    render::SetOcclusion(autoplay.occlusion);
    game::OverrideSky(autoplay);
    game::SetTerrainViews(autoplay.terrainViews);
    game::SetDifficulty(autoplay.difficulty);
    game::StartMission(options.seed);
    FILE* csv = options.csv != nullptr ? fopen(options.csv, "w") : nullptr;
    if (csv != nullptr) {
        fprintf(csv, "time,total");
        for (int i = 0; i < render::STAGE_COUNT; i++)
            fprintf(csv, ",%s", render::StageName(static_cast<render::Stage>(i)));
        fprintf(csv, ",depth\n");
    }
    int last = static_cast<int>(options.seconds * STEPS_PER_SECOND);
    for (int step = 0; step < last && game::MissionOutcome() == game::Outcome::PLAYING; step++) {
        game::UpdateMission(game::AutopilotInput(), game::STEP);
        float time = static_cast<float>(step) / STEPS_PER_SECOND;
        bool model = time >= options.from && step % options.every == 0;
        gpu_model::SetModelling(model);
        game::DrawMission(1.0f);
        render::EndFrame();
        if (!model)
            continue;
        const gpu_model::FrameWork& f = gpu_model::LastFrame();
        modelled++;
        for (int i = 0; i < render::STAGE_COUNT; i++)
            Add(sum.stages[i], f.stages[i]);
        sum.clearBytes += f.clearBytes;
        render::FrameStats stats = render::LastFrameStats();
        rendererSum.vertices += stats.vertices;
        rendererSum.vertexMs += stats.vertexMs;
        rendererSum.triangles += stats.triangles;
        double ms = FrameMs(f);
        if (ms > heaviestMs) {
            heaviestMs = ms;
            heaviest = f;
            heaviestTime = time;
        }
        if (csv != nullptr) {
            fprintf(csv, "%.2f,%.3f", time, ms);
            for (const gpu_model::StageWork& stage : f.stages)
                fprintf(csv, ",%.3f", stage.gpuMs);
            fprintf(csv, ",%016llx\n", static_cast<unsigned long long>(gpu_model::LastDepthHash()));
        }
    }
    if (csv != nullptr)
        fclose(csv);
    if (modelled == 0)
        return 1;
    printf("GPU model: seed %u, %d frames modelled (one in %d), 1280 x 720\n", options.seed, modelled, options.every);
    printf("vertex programs (instructions):");
    const char* lengths = gpu_model::ProgramLengths();
    int index = 0;
    for (const char* c = lengths; *c != '\0'; index++) {
        int length = atoi(c);
        printf(" %s %d", index < PROGRAM_NAME_COUNT ? PROGRAM_NAMES[index] : "?", length);
        while (*c != '\0' && *c != ' ')
            c++;
        while (*c == ' ')
            c++;
    }
    printf("\nrenderer's own estimate (average): %.1fk vertices, vertex %.2f ms, %.1fk triangles\n",
           rendererSum.vertices / 1000.0 / modelled, rendererSum.vertexMs / modelled,
           rendererSum.triangles / 1000.0 / modelled);
    Report("average frame", sum, modelled);
    char title[96];
    snprintf(title, sizeof(title), "heaviest frame (%.1f s into the mission, %.1f ms)", heaviestTime, heaviestMs);
    Report(title, heaviest, 1);
    return 0;
}
