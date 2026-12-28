# Copyright © 2026 Thor H. Linløkken <thj@thj.no>
# License: CERN-OHL-S v2
#
# Top-level build orchestration — every target runs from the repo
# root, so "make sram" simply works:
#
#   make sim        full gateware sim suite (parallelize: make -j4 sim)
#   make pack       synthesize + place/route -> rtl/pack.fs
#   make sram       load pack.fs into FPGA SRAM (volatile, fast)
#   make flash      write pack.fs to FPGA flash (persistent)
#   make fpga-clock set the FPGA module's clock generator to the design's
#                   clock and store it (tools/lab/board_clock.py): a new
#                   board needs it once
#   make fw         build the ESP32 firmware, then warn of every function of
#                   app/main that neither the firmware nor the csp tool
#                   links, oldest first (tools/firmware/unused_functions.py)
#   make fw-flash   build + flash the ESP32 firmware (port must be
#                   free — exit the monitor first)
#   make fw-monitor attach the IDF serial monitor (Ctrl+] exits)
#   make fw-console attach the console with screen (Ctrl-A K exits);
#                   everything is logged to app/build/console.log,
#                   overwritten on every run
#   make fw-test    host test: every preset-file value loads back exactly,
#                   banks.toml reads and writes back, the factory presets
#                   and banks read back exactly and are in the writer's own
#                   form (comment lines aside), the edits of the bank table
#                   (app/main/bank_edit.cpp) change the files, the folders
#                   and banks.toml together, and the sound engine
#                   (app/main/sound_engine.cpp) sends what its parameters,
#                   commits, notes and voices should, each word the
#                   arithmetic it should be; and the case light's modes
#                   (app/main/light_modes.cpp) draw what they should for
#                   the notes they hear; and the DHCP server
#                   (app/main/dhcp_server_core.hpp) answers a client's
#                   messages with an address and never with a router or a
#                   DNS server; and the WebSocket MIDI port
#                   (app/main/websocket_midi_core.hpp) queues a message for
#                   every connection but the one it came through; and the
#                   USB sound card (app/main/usb_audio_core.hpp) turns the
#                   bus's words into samples and back, and paces the
#                   playback inside its window when the computer's clock
#                   is the faster and when it is the slower; and the save
#                   sound (app/main/save_sound_core.hpp) is the wave it is
#                   said to be and goes on unbroken through a storage write
#   make csp        build tools/csp: the CSP assembler and simulator
#                   (app/build/host/csp asm|sim|image program.s; `image`
#                   writes the rows and the ROM as hex for a bench, which
#                   rtl/Makefile does for tb_top's boot self-test)
#   make csp-test   host tests of the CSP reference model and assembler, of
#                   the boot self-test's program (app/main/csp/selftest.cpp),
#                   and of the DSP graph
#                   (app/main/csp/dsp_graph.cpp): the sound engine's wiring
#                   (app/main/sound_engine.cpp) gives its formulas' sinks on
#                   the model, and its program, wired for every path and
#                   for fewer, holds every sink to the interpreter of the
#                   graph (tools/csp/test/graph_evaluator.cpp), pass for
#                   pass; prints the rows and cycles of each program. Also
#                   the graph model (app/main/csp/csp_graph.cpp), a host
#                   model of a diagram and its bounds that no firmware
#                   includes yet: it prints the envelope's bounds
#   make format     reformat our C and C++ sources (.clang-format: the
#                   Java Code Conventions); app/lib is left alone
#   make format-check  fail on any source that is not formatted; fw,
#                   fw-test and csp-test run it first
#   make fw-storage-flash  write the preset storage partition, packed
#                   from app/storage — ERASES all user presets
#   make fw-storage-read DIR=x   replace folder x with the synth's storage
#   make fw-storage-write DIR=x  replace the synth's storage with folder x
#
# The storage targets use tools/storage/storage_image.py, which finds
# ESP-IDF and the file system's sources through the firmware build: run
# "make fw" once first. ESPPORT picks the serial port.
#   make tools      fetch the OSS CAD Suite releases pinned in
#                   tools/oss-cad-suite.version (the flow) and
#                   tools/oss-cad-suite-pack.version (its gowin_pack alone
#                   writes the bitstream) into .tools/ (the gateware
#                   targets use them when they are there)
#   make tools-check   is there a newer release of either?
#   make tools-upgrade pin the newest release for the flow; then make
#                   tools, make sim-lockstep, and re-check PLACER_BETA in
#                   rtl/Makefile. tools-upgrade-pack does the same for the
#                   bitstream generator; then the clock sweep on the board
#   make all        gateware bitstream + firmware build
#
# After ANY gateware load (sram/flash) the FPGA's parameter RAM is
# back at the boot image while the engine link still believes its own
# image is current — restart the ESP32 (make fw-flash, or its reset
# button) so the full image is rewritten. Board must match tree.

