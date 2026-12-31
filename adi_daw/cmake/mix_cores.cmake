# SPDX-License-Identifier: AGPL-3.0-or-later
set(ADI_MIX_LIMITER_BUILD_OWNER_TESTS ON)
add_subdirectory(src/adi/mix/limiter)
target_link_libraries(adi_mix_limiter_owner_tests PRIVATE adi_warnings)
target_link_libraries(adi_core PRIVATE adi_mix_limiter)
set(ADI_MIX_EQ_HIGHWAY_SOURCE_DIR "${ADI_THIRD_PARTY}/highway" CACHE PATH
    "Pinned Highway 1.4.0 source for the authored EQ engine")
add_subdirectory(src/adi/mix/eq)
add_subdirectory(src/adi/mix/carve)
add_subdirectory(src/adi/mix/focus)
add_subdirectory(src/adi/mix/eq_chain)
add_subdirectory(src/adi/mix/compressor)
add_subdirectory(src/adi/mix/filters)
add_subdirectory(src/adi/mix/gate)
add_subdirectory(src/adi/mix/key_eq)
add_subdirectory(src/adi/mix/clean_key)
add_subdirectory(src/adi/mix/opto)
add_subdirectory(src/adi/mix/deesser)
target_sources(adi_core PRIVATE src/adi/mix/eq/Backend.cpp)
target_link_libraries(adi_core PRIVATE adi_mix_eq adi_mix_eq_chain_backend)
target_sources(adi_core PRIVATE src/adi/mix_functions.cpp src/adi/mix_function_edit.cpp
    src/juce/mix_function_host.cpp src/juce/mix_eq_host.cpp src/juce/mix_compressor_host.cpp)
# The EQ's normalized-to-physical law must land defaults on their exact values
# (Gain Scale 100 %, which the neutral-EQ sleep proof compares): low+(high-low)*n
# contracted into a fused multiply-add gives 100.0000076 on Apple clang arm64.
# The Limiter host's Clip law (min+(max-min)*n, then min+step*floor(...), and
# the inline ControlMapping.h snaps) and the Clean host's -60+60*v contract the
# same way, off by one float on 225 of 481 steps of a 0.1 dB control (Input
# step 162: -7.79999924 against -7.79999971) and on about a third of Clean
# thresholds. MSVC's /fp:precise does not contract.
if(NOT MSVC)
    set_property(SOURCE src/juce/mix_eq_host.cpp src/juce/mix_function_host.cpp
        src/juce/mix_compressor_host.cpp APPEND PROPERTY COMPILE_OPTIONS -ffp-contract=off)
endif()
target_link_libraries(adi_core PRIVATE adi_mix_compressor)
foreach(_adi_mix_suite functions limiter document render_intent pdc_pin eq eq_host eq_pipeline parameter_feed compressor_host eq_native_serial)
    add_executable(adi_mix_${_adi_mix_suite}_tests tests/test_mix_${_adi_mix_suite}.cpp)
    target_link_libraries(adi_mix_${_adi_mix_suite}_tests PRIVATE adi_core adi_warnings)
    add_test(NAME adi_mix_${_adi_mix_suite}_tests COMMAND adi_mix_${_adi_mix_suite}_tests)
endforeach()
add_executable(adi_mix_carve_tests tests/test_mix_carve.cpp)
target_link_libraries(adi_mix_carve_tests PRIVATE adi_mix_carve adi_warnings)
add_test(NAME adi_mix_carve_tests COMMAND adi_mix_carve_tests)
add_executable(adi_mix_key_tests tests/test_mix_key.cpp)
target_include_directories(adi_mix_key_tests PRIVATE src)
target_link_libraries(adi_mix_key_tests PRIVATE adi_warnings)
add_test(NAME adi_mix_key_tests COMMAND adi_mix_key_tests)
add_executable(adi_mix_focus_tests tests/test_mix_focus.cpp)
target_link_libraries(adi_mix_focus_tests PRIVATE adi_mix_focus adi_warnings Threads::Threads)
set(_adi_mix_focus_parts phase rates budget reuse control)
foreach(_part IN LISTS _adi_mix_focus_parts)
    add_test(NAME adi_mix_focus_tests_${_part}
        COMMAND adi_mix_focus_tests --part ${_part} ${_adi_mix_focus_parts})
    set_tests_properties(adi_mix_focus_tests_${_part} PROPERTIES COST 21)
endforeach()
add_executable(adi_mix_eq_chain_tests tests/test_mix_eq_chain.cpp)
target_link_libraries(adi_mix_eq_chain_tests PRIVATE adi_mix_eq_chain adi_warnings Threads::Threads)
add_test(NAME adi_mix_eq_chain_tests COMMAND adi_mix_eq_chain_tests)
add_executable(adi_mix_eq_chain_backend_tests tests/test_mix_eq_chain_backend.cpp)
target_link_libraries(adi_mix_eq_chain_backend_tests PRIVATE adi_mix_eq_chain_backend adi_warnings Threads::Threads)
add_test(NAME adi_mix_eq_chain_backend_tests COMMAND adi_mix_eq_chain_backend_tests)
add_executable(adi_mix_compressor_tests tests/test_mix_compressor.cpp)
target_link_libraries(adi_mix_compressor_tests PRIVATE adi_mix_compressor adi_warnings)
add_test(NAME adi_mix_compressor_tests COMMAND adi_mix_compressor_tests)

add_executable(adi_mix_filters_tests tests/test_mix_filters.cpp)
target_link_libraries(adi_mix_filters_tests PRIVATE adi_mix_filters adi_warnings)
add_test(NAME adi_mix_filters_tests COMMAND adi_mix_filters_tests)

add_executable(adi_mix_deesser_tests tests/test_mix_deesser.cpp)
target_link_libraries(adi_mix_deesser_tests PRIVATE adi_mix_deesser adi_warnings)
add_test(NAME adi_mix_deesser_tests COMMAND adi_mix_deesser_tests)

add_executable(adi_mix_key_eq_tests tests/test_mix_key_eq.cpp)
target_link_libraries(adi_mix_key_eq_tests PRIVATE adi_mix_key_eq adi_warnings)
add_test(NAME adi_mix_key_eq_tests COMMAND adi_mix_key_eq_tests)

add_executable(adi_mix_clean_key_tests tests/test_mix_clean_key.cpp)
target_link_libraries(adi_mix_clean_key_tests PRIVATE adi_mix_clean_key adi_warnings)
add_test(NAME adi_mix_clean_key_tests COMMAND adi_mix_clean_key_tests)

adi_add_opto_gain_tests()

add_executable(adi_mix_gate_tests tests/test_mix_gate.cpp)
target_link_libraries(adi_mix_gate_tests PRIVATE adi_mix_gate adi_warnings)
add_test(NAME adi_mix_gate_tests COMMAND adi_mix_gate_tests)

# The cores compile with -ffp-contract=off, and so do these suites in each
# core's own CMakeLists. Registered here they would otherwise take the
# compiler's default: Apple clang contracts by default (fused multiply-adds
# on arm64), which no other leg does under -std=c++20. Keep the tests on the
# cores' arithmetic contract. The Opto suite sets this in its own function.
# The limiter and compressor_host suites share their hosts' contract above.
if(NOT MSVC)
    foreach(_adi_mix_core_suite compressor filters deesser key_eq clean_key gate limiter compressor_host)
        target_compile_options(adi_mix_${_adi_mix_core_suite}_tests PRIVATE -ffp-contract=off)
    endforeach()
endif()
