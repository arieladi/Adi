# SPDX-License-Identifier: AGPL-3.0-or-later
string(RANDOM LENGTH 10 ALPHABET 0123456789abcdef run_id)
if(DEFINED SCRIPT)
    set(output "${CMAKE_CURRENT_BINARY_DIR}/ui-script-session-${run_id}")
    execute_process(COMMAND "${RUNNER}" --new "${SCRIPT}" --out "${output}"
                    RESULT_VARIABLE passed TIMEOUT 165)
    if(NOT passed STREQUAL "0" OR NOT EXISTS "${output}/09-exported.png" OR NOT EXISTS "${output}/Walk.wav")
        message(FATAL_ERROR "The nine-step session failed (${passed}), see ${output}/transcript.jsonl")
    endif()
    return()
endif()
set(output "${CMAKE_CURRENT_BINARY_DIR}/ui-script-at13-${run_id}")
file(MAKE_DIRECTORY "${output}")
file(WRITE "${output}/pass.jsonl" [=[
{"note":"AT-13 drives Play on the fake-peer window and writes a PNG"}
{"request":"ui.click","params":{"target":"transport.play"}}
{"request":"ui.inspect","label":"Play reached the window","expect":[{"at":"/playing","equals":true}]}
{"shot":"playing.png"}
]=])
file(WRITE "${output}/fail.jsonl" [=[
{"request":"ui.inspect","label":"planted transport regression","expect":[{"at":"/playing","equals":true}]}
]=])
execute_process(COMMAND "${RUNNER}" --new "${output}/pass.jsonl" --out "${output}/pass"
                RESULT_VARIABLE passed TIMEOUT 25)
if(NOT passed STREQUAL "0" OR NOT EXISTS "${output}/pass/playing.png" OR
   NOT EXISTS "${output}/pass/transcript.jsonl" OR NOT IS_DIRECTORY "${output}/pass/home")
    message(FATAL_ERROR "AT-13 positive run failed (${passed}), see ${output}/pass")
endif()
execute_process(COMMAND "${RUNNER}" --new "${output}/fail.jsonl" --out "${output}/fail"
                RESULT_VARIABLE failed TIMEOUT 25)
if(NOT failed STREQUAL "1" OR NOT EXISTS "${output}/fail/transcript.jsonl")
    message(FATAL_ERROR "AT-13 negative run returned ${failed}, expected 1")
endif()
file(READ "${output}/fail/transcript.jsonl" transcript)
if(NOT transcript MATCHES "\"pass\":false" OR NOT transcript MATCHES "\"exit\":1")
    message(FATAL_ERROR "AT-13 transcript missed the failed expectation")
endif()