# ESP-IDF is found by tools/esp_idf.sh (docs/dependencies.md):
# idf.py on the PATH if the shell is activated, otherwise the newest
# activation script it knows of, sourced in a subshell of its own so nothing
# reaches this environment; with none found it says so and stops. Agents run
# idf.py the same way: `tools/esp_idf.sh idf.py ...`, `--where` tells which.
# Override with IDF=<command that runs idf.py>.
IDF ?= $(CURDIR)/tools/esp_idf.sh idf.py
STORAGE_IMAGE = python3 tools/storage/storage_image.py
# The console port, the CH343 in the module's socket marked COM. Its name is
# not stable (the USB device adds an ACM port of its own), so the by-id name
# comes first; the ACM/usbmodem globs are the fallback. idf.py and the
# storage tool take the port from the environment: without it they try
# every serial port, the FPGA module's two before this one.
ESPPORT ?= $(firstword $(wildcard /dev/serial/by-id/usb-1a86_USB_Single_Serial_*-if00 /dev/ttyACM* /dev/cu.usbmodem*))
ifneq ($(ESPPORT),)
export ESPPORT
endif
HOST_CC  ?= cc
HOST_CXX ?= c++
HOST_DIR  = app/build/host
FW_TEST   = $(HOST_DIR)/preset_units_test
FW_TEST_C   = app/lib/tomlc17/src/tomlc17.c
FW_TEST_CXX = app/test/preset_units_test.cpp app/main/preset.cpp app/main/preset_units.cpp app/main/preset_file.cpp app/main/safe_file.cpp
SOUND_ENGINE_TEST = $(HOST_DIR)/sound_engine_test
SOUND_ENGINE_TEST_CXX = app/test/sound_engine_test.cpp $(CSP_SHARED) $(CSP_GRAPH)
BANKS_TEST  = $(HOST_DIR)/banks_test
BANKS_TEST_CXX = app/test/banks_test.cpp app/main/banks.cpp app/main/safe_file.cpp
BANK_EDIT_TEST = $(HOST_DIR)/bank_edit_test
BANK_EDIT_TEST_CXX = app/test/bank_edit_test.cpp app/main/bank_edit.cpp app/main/banks.cpp app/main/safe_file.cpp app/main/preset.cpp app/main/preset_units.cpp app/main/preset_file.cpp
PARSER_TEST = $(HOST_DIR)/midi_parser_test
PARSER_TEST_CXX = app/test/midi_parser_test.cpp
LIGHT_TEST  = $(HOST_DIR)/light_modes_test
LIGHT_TEST_CXX = app/test/light_modes_test.cpp app/main/light_modes.cpp
TDM_SLOTS_TEST = $(HOST_DIR)/tdm_slots_test
TDM_SLOTS_TEST_CXX = app/test/tdm_slots_test.cpp
MIDI_CLOCK_TEST = $(HOST_DIR)/midi_clock_test
MIDI_CLOCK_TEST_CXX = app/test/midi_clock_test.cpp
EFFECTS_TEST = $(HOST_DIR)/effects_test
EFFECTS_TEST_CXX = app/test/effects_test.cpp
EFFECTS_ENGINE_TEST = $(HOST_DIR)/effects_engine_test
EFFECTS_ENGINE_TEST_CXX = app/test/effects_engine_test.cpp
REVERB_TEST = $(HOST_DIR)/reverb_test
REVERB_TEST_CXX = app/test/reverb_test.cpp
DHCP_SERVER_TEST = $(HOST_DIR)/dhcp_server_test
DHCP_SERVER_TEST_CXX = app/test/dhcp_server_test.cpp
WEBSOCKET_MIDI_TEST = $(HOST_DIR)/websocket_midi_test
WEBSOCKET_MIDI_TEST_CXX = app/test/websocket_midi_test.cpp
LIMITER_METER_TEST = $(HOST_DIR)/limiter_meter_test
LIMITER_METER_TEST_CXX = app/test/limiter_meter_test.cpp
SAVE_SOUND_TEST = $(HOST_DIR)/save_sound_test
SAVE_SOUND_TEST_CXX = app/test/save_sound_test.cpp
WEB_FILES_TEST = $(HOST_DIR)/web_files_test
WEB_FILES_TEST_CXX = app/test/web_files_test.cpp
RAM_LEDGER_TEST = $(HOST_DIR)/ram_ledger_test
RAM_LEDGER_TEST_CXX = app/test/ram_ledger_test.cpp
CONSOLE_TEST = $(HOST_DIR)/console_test
CONSOLE_TEST_CXX = app/test/console_test.cpp
USB_AUDIO_TEST = $(HOST_DIR)/usb_audio_test
USB_AUDIO_TEST_CXX = app/test/usb_audio_test.cpp
SYSTEM_SETTINGS_TEST = $(HOST_DIR)/system_settings_test
SYSTEM_SETTINGS_TEST_CXX = app/test/system_settings_test.cpp app/main/safe_file.cpp
FILE_DUMP_TEST = $(HOST_DIR)/file_dump_test
FILE_DUMP_TEST_CXX = app/test/file_dump_test.cpp
# The firmware's file system, in the copy the firmware build fetches with
# the esp_littlefs component.
LITTLEFS_DIR = app/managed_components/joltwallet__littlefs/src/littlefs
LITTLEFS_C   = $(LITTLEFS_DIR)/lfs.c $(LITTLEFS_DIR)/lfs_util.c
LIBRARY_TEST = $(HOST_DIR)/library_test
LIBRARY_TEST_CXX = app/test/library_test.cpp
SAFE_FILE_TEST = $(HOST_DIR)/safe_file_test
SAFE_FILE_TEST_CXX = app/test/safe_file_test.cpp
CC_MAP_TEST = $(HOST_DIR)/cc_map_test
CC_MAP_TEST_CXX = app/test/cc_map_test.cpp app/main/cc_map.cpp app/main/preset.cpp app/main/preset_units.cpp app/main/preset_file.cpp app/main/safe_file.cpp
# The graph model's own test: a host model of the diagram and its bounds,
# separate from the firmware, so it runs with the CSP tests and not with the
# firmware's.
GRAPH_MODEL      = app/test/csp_graph_test.cpp app/main/csp/csp_graph.cpp
GRAPH_MODEL_HDR  = app/main/csp/csp_graph.hpp
GRAPH_MODEL_TEST = $(HOST_DIR)/csp_graph_test
HOST_FLAGS  = -O2 -Wall -Wextra -Iapp/main -Iapp/lib/tomlc17/src
CSP_DIR     = tools/csp
CSP_SHARED  = app/main/csp/csp.cpp app/main/csp/program_builder.cpp app/main/csp/envelope.cpp
CSP_SRC     = $(CSP_SHARED) app/main/csp/selftest.cpp $(CSP_DIR)/processor.cpp $(CSP_DIR)/assembler.cpp
CSP_HDR     = app/main/csp/csp.hpp app/main/csp/program_builder.hpp app/main/csp/envelope.hpp app/main/csp/selftest.hpp \
              $(CSP_DIR)/processor.hpp $(CSP_DIR)/assembler.hpp
