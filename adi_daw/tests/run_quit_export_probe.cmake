# SPDX-License-Identifier: GPL-3.0-or-later
string(RANDOM LENGTH 12 ALPHABET 0123456789abcdef id)
set(sandbox "${CMAKE_CURRENT_BINARY_DIR}/export-probe-${id}")
file(MAKE_DIRECTORY "${sandbox}/home")
set(project "${sandbox}/fixture.adi")
if(PROBE_AUDIO_DROP)
    set(probe --export-drop-probe "${sandbox}/export.wav")
else()
    set(probe --quit-export-probe "${sandbox}/fixture.zip")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" -E env "ADI_HOME=${sandbox}/home" "${FIXTURE}" --fixture "${project}"
                RESULT_VARIABLE fixture_status TIMEOUT 10)
if(NOT fixture_status STREQUAL "0")
    file(REMOVE_RECURSE "${sandbox}")
    message(FATAL_ERROR "Creating the export probe fixture failed (${fixture_status})")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" -E env --unset=DISPLAY "ADI_HOME=${sandbox}/home" "${APP}"
                        --control-test --no-audio ${probe} "${project}"
                RESULT_VARIABLE app_status TIMEOUT 15)
file(REMOVE_RECURSE "${sandbox}")
if(NOT app_status STREQUAL "0")
    message(FATAL_ERROR "Export probe failed (${app_status})")
endif()
