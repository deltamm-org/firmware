# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Tommi Tauriainen

add_library(dmm_app STATIC src/app.cpp src/audio.cpp src/audio.h src/channel_use.cpp src/channel_use.h src/credits.cpp src/credits.h src/draw.cpp src/draw.h src/input.cpp src/input.h src/menu.cpp src/menu.h src/menu_screen.cpp src/menu_screen.h src/radio.cpp src/radio.h src/radio_internal.h src/radio_logic.h src/received_call.h src/roaming.cpp src/roaming.h src/system.cpp src/system.h src/ui.cpp src/ui.h src/ui_pacer.h src/standby.cpp src/standby.h src/text_input.cpp src/text_input.h src/gps.cpp src/gps.h)
target_include_directories(dmm_app PUBLIC include ${DMM_PARTS_DIR})
target_link_libraries(dmm_app PUBLIC dmm_services dmm_version)
dmm_core_options(dmm_app)
option(DMM_DEBUG_COMMANDS "Console commands for testing: zone, channel, roam use" ON)
if(DMM_DEBUG_COMMANDS)
    target_compile_definitions(dmm_app PRIVATE DMM_DEBUG_COMMANDS)
endif()
# The key test screen (Tools > Key test), for bringing up a radio: in debug
# builds, and in others with DMM_KEY_TEST on.
option(DMM_KEY_TEST "The key test screen in every build, not only debug builds" OFF)
target_compile_definitions(dmm_app PRIVATE $<$<OR:$<BOOL:${DMM_KEY_TEST}>,$<CONFIG:Debug>>:DMM_KEY_TEST>)
