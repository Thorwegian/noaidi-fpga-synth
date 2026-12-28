# Copyright © 2026 Thor H. Linløkken <thj@thj.no>
# License: CERN-OHL-S v2

# stress_test.c is the flood that CONFIG_NOAIDI_STRESS_TEST's call in main.cpp
# starts, so it is built only when that call is.
set(main_srcs
    "main.cpp" "event_bus.cpp" "midi_in.c" "midi_log.cpp"
    "midi_parser.c" "spi_link.cpp" "engine_link.cpp" "engine_image.cpp" "engine_selftest.cpp" "sound_engine.cpp"
    "voice_alloc.cpp" "cc_map.cpp" "midi_out.cpp" "midi_sysex.cpp" "file_dump.cpp" "library.cpp" "midi_clock.cpp" "effects.cpp" "ble_midi.c" "console.cpp" "cli.cpp" "cli_banks.cpp" "cli_system.cpp" "cli_csp.cpp"
    "usb_device.cpp" "usb_midi.cpp" "usb_audio.cpp" "usb_network.cpp" "http_server.cpp" "websocket_midi.cpp" "ram_ledger.cpp" "case_light.cpp" "light_modes.cpp" "tdm_link.cpp" "save_sound.cpp" "storage.cpp" "system_settings.cpp" "preset_units.cpp" "preset.cpp" "preset_file.cpp" "safe_file.cpp" "banks.cpp" "bank_edit.cpp"
    "csp/csp.cpp" "csp/program_builder.cpp" "csp/envelope.cpp" "csp/dsp_graph.cpp" "csp/selftest.cpp"
    "../lib/tomlc17/src/tomlc17.c")
if(CONFIG_NOAIDI_STRESS_TEST)
    list(APPEND main_srcs "stress_test.c")
endif()

idf_component_register(SRCS ${main_srcs}
                       PRIV_REQUIRES spi_flash esp_app_format esp_driver_spi esp_driver_gpio esp_driver_uart esp_timer
                                     esp_driver_rmt esp_adc esp_driver_i2s
                                     nvs_flash bt esp_ringbuf esp_psram esp_tinyusb
                                     esp_netif lwip esp_event esp_http_server
                                     littlefs vfs
                       INCLUDE_DIRS ""
                       PRIV_INCLUDE_DIRS "../lib/tomlc17/src")

target_compile_definitions(${COMPONENT_LIB} PRIVATE NOAIDI_BUILD="${NOAIDI_BUILD}")

# TinyUSB's audio class (usb_audio.cpp) is sized when TinyUSB itself is
# compiled, by macros esp_tinyusb's configuration has no keys for, so they
# go to its library from here, and from it to this component: one function
# with a stream each way, a packet of at most 196 bytes (49 frames of two
# 16-bit samples, usb_audio_core.hpp), four packets of FIFO for the capture
# and sixteen for the playback, whose pacing needs the room.
idf_component_get_property(tinyusb_lib espressif__esp_tinyusb COMPONENT_LIB)
target_compile_definitions(${tinyusb_lib} PUBLIC
    CFG_TUD_AUDIO=1
    CFG_TUD_AUDIO_ENABLE_EP_IN=1
    CFG_TUD_AUDIO_ENABLE_EP_OUT=1
    CFG_TUD_AUDIO_FUNC_1_EP_IN_SZ_MAX=196
    CFG_TUD_AUDIO_FUNC_1_EP_OUT_SZ_MAX=196
    CFG_TUD_AUDIO_FUNC_1_EP_IN_SW_BUF_SZ=784
    CFG_TUD_AUDIO_FUNC_1_EP_OUT_SW_BUF_SZ=3136)

# The format check runs ahead of this component's compilation, so every path
# that builds the firmware runs it: `make fw`'s prerequisite is one door in,
# and `tools/esp_idf.sh idf.py build` is another, with no
# Makefile in it.
add_custom_target(format_check ALL
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/format_check.sh
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/../..
    COMMENT "Checking that the sources are formatted"
    VERBATIM)
add_dependencies(${COMPONENT_LIB} format_check)

# tomlc17 prints a uint32_t with %x, which is a format mismatch on this
# target (uint32_t is unsigned long); it only affects an error message.
set_source_files_properties("../lib/tomlc17/src/tomlc17.c" PROPERTIES COMPILE_OPTIONS "-Wno-format")
