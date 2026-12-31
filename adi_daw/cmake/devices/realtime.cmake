# SPDX-License-Identifier: AGPL-3.0-or-later
# The 3 December session's performance pass (WTS-01, ADR-0248 d2): every
# built-in's callback at 64 and 128 frames, alone and in WTS-01's project, for
# allocation, cost and spikes. With the acceptance suite (-DADI_ACCEPTANCE=ON,
# ctest -L acceptance); its timings are checked in an optimised build only.
if(ADI_ACCEPTANCE AND ADI_WITH_PD)
    add_executable(adi_builtin_realtime_tests tests/test_builtin_realtime.cpp)
    target_link_libraries(adi_builtin_realtime_tests PRIVATE adi_core adi_settings adi_warnings)
    set(_adi_builtin_realtime_parts 64 128)
    foreach(_part IN LISTS _adi_builtin_realtime_parts)
        add_test(NAME adi_builtin_realtime_tests_${_part}
            COMMAND adi_builtin_realtime_tests --part ${_part} ${_adi_builtin_realtime_parts})
        set_tests_properties(adi_builtin_realtime_tests_${_part} PROPERTIES COST 105 TIMEOUT 1800
            LABELS "acceptance;performance")
        # The optimised legs check deadlines. Do not measure one half under the other's load.
        if(NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
            set_property(TEST adi_builtin_realtime_tests_${_part} PROPERTY RESOURCE_LOCK adi_realtime_measurement)
        endif()
    endforeach()
endif()
