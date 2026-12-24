# SPDX-License-Identifier: GPL-3.0-or-later
# SC-88, DEV-22. Live 12 comparison awaits devices reading 21.
target_sources(adi_core PRIVATE src/adi/dsp/live_limiter.cpp)
add_executable(adi_live_limiter_tests tests/test_live_limiter.cpp)
target_link_libraries(adi_live_limiter_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_live_limiter_tests COMMAND adi_live_limiter_tests)
if(ADI_WITH_PD)
    target_sources(adi_pd_builtins PRIVATE src/adi/pd_builtins/live_limiter_tilde.cpp)
endif()
