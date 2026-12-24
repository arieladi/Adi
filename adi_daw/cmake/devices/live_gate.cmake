# SPDX-License-Identifier: GPL-3.0-or-later
# SC-88, DEV-22. Live 12 comparison awaits devices reading 20.
target_sources(adi_core PRIVATE src/adi/dsp/live_gate.cpp)
add_executable(adi_live_gate_tests tests/test_live_gate.cpp)
target_link_libraries(adi_live_gate_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_live_gate_tests COMMAND adi_live_gate_tests)
if(ADI_WITH_PD)
    target_sources(adi_pd_builtins PRIVATE src/adi/pd_builtins/live_gate_tilde.cpp)
endif()