CSP_TOOL    = $(HOST_DIR)/csp
CSP_TEST    = $(HOST_DIR)/csp_test
# The DSP graph, the sound engine that wires the Noaidi as one, and their
# test: the engine's program from the graph, its every sink held to the
# graph's interpreter.
CSP_GRAPH      = app/main/csp/dsp_graph.cpp app/main/sound_engine.cpp app/main/preset.cpp
CSP_GRAPH_HDR  = app/main/csp/dsp_graph.hpp app/main/csp/dsp_graph_netlist.hpp \
                 app/main/sound_engine.hpp app/main/preset.h app/main/csp/lfo.hpp
CSP_GRAPH_TEST = $(HOST_DIR)/dsp_graph_test
# The interpreter of a built graph: the netlist's arithmetic, for the host.
CSP_EVALUATOR     = $(CSP_DIR)/test/graph_evaluator.cpp
CSP_EVALUATOR_HDR = $(CSP_DIR)/test/graph_evaluator.hpp

all: pack fw

sim:
	$(MAKE) -C rtl sim

pack:
	$(MAKE) -C rtl pack.fs

sram:
	$(MAKE) -C rtl sram

flash:
	$(MAKE) -C rtl flash

fpga-clock:
	python3 tools/lab/board_clock.py --design
	@echo "now restart the ESP32 (its reset button), so the engine link writes its image again"

