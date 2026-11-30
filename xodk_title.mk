# Builds the game as an XODK title. The top-level Makefile runs it from the repository (make -f xodk_title.mk) with
# BUILD set to the game's folder under build/, so XODK's xbox/default.xbe (with main.exe and the objects in bin/) lands there and the
# source tree stays clean. Everything else comes from XODK's xodk.mk (its settings are listed at the top of that file).
#
# Set by the caller:
#   XODK_SDK   the SDK as it ships (the folder that holds xodk.mk)
#   BUILD      the title's build folder
#   GEN_DIR    the folder of generated headers (version.h)

XODK_TITLE := RedBaboon Remastered
XODK_TITLE_ID := RB-001
XODK_SOURCES := $(sort $(wildcard src/*.cpp src/*/*.cpp))
XODK_CXXFLAGS_EXTRA := -Isrc -I$(GEN_DIR) -Wall -Wno-unused-function
XODK_CXXFLAGS_EXTRA += $(if $(PUSH_BUFFER_KB),-DREDBABOON_PUSH_BUFFER_KB=$(PUSH_BUFFER_KB))

include $(XODK_SDK)/xodk.mk
