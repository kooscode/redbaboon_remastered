# RedBaboon Remastered: builds the game (an XODK title), the host tests and the content preview. Everything a build
# writes goes under build/; `make clean` removes it.
#
#   make                 the game: build/RedBaboon/default.xbe
#   make trace           a trace build of the game, build/RedBaboonTrace/default.xbe: it also keeps its log in a file
#                        on the console and logs XODK's frame statistics (TRACE=1 does the same for iso and xemu)
#   make profile_build   a build to measure with XODK's profiler, build/RedBaboonProfile/default.xbe: XODK's frame
#                        statistics, the default settings whatever is saved, and no file written
#   make iso             build/RedBaboon.iso, an XISO of the game for xemu
#   make test            build and run the host tests (flight model, mission simulation, crates, seed parser,
#                        difficulty levels, settings file)
#   make audio_render    render every sound effect and music track to WAV files in build/audio/
#   make audio_game      run the game's audio through a whole mission on the host: build/audio/game_path.wav
#   make preview         render the procedural meshes and textures to PNG files in build/preview/
#   make gpu_model       the autoplay mission drawn into a model of the NV2A: GPU work and time by stage (ARGS=...)
#   make xemu            run the game in xemu at 720p (tools/xemu/run.py, docs/xemu.md); ARGS=... adds options
#   make clean           remove build/
#
# The game is built with XODK (https://github.com/kooscode/xodk), the SDK as it ships: by default the release named
# below, which the first build downloads, checks and unpacks into third_party/xodk_sdk (not in git); or XODK_SDK set to
# another folder with xodk.mk (an SDK you unzipped, or an XODK source tree's build/sdk/xodk when working on XODK itself),
# here or in local.mk (not in git). XODK needs LLVM 21 (its README).

# The game's version: the title screen, the debug log and the XBE certificate (dashboards) show it.
VERSION = 1.01

ROOT := $(realpath $(CURDIR))
BUILD := $(ROOT)/build
-include $(ROOT)/local.mk
XODK_VERSION := 0.1.14
XODK_SDK_ZIP := xodk_v$(XODK_VERSION)_linux_x86_64
XODK_SDK_URL := https://github.com/kooscode/xodk/releases/download/v$(XODK_VERSION)/$(XODK_SDK_ZIP).zip
XODK_SDK_SHA256 := 895f8cb2e728f1355ce6da1dd6d696e5a1b39ea0f3185187d6eaf7e2cfe97199
XODK_SDK_DIR := $(ROOT)/third_party/xodk_sdk
XODK_SDK ?= $(XODK_SDK_DIR)/$(XODK_SDK_ZIP)/xodk
OXOS_DIR ?= $(realpath $(ROOT)/../OXOS)
export XODK_SDK OXOS_DIR