tools:
	scripts/tools.sh install
	scripts/tools.sh install pack
	scripts/nextpnr.sh install

tools-check:
	scripts/tools.sh check
	scripts/tools.sh check pack
	scripts/nextpnr.sh check

tools-upgrade:
	scripts/tools.sh upgrade

tools-upgrade-pack:
	scripts/tools.sh upgrade pack

fw: format-check $(CSP_TOOL)
	cd app && $(IDF) build
	python3 tools/firmware/unused_functions.py --firmware app/build --host-tool $(CSP_TOOL)

fw-flash:
	cd app && $(IDF) flash

fw-monitor:
	cd app && $(IDF) monitor

CONSOLE_LOG = app/build/console.log
fw-console:
	@test -n "$(ESPPORT)" || { echo "no ESP32 serial port found; set ESPPORT=/dev/..."; exit 2; }
	mkdir -p app/build
	rm -f $(CONSOLE_LOG)
	printf 'logfile $(CURDIR)/$(CONSOLE_LOG)\nlogfile flush 1\ndeflog on\n' > app/build/screenrc
	screen -c app/build/screenrc $(ESPPORT) 115200

$(LITTLEFS_C):
	@echo "no LittleFS sources in $(LITTLEFS_DIR): run \"make fw\" once first, which fetches them"; exit 2

