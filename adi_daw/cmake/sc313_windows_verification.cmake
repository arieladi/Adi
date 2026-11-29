# SPDX-License-Identifier: AGPL-3.0-or-later
# Verification ref only. The stock JUCE CI job builds adi_audio_probe.
find_program(ADI_SC313_POWERSHELL NAMES pwsh REQUIRED)
find_package(Git REQUIRED)
execute_process(
    COMMAND "${GIT_EXECUTABLE}" rev-parse "HEAD:adi_daw/tests/test_ui_shell.cpp"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/.."
    OUTPUT_VARIABLE adi_sc313_shell_source
    OUTPUT_STRIP_TRAILING_WHITESPACE
    COMMAND_ERROR_IS_FATAL ANY)
if(NOT adi_sc313_shell_source STREQUAL "f5ac7a865701a81d152650de7af92174f306bd0a")
    message(FATAL_ERROR "The SC-313 verification ref has the wrong shell test source.")
endif()
message(STATUS "SC-313 subject d6dfa7486fcb5f7a897e4e94e96e3dc7979ec835, shell test blob ${adi_sc313_shell_source}")

set(adi_sc313_scripts "${CMAKE_CURRENT_SOURCE_DIR}/tests/ui_scripts")
set(adi_sc313_logs "${CMAKE_BINARY_DIR}/sc313-windows-logs")
set(adi_sc313_repeat_script "${adi_sc313_scripts}/sc313-windows-repeat.ps1")

add_executable(adi_sc313_desktop_helper EXCLUDE_FROM_ALL "${adi_sc313_scripts}/sc313-windows-repeat.cpp")
target_link_libraries(adi_sc313_desktop_helper PRIVATE adi_warnings user32)

add_executable(adi_sc313_foreground_probe EXCLUDE_FROM_ALL "${adi_sc313_scripts}/sc313_windows_foreground.cpp")
target_link_libraries(adi_sc313_foreground_probe PRIVATE adi_ui_shell adi_warnings user32)

add_custom_target(adi_sc313_desktop_preflight
    COMMAND "${ADI_SC313_POWERSHELL}" -NoProfile -File "${adi_sc313_repeat_script}"
            -Preflight -DesktopHelper "$<TARGET_FILE:adi_sc313_desktop_helper>" -LogDirectory "${adi_sc313_logs}"
    USES_TERMINAL VERBATIM)
add_dependencies(adi_sc313_desktop_preflight adi_sc313_desktop_helper)
add_dependencies(adi_ui_shell_tests adi_sc313_desktop_preflight)

add_custom_target(adi_sc313_windows_verification
    COMMAND "${ADI_SC313_POWERSHELL}" -NoProfile -File "${adi_sc313_repeat_script}"
            -BuildDirectory "${CMAKE_BINARY_DIR}" -DesktopHelper "$<TARGET_FILE:adi_sc313_desktop_helper>"
            -LogDirectory "${adi_sc313_logs}"
    COMMAND "${ADI_SC313_POWERSHELL}" -NoProfile -File "${adi_sc313_scripts}/sc313-windows-foreground.ps1"
            -Probe "$<TARGET_FILE:adi_sc313_foreground_probe>"
    USES_TERMINAL VERBATIM)
add_dependencies(adi_sc313_windows_verification adi_ui_shell_tests adi_sc313_foreground_probe)
add_dependencies(adi_audio_probe adi_sc313_windows_verification)
