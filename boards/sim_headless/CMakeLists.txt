# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Tommi Tauriainen

add_executable(sim main.cpp)
target_link_libraries(sim PRIVATE dmm_app dmm_sim_common)
dmm_warnings(sim)

add_test(NAME sim-boots COMMAND sim --seconds 2 --leds)
set_tests_properties(sim-boots PROPERTIES
    PASS_REGULAR_EXPRESSION "DeltaMM [0-9.]+ on sim_headless.*LED red on.*LED red off")

# Switching off with PTT held and the battery empty: the transmission ends,
# the transceiver goes off without being tuned again, and a console PTT or
# receive audio afterwards reaches neither the air nor the speaker.
add_test(NAME sim-switch-off COMMAND sim --seconds 15 --battery 5500 --hold PTT --command-at 13 --command "ptt 500"
    --command "rx on")
set_tests_properties(sim-switch-off PROPERTIES
    PASS_REGULAR_EXPRESSION "sim: transmit [0-9]+ Hz.*transmit off \\(switching off\\).*sim: transceiver off.*radio: switched off.*console: > rx on"
    FAIL_REGULAR_EXPRESSION "transmit off \\(switching off\\).*(sim: transmit|sim: receive|console PTT for|PTT: not ready|sim: speaker on)")