fw-test: format-check $(FW_TEST_C) $(FW_TEST_CXX) $(LITTLEFS_C)
	mkdir -p $(HOST_DIR)
	cd $(HOST_DIR) && $(HOST_CC) $(HOST_FLAGS:-I%=-I$(CURDIR)/%) -c $(addprefix $(CURDIR)/,$(FW_TEST_C))
	$(HOST_CXX) -std=c++20 -fno-exceptions $(HOST_FLAGS) -o $(FW_TEST) $(FW_TEST_CXX) \
	    $(addprefix $(HOST_DIR)/,$(notdir $(FW_TEST_C:.c=.o))) -lm
	$(FW_TEST) $(shell find app/storage/Presets -name '*.toml')
	$(HOST_CXX) -std=c++20 -fno-exceptions $(HOST_FLAGS) -o $(BANKS_TEST) $(BANKS_TEST_CXX) \
	    $(HOST_DIR)/tomlc17.o
	$(BANKS_TEST) app/storage/banks.toml $(shell find app/storage/Presets -name '*.toml')
	$(HOST_CXX) -std=c++20 -fno-exceptions $(HOST_FLAGS) -o $(BANK_EDIT_TEST) $(BANK_EDIT_TEST_CXX) \
	    $(HOST_DIR)/tomlc17.o -lm
	$(BANK_EDIT_TEST)
	$(HOST_CXX) -std=c++20 -fno-exceptions $(HOST_FLAGS) -o $(SOUND_ENGINE_TEST) $(SOUND_ENGINE_TEST_CXX)
	$(SOUND_ENGINE_TEST)
	$(HOST_CXX) -std=c++20 -fno-exceptions $(HOST_FLAGS) -o $(CC_MAP_TEST) $(CC_MAP_TEST_CXX) \
	    $(addprefix $(HOST_DIR)/,$(notdir $(FW_TEST_C:.c=.o))) -lm
	$(CC_MAP_TEST) $(shell find app/storage/Presets -name '*.toml')
	cd $(HOST_DIR) && $(HOST_CC) $(HOST_FLAGS:-I%=-I$(CURDIR)/%) -c $(CURDIR)/app/main/midi_parser.c
	$(HOST_CXX) -std=c++20 -fno-exceptions $(HOST_FLAGS) -o $(PARSER_TEST) $(PARSER_TEST_CXX) $(HOST_DIR)/midi_parser.o
	$(PARSER_TEST)
	$(HOST_CXX) -std=c++20 -fno-exceptions $(HOST_FLAGS) -o $(LIGHT_TEST) $(LIGHT_TEST_CXX)
	$(LIGHT_TEST)
	$(HOST_CXX) -std=c++20 -fno-exceptions $(HOST_FLAGS) -o $(TDM_SLOTS_TEST) $(TDM_SLOTS_TEST_CXX)
	$(TDM_SLOTS_TEST)
	$(HOST_CXX) -std=c++20 -fno-exceptions $(HOST_FLAGS) -o $(MIDI_CLOCK_TEST) $(MIDI_CLOCK_TEST_CXX)
	$(MIDI_CLOCK_TEST)
	$(HOST_CXX) -std=c++20 -fno-exceptions $(HOST_FLAGS) -o $(EFFECTS_TEST) $(EFFECTS_TEST_CXX)
	$(EFFECTS_TEST)
	$(HOST_CXX) -std=c++20 -fno-exceptions $(HOST_FLAGS) -o $(EFFECTS_ENGINE_TEST) $(EFFECTS_ENGINE_TEST_CXX)
	$(EFFECTS_ENGINE_TEST)
	$(HOST_CXX) -std=c++20 -fno-exceptions $(HOST_FLAGS) -o $(REVERB_TEST) $(REVERB_TEST_CXX)
	$(REVERB_TEST)
	$(HOST_CXX) -std=c++20 -fno-exceptions $(HOST_FLAGS) -o $(DHCP_SERVER_TEST) $(DHCP_SERVER_TEST_CXX)
	$(DHCP_SERVER_TEST)
	$(HOST_CXX) -std=c++20 -fno-exceptions $(HOST_FLAGS) -o $(WEBSOCKET_MIDI_TEST) $(WEBSOCKET_MIDI_TEST_CXX)
	$(WEBSOCKET_MIDI_TEST)
	$(HOST_CXX) -std=c++20 -fno-exceptions $(HOST_FLAGS) -o $(LIMITER_METER_TEST) $(LIMITER_METER_TEST_CXX)
	$(LIMITER_METER_TEST)
	$(HOST_CXX) -std=c++20 -fno-exceptions $(HOST_FLAGS) -o $(SAVE_SOUND_TEST) $(SAVE_SOUND_TEST_CXX)
	$(SAVE_SOUND_TEST)
	$(HOST_CXX) -std=c++20 -fno-exceptions $(HOST_FLAGS) -o $(WEB_FILES_TEST) $(WEB_FILES_TEST_CXX)
	$(WEB_FILES_TEST)
	$(HOST_CXX) -std=c++20 -fno-exceptions $(HOST_FLAGS) -o $(RAM_LEDGER_TEST) $(RAM_LEDGER_TEST_CXX)
	$(RAM_LEDGER_TEST)
	$(HOST_CXX) -std=c++20 -fno-exceptions $(HOST_FLAGS) -o $(CONSOLE_TEST) $(CONSOLE_TEST_CXX)
	$(CONSOLE_TEST)
	$(HOST_CXX) -std=c++20 -fno-exceptions $(HOST_FLAGS) -o $(USB_AUDIO_TEST) $(USB_AUDIO_TEST_CXX)
	$(USB_AUDIO_TEST)
	$(HOST_CXX) -std=c++20 -fno-exceptions $(HOST_FLAGS) -o $(SYSTEM_SETTINGS_TEST) $(SYSTEM_SETTINGS_TEST_CXX) \
	    $(HOST_DIR)/tomlc17.o
	$(SYSTEM_SETTINGS_TEST) app/storage/system.toml
	$(HOST_CXX) -std=c++20 -fno-exceptions $(HOST_FLAGS) -o $(FILE_DUMP_TEST) $(FILE_DUMP_TEST_CXX)
	$(FILE_DUMP_TEST)
	$(HOST_CXX) -std=c++20 -fno-exceptions $(HOST_FLAGS) -o $(LIBRARY_TEST) $(LIBRARY_TEST_CXX)
	$(LIBRARY_TEST)
	cd $(HOST_DIR) && $(HOST_CC) -O2 -w -DLFS_NO_DEBUG -DLFS_NO_WARN -DLFS_NO_ERROR -c $(addprefix $(CURDIR)/,$(LITTLEFS_C))
	$(HOST_CXX) -std=c++20 -fno-exceptions $(HOST_FLAGS) -I$(LITTLEFS_DIR) -o $(SAFE_FILE_TEST) $(SAFE_FILE_TEST_CXX) \
	    $(HOST_DIR)/lfs.o $(HOST_DIR)/lfs_util.o
	$(SAFE_FILE_TEST)