GAME_HDRS = $(wildcard $(ROOT)/src/*/*.h)
# A trace build (make trace, or TRACE=1) defines REDBABOON_TRACE and has folders of its own, so the release build's
# objects never mix with it and its XBE is never mistaken for the release one.
# A profile build (make profile_build, or PROFILE=1) defines REDBABOON_PROFILE and has folders of its own too.
GAME_BUILD = $(BUILD)/xodk$(if $(PROFILE),_profile,$(if $(TRACE),_trace))
GAME_OUT = $(BUILD)/RedBaboon$(if $(PROFILE),Profile,$(if $(TRACE),Trace))
GEN_DIR = $(GAME_BUILD)/gen
XODK_MAKE = $(MAKE) --no-print-directory -C $(ROOT) -f $(ROOT)/xodk_title.mk BUILD=$(GAME_BUILD) GEN_DIR=$(GEN_DIR) \
    XODK_SDK=$(XODK_SDK)
# XODK's own targets, passed to it (below).
XODK_PRINT_TARGETS = print-sdk print-symbols print-xbox-dir print-iso
XODK_TARGETS = deploy run debug symbols profile profile-compare wait_for_console

.PHONY: all game game_inputs $(XODK_PRINT_TARGETS) $(XODK_TARGETS) trace profile_build iso test audio_render audio_game preview gpu_model xemu clean check_xodk xodk_sdk
all: game

# --- The Xbox title

# XODK is fetched on the first build when the default SDK folder is empty; an XODK_SDK of your own must already be there.
check_xodk:
	@test -f "$(XODK_SDK)/xodk.mk" || case "$(XODK_SDK)" in \
	    "$(XODK_SDK_DIR)"/*) $(MAKE) --no-print-directory xodk_sdk ;; \
	    *) echo "XODK is missing: XODK_SDK ($(XODK_SDK)) has no xodk.mk"; exit 1 ;; \
	    esac

# The XODK release the game is built with, into third_party/xodk_sdk (not in git): XODK_ZIP=FILE takes a zip you have,
# else it is downloaded (curl; gh with your GitHub login when that fails, e.g. while the repository is private). Its
# SHA-256 is checked: a zip that does not match is deleted and the build stops. Then it is unpacked.
XODK_SDK_FILE := $(XODK_SDK_DIR)/$(XODK_SDK_ZIP).zip
xodk_sdk:
	@mkdir -p $(XODK_SDK_DIR)
	@if [ -n "$(XODK_ZIP)" ]; then cp "$(XODK_ZIP)" "$(XODK_SDK_FILE)"; \
	elif [ ! -f "$(XODK_SDK_FILE)" ]; then \
	    echo "XODK $(XODK_VERSION): downloading $(XODK_SDK_URL)"; \
	    curl -fsSL --connect-timeout 20 --max-time 600 -o "$(XODK_SDK_FILE).part" "$(XODK_SDK_URL)" \
	        && mv "$(XODK_SDK_FILE).part" "$(XODK_SDK_FILE)" \
	    || { rm -f "$(XODK_SDK_FILE).part"; echo "XODK $(XODK_VERSION): trying gh release download"; \
	        timeout 600 gh release download v$(XODK_VERSION) --repo kooscode/xodk -p "$(XODK_SDK_ZIP).zip" -D "$(XODK_SDK_DIR)" --clobber; } \
	    || { echo "XODK $(XODK_VERSION): could not download it; get $(XODK_SDK_ZIP).zip and run make XODK_ZIP=FILE"; exit 1; }; \
	fi
	@echo "$(XODK_SDK_SHA256)  $(XODK_SDK_FILE)" | sha256sum -c --quiet - || \
	    { rm -f "$(XODK_SDK_FILE)"; echo "XODK $(XODK_VERSION): the zip's SHA-256 does not match; deleted it"; exit 1; }
	@rm -rf "$(XODK_SDK_DIR)/$(XODK_SDK_ZIP)"
	@cd $(XODK_SDK_DIR) && unzip -q $(XODK_SDK_ZIP).zip
	@echo "XODK $(XODK_VERSION) is in $(XODK_SDK)"

# version.h (in the game's gen/ folder, on its include path) is rewritten only when VERSION changes, so a new
# version rebuilds only main.cpp.
VERSION_HEADER = $(GEN_DIR)/version.h

# The loading screen's portrait is made at build time by a host program (tools/portrait, docs/design.md §8) into a
# header the game includes; it also writes PNGs of it into build/preview/. It paints its own portrait, or, when there
# is an image of your own at assets/portrait.png, uses that (README.md, "Your own portrait").
PORTRAIT_TOOL = $(BUILD)/tools/portrait
PORTRAIT_HEADER = $(GEN_DIR)/portrait_data.h
PORTRAIT_IMAGE = $(wildcard $(ROOT)/assets/portrait.png)
PORTRAIT_CHOICE = $(GEN_DIR)/portrait_source.txt
PORTRAIT_SRCS = $(addprefix $(ROOT)/tools/portrait/,portrait.cpp painting.cpp png_read.cpp)
# Everything built from src/ needs it (content/portrait.cpp includes it).
GAME_HDRS += $(PORTRAIT_HEADER)

$(PORTRAIT_TOOL): $(PORTRAIT_SRCS) $(wildcard $(ROOT)/tools/portrait/*.h) $(ROOT)/tools/preview/raster.cpp \
        $(ROOT)/tools/preview/raster.h $(ROOT)/src/core/vmath.h
	@mkdir -p $(@D)
	$(HOST_CXX) $(HOST_CXXFLAGS) -I$(ROOT)/tools/preview -pthread -o $@ $(PORTRAIT_SRCS) $(ROOT)/tools/preview/raster.cpp

# Which source the header was made from, rewritten only when that changes (an image added or taken away).
.PHONY: portrait_choice
$(PORTRAIT_CHOICE): portrait_choice
	@mkdir -p $(@D)
	@echo '$(PORTRAIT_IMAGE)' > $@.tmp
	@cmp -s $@.tmp $@ && rm $@.tmp || mv $@.tmp $@

$(PORTRAIT_HEADER): $(PORTRAIT_TOOL) $(PORTRAIT_CHOICE) $(PORTRAIT_IMAGE)
	@mkdir -p $(@D) $(BUILD)/preview
	$< $@.tmp $(BUILD)/preview $(PORTRAIT_IMAGE)
	@mv $@.tmp $@

# What the game's sources need before XODK builds them: the SDK and the generated headers.
game_inputs: check_xodk $(PORTRAIT_HEADER)
	@mkdir -p $(GEN_DIR)
	@printf '%s\n' '// Generated by the Makefile from VERSION: the game'"'"'s version.' '#pragma once' '' \
	    'constexpr const char* VERSION = "$(VERSION)";' > $(VERSION_HEADER).tmp
	@cmp -s $(VERSION_HEADER).tmp $(VERSION_HEADER) && rm $(VERSION_HEADER).tmp || \
	    mv $(VERSION_HEADER).tmp $(VERSION_HEADER)

game: game_inputs
	+$(XODK_MAKE) all
	@mkdir -p $(GAME_OUT)
	@cp $(GAME_BUILD)/xbox/default.xbe $(GAME_OUT)/default.xbe
	python3 -I $(ROOT)/tools/xbe_version.py $(GAME_OUT)/default.xbe $(VERSION)

trace:
	+@$(MAKE) --no-print-directory game TRACE=1

profile_build:
	+@$(MAKE) --no-print-directory game PROFILE=1

# XODK's own targets, run on the game's build (xodk.mk lists them): what XODK's VS Code extension calls (print-sdk,
# print-symbols, deploy with XODK_DEBUG=yes) and the console shortcuts. XODK_DEBUG=yes builds into build/xodk/debug/.
$(XODK_PRINT_TARGETS): check_xodk
	+@$(XODK_MAKE) -s $@
$(XODK_TARGETS): game_inputs
	+$(XODK_MAKE) $@

iso: game
	$(XODK_SDK)/bin/extract-xiso -c $(GAME_OUT) $(GAME_OUT).iso >/dev/null

# --- Host programs (g++ or clang on the PC)

HOST_CXX ?= g++
HOST_CXXFLAGS = -std=c++23 -O2 -g -Wall -Wextra -Wno-unused-parameter -I$(ROOT)/src -I$(GEN_DIR)
HOST_GAME_SRCS = $(sort $(wildcard $(ROOT)/src/game/*.cpp $(ROOT)/src/content/*.cpp))
HOST_AUDIO_SRCS = $(addprefix $(ROOT)/src/audio/,synth.cpp sfx.cpp music.cpp mixer.cpp audio.cpp soundcheck.cpp)
HOST_STUBS = $(addprefix $(ROOT)/tests/host/,render_null.cpp audio_null.cpp input_null.cpp platform_null.cpp)
HOST_TESTS = $(BUILD)/tests/flight_test $(BUILD)/tests/sim_test $(BUILD)/tests/pickup_test $(BUILD)/tests/seed_test \
    $(BUILD)/tests/difficulty_test $(BUILD)/tests/settings_test $(BUILD)/tests/occlusion_test

test: $(HOST_TESTS)
	$(BUILD)/tests/flight_test
	$(BUILD)/tests/sim_test
	$(BUILD)/tests/pickup_test
	$(BUILD)/tests/seed_test
	$(BUILD)/tests/difficulty_test
	$(BUILD)/tests/settings_test
	$(BUILD)/tests/occlusion_test

HOST_GAME_TESTS = $(BUILD)/tests/flight_test $(BUILD)/tests/sim_test $(BUILD)/tests/pickup_test \
    $(BUILD)/tests/difficulty_test
$(HOST_GAME_TESTS): $(BUILD)/tests/%: $(ROOT)/tests/host/%.cpp $(HOST_GAME_SRCS) \
        $(HOST_STUBS) $(GAME_HDRS)
	@mkdir -p $(@D)
	$(HOST_CXX) $(HOST_CXXFLAGS) -fno-exceptions -fno-rtti -o $@ $< $(HOST_GAME_SRCS) $(HOST_STUBS)

$(BUILD)/tests/seed_test: $(ROOT)/tests/host/seed_test.cpp $(ROOT)/src/game/seed.cpp $(GAME_HDRS)
	@mkdir -p $(@D)
	$(HOST_CXX) $(HOST_CXXFLAGS) -fno-exceptions -fno-rtti -o $@ $< $(ROOT)/src/game/seed.cpp

$(BUILD)/tests/settings_test: $(ROOT)/tests/host/settings_test.cpp $(ROOT)/src/platform/settings_file.cpp \
        $(ROOT)/tests/host/platform_null.cpp $(GAME_HDRS)
	@mkdir -p $(@D)
	$(HOST_CXX) $(HOST_CXXFLAGS) -fno-exceptions -fno-rtti -o $@ $< $(ROOT)/src/platform/settings_file.cpp \
	    $(ROOT)/tests/host/platform_null.cpp

$(BUILD)/tests/occlusion_test: $(ROOT)/tests/host/occlusion_test.cpp $(ROOT)/src/render/occlusion.cpp \
        $(ROOT)/src/render/occlusion.h $(ROOT)/src/core/vmath.h
	@mkdir -p $(@D)
	$(HOST_CXX) $(HOST_CXXFLAGS) -fno-exceptions -fno-rtti -o $@ $< $(ROOT)/src/render/occlusion.cpp

audio_render: $(BUILD)/tests/audio_render
	@mkdir -p $(BUILD)/audio
	$< $(BUILD)/audio

HOST_AUDIO_DEVICE = $(ROOT)/tests/host/host_audio.cpp

$(BUILD)/tests/audio_render: $(ROOT)/tests/host/audio_render/main.cpp $(HOST_AUDIO_SRCS) $(HOST_AUDIO_DEVICE) \
        $(ROOT)/tests/host/host_audio.h $(GAME_HDRS)
	@mkdir -p $(@D)
	$(HOST_CXX) $(HOST_CXXFLAGS) -I$(ROOT)/tests/host -o $@ $< $(HOST_AUDIO_SRCS) $(HOST_AUDIO_DEVICE)

audio_game: $(BUILD)/tests/audio_game
	@mkdir -p $(BUILD)/audio
	$< $(BUILD)/audio/game_path.wav

$(BUILD)/tests/audio_game: $(ROOT)/tests/host/audio_game/main.cpp $(HOST_GAME_SRCS) $(HOST_AUDIO_SRCS) \
        $(HOST_AUDIO_DEVICE) $(ROOT)/tests/host/host_audio.h $(GAME_HDRS)
	@mkdir -p $(@D)
	$(HOST_CXX) $(HOST_CXXFLAGS) -I$(ROOT)/tests/host -o $@ $< $(HOST_GAME_SRCS) $(HOST_AUDIO_SRCS) $(HOST_AUDIO_DEVICE) \
	    $(ROOT)/tests/host/render_null.cpp $(ROOT)/tests/host/input_null.cpp $(ROOT)/tests/host/platform_null.cpp

PREVIEW_SRCS = $(wildcard $(ROOT)/src/content/*.cpp) $(ROOT)/src/game/daylight.cpp $(ROOT)/tools/preview/preview.cpp \
    $(ROOT)/tools/preview/raster.cpp

preview: $(BUILD)/tools/preview
	$< $(BUILD)/preview

$(BUILD)/tools/preview: $(PREVIEW_SRCS) $(GAME_HDRS) $(ROOT)/tools/preview/raster.h
	@mkdir -p $(@D)
	$(HOST_CXX) $(HOST_CXXFLAGS) -I$(ROOT)/tools/preview -o $@ $(PREVIEW_SRCS)

# The renderer as it is, over a GL that models the GPU (tools/gpu_model); it needs the PC's GL headers (Mesa's
# GL/gl.h and GL/glext.h) for the GL's names.
GPU_MODEL_SRCS = $(HOST_GAME_SRCS) $(addprefix $(ROOT)/src/render/,render_xodk.cpp mesh_chunks.cpp occlusion.cpp font_deco.cpp) \
    $(wildcard $(ROOT)/tools/gpu_model/*.cpp) $(addprefix $(ROOT)/tests/host/,audio_null.cpp input_null.cpp)

gpu_model: $(BUILD)/tools/gpu_model
	$< $(ARGS)

# An object a source, so that make -j builds it in seconds.
GPU_MODEL_OBJS = $(patsubst $(ROOT)/%.cpp,$(BUILD)/tools/gpu_model_objects/%.o,$(GPU_MODEL_SRCS))

$(BUILD)/tools/gpu_model_objects/%.o: $(ROOT)/%.cpp $(GAME_HDRS) $(wildcard $(ROOT)/tools/gpu_model/*.h) \
        $(shell find $(ROOT)/tools/gpu_model/include -name '*.h' -o -name '*.hpp')
	@mkdir -p $(@D)
	$(HOST_CXX) $(HOST_CXXFLAGS) -I$(ROOT)/tools/gpu_model/include -DGL_GLEXT_PROTOTYPES -fno-exceptions -fno-rtti \
	    -pthread -c -o $@ $<

$(BUILD)/tools/gpu_model: $(GPU_MODEL_OBJS)
	$(HOST_CXX) -pthread -o $@ $^

# --- Rigs

xemu: game
	python3 -I $(ROOT)/tools/xemu/run.py $(GAME_OUT) $(ARGS)

clean:
	rm -rf $(BUILD)