# The format check: one script, which the ESP-IDF build runs too
# (app/main/CMakeLists.txt), so a build outside make cannot skip it.
# CLANG_FORMAT names the binary; .clang-format is written for version 18.
format:
	@tools/format_check.sh --write

format-check:
	@tools/format_check.sh

# The csp tool's link is one of the two that say whether a function of
# app/main is used (tools/firmware/unused_functions.py): the linker drops
# what the tool does not reference, and the debug information names each
# remaining function's source line.
HOST_LINK_JUDGES = -g -ffunction-sections -Wl,--gc-sections

$(CSP_TOOL): $(CSP_SRC) $(CSP_HDR) $(CSP_GRAPH) $(CSP_GRAPH_HDR) $(CSP_DIR)/performance.hpp $(CSP_DIR)/main.cpp
	mkdir -p $(HOST_DIR)
	$(HOST_CXX) -std=c++20 -O2 -Wall -Wextra $(HOST_LINK_JUDGES) -Iapp/main -o $@ $(CSP_SRC) $(CSP_GRAPH) $(CSP_DIR)/main.cpp

csp: $(CSP_TOOL)

csp-test: format-check $(CSP_SRC) $(CSP_HDR) $(CSP_GRAPH) $(CSP_GRAPH_HDR) $(CSP_EVALUATOR) $(CSP_EVALUATOR_HDR) $(CSP_DIR)/performance.hpp $(CSP_DIR)/test/csp_test.cpp $(CSP_DIR)/test/dsp_graph_test.cpp $(CSP_TOOL) $(GRAPH_MODEL) $(GRAPH_MODEL_HDR)
	mkdir -p $(HOST_DIR)
	$(HOST_CXX) -std=c++20 -O2 -Wall -Wextra -Iapp/main -o $(CSP_TEST) $(CSP_SRC) $(CSP_DIR)/test/csp_test.cpp
	$(CSP_TEST)
	$(HOST_CXX) -std=c++20 -O2 -Wall -Wextra -Iapp/main -o $(CSP_GRAPH_TEST) $(CSP_SRC) $(CSP_GRAPH) $(CSP_EVALUATOR) $(CSP_DIR)/test/dsp_graph_test.cpp
	$(CSP_GRAPH_TEST)
	$(HOST_CXX) -std=c++20 -O2 -Wall -Wextra -Iapp/main -o $(GRAPH_MODEL_TEST) $(GRAPH_MODEL)
	$(GRAPH_MODEL_TEST)

fw-storage-flash:
	$(MAKE) fw-storage-write DIR=app/storage

fw-storage-write:
	@test -n "$(DIR)" || { echo "usage: make fw-storage-write DIR=folder"; exit 2; }
	$(STORAGE_IMAGE) write "$(DIR)"

fw-storage-read:
	@test -n "$(DIR)" || { echo "usage: make fw-storage-read DIR=folder"; exit 2; }
	$(STORAGE_IMAGE) read "$(DIR)"

clean:
	$(MAKE) -C rtl clean

.PHONY: all tools tools-check tools-upgrade sim pack sram flash fpga-clock fw fw-flash fw-monitor fw-console fw-test csp csp-test format format-check fw-storage-flash fw-storage-write fw-storage-read clean
