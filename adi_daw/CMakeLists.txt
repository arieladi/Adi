# SPDX-License-Identifier: GPL-3.0-or-later
#
# adi_daw — step 4: the headless reference implementation.
#
# JUCE is deliberately NOT a dependency of this tree. The .adi reader/writer is
# a pure, portable data layer with no audio, no GUI and no realtime code, and
# keeping JUCE out is what enforces that (ADR-0010: the format is a persistence
# layer, not the runtime model). JUCE arrives in step 5, in a separate target
# that links adi_core — not the other way round.

# 3.25, not 3.21: the SYSTEM argument to add_subdirectory below was added in
# 3.25, so a 3.21 CMake would fail to configure this file with
# "add_subdirectory called with incorrect number of arguments". The declared
# minimum has to be one that can actually build the tree.
cmake_minimum_required(VERSION 3.25)
project(adi_daw LANGUAGES C CXX VERSION 0.1.0)

option(ADI_WITH_JUCE "Build the JUCE-dependent targets (step 6)" OFF)
if(APPLE AND ADI_WITH_JUCE)
    enable_language(OBJCXX)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "" FORCE)
endif()

# ---------------------------------------------------------------------------
# The suites run in parallel (ci.yml: ctest --parallel N), so no two may share
# state a test can see. Audited 2026-11-10 (win):
#
#   temp folders   tests/temp_directory.hpp names each by suite, PID and an
#                  exclusive create; the four Pd suites with their own stems
#                  are each one binary; warp staging (warp.cpp) also claims its
#                  folder with an exclusive create. Nothing to do.
#   build dir      the only files written to ctest's working directory are the
#                  per-suite *-render.wav artifacts, one name per suite
#                  (checked by listing the build dir before and after a run).
#   ports          server fixtures bind only loopback sockets on OS-assigned ports.
#   scanner        child processes, registries and quarantine rows all live in
#                  each suite's own TempDirectory; the CLAP fixtures are copied
#                  there before a probe, so their .pids logs are private.
#   app data       NOT private before this block. A test that reaches the
#                  default decode cache, analysis cache, plug-in registry or
#                  settings without setting ADI_HOME itself reads and writes
#                  the real %LOCALAPPDATA%\ADI (or XDG / Library equivalent):
#                  one folder for every suite, and on a desk the director's
#                  own. Measured: ui_document (default analysis cache) and
#                  progressive_decode (default decode cache) did; the others
#                  that use those caches set ADI_HOME themselves and still do.
#                  Fixed below for every test, not only those two, so a new
#                  suite cannot reopen it: each gets its own ADI_HOME under
#                  build/test_home/<test>.
#   Link           adi_link_session_tests opens two real Ableton Link peers
#                  over local multicast and requires EXACTLY one peer each. A
#                  second Link session on the machine joins that session and
#                  breaks it, so the Link suites hold one lock.
#                  adi_link_playback_tests opens peers only with --peers, which
#                  ctest does not pass; it holds the lock so that turning that
#                  on later cannot race.
#   the disk       shared by every suite, and the one that decided the speed:
#                  four suites that each flush the disk hundreds of times only
#                  queue behind one another. Store::createEmpty was the
#                  flusher (one durable commit per schema statement); it now
#                  commits its schema once. Keep new fixtures from flushing
#                  per statement, or --parallel stops paying on Windows.
#
# Deferred to the end of this directory so that a suite added anywhere below,
# including the cmake/devices modules, is covered without remembering to.
# ---------------------------------------------------------------------------
function(adi_isolate_tests)
    get_property(_adi_tests DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" PROPERTY TESTS)
    foreach(_adi_test IN LISTS _adi_tests)
        set_property(TEST "${_adi_test}" APPEND PROPERTY ENVIRONMENT
            "ADI_HOME=${CMAKE_CURRENT_BINARY_DIR}/test_home/${_adi_test}")
    endforeach()
    foreach(_adi_test IN ITEMS adi_link_session_tests adi_link_playback_tests)
        if(_adi_test IN_LIST _adi_tests)
            set_property(TEST "${_adi_test}" APPEND PROPERTY RESOURCE_LOCK adi_link_network)
        endif()
    endforeach()
    # In the eight-worker macOS trial these three failed their timing
    # checks beside other tests and passed by themselves (PR 917).
    # The background render budget already runs by itself on every OS.
    if(APPLE)
        foreach(_adi_test IN ITEMS adi_scan_self_test_tests adi_native_plugin_host_tests
                                   adi_metronome_clicks_tests)
            if(_adi_test IN_LIST _adi_tests)
                set_property(TEST "${_adi_test}" PROPERTY RUN_SERIAL TRUE)
            endif()
        endforeach()
    endif()
    # Longest first. A CI runner is fresh, so ctest has no timings from a
    # previous run and would start suites in registration order, leaving the
    # heaviest to start late and finish alone. COST is in seconds; only the
    # order matters, and a local rerun replaces it with measured times. The
    # list is the suites that took 80 s or more on the hosted Windows runner,
    # four at a time, MSVC Debug (run 51879255994, 26 December); before, it
    # was a local serial run of 11 November, which did not name the three
    # longest. adi_history_retention_fuzz_tests has its own COST below.
    foreach(_adi_cost IN ITEMS background_render_budget:124
            clip_edit:122 edit_plan:111 project_files:108
            mixer:105 undo_walk_budget:104
            recording_commands:88 render_queue:86
            param_live_replay:86 builtin_devices:82)
        string(REPLACE ":" ";" _adi_cost "${_adi_cost}")
        list(GET _adi_cost 0 _adi_name)
        list(GET _adi_cost 1 _adi_seconds)
        if("adi_${_adi_name}_tests" IN_LIST _adi_tests)
            set_property(TEST "adi_${_adi_name}_tests" PROPERTY COST "${_adi_seconds}")
        endif()
    endforeach()
endfunction()
cmake_language(DEFER CALL adi_isolate_tests)

# ---------------------------------------------------------------------------
# Dependencies, from third_party/ (see docs/EXTERNAL-CODE.md).
# Both are MIT and GPLv3-compatible; neither is vendored into git.
# ---------------------------------------------------------------------------
set(ADI_THIRD_PARTY "${CMAKE_CURRENT_SOURCE_DIR}/third_party" CACHE PATH
    "Pinned external dependency source tree (may be shared by isolated worktrees)")

foreach(dep SQLiteCpp json)
    if(NOT EXISTS "${ADI_THIRD_PARTY}/${dep}/CMakeLists.txt")
        message(FATAL_ERROR
            "third_party/${dep} is missing. These are gitignored clones — run:\n"
            "    bash adi_daw/tools/fetch_external.sh")
    endif()
endforeach()

if(NOT EXISTS "${ADI_THIRD_PARTY}/sqlite/sqlite3.c" OR NOT EXISTS "${ADI_THIRD_PARTY}/sqlite/sqlite3.h")
    message(FATAL_ERROR "Missing sqlite; run tools/fetch_external.sh --build-only")
endif()
add_library(adi_sqlite3 STATIC
    "${ADI_THIRD_PARTY}/sqlite/sqlite3.c"
    "${ADI_THIRD_PARTY}/sqlite/sqlite3.h")
add_library(SQLite::SQLite3 ALIAS adi_sqlite3)
set_target_properties(adi_sqlite3 PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(adi_sqlite3 SYSTEM PUBLIC "${ADI_THIRD_PARTY}/sqlite")
target_compile_definitions(adi_sqlite3 PUBLIC
    SQLITE_ENABLE_COLUMN_METADATA
    SQLITE_OMIT_LOAD_EXTENSION)
if(UNIX)
    find_package(Threads REQUIRED)
    target_link_libraries(adi_sqlite3 PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
    if(CMAKE_C_COMPILER_ID STREQUAL "GNU" OR CMAKE_C_COMPILER_ID MATCHES "Clang")
        target_compile_options(adi_sqlite3 PRIVATE -ffunction-sections)
    endif()
    if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
        target_compile_options(adi_sqlite3 PRIVATE -Wimplicit-fallthrough=0 -Wno-cast-function-type)
    endif()
endif()

set(SQLITECPP_RUN_CPPLINT      OFF CACHE BOOL "" FORCE)
set(SQLITECPP_BUILD_TESTS      OFF CACHE BOOL "" FORCE)
set(SQLITECPP_BUILD_EXAMPLES   OFF CACHE BOOL "" FORCE)
set(SQLITECPP_INSTALL          OFF CACHE BOOL "" FORCE)
set(SQLITECPP_INTERNAL_SQLITE  OFF CACHE BOOL "" FORCE)
set(SQLITECPP_FIND_SQLITE      OFF CACHE BOOL "" FORCE)
set(SQLITE_OMIT_LOAD_EXTENSION ON  CACHE BOOL "" FORCE)
set(JSON_BuildTests            OFF CACHE BOOL "" FORCE)
set(JSON_Install               OFF CACHE BOOL "" FORCE)

add_subdirectory("${ADI_THIRD_PARTY}/SQLiteCpp" "${CMAKE_BINARY_DIR}/third_party/SQLiteCpp" EXCLUDE_FROM_ALL SYSTEM)
add_subdirectory("${ADI_THIRD_PARTY}/json" "${CMAKE_BINARY_DIR}/third_party/json" EXCLUDE_FROM_ALL SYSTEM)

# ADR-0127: pinned C dependencies. BLAKE3's SIMD paths: see below.
foreach(source BLAKE3/c/blake3.c miniz/miniz.c pffft/pffft.c)
    if(NOT EXISTS "${ADI_THIRD_PARTY}/${source}")
        message(FATAL_ERROR "Missing ${source}; run tools/fetch_external.sh --build-only")
    endif()
endforeach()
add_library(adi_blake3 STATIC
    "${ADI_THIRD_PARTY}/BLAKE3/c/blake3.c"
    "${ADI_THIRD_PARTY}/BLAKE3/c/blake3_dispatch.c"
    "${ADI_THIRD_PARTY}/BLAKE3/c/blake3_portable.c")
# ADR-0147, ADR-0150, ADR-0153: every SIMD path the CPU has, chosen at run time
# by BLAKE3's own dispatcher (cpuid and xgetbv), so one binary runs everywhere
# and takes the fastest path the machine offers. Measured on a Ryzen 7 5700X3D,
# 1 GiB in memory: portable 650, SSE4.1 1,726, AVX2 3,381 MiB/s. Each ISA's flag
# is set on its own source file only, so no instruction leaks into code that
# runs before the dispatcher has checked. Universal Apple builds (one compile,
# two architectures) stay portable: a per-file ISA flag cannot apply to both.
set(_adi_b3 "${ADI_THIRD_PARTY}/BLAKE3/c")
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64|i[3-6]86|x86)$"
   AND NOT CMAKE_OSX_ARCHITECTURES MATCHES "arm64")
    target_sources(adi_blake3 PRIVATE "${_adi_b3}/blake3_sse2.c" "${_adi_b3}/blake3_sse41.c"
        "${_adi_b3}/blake3_avx2.c" "${_adi_b3}/blake3_avx512.c")
    target_compile_definitions(adi_blake3 PRIVATE BLAKE3_USE_NEON=0)
    if(MSVC)
        # SSE2 and SSE4.1 intrinsics need no flag on MSVC; AVX2 and AVX-512 do.
        set_source_files_properties("${_adi_b3}/blake3_avx2.c" PROPERTIES COMPILE_OPTIONS "/arch:AVX2")
        set_source_files_properties("${_adi_b3}/blake3_avx512.c" PROPERTIES COMPILE_OPTIONS "/arch:AVX512")
    else()
        set_source_files_properties("${_adi_b3}/blake3_sse2.c" PROPERTIES COMPILE_OPTIONS "-msse2")
        set_source_files_properties("${_adi_b3}/blake3_sse41.c" PROPERTIES COMPILE_OPTIONS "-msse4.1")
        set_source_files_properties("${_adi_b3}/blake3_avx2.c" PROPERTIES COMPILE_OPTIONS "-mavx2")
        set_source_files_properties("${_adi_b3}/blake3_avx512.c" PROPERTIES COMPILE_OPTIONS "-mavx512f;-mavx512vl")
    endif()
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$"
       AND NOT CMAKE_OSX_ARCHITECTURES MATCHES "x86_64")
    # NEON is part of every 64-bit ARM, Apple Silicon included: no flag.
    target_sources(adi_blake3 PRIVATE "${_adi_b3}/blake3_neon.c")
    target_compile_definitions(adi_blake3 PRIVATE BLAKE3_USE_NEON=1
        BLAKE3_NO_SSE2 BLAKE3_NO_SSE41 BLAKE3_NO_AVX2 BLAKE3_NO_AVX512)
else()
    target_compile_definitions(adi_blake3 PRIVATE BLAKE3_USE_NEON=0
        BLAKE3_NO_SSE2 BLAKE3_NO_SSE41 BLAKE3_NO_AVX2 BLAKE3_NO_AVX512)
endif()
target_include_directories(adi_blake3 SYSTEM PUBLIC "${ADI_THIRD_PARTY}/BLAKE3/c")
# Select the upstream C sources without introducing its global build options.
add_library(adi_miniz STATIC
    "${ADI_THIRD_PARTY}/miniz/miniz.c" "${ADI_THIRD_PARTY}/miniz/miniz_zip.c"
    "${ADI_THIRD_PARTY}/miniz/miniz_tdef.c" "${ADI_THIRD_PARTY}/miniz/miniz_tinfl.c")
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated/miniz")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/generated/miniz/miniz_export.h"
    "#pragma once\n#define MINIZ_EXPORT\n")
target_include_directories(adi_miniz SYSTEM PUBLIC "${ADI_THIRD_PARTY}/miniz"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/miniz")
# All disk I/O uses C++ path-aware streams and 64-bit offsets, including i386.
# Filesystem timestamps are not part of this media container contract. Avoid
# miniz's unused local-time conversion and its process-global CRT timezone state.
target_compile_definitions(adi_miniz PUBLIC MINIZ_NO_STDIO MINIZ_NO_TIME MINIZ_NO_ZLIB_COMPATIBLE_NAMES)

# PFFFT, the FFT behind dsp::Spectrum (ADR-0024, ADR-0195 d5). Pinned in its own
# right at the commit bungee carries as a submodule, because when the warp
# engine lands ADI links this FFT anyway and a second one would be two FFTs in
# one binary.
#
# SIMD is left as PFFFT finds it -- it detects SSE, NEON and Altivec itself and
# falls back to scalar, and the scalar path gives the same numbers, just slower.
# The one thing it needs from us is 16-byte alignment on its buffers, which
# dsp::Spectrum gets from pffft_aligned_malloc rather than from a vector.
#
# Its warnings are upstream's, not this tree's, so it is added without
# adi_warnings -- the same treatment airwin2rack and libpd get.
add_library(adi_pffft STATIC "${ADI_THIRD_PARTY}/pffft/pffft.c")
target_include_directories(adi_pffft SYSTEM PUBLIC "${ADI_THIRD_PARTY}/pffft")
if(MSVC)
    target_compile_options(adi_pffft PRIVATE /wd4244 /wd4305 /wd4996)
else()
    target_compile_options(adi_pffft PRIVATE -Wno-unused-function -Wno-unused-parameter)
endif()

# ADR-0061 / ADR-0188: upstream portable single-file R3 build, prepared off
# the callback. Keep vendor warnings separate from ADI's strict own-code target.
if(NOT EXISTS "${ADI_THIRD_PARTY}/rubberband/single/RubberBandSingle.cpp")
    message(FATAL_ERROR "Missing rubberband; run tools/fetch_external.sh --build-only")
endif()
add_library(adi_rubberband STATIC "${ADI_THIRD_PARTY}/rubberband/single/RubberBandSingle.cpp")
set_target_properties(adi_rubberband PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(adi_rubberband SYSTEM PUBLIC "${ADI_THIRD_PARTY}/rubberband")
if(WIN32)
    target_compile_definitions(adi_rubberband PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
endif()
if(APPLE)
    find_library(ADI_ACCELERATE_FRAMEWORK Accelerate REQUIRED)
    target_link_libraries(adi_rubberband PUBLIC "${ADI_ACCELERATE_FRAMEWORK}")
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # RubberBandSingle.cpp asks std::atomic<double>::is_lock_free(), which libstdc++
    # answers through __atomic_is_lock_free in libatomic. gcc links it on its own;
    # clang with libstdc++ does not, and the clang legs failed at link time without it.
    target_link_libraries(adi_rubberband PUBLIC atomic)
endif()

# ---------------------------------------------------------------------------
# Warnings. The whole value of choosing C++ here is that layout and lifetime
# mistakes become compile errors, so the warnings that catch them matter.
#
# These live on an INTERFACE target rather than in add_compile_options(), which
# is directory-scoped and was therefore also applying them to third_party/. On
# clang that produced 1306 warnings from sqlite3.c and SQLiteCpp -- an amalgam of
# noise deep enough to bury a real warning in our own code, which is the only
# thing this flag set exists to surface. (SYSTEM on add_subdirectory does not
# help: it marks the dependency's INCLUDE DIRECTORIES as system, which silences
# diagnostics from its headers when WE include them, not diagnostics raised
# while compiling its own .c and .cpp files.)
#
# Owned targets link this PRIVATE. Targets that also compile JUCE modules use
# the same policy on their own source files only; third-party sources omit it.
# ---------------------------------------------------------------------------
# CI's strict job turns this on. It lives on adi_warnings rather than in
# CMAKE_CXX_FLAGS deliberately: a global -Werror would also apply to
# third_party/, and sqlite3.c is a 250k-line amalgamation that has never
# promised to be warning-free under our flag set. Our code is what we gate.
option(ADI_WERROR "Treat warnings in our own code as errors" OFF)

add_library(adi_warnings INTERFACE)

if(MSVC)
    target_compile_options(adi_warnings INTERFACE
        /W4 /permissive- /utf-8 /Zc:preprocessor
        # Without this MSVC reports __cplusplus as 199711L regardless of the
        # standard actually in use, which makes any version diagnostic a lie.
        /Zc:__cplusplus
        /we4477 /we4020 /we4013)   # format, arg count, implicit decl
else()
    target_compile_options(adi_warnings INTERFACE
        -Wall -Wextra -Wpedantic
        -Wcast-align -Wconversion -Wsign-conversion
        -Wno-unused-parameter)
endif()

if(ADI_WERROR)
    target_compile_options(adi_warnings INTERFACE
        $<IF:$<BOOL:${MSVC}>,/WX,-Werror>)
endif()

# ---------------------------------------------------------------------------
# adi_core — the format library. No JUCE, no audio, no threads.
# ---------------------------------------------------------------------------
# The DDL is generated from docs/format/schema.sql rather than pasted, so the
# binary and tools/validate_schema.py exercise the same bytes. A hand-copied
# schema drifts in the worst direction: the validator keeps passing while the
# shipped binary creates a different database.
set(ADI_SCHEMA_SQL "${CMAKE_CURRENT_SOURCE_DIR}/docs/format/schema.sql")
set(ADI_SCHEMA_HPP "${CMAKE_CURRENT_BINARY_DIR}/generated/adi/schema_sql.hpp")

add_custom_command(
    OUTPUT  "${ADI_SCHEMA_HPP}"
    COMMAND "${CMAKE_COMMAND}"
            -DIN=${ADI_SCHEMA_SQL} -DOUT=${ADI_SCHEMA_HPP}
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_schema.cmake"
    DEPENDS "${ADI_SCHEMA_SQL}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_schema.cmake"
    COMMENT "Embedding schema.sql"
    VERBATIM)

add_library(adi_core STATIC
    src/adi/applied_batches.cpp
    src/adi/appdata.cpp
    src/adi/panel.cpp
    src/adi/plugin_registry.cpp
    src/adi/scan_process.cpp
    src/adi/plugin_scanner.cpp
    src/adi/plugin_hint.cpp
    src/adi/scan_catalogue.cpp
    src/adi/scan_prune.cpp
    src/adi/scan_stamp.cpp
    src/adi/media/blake3.cpp
    src/adi/media/zip_writer.cpp
    src/adi/interchange/smf.cpp
    src/adi/interchange/midi_clip_file.cpp
    src/adi/audio/wav_file.cpp
    src/adi/audio/aiff_file.cpp
    src/adi/audio/mp4_aac.cpp
    src/adi/audio/stem_manifest.cpp
    src/adi/render/ni_stems.cpp
    src/adi/media/stem_import.cpp
    src/adi/media/separated_stems.cpp
    src/adi/blob.cpp
    # Deliberately in adi_core rather than behind ADI_WITH_JUCE: device_core
    # includes no JUCE, so its tests run on all seven ABIs instead of only in
    # the one JUCE job. See src/juce/device_core.hpp.
    src/juce/device_core.cpp
    # Same rule, same payoff: the device CONTRACT has no JUCE in it, so the
    # missing-plugin placeholder and the node wrapper are tested on every ABI
    # rather than only where a plugin SDK exists. See src/juce/device_model.hpp.
    src/juce/device_model.cpp
    src/juce/remote_device.cpp
    src/juce/audiogridder_transport.cpp
    src/juce/native_plugin_transport.cpp
    src/juce/net_native_plugin_parameters.cpp
    src/juce/net_plugin_admission.cpp
    src/juce/net_plugin_routing.cpp
    src/juce/net_plugin_server.cpp
    # CLAP hosting, and it needs NO JUCE -- clap is a header-only MIT C API
    # with no dependencies, so the host side lives in adi_core and its tests
    # run on all seven ABIs. VST3 hosting can only ever be exercised in the
    # one job that has a plugin SDK. See src/juce/clap_host.hpp (ADR-0075).
    src/juce/clap_host.cpp
    src/juce/clap_editor_host.cpp
    src/juce/device_host.cpp
    src/juce/pd_device.cpp
    # The table of compiled-in Pd externals (ADR-0188 d8). No libpd in the
    # registry itself, so it builds on every ABI; only the setup functions it
    # calls touch Pd.
    src/juce/pd_builtins.cpp
    # The sample slot (ADR-0192 d4). No libpd in it either -- the handoff is
    # SnapshotPublisher and the decode is the audio layer, so it builds on
    # every ABI.
    src/juce/pd_samples.cpp
    # The static declaration parse (ADR-0177 fix 3, ADR-0183): no libpd in it
    # at all, deliberately -- the declared set must never depend on Pd running,
    # which is also why it is built on every ABI including the ones where the
    # runtime below is not.
    src/juce/pd_declarations.cpp
    # PD4: the allowed-object walk, static like the parse above.
    src/juce/pd_object_walk.cpp
    # DEV-16 step 1: the .amxd reader and translator, static too.
    src/juce/pd_amxd.cpp
    src/adi/cue_settings.cpp
    src/adi/transport_settings.cpp
    src/adi/auto_fades.cpp
    src/adi/smooth_comp_edges.cpp
    src/adi/store.cpp
    src/adi/project_files.cpp
    src/adi/ops.cpp
    src/adi/ops_schema.cpp
    src/adi/row_capture.cpp
    src/adi/marker_ops.cpp
    src/adi/clip_property_ops.cpp
    src/adi/ops_catalog.cpp
    src/adi/note_flags_ops.cpp
    src/adi/device_copy.cpp
    src/adi/device_presets.cpp
    src/adi/builtin_catalog.cpp
    src/adi/dsp/midi_notes.cpp
    src/adi/builtin_insert.cpp
    src/adi/row_capture.cpp
    src/juce/builtin_host.cpp
    src/juce/builtin_values.cpp
    src/adi/track_audio_input.cpp
    src/adi/track_audio_output.cpp
    src/adi/track_recording.cpp
    src/adi/row_capture.cpp
    src/adi/row_capture.cpp
    src/adi/track_image.cpp
    src/adi/library_transfer.cpp
    src/adi/row_capture.cpp
    src/adi/return_send_tap.cpp
    src/adi/note_transforms.cpp
    src/adi/note_stream_detail.cpp
    src/adi/note_diff_plan.cpp
    src/adi/note_diff.cpp
    src/adi/ui/midi_tools.cpp
    src/adi/note_overlap_plan.cpp
    src/adi/controller_lanes.cpp
    src/juce/builtin_samples.cpp
    src/adi/sample_slots.cpp
    src/adi/automation_edits.cpp
    src/adi/automation_lanes.cpp
    src/adi/automation_edits.cpp
    src/adi/automation_lanes.cpp
    src/adi/automation_shapes.cpp
    src/adi/automation_edits.cpp
    src/adi/automation_lanes.cpp
    src/adi/automation_shapes.cpp
    src/adi/engine/automation_recording.cpp
    src/adi/controller_maps.cpp
    src/adi/gesture_session.cpp
    src/adi/gesture_producers.cpp
    src/adi/quiet_gesture.cpp
    src/adi/op_transaction_resources.cpp
    src/adi/history.cpp
    src/adi/history_list.cpp
    src/adi/history_policy.cpp
    src/adi/history_compaction.cpp
    src/adi/history_content.cpp
    src/adi/history_roots.cpp
    src/adi/history_archive.cpp
    src/adi/digest.cpp
    src/adi/check.cpp
    src/adi/engine/snapshot.cpp
    src/adi/engine/tempo_map.cpp
    src/adi/engine/automation_snapshot.cpp
    src/adi/engine/clip_details.cpp
    src/adi/engine/clip_details.cpp
    src/adi/engine/scale_context.cpp
    src/adi/engine/clip_details.cpp
    src/adi/engine/scale_context.cpp
    src/adi/engine/scale_timeline.cpp
    src/adi/engine/clip_details.cpp
    src/adi/engine/scale_context.cpp
    src/adi/engine/scala_import.cpp
    src/adi/engine/clip_details.cpp
    src/adi/engine/scale_context.cpp
    src/adi/tuning_ops.cpp
    src/adi/render/heavy_job.cpp
    src/adi/render/background_budget.cpp
    src/adi/render/queue.cpp
    src/adi/render/freeze_capture.cpp
    src/adi/freeze_fingerprint.cpp
    src/adi/freeze_groups.cpp
    src/adi/freeze_state.cpp
    src/adi/freeze_commands.cpp
    src/adi/bounce_commands.cpp
    src/adi/render/normalization.cpp
    src/adi/engine/project_view.cpp
    src/adi/engine/graph.cpp
    src/adi/engine/render_workers.cpp
    src/adi/engine/plan.cpp
    src/adi/dsp/biquad.cpp
    src/adi/dsp/limiter.cpp
    src/adi/dsp/rmsc.cpp

    src/adi/dsp/masking.cpp
    src/adi/dsp/spectrum.cpp
    src/adi/dsp/auto_gain.cpp
    src/adi/dsp/true_peak.cpp
    src/adi/engine/latency.cpp
    src/adi/engine/host.cpp
    src/adi/engine/realize.cpp
    src/adi/engine/session.cpp
    src/adi/engine/remote_devices.cpp
    src/adi/engine/clap_block_wire.cpp
    src/adi/engine/live_midi_input.cpp
    src/adi/engine/midi_input_capture.cpp
    src/adi/engine/session_runtime.cpp
    src/adi/engine/gesture_preview.cpp
    src/adi/engine/main_loudness.cpp
    src/adi/engine/audio_recording.cpp
    src/adi/engine/recording_recovery_plan.cpp
    src/adi/engine/recording_recovery_wave.cpp
    src/adi/recording_commands.cpp
    src/adi/engine/gain_stage.cpp
    src/adi/engine/cue_monitor.cpp
    src/adi/engine/sample_preview.cpp
    src/adi/engine/mixer.cpp
    src/adi/engine/audio_memory.cpp
    src/adi/engine/summing.cpp
    src/adi/engine/scope.cpp
    src/adi/summing_flavors.cpp
    src/adi/engine/param_automation.cpp
    src/adi/engine/play_quantize.cpp
    src/adi/engine/param_ops.cpp
    src/adi/plugin_editor_save.cpp
    src/adi/engine/param_edits.cpp
    src/adi/engine/mpe_input.cpp
    src/adi/engine/mpe_output.cpp
    src/adi/textproj.cpp
    src/adi/store_rows.cpp
    src/adi/textproj_store.cpp
    "${ADI_SCHEMA_HPP}"
)
if(MSVC)
    # The session's Debug template instantiations exceed the COFF section limit.
    set_property(SOURCE src/adi/engine/session.cpp APPEND PROPERTY COMPILE_OPTIONS /bigobj)
endif()
target_sources(adi_core PRIVATE src/adi/split_pan_ops.cpp src/adi/device_key_routes.cpp src/adi/device_key_edit.cpp)
include(cmake/mix_cores.cmake)
add_executable(adi_device_key_routes_tests tests/test_device_key_routes.cpp)
target_link_libraries(adi_device_key_routes_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_device_key_routes_tests COMMAND adi_device_key_routes_tests)

target_sources(adi_core PRIVATE src/adi/audio/warp.cpp src/adi/audio/warp_map.cpp src/adi/audio/transients.cpp src/adi/audio/auto_warp.cpp src/adi/engine/warp_projection.cpp)
target_sources(adi_core PRIVATE src/adi/audio/streaming_warp.cpp src/adi/audio/realtime_warp_r3.cpp)
target_sources(adi_core PRIVATE src/adi/engine/warp_r3_pages.cpp)
target_link_libraries(adi_core PRIVATE adi_rubberband)
target_sources(adi_core PRIVATE src/adi/row_capture.cpp src/adi/clip_edit_ops.cpp src/adi/take_lane_ops.cpp src/adi/edit_rows.cpp src/adi/edit_time.cpp
  src/adi/clip_volume.cpp
  src/adi/clip_modulation.cpp
  src/adi/groove.cpp
  src/adi/clip_fade_shapes.cpp
  src/adi/row_ids.cpp src/adi/automation_time_edit.cpp src/adi/automation_clipboard.cpp src/adi/automation_splice.cpp src/adi/automation_splice_store.cpp src/adi/clip_image.cpp src/adi/clip_commands.cpp src/adi/fade_commands.cpp
  src/adi/edit_placement.cpp src/adi/edit_plan.cpp
  src/adi/material_commands.cpp src/adi/sample_defaults.cpp src/adi/warp_commands.cpp)
target_include_directories(adi_core PUBLIC "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_definitions(adi_core PUBLIC
    ADI_VERSION_STRING="${PROJECT_VERSION}")
target_include_directories(adi_core PUBLIC src)

# Header-only, MIT, pinned by tag and commit (ADR-0024). SYSTEM so a C API's
# headers do not have to survive this tree's warning wall.
if(NOT EXISTS "${ADI_THIRD_PARTY}/clap/include/clap/clap.h")
    message(FATAL_ERROR
        "third_party/clap is absent. It is pinned and fetched by:\n"
        "    bash adi_daw/tools/fetch_external.sh --build-only")
endif()
target_include_directories(adi_core SYSTEM PUBLIC "${ADI_THIRD_PARTY}/clap/include")
target_link_libraries(adi_core PUBLIC SQLiteCpp nlohmann_json::nlohmann_json)
target_link_libraries(adi_core PRIVATE adi_warnings adi_blake3 adi_miniz)
target_sources(adi_core PRIVATE src/adi/render/flac_writer.cpp)
set(ADI_FLAC_SOURCE "${ADI_THIRD_PARTY}/flac" CACHE PATH "Pinned libFLAC source for export")
if(EXISTS "${ADI_FLAC_SOURCE}/CMakeLists.txt")
    function(adi_add_libflac)
        set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
        set(BUILD_CXXLIBS OFF)
        set(BUILD_PROGRAMS OFF)
        set(BUILD_EXAMPLES OFF)
        set(BUILD_TESTING OFF)
        set(BUILD_DOCS OFF)
        set(INSTALL_MANPAGES OFF)
        set(WITH_OGG OFF)
        add_subdirectory("${ADI_FLAC_SOURCE}" "${CMAKE_BINARY_DIR}/third_party/flac" EXCLUDE_FROM_ALL SYSTEM)
    endfunction()
    adi_add_libflac()
    target_link_libraries(adi_core PRIVATE FLAC::FLAC)
    target_compile_definitions(adi_core PRIVATE ADI_HAVE_FLAC=1)
endif()

include(cmake/LameExport.cmake)
# PUBLIC: dsp/spectrum.cpp includes pffft.h, and nothing else in the tree does.
target_link_libraries(adi_core PRIVATE adi_pffft)

# AAC remains a worker/platform service, independent of JUCE (ADR-0191/0204).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    include(TestBigEndian)
    test_big_endian(ADI_AAC_BIG_ENDIAN)
    if(ADI_AAC_BIG_ENDIAN)
        set(_adi_aac_be 1)
    else()
        set(_adi_aac_be 0)
    endif()
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated/aac/libavutil")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/generated/aac/libavutil/avconfig.h"
        "#pragma once\n#define AV_HAVE_BIGENDIAN ${_adi_aac_be}\n#define AV_HAVE_FAST_UNALIGNED 0\n")
    foreach(_adi_aac_major 6 7)
        if(NOT EXISTS "${ADI_THIRD_PARTY}/ffmpeg${_adi_aac_major}/libavcodec/avcodec.h")
            message(FATAL_ERROR "AAC public headers missing: run tools/fetch_external.sh --build-only")
        endif()
        add_library(adi_aac${_adi_aac_major} OBJECT "src/adi/audio/aac_ffmpeg${_adi_aac_major}.cpp")
        target_include_directories(adi_aac${_adi_aac_major} PRIVATE src)
        target_include_directories(adi_aac${_adi_aac_major} SYSTEM PRIVATE
            "${ADI_THIRD_PARTY}/ffmpeg${_adi_aac_major}" "${CMAKE_CURRENT_BINARY_DIR}/generated/aac")
        target_link_libraries(adi_aac${_adi_aac_major} PRIVATE adi_warnings)
        target_sources(adi_core PRIVATE $<TARGET_OBJECTS:adi_aac${_adi_aac_major}>)
    endforeach()
    target_sources(adi_core PRIVATE src/adi/audio/aac_linux.cpp)
    target_link_libraries(adi_core PRIVATE ${CMAKE_DL_LIBS})
elseif(APPLE)
    target_sources(adi_core PRIVATE src/adi/audio/aac_apple.cpp)
    target_link_libraries(adi_core PRIVATE "-framework AudioToolbox" "-framework CoreFoundation")
elseif(WIN32)
    target_sources(adi_core PRIVATE src/adi/audio/aac_windows.cpp)
    target_link_libraries(adi_core PRIVATE mfplat mfreadwrite mfuuid ole32)
endif()


# ---------------------------------------------------------------------------
# libpd -- the Pure Data runtime (ADR-0035, ADR-0183).
#
# PD_MULTI IS NOT OPTIONAL HERE, and it is the one setting worth explaining.
# Plain libpd is a SINGLE Pd instance per process: every open patch shares one
# DSP graph, one sample rate, one block size, and one `libpd_process_float`
# call that runs all of them together. A DAW needs the opposite -- a device in
# track 1's chain processed when the graph reaches track 1, at that node's block
# size, with its own latency (ADR-0095). PD_MULTI compiles pure-data with
# PDINSTANCE, giving one `t_pdinstance` per device and `libpd_set_instance` to
# choose it, which is what makes a Pd patch a device rather than a session-wide
# effect.
#
# It lives in adi_core, not behind ADI_WITH_JUCE, for the reason stated above
# device_core and clap_host: libpd is a C library with no GUI and no plugin SDK,
# so it compiles on every ABI, and the Pd tier's tests run on all seven rather
# than in the one JUCE job.
#
# Shared is off: we link one static archive and ship no libpd.dylib for anyone
# to mistake for a plug-in. The C examples follow the shared build and go too.
#
# PD_LOCALE is left ON, as upstream has it. Pd parses "1.5" out of patch files
# with the C library's float parser, so a host process running under a
# comma-decimal locale would read every float in every patch wrong. It sets
# LC_NUMERIC process-wide, which is intrusive for a host -- but a DAW that
# silently misreads its own device patches on a French machine is worse than one
# that formats a number differently, and every DAW that embeds Pd takes this.
#
# ADI_WITH_PD IS ON EVERYWHERE THE DEPENDENCY CAN BE BUILT, and OFF on MSVC
# unless someone provides pthreads -- which is upstream's requirement, not a
# choice made here. libpd's own CMakeLists fails hard under MSVC without
# PTHREADS_LIB and PTHREADS_INCLUDE_DIR ("Please provide a path to the pthreads
# library and its headers"), because Pd threads with pthreads and MSVC ships no
# implementation. GCC and clang on Windows would use winpthreads; MSVC has
# nothing.
#
# Closing that means ADDING A SHIPPED DEPENDENCY -- pthread-win32, or vcpkg's
# copy of it -- and EXTERNAL-CODE.md's rows say who decides that: several are
# marked "director-granted". So the Pd tier is gated rather than that decision
# being taken here, and ADR-0183 d24 states the two options and their costs.
#
# WHAT IS NOT GATED: the declaration parse. ADR-0177 fix 3 puts the declared set
# behind a static parse with Pd not running, so it has no libpd in it, and it
# and its tests build on every ABI including this one. The half of ADR-0188 d8
# that refuses [declare -lib] from the patch text is therefore still tested on
# Windows; the half that scans directories is not.
option(ADI_WITH_PD "Build the Pure Data device tier (needs libpd)" ON)
if(ADI_WITH_PD AND MSVC AND (NOT PTHREADS_LIB OR NOT PTHREADS_INCLUDE_DIR OR PTHREADS_LIB STREQUAL "adi_pthreads4w"))
    # pthreads4w, granted by the director for exactly this (ADR-0192 d5).
    #
    # THE WHOLE LIBRARY IS ONE TRANSLATION UNIT. `pthread.c` #includes 145 of
    # the other 146 sources -- everything except `signal.c`, which upstream
    # leaves out on purpose. So this target is one source file, and adding a
    # second would define every symbol twice.
    #
    # `dll.c` IS among them and must stay, because a STATIC pthreads4w has no
    # DllMain to initialise it. Instead `dll.c` puts `on_process_init` in
    # `.CRT$XCU` so the C runtime calls it before main, and `implement.h`
    # references `__ptw32_autostatic_anchor()` so the linker cannot drop the
    # module that holds it. Compiling `pthread.c` alone carries both.
    #
    # `__PTW32_STATIC_LIB` is PUBLIC because it changes `__PTW32_DLLPORT` in
    # `_ptw32.h`, which every consumer's `pthread.h` reads: a library built
    # static and a consumer expecting a DLL disagree about `dllimport` and the
    # link fails. `HAVE_CONFIG_H` is PRIVATE -- `config.h` defines
    # `__PTW32_BUILD`, which is true of the library and false of its users.
    # The cleanup style is left alone: `pthread.h` defaults to
    # `__PTW32_CLEANUP_C`, which is the flavour we want, and a default both
    # sides read beats a definition one side might miss.
    if(EXISTS "${ADI_THIRD_PARTY}/pthreads4w/pthread.c")
        add_library(adi_pthreads4w STATIC "${ADI_THIRD_PARTY}/pthreads4w/pthread.c")
        target_compile_definitions(adi_pthreads4w
            PUBLIC  __PTW32_STATIC_LIB
            PRIVATE HAVE_CONFIG_H _CRT_SECURE_NO_WARNINGS)
        target_include_directories(adi_pthreads4w SYSTEM PUBLIC
            "${ADI_THIRD_PARTY}/pthreads4w")
        # Upstream's own warnings, not this tree's: 2017 C against MSVC 19.4x.
        target_compile_options(adi_pthreads4w PRIVATE
            /wd4100 /wd4127 /wd4189 /wd4244 /wd4267 /wd4996)
        # libpd tests these two and calls FATAL_ERROR if either is empty, then
        # uses PTHREADS_LIB in target_link_libraries -- where a TARGET name is
        # better than a path, because it carries the include directory and the
        # PUBLIC definition above with it.
        set(PTHREADS_LIB adi_pthreads4w CACHE STRING "" FORCE)
        set(PTHREADS_INCLUDE_DIR "${ADI_THIRD_PARTY}/pthreads4w" CACHE PATH "" FORCE)
        message(STATUS "ADI_WITH_PD on for MSVC: pthreads4w from third_party (ADR-0192 d5)")
    else()
        message(STATUS
            "ADI_WITH_PD off: libpd needs pthreads under MSVC, and "
            "third_party/pthreads4w is absent. It is pinned and fetched by:\n"
            "    bash adi_daw/tools/fetch_external.sh --build-only")
        set(ADI_WITH_PD OFF)
    endif()
endif()

if(ADI_WITH_PD)
if(NOT EXISTS "${ADI_THIRD_PARTY}/libpd/libpd_wrapper/z_libpd.h")
    message(FATAL_ERROR
        "third_party/libpd is absent. It is pinned and fetched by:\n"
        "    bash adi_daw/tools/fetch_external.sh --build-only")
endif()
if(NOT EXISTS "${ADI_THIRD_PARTY}/libpd/pure-data/src/m_pd.h")
    message(FATAL_ERROR
        "third_party/libpd is present but its pure-data submodule is not.\n"
        "pure-data IS the DSP; libpd without it is a wrapper around nothing.\n"
        "    bash adi_daw/tools/fetch_external.sh --build-only")
endif()
# LIBPD'S HEADERS DECLARE EVERY SYMBOL `__declspec(dllimport)` ON WINDOWS
# UNLESS TOLD OTHERWISE, and we link the static library. `m_pd.h` defines
# `EXTERN` as `dllexport` for libpd's own sources (`PD_INTERNAL`) and
# `dllimport` for everyone else, so `adi_core` compiled references to
# `__imp_libpd_init` and the rest, and the link failed with two dozen LNK2019s
# naming symbols that were sitting in the archive all along. Measured, in CI:
# the compile was clean and only the link failed, which is what a dllimport
# mismatch looks like.
#
# `PD_DEFINE_EXTERN` is libpd's own knob for exactly this ("a custom string for
# special linking purposes"). Setting it to `extern` makes `EXTERN` plain on
# both sides -- `m_pd.h` guards it with `#ifndef EXTERN`, so this wins -- and
# libpd's own sources stop emitting `dllexport` too, which is right for an
# archive nobody imports from.
#
# It is set unconditionally rather than under `if(MSVC)`: on ELF and Mach-O
# `EXTERN` is already plain `extern`, so this changes nothing there, and one
# code path is worth more than a conditional that only one platform exercises.
# A NORMAL variable, not a cache entry: libpd declares it with `option()`, and
# under CMP0077 a normal variable of the same name makes `option()` a no-op.
set(PD_DEFINE_EXTERN      extern)
set(PD_MULTI              ON  CACHE BOOL "" FORCE)
set(PD_UTILS              ON  CACHE BOOL "" FORCE)
set(PD_EXTRA              ON  CACHE BOOL "" FORCE)
set(LIBPD_STATIC          ON  CACHE BOOL "" FORCE)
set(LIBPD_SHARED          OFF CACHE BOOL "" FORCE)
set(PD_BUILD_C_EXAMPLES   OFF CACHE BOOL "" FORCE)
add_subdirectory("${ADI_THIRD_PARTY}/libpd" "${CMAKE_BINARY_DIR}/third_party/libpd" EXCLUDE_FROM_ALL SYSTEM)
include(src/juce/pd_loader_fix.cmake)
# DF-E123: UBSan's function-type check (-fsanitize=function, part of clang's -fsanitize=undefined) stays off
# for libpd's own sources, and only there. Pd's object system keeps every method as a generic function
# pointer with the argument signature it was registered with (A_GIMME, A_FLOAT, ...) and calls it through
# that signature: class_new's constructors and pd_typedmess's dispatch (m_class.c) call canvas_new and every
# object's methods so by design, on every ABI Pd supports. The check reports each such call; it is not a
# memory fault, and AddressSanitizer and the rest of UBSan still check Pd. ADI's own code, which calls Pd
# through its declared prototypes, keeps the check. GCC has no function-type check (and rejects the flag);
# on clang without the sanitizer the flag changes nothing. The pinned Pd source is never edited.
# The float-to-int conversion check (-fsanitize=float-cast-overflow) is off for libpd too: Pd converts a
# message's float arguments to int unchecked (canvas_connect's object and outlet numbers, g_editor.c), so
# patch text with "connect 1e+21 ..." (the object-walk suite's fuzz) converts out of range. x86-64 gives
# INT_MIN and ARM64 saturates; either way no object has that number and Pd refuses the connection, as for
# any bad index. GCC and clang both know this check.
if(CMAKE_C_COMPILER_ID MATCHES "Clang")
    target_compile_options(libpd_static PRIVATE -fno-sanitize=function -fno-sanitize=float-cast-overflow)
else()
    target_compile_options(libpd_static PRIVATE $<$<C_COMPILER_ID:GNU>:-fno-sanitize=float-cast-overflow>)
endif()
target_include_directories(adi_core SYSTEM PUBLIC
    "${ADI_THIRD_PARTY}/libpd/libpd_wrapper"
    "${ADI_THIRD_PARTY}/libpd/libpd_wrapper/util"
    "${ADI_THIRD_PARTY}/libpd/pure-data/src")
target_link_libraries(adi_core PUBLIC libpd_static)
# LIBPD ONLY LINKS ITS SYSTEM LIBRARIES INTO THE SHARED TARGET, and we build the
# static one. Read, not discovered in a red build: libpd's CMakeLists gives
# `Ws2_32` and `${PTHREADS_LIB}` to `libpd` (SHARED) and gives `libpd_static`
# nothing but its two INTERFACE settings targets, which carry compile
# definitions and include directories only. So on Windows the pthreads and
# winsock symbols Pd uses -- `s_inter.c` opens sockets -- are this target's to
# supply, or `adi_core` fails to link with nothing on any path saying why.
if(WIN32)
    target_link_libraries(adi_core PUBLIC Ws2_32)
    if(MSVC AND TARGET adi_pthreads4w)
        target_link_libraries(adi_core PUBLIC adi_pthreads4w)
    endif()
endif()
# PDINSTANCE changes struct layouts in m_pd.h, so every translation unit that
# includes it must agree. It is PUBLIC on the libpd target, but stated here too
# because a mismatch is not a link error -- it is a silent layout disagreement.
target_compile_definitions(adi_core PUBLIC PDINSTANCE=1 PDTHREADS=1)
# The libpd side of PdPatchEngine (ADR-0183), added to adi_core here rather than
# in its source list, because these are the Pd sources that include z_libpd.h
# (pd_vocabulary.cpp reads the creator table for PD4's walk).
target_sources(adi_core PRIVATE src/juce/pd_engine.cpp src/juce/pd_vocabulary.cpp)
target_compile_definitions(adi_core PUBLIC ADI_WITH_PD=1)

# Compiled-in externals stay in an OBJECT library so registration constructors
# survive static linking. cmake/devices/*.cmake adds sources after this target
# exists; no per-device source list or shared registration edit is required.
add_library(adi_pd_builtins OBJECT)
target_link_libraries(adi_pd_builtins PRIVATE libpd_static adi_warnings)
target_include_directories(adi_pd_builtins PRIVATE src)
target_link_libraries(adi_core PUBLIC adi_pd_builtins "$<TARGET_OBJECTS:adi_pd_builtins>")
endif()

# ADR-0173, ADR-0174: the 16 Airwindows console algorithms behind native group
# summing, from airwin2rack (MIT), pinned by commit. Built as upstream builds
# them: their warnings are not this tree's, so they get none of its flags.
set(ADI_AIRWIN "${ADI_THIRD_PARTY}/airwin2rack/src")
if(NOT EXISTS "${ADI_AIRWIN}/airwin_consolidated_base.h")
    message(FATAL_ERROR
        "third_party/airwin2rack is absent. It is pinned and fetched by:\n"
        "    bash adi_daw/tools/fetch_external.sh --build-only")
endif()
set(ADI_CONSOLE_ALGORITHMS
    Console9Channel Console9Buss ConsoleLAChannel ConsoleLABuss ConsoleMCChannel ConsoleMCBuss
    ConsoleMDChannel ConsoleMDBuss PurestConsole3Channel PurestConsole3Buss PDChannel PDBuss
    C5RawChannel C5RawBuss AtmosphereChannel AtmosphereBuss)
set(adi_console_sources "${ADI_AIRWIN}/airwin_consolidated_base.cpp")
foreach(algo IN LISTS ADI_CONSOLE_ALGORITHMS)
    list(APPEND adi_console_sources "${ADI_AIRWIN}/autogen_airwin/${algo}.cpp"
                                    "${ADI_AIRWIN}/autogen_airwin/${algo}Proc.cpp")
endforeach()
add_library(adi_airwin_console STATIC ${adi_console_sources})
target_include_directories(adi_airwin_console SYSTEM PUBLIC "${ADI_AIRWIN}")
target_compile_definitions(adi_airwin_console PUBLIC _USE_MATH_DEFINES)
if(MSVC)
    target_compile_options(adi_airwin_console PRIVATE /w /bigobj)
else()
    target_compile_options(adi_airwin_console PRIVATE -w)
endif()
target_link_libraries(adi_core PRIVATE adi_airwin_console)

# ---------------------------------------------------------------------------
# adi_tool — headless CLI. The only executable until step 5.
# ---------------------------------------------------------------------------
# The Propose-tier changeset (ADR-0145 d9, ADR-0148): its own library so the
# agent's staging layer is a separate unit from the core it drives.
add_library(adi_changeset STATIC src/adi/changeset.cpp)
target_link_libraries(adi_changeset PUBLIC adi_core PRIVATE adi_warnings)

add_executable(adi_tool src/main.cpp)
target_link_libraries(adi_tool PRIVATE adi_settings adi_core adi_changeset adi_control adi_warnings)

# ---------------------------------------------------------------------------
# Tests. No framework yet on purpose — a dependency we would have to justify,
# for asserts we can write in plain C++. Revisit if this grows past one file.
# ---------------------------------------------------------------------------
enable_testing()
add_executable(adi_tests tests/test_main.cpp)
target_link_libraries(adi_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_tests COMMAND adi_tests)

# A separate binary from adi_tests so a store failure is distinguishable from a
# blob failure at a glance in CI, without reading the log.
add_executable(adi_store_tests tests/test_store.cpp)
target_compile_definitions(adi_store_tests PRIVATE ADI_TRACK_ROUTING_SCHEMA="${CMAKE_CURRENT_SOURCE_DIR}/docs/format/pending/track-routing-1.31.sql")
target_link_libraries(adi_store_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_store_tests COMMAND adi_store_tests)
add_executable(adi_project_files_tests tests/test_project_files.cpp)
target_link_libraries(adi_project_files_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_project_files_tests COMMAND adi_project_files_tests)

add_executable(adi_project_replace_tests tests/test_project_replace.cpp)
target_link_libraries(adi_project_replace_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_project_replace_tests COMMAND adi_project_replace_tests)
# RUN_SERIAL: on Linux its recycled-inode cases hold a raw lock on the lease name of a
# freed inode number, for up to two seconds each. A file another suite makes meanwhile in
# the same temporary file system is given that number and refused its lease.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set_tests_properties(adi_project_replace_tests PROPERTIES RUN_SERIAL TRUE)
endif()

add_executable(adi_project_bootstrap_tests tests/test_project_bootstrap.cpp)
target_link_libraries(adi_project_bootstrap_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_project_bootstrap_tests COMMAND adi_project_bootstrap_tests)

# Separate again, for the same reason: an ops failure and a store failure should
# be distinguishable from the CI summary without opening the log.
add_executable(adi_ops_tests tests/test_ops.cpp)
target_link_libraries(adi_ops_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_ops_tests COMMAND adi_ops_tests)

add_executable(adi_track_delete_tests tests/test_track_delete.cpp)
target_link_libraries(adi_track_delete_tests PRIVATE adi_core adi_warnings)
target_compile_definitions(adi_track_delete_tests PRIVATE
    ADI_TRACK_ROUTING_SCHEMA="${CMAKE_CURRENT_SOURCE_DIR}/docs/format/pending/track-routing-1.31.sql")
add_test(NAME adi_track_delete_tests COMMAND adi_track_delete_tests)

add_executable(adi_history_move_tests tests/test_history_move.cpp)
target_link_libraries(adi_history_move_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_history_move_tests COMMAND adi_history_move_tests)

add_executable(adi_history_tests tests/test_history.cpp)
target_link_libraries(adi_history_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_history_tests COMMAND adi_history_tests)

# The round-trip corpus (ADR-0021 §7.4). Its own binary because it is an
# INTEGRATION test -- store, ops and history together -- and a failure here
# means something different from a failure in any of the three unit suites.
add_executable(adi_replay_tests tests/test_replay.cpp)
target_link_libraries(adi_replay_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_replay_tests COMMAND adi_replay_tests)

add_executable(adi_track_recording_tests tests/test_track_recording.cpp)
target_link_libraries(adi_track_recording_tests PRIVATE adi_core adi_warnings)
target_compile_definitions(adi_track_recording_tests PRIVATE
    ADI_RECORD_QUANTIZE_SCHEMA="${CMAKE_CURRENT_SOURCE_DIR}/docs/format/pending/track-record-quantize-1.32.sql")
add_test(NAME adi_track_recording_tests COMMAND adi_track_recording_tests)

add_executable(adi_catalog_tests tests/test_catalog.cpp)
target_link_libraries(adi_catalog_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_catalog_tests COMMAND adi_catalog_tests)

add_executable(adi_check_tests tests/test_check.cpp)
target_link_libraries(adi_check_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_check_tests COMMAND adi_check_tests)

# Remarks (ADR-0131): the table, its four ops, and what they must not read.
add_executable(adi_snapshot_remarks_tests tests/test_snapshot_remarks.cpp)
target_link_libraries(adi_snapshot_remarks_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_snapshot_remarks_tests COMMAND adi_snapshot_remarks_tests)

add_executable(adi_remarks_tests tests/test_remarks.cpp)
target_link_libraries(adi_remarks_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_remarks_tests COMMAND adi_remarks_tests)

add_executable(adi_marker_tests tests/test_markers.cpp)
target_link_libraries(adi_marker_tests PRIVATE adi_core adi_warnings)
target_compile_definitions(adi_marker_tests PRIVATE
    ADI_MARKER_HISTORY_FILE="${CMAKE_CURRENT_SOURCE_DIR}/docs/format/history/schema-1.9.sql")
add_test(NAME adi_marker_tests COMMAND adi_marker_tests)

add_executable(adi_note_flags_tests tests/test_note_flags.cpp)
target_link_libraries(adi_note_flags_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_note_flags_tests COMMAND adi_note_flags_tests)

add_executable(adi_clip_properties_tests tests/test_clip_properties.cpp)
target_link_libraries(adi_clip_properties_tests PRIVATE adi_core adi_warnings)
target_compile_definitions(adi_clip_properties_tests PRIVATE
    ADI_CLIP_PROPERTIES_HISTORY="${CMAKE_CURRENT_SOURCE_DIR}/docs/format/history/schema-1.10.sql")
add_test(NAME adi_clip_properties_tests COMMAND adi_clip_properties_tests)

# History snapshots (ADR-0128): revert never discards, across branches too.
add_executable(adi_snapshots_tests tests/test_snapshots.cpp)
target_link_libraries(adi_snapshots_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_snapshots_tests COMMAND adi_snapshots_tests)

add_executable(adi_history_list_tests tests/test_history_list.cpp)
target_link_libraries(adi_history_list_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_history_list_tests COMMAND adi_history_list_tests)

# Upgrading an older 1.x file (ADR-0144): built from the frozen schema.sql of
# each minor, which is why the test is told where the history lives.
# The settings store (ADR-0152): the registry, the per-application file,
# presets, bundles and the agent's pipeline. No UI.
add_library(adi_settings STATIC
    src/adi/settings/registry.cpp
    src/adi/settings/store.cpp
    src/adi/edit_policy.cpp
    src/adi/settings/channel_config.cpp
    src/adi/settings/device_grant.cpp
    src/adi/settings/bundle.cpp
    src/adi/settings/catalogue.cpp)
target_link_libraries(adi_settings PUBLIC adi_core PRIVATE adi_miniz adi_warnings)

add_executable(adi_settings_tests tests/test_settings.cpp)
target_link_libraries(adi_settings_tests PRIVATE adi_settings adi_core adi_miniz adi_warnings)
target_compile_definitions(adi_settings_tests PRIVATE
    ADI_DOCS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/docs")
add_test(NAME adi_settings_tests COMMAND adi_settings_tests)

add_executable(adi_changeset_tests tests/test_changeset.cpp)
target_link_libraries(adi_changeset_tests PRIVATE adi_changeset adi_core adi_warnings)
add_test(NAME adi_changeset_tests COMMAND adi_changeset_tests)

# CTL-02: the registry describes itself; AC-24, schema and boundary agree.
add_executable(adi_ops_schema_tests tests/test_ops_schema.cpp)
target_link_libraries(adi_ops_schema_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_ops_schema_tests COMMAND adi_ops_schema_tests)

# ---------------------------------------------------------------------------
# The control stack (ADR-0232, ADR-0233; docs/CONTROL-MCP.md): one JUCE-free
# dispatcher, its MCP projection, and adi-mcp, the stdio bridge (CTL-08).
# No JUCE and no socket here: the loopback listener (CTL-04) and the app host
# (CTL-09) are later PRs. Top-level scope on purpose, so adi_isolate_tests
# gives these suites their ADI_HOME and test_all.sh finds them.
# ---------------------------------------------------------------------------
add_library(adi_control STATIC
    src/adi/control/agent_process.cpp
    src/adi/control/agent_runtime.cpp
    src/adi/control/agent_log.cpp
    src/adi/control/browser_catalogue.cpp
    src/adi/control/consent.cpp
    src/adi/control/consent_file.cpp
    src/adi/control/consent_scope.cpp
    src/adi/control/jobs.cpp
    src/adi/control/render_jobs.cpp
    src/adi/control/stem_jobs.cpp
    src/adi/control/session_discovery.cpp
    src/adi/control/loopback_listener.cpp
    src/adi/control/loopback_bridge.cpp
    src/adi/control/live_project.cpp
    src/adi/control/jsonrpc.cpp
    src/adi/control/service.cpp
    src/adi/control/telemetry.cpp
    src/adi/control/project_access.cpp
    src/adi/control/headless_project.cpp
    src/adi/control/projection.cpp
    src/adi/control/changeset_queue.cpp
    src/adi/control/methods.cpp
    src/adi/control/mcp.cpp
    src/adi/control/stdio_server.cpp
    src/juce/app_control.cpp)
if(NOT EXISTS "${ADI_THIRD_PARTY}/cpp-httplib/httplib.h")
    message(FATAL_ERROR "Run adi_daw/tools/fetch_external.sh --build-only for cpp-httplib")
endif()
target_include_directories(adi_control SYSTEM PRIVATE "${ADI_THIRD_PARTY}/cpp-httplib")
target_compile_definitions(adi_control PRIVATE
    CPPHTTPLIB_WEBSOCKET_MAX_PAYLOAD_LENGTH=245760
    CPPHTTPLIB_WEBSOCKET_CLOSE_TIMEOUT_SECOND=1)
target_link_libraries(adi_control PUBLIC adi_changeset adi_core PRIVATE adi_warnings)
if(WIN32)
    target_link_libraries(adi_control PRIVATE bcrypt ws2_32)
endif()

add_executable(adi_mcp tools/adi-mcp/main.cpp)
target_link_libraries(adi_mcp PRIVATE adi_control adi_settings adi_changeset adi_core adi_warnings)
set_target_properties(adi_mcp PROPERTIES OUTPUT_NAME adi-mcp)

add_executable(adi_rpc_permissions_tests tests/test_rpc_permissions.cpp)
target_link_libraries(adi_rpc_permissions_tests PRIVATE adi_control adi_core adi_warnings)
add_test(NAME adi_rpc_permissions_tests COMMAND adi_rpc_permissions_tests)

add_executable(adi_consent_tests tests/test_consent.cpp)
target_link_libraries(adi_consent_tests PRIVATE adi_control adi_warnings)
add_test(NAME adi_consent_tests COMMAND adi_consent_tests)

add_executable(adi_jobs_tests tests/test_jobs.cpp)
target_link_libraries(adi_jobs_tests PRIVATE adi_control adi_warnings)
add_test(NAME adi_jobs_tests COMMAND adi_jobs_tests)

add_executable(adi_agent_runtime_tests tests/test_agent_runtime.cpp)
target_link_libraries(adi_agent_runtime_tests PRIVATE adi_control adi_warnings)
add_test(NAME adi_agent_runtime_tests COMMAND adi_agent_runtime_tests)

option(ADI_AGENT_HELPER_TESTS "Run the agent tests that need the built Node helper" OFF)
if(ADI_AGENT_HELPER_TESTS)
    find_program(ADI_AGENT_NODE NAMES node REQUIRED)
    set(ADI_AGENT_HELPER "${CMAKE_CURRENT_SOURCE_DIR}/agent/dist/main.js")
    if(NOT EXISTS "${ADI_AGENT_HELPER}")
        message(FATAL_ERROR "Build the agent helper first with 'npm ci' and 'npm run build' in adi_daw/agent")
    endif()
    add_test(NAME adi_agent_runtime_node_tests COMMAND adi_agent_runtime_tests
        --node-helper "${ADI_AGENT_NODE}" "${ADI_AGENT_HELPER}")
    add_executable(adi_agent_injection_tests tests/test_agent_injection.cpp)
    target_link_libraries(adi_agent_injection_tests PRIVATE adi_control adi_warnings)
    add_dependencies(adi_agent_injection_tests adi_tool)
    add_test(NAME adi_agent_injection_tests COMMAND adi_agent_injection_tests
        "${ADI_AGENT_NODE}" "${ADI_AGENT_HELPER}" $<TARGET_FILE:adi_tool>)
endif()

add_executable(adi_agent_log_tests tests/test_agent_log.cpp)
target_link_libraries(adi_agent_log_tests PRIVATE adi_control adi_warnings)
add_test(NAME adi_agent_log_tests COMMAND adi_agent_log_tests)

add_executable(adi_browser_catalogue_tests tests/test_browser_catalogue.cpp)
target_link_libraries(adi_browser_catalogue_tests PRIVATE adi_control adi_warnings)
add_test(NAME adi_browser_catalogue_tests COMMAND adi_browser_catalogue_tests)

add_executable(adi_tracked_render_queue_tests tests/test_tracked_render_queue.cpp)
target_link_libraries(adi_tracked_render_queue_tests PRIVATE adi_control adi_warnings)
add_test(NAME adi_tracked_render_queue_tests COMMAND adi_tracked_render_queue_tests)

add_executable(adi_loopback_listener_tests tests/test_loopback_listener.cpp)
target_include_directories(adi_loopback_listener_tests SYSTEM PRIVATE "${ADI_THIRD_PARTY}/cpp-httplib")
target_compile_definitions(adi_loopback_listener_tests PRIVATE
    CPPHTTPLIB_WEBSOCKET_MAX_PAYLOAD_LENGTH=245760
    CPPHTTPLIB_WEBSOCKET_CLOSE_TIMEOUT_SECOND=1)
target_link_libraries(adi_loopback_listener_tests PRIVATE adi_control adi_warnings)
add_test(NAME adi_loopback_listener_tests COMMAND adi_loopback_listener_tests)

add_executable(adi_app_control_tests tests/test_app_control.cpp)
target_include_directories(adi_app_control_tests SYSTEM PRIVATE "${ADI_THIRD_PARTY}/cpp-httplib")
target_compile_definitions(adi_app_control_tests PRIVATE
    CPPHTTPLIB_WEBSOCKET_MAX_PAYLOAD_LENGTH=245760
    CPPHTTPLIB_WEBSOCKET_CLOSE_TIMEOUT_SECOND=1)
target_link_libraries(adi_app_control_tests PRIVATE adi_control adi_warnings)
add_test(NAME adi_app_control_tests COMMAND adi_app_control_tests)

add_executable(adi_loopback_bridge_tests tests/test_loopback_bridge.cpp)
target_link_libraries(adi_loopback_bridge_tests PRIVATE adi_control adi_warnings)
add_dependencies(adi_loopback_bridge_tests adi_mcp)
target_compile_definitions(adi_loopback_bridge_tests PRIVATE ADI_MCP_PATH="$<TARGET_FILE:adi_mcp>")
add_test(NAME adi_loopback_bridge_tests COMMAND adi_loopback_bridge_tests)

add_executable(adi_control_mcp_tests tests/test_control_mcp.cpp)
target_link_libraries(adi_control_mcp_tests PRIVATE adi_control adi_changeset adi_core adi_warnings)
add_dependencies(adi_control_mcp_tests adi_mcp adi_tool)
target_compile_definitions(adi_control_mcp_tests PRIVATE
    ADI_MCP_PATH="$<TARGET_FILE:adi_mcp>" ADI_TOOL_PATH="$<TARGET_FILE:adi_tool>")
add_test(NAME adi_control_mcp_tests COMMAND adi_control_mcp_tests)

# The read levels on a seeded project, called directly (AGT-02; R5.6, R5.11).
add_executable(adi_control_projection_tests tests/test_control_projection.cpp)
target_link_libraries(adi_control_projection_tests PRIVATE adi_control adi_changeset adi_core adi_warnings)
add_test(NAME adi_control_projection_tests COMMAND adi_control_projection_tests)

add_executable(adi_migrate_tests tests/test_migrate.cpp)
target_link_libraries(adi_migrate_tests PRIVATE adi_core adi_warnings)
target_compile_definitions(adi_migrate_tests PRIVATE
    ADI_SCHEMA_HISTORY_DIR="${CMAKE_CURRENT_SOURCE_DIR}/docs/format/history")
set(_adi_migrate_parts versions files session warp)
foreach(_part IN LISTS _adi_migrate_parts)
    add_test(NAME adi_migrate_tests_${_part}
        COMMAND adi_migrate_tests --part ${_part} ${_adi_migrate_parts})
    set_tests_properties(adi_migrate_tests_${_part} PROPERTIES COST 50)
endforeach()

# Schema 1.24: the clip volume curve, Auto Fades and authored fade shapes in a
# real project file, new and upgraded from 1.23, through close, reopen, Undo
# and Redo. It never installs a table by hand.
add_executable(adi_fade_format_tests tests/test_fade_format.cpp)
target_link_libraries(adi_fade_format_tests PRIVATE adi_core adi_warnings)
target_compile_definitions(adi_fade_format_tests PRIVATE
    ADI_SCHEMA_HISTORY_DIR="${CMAKE_CURRENT_SOURCE_DIR}/docs/format/history")
add_test(NAME adi_fade_format_tests COMMAND adi_fade_format_tests)

# The engine skeleton. Its own binary because its concurrency test is the only
# one in the tree that runs a second thread, and a failure there means something
# categorically different from a failure anywhere else.
# The audio-device core. No JUCE, so this runs everywhere; the JUCE half is
# thin enough that the JUCE job only has to prove a callback arrives.
#
# Its own binary because it replaces global operator new to count allocations --
# ADR-0010 says process() must not allocate, and that turns the claim into an
# observation. Linking that into another suite would count their allocations too.
add_executable(adi_device_tests tests/test_device.cpp)
target_link_libraries(adi_device_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_device_tests COMMAND adi_device_tests)

add_executable(adi_wasapi_input_loss_tests tests/test_wasapi_input_loss.cpp)
target_include_directories(adi_wasapi_input_loss_tests PRIVATE src)
target_link_libraries(adi_wasapi_input_loss_tests PRIVATE adi_warnings)
add_test(NAME adi_wasapi_input_loss_tests COMMAND adi_wasapi_input_loss_tests)

# The nine device ops. Its own binary because its findings are per-row: the
# round-trip corpus cannot see them, since undoing device.insert cascades
# plugin_params away before the comparison. See the file header.
# The device CONTRACT -- no JUCE, no VST3, so it runs on all seven ABIs. That
# it needs no plugin SDK to compile is part of what it asserts.
# ADR-0054's input parser. No JUCE, so it runs on all seven ABIs -- and the
# mandate's failure mode is that nothing fails, so the checks are about
# resolution surviving rather than values being roughly right.
# The CLAP host. No JUCE and no plugin SDK, so it runs on all seven ABIs --
# which is the headline difference from VST3 hosting (ADR-0075).
# A real .clap, loaded with no JUCE and no plugin SDK -- dlopen and one
# exported symbol. Not a test: it needs a plugin installed, and CI has none.
add_executable(adi_clap_probe src/juce/clap_probe.cpp)
target_link_libraries(adi_clap_probe PRIVATE adi_core adi_warnings)

add_executable(adi_plugin_scanner src/juce/plugin_scan_host.cpp)
# Our warning policy on our one source, not on JUCE's module translation units, which
# this target compiles when it links the headless VST3 format (as ui_shell.cmake does).
target_link_libraries(adi_plugin_scanner PRIVATE adi_core)
set_source_files_properties(src/juce/plugin_scan_host.cpp PROPERTIES
    COMPILE_OPTIONS "$<TARGET_PROPERTY:adi_warnings,INTERFACE_COMPILE_OPTIONS>")
add_dependencies(adi_clap_probe adi_plugin_scanner)

foreach(_adi_scan_fixture IN ITEMS adi_scan_clap_fixture adi_scan_clap_static_fixture)
    add_library(${_adi_scan_fixture} MODULE tests/fixtures/scan_clap.cpp)
    target_include_directories(${_adi_scan_fixture} SYSTEM PRIVATE "${ADI_THIRD_PARTY}/clap/include")
    target_link_libraries(${_adi_scan_fixture} PRIVATE adi_warnings)
    set_target_properties(${_adi_scan_fixture} PROPERTIES PREFIX "" SUFFIX ".clap")
endforeach()
target_compile_definitions(adi_scan_clap_static_fixture PRIVATE ADI_SCAN_STATIC_CRASH=1)
add_executable(adi_plugin_scanner_tests tests/test_plugin_scanner.cpp)
target_link_libraries(adi_plugin_scanner_tests PRIVATE adi_core adi_warnings)
target_compile_definitions(adi_plugin_scanner_tests PRIVATE
    ADI_SCAN_HELPER="$<TARGET_FILE:adi_plugin_scanner>"
    ADI_SCAN_FIXTURE="$<TARGET_FILE:adi_scan_clap_fixture>"
    ADI_SCAN_STATIC_FIXTURE="$<TARGET_FILE:adi_scan_clap_static_fixture>")
add_dependencies(adi_plugin_scanner_tests adi_plugin_scanner adi_scan_clap_fixture adi_scan_clap_static_fixture)
add_test(NAME adi_plugin_scanner_tests COMMAND adi_plugin_scanner_tests)

add_executable(adi_plugin_hint_tests tests/test_plugin_hint.cpp)
target_link_libraries(adi_plugin_hint_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_plugin_hint_tests COMMAND adi_plugin_hint_tests)
add_executable(adi_json_reader_tests tests/test_json_reader.cpp)
target_link_libraries(adi_json_reader_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_json_reader_tests COMMAND adi_json_reader_tests)

add_executable(adi_scan_self_test_tests tests/test_scan_self_test.cpp)
target_link_libraries(adi_scan_self_test_tests PRIVATE adi_core adi_warnings)
target_compile_definitions(adi_scan_self_test_tests PRIVATE
    ADI_SCAN_HELPER="$<TARGET_FILE:adi_plugin_scanner>"
    ADI_SCAN_FIXTURE="$<TARGET_FILE:adi_scan_clap_fixture>")
add_dependencies(adi_scan_self_test_tests adi_plugin_scanner adi_scan_clap_fixture)
add_test(NAME adi_scan_self_test_tests COMMAND adi_scan_self_test_tests)

add_executable(adi_scan_cache_tests tests/test_scan_cache.cpp)
target_link_libraries(adi_scan_cache_tests PRIVATE adi_core adi_warnings)
set(_adi_scan_cache_parts refresh strikes rescan registry abandon)
foreach(_part IN LISTS _adi_scan_cache_parts)
    add_test(NAME adi_scan_cache_tests_${_part}
        COMMAND adi_scan_cache_tests --part ${_part} ${_adi_scan_cache_parts})
    set_tests_properties(adi_scan_cache_tests_${_part} PROPERTIES COST 25)
endforeach()
add_executable(adi_scan_prune_tests tests/test_scan_prune.cpp)
target_link_libraries(adi_scan_prune_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_scan_prune_tests COMMAND adi_scan_prune_tests)
add_executable(adi_scan_catalogue_tests tests/test_scan_catalogue.cpp)
target_link_libraries(adi_scan_catalogue_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_scan_catalogue_tests COMMAND adi_scan_catalogue_tests)

add_executable(adi_scan_process_tests tests/test_scan_process.cpp)
target_link_libraries(adi_scan_process_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_scan_process_tests COMMAND adi_scan_process_tests)

add_executable(adi_scan_quarantine_tests tests/test_scan_quarantine.cpp)
target_link_libraries(adi_scan_quarantine_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_scan_quarantine_tests COMMAND adi_scan_quarantine_tests)

add_executable(adi_dsp_tests tests/test_dsp.cpp)
target_link_libraries(adi_dsp_tests PRIVATE adi_core adi_warnings)
# The Pd patches are read from the source tree, not copied next to the binary.
target_compile_definitions(adi_dsp_tests PRIVATE ADI_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME adi_dsp_tests COMMAND adi_dsp_tests)


# The declaration parse. Links adi_core but touches no libpd: ADR-0177 fix 3
# puts the declared set behind a static parse of the patch text, and a test that
# needed Pd running to read a declaration would not be testing that.

# [adi.sample] and its handoff. Links adi_core and touches no libpd, for the
# reason the declaration parse does not: the slot is SnapshotPublisher and the
# decode is the audio layer, so both are tested on every ABI -- including the
# ones where the Pd runtime is not built.
add_executable(adi_pd_sample_tests tests/test_pd_samples.cpp)
target_link_libraries(adi_pd_sample_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_pd_sample_tests COMMAND adi_pd_sample_tests)

# dsp::Spectrum (ADR-0183 d7, ADR-0195 d5). The wrapper is what is tested, not
# PFFFT: its real packing puts DC and Nyquist in the first two slots, and the
# reference is a direct DFT written from the definition.
add_executable(adi_spectrum_tests tests/test_spectrum.cpp)
target_link_libraries(adi_spectrum_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_spectrum_tests COMMAND adi_spectrum_tests)

# The masking measure (ADR-0195 d5). Pure: no engine, no view, no agent -- the
# analyser overlay and analyze.masking are both callers, and this is where they
# are made to agree.
add_executable(adi_masking_tests tests/test_masking.cpp)
target_link_libraries(adi_masking_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_masking_tests COMMAND adi_masking_tests)

add_executable(adi_pd_declaration_tests tests/test_pd_declarations.cpp)
target_link_libraries(adi_pd_declaration_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_pd_declaration_tests COMMAND adi_pd_declaration_tests)

# PD4: the allowed-object walk; with Pd, also the vocabulary read from the build
# and every shipped patch walked against it.
add_executable(adi_pd_object_walk_tests tests/test_pd_object_walk.cpp)
target_link_libraries(adi_pd_object_walk_tests PRIVATE adi_core adi_warnings)
target_compile_definitions(adi_pd_object_walk_tests PRIVATE ADI_PD_PATCH_DIR="${CMAKE_CURRENT_SOURCE_DIR}/pd")
add_test(NAME adi_pd_object_walk_tests COMMAND adi_pd_object_walk_tests)

# DEV-16 step 1: .amxd devices written by the test, translated, walked and played.
add_executable(adi_pd_amxd_tests tests/test_pd_amxd.cpp)
target_link_libraries(adi_pd_amxd_tests PRIVATE adi_core adi_warnings)
target_compile_definitions(adi_pd_amxd_tests PRIVATE ADI_PD_PATCH_DIR="${CMAKE_CURRENT_SOURCE_DIR}/pd")
add_test(NAME adi_pd_amxd_tests COMMAND adi_pd_amxd_tests)

# libpd actually running, as against test_pd.cpp's contract-with-a-fake. The
# patch directory is compiled in rather than found from the working directory,
# which differs between a local run and CI.
if(ADI_WITH_PD)
    add_executable(adi_pd_engine_tests tests/test_pd_engine.cpp)
    target_link_libraries(adi_pd_engine_tests PRIVATE adi_core adi_warnings)
    if(WIN32)
        target_link_libraries(adi_pd_engine_tests PRIVATE dbghelp)
    endif()
    target_compile_definitions(adi_pd_engine_tests PRIVATE
        ADI_PD_PATCH_DIR="${CMAKE_CURRENT_SOURCE_DIR}/pd"
        ADI_PD_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/pd")
    add_test(NAME adi_pd_engine_tests COMMAND adi_pd_engine_tests)

    # DEV-10: the three starter templates parse, walk clean, open and play.
    add_executable(adi_pd_template_tests tests/test_pd_templates.cpp)
    target_link_libraries(adi_pd_template_tests PRIVATE adi_core adi_warnings)
    target_compile_definitions(adi_pd_template_tests PRIVATE ADI_PD_PATCH_DIR="${CMAKE_CURRENT_SOURCE_DIR}/pd")
    add_test(NAME adi_pd_template_tests COMMAND adi_pd_template_tests)


endif()

add_executable(adi_pd_tests tests/test_pd.cpp)
target_link_libraries(adi_pd_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_pd_tests COMMAND adi_pd_tests)

add_executable(adi_device_host_tests tests/test_device_host.cpp)
target_link_libraries(adi_device_host_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_device_host_tests COMMAND adi_device_host_tests)

add_executable(adi_plugin_editor_tests tests/test_plugin_editor.cpp)
target_link_libraries(adi_plugin_editor_tests PRIVATE adi_core adi_warnings Threads::Threads)
add_test(NAME adi_plugin_editor_tests COMMAND adi_plugin_editor_tests)

add_executable(adi_clap_tests tests/test_clap.cpp)
target_link_libraries(adi_clap_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_clap_tests COMMAND adi_clap_tests)
# Its threaded tests wait on each other. Each wait has a deadline, and a
# watchdog ends the suite if any wait outlives it, but a leg that runs ctest
# with no --timeout gets this bound too (ADR-0089 d4).
set_tests_properties(adi_clap_tests PROPERTIES TIMEOUT 300)

add_executable(adi_mpe_tests tests/test_mpe.cpp)
target_link_libraries(adi_mpe_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_mpe_tests COMMAND adi_mpe_tests)

add_executable(adi_mpe_output_tests tests/test_mpe_output.cpp)
target_link_libraries(adi_mpe_output_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_mpe_output_tests COMMAND adi_mpe_output_tests)

add_executable(adi_device_model_tests tests/test_device_model.cpp)
target_link_libraries(adi_device_model_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_device_model_tests COMMAND adi_device_model_tests)

add_executable(adi_remote_device_tests tests/test_remote_device.cpp)
target_link_libraries(adi_remote_device_tests PRIVATE adi_core adi_warnings Threads::Threads)
add_test(NAME adi_remote_device_tests COMMAND adi_remote_device_tests)

add_executable(adi_plugin_admission_tests tests/test_plugin_admission.cpp)
target_link_libraries(adi_plugin_admission_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_plugin_admission_tests COMMAND adi_plugin_admission_tests)

add_executable(adi_clap_block_wire_tests tests/test_clap_block_wire.cpp)
target_link_libraries(adi_clap_block_wire_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_clap_block_wire_tests COMMAND adi_clap_block_wire_tests)

add_executable(adi_plugin_server_catalogue_tests tests/test_plugin_server_catalogue.cpp)
target_link_libraries(adi_plugin_server_catalogue_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_plugin_server_catalogue_tests COMMAND adi_plugin_server_catalogue_tests)

if(WIN32 AND NOT ADI_WITH_PD)
    target_link_libraries(adi_core PRIVATE Ws2_32)
endif()
add_library(adi_catalogue_clap_fixture MODULE tests/fixtures/catalogue_clap.cpp)
target_include_directories(adi_catalogue_clap_fixture SYSTEM PRIVATE "${ADI_THIRD_PARTY}/clap/include")
target_link_libraries(adi_catalogue_clap_fixture PRIVATE adi_warnings)
set_target_properties(adi_catalogue_clap_fixture PROPERTIES PREFIX "" SUFFIX ".clap")

find_package(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME adi_plugin_server_latency_tests COMMAND "${Python3_EXECUTABLE}" -B -W error
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_plugin_server_latency.py")

    add_executable(adi_audiogridder_transport_tests tests/test_audiogridder_transport.cpp)
    target_link_libraries(adi_audiogridder_transport_tests PRIVATE adi_core adi_warnings)
    # These binaries need the Python fixture. The standalone shell runner
    # discovers only self-contained binaries in the build root.
    set_target_properties(adi_audiogridder_transport_tests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/test-support")
    add_test(NAME adi_audiogridder_transport_tests COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/audiogridder_fixture.py" "$<TARGET_FILE:adi_audiogridder_transport_tests>")

    add_executable(adi_remote_session_tests tests/test_remote_session.cpp)
    target_link_libraries(adi_remote_session_tests PRIVATE adi_core adi_warnings)
    set_target_properties(adi_remote_session_tests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/test-support")
    add_dependencies(adi_remote_session_tests adi_catalogue_clap_fixture)
    add_test(NAME adi_remote_session_tests COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_remote_session.py"
        "$<TARGET_FILE:adi_remote_session_tests>" "$<TARGET_FILE:adi_catalogue_clap_fixture>")

    add_executable(adi_remote_tcp_playback_tests tests/test_remote_tcp_playback.cpp)
    target_link_libraries(adi_remote_tcp_playback_tests PRIVATE adi_core adi_warnings)
    set_target_properties(adi_remote_tcp_playback_tests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/test-support")
    add_test(NAME adi_remote_tcp_playback_tests COMMAND "${Python3_EXECUTABLE}" -B -W error
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_remote_tcp_playback.py"
        "$<TARGET_FILE:adi_remote_tcp_playback_tests>")
    set_tests_properties(adi_remote_tcp_playback_tests PROPERTIES TIMEOUT 120)

    add_executable(adi_native_plugin_transport_tests tests/test_native_plugin_transport.cpp)
    target_link_libraries(adi_native_plugin_transport_tests PRIVATE adi_core adi_warnings)
    set_target_properties(adi_native_plugin_transport_tests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/test-support")
    add_test(NAME adi_native_plugin_transport_tests COMMAND "${Python3_EXECUTABLE}" -B -W error
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/native_plugin_fixture.py"
        "$<TARGET_FILE:adi_native_plugin_transport_tests>")

    add_library(adi_native_host_clap_fixture MODULE tests/fixtures/native_host_clap.cpp)
    target_include_directories(adi_native_host_clap_fixture SYSTEM PRIVATE "${ADI_THIRD_PARTY}/clap/include")
    target_link_libraries(adi_native_host_clap_fixture PRIVATE adi_warnings)
    set_target_properties(adi_native_host_clap_fixture PROPERTIES PREFIX "" SUFFIX ".clap")
    # The host loads a .clap as a bundle on macOS (Contents/MacOS/<name>), so
    # the fixture is built as one there; elsewhere the .clap is the file.
    set(_adi_native_host_clap "$<TARGET_FILE:adi_native_host_clap_fixture>")
    if(APPLE)
        set_target_properties(adi_native_host_clap_fixture PROPERTIES BUNDLE TRUE BUNDLE_EXTENSION clap)
        set(_adi_native_host_clap "$<TARGET_BUNDLE_DIR:adi_native_host_clap_fixture>")
    endif()

    add_executable(adi_native_plugin_host_tests tests/test_native_plugin_host.cpp)
    target_link_libraries(adi_native_plugin_host_tests PRIVATE adi_core adi_warnings)
    add_dependencies(adi_native_plugin_host_tests adi_native_host_clap_fixture)
    set_target_properties(adi_native_plugin_host_tests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/test-support")
    add_test(NAME adi_native_plugin_host_tests COMMAND "${Python3_EXECUTABLE}" -B -W error
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_native_plugin_host.py"
        "$<TARGET_FILE:adi_native_plugin_host_tests>" "${_adi_native_host_clap}")
    set_tests_properties(adi_native_plugin_host_tests PROPERTIES TIMEOUT 40)

    add_test(NAME adi_plugin_server_discovery_tests COMMAND "${Python3_EXECUTABLE}" -B -W error
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_plugin_server_discovery.py"
        "$<TARGET_FILE:adi_plugin_server_catalogue_tests>")
    set_tests_properties(adi_plugin_server_discovery_tests PROPERTIES TIMEOUT 60)
endif()

add_executable(adi_delay_compensation_tests tests/test_delay_compensation.cpp)
target_link_libraries(adi_delay_compensation_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_delay_compensation_tests COMMAND adi_delay_compensation_tests)

add_executable(adi_bypass_delay_tests tests/test_bypass_delay.cpp)
target_link_libraries(adi_bypass_delay_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_bypass_delay_tests COMMAND adi_bypass_delay_tests)

add_executable(adi_device_copy_tests tests/test_device_copy.cpp)
target_link_libraries(adi_device_copy_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_device_copy_tests COMMAND adi_device_copy_tests)

add_executable(adi_device_presets_tests tests/test_device_presets.cpp)
target_link_libraries(adi_device_presets_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_device_presets_tests COMMAND adi_device_presets_tests)

add_executable(adi_sample_slots_tests tests/test_sample_slots.cpp)
target_link_libraries(adi_sample_slots_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_sample_slots_tests COMMAND adi_sample_slots_tests)

add_executable(adi_midi_effects_tests tests/test_midi_effects.cpp)
target_link_libraries(adi_midi_effects_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_midi_effects_tests COMMAND adi_midi_effects_tests)

add_executable(adi_builtin_devices_tests tests/test_builtin_devices.cpp)
target_link_libraries(adi_builtin_devices_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_builtin_devices_tests COMMAND adi_builtin_devices_tests)
# DF-E37 (c): a built-in's saved values survive a range change.
add_executable(adi_builtin_value_tests tests/test_builtin_values.cpp)
target_link_libraries(adi_builtin_value_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_builtin_value_tests COMMAND adi_builtin_value_tests)

add_executable(adi_device_ops_tests tests/test_device_ops.cpp)
target_link_libraries(adi_device_ops_tests PRIVATE adi_core adi_warnings)
target_compile_definitions(adi_device_ops_tests PRIVATE
    ADI_CHAIN_COLOR_SCHEMA="${CMAKE_CURRENT_SOURCE_DIR}/docs/format/pending/device-chain-color-1.42.sql")
add_test(NAME adi_device_ops_tests COMMAND adi_device_ops_tests)

add_executable(adi_plan_tests tests/test_plan.cpp)
target_link_libraries(adi_plan_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_plan_tests COMMAND adi_plan_tests)

add_executable(adi_host_tests tests/test_host.cpp)
target_link_libraries(adi_host_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_host_tests COMMAND adi_host_tests)
add_executable(adi_transport_generation_tests tests/test_transport_generation.cpp)
target_link_libraries(adi_transport_generation_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_transport_generation_tests COMMAND adi_transport_generation_tests)

add_executable(adi_retap_tests tests/test_retap.cpp)
target_link_libraries(adi_retap_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_retap_tests COMMAND adi_retap_tests)

add_executable(adi_realize_tests tests/test_realize.cpp)
target_link_libraries(adi_realize_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_realize_tests COMMAND adi_realize_tests)

# ADR-0122: a real .adi, loaded, its devices resolved, played through the
# device contract at every block size. No JUCE, so it runs on all seven
# ABIs; the JUCE half (adi_play) only has to prove a device callback
# reaches it.
add_executable(adi_cue_monitor_tests tests/test_cue_monitor.cpp)
target_compile_definitions(adi_cue_monitor_tests PRIVATE ADI_TRACK_ROUTING_SCHEMA="${CMAKE_CURRENT_SOURCE_DIR}/docs/format/pending/track-routing-1.31.sql")
target_link_libraries(adi_cue_monitor_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_cue_monitor_tests COMMAND adi_cue_monitor_tests)

add_executable(adi_sample_preview_tests tests/test_sample_preview.cpp)
target_link_libraries(adi_sample_preview_tests PRIVATE adi_core adi_warnings Threads::Threads)
target_compile_definitions(adi_sample_preview_tests PRIVATE
    ADI_PREVIEW_DECODE_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/decode"
    ADI_PREVIEW_AAC_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/aac_import")
add_test(NAME adi_sample_preview_tests COMMAND adi_sample_preview_tests)

add_executable(adi_transport_settings_tests tests/test_transport_settings.cpp)
target_link_libraries(adi_transport_settings_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_transport_settings_tests COMMAND adi_transport_settings_tests)

# The metronome clicks on every beat through the window's document path.
add_executable(adi_metronome_clicks_tests tests/test_metronome_clicks.cpp)
target_link_libraries(adi_metronome_clicks_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_metronome_clicks_tests COMMAND adi_metronome_clicks_tests)

# F11 (SC-687): Auto Fades in Export, Freeze and Bounce as in playback.
add_executable(adi_auto_fade_renders_tests tests/test_auto_fade_renders.cpp)
target_link_libraries(adi_auto_fade_renders_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_auto_fade_renders_tests COMMAND adi_auto_fade_renders_tests)

# Songs with a slow device (a long delay of its own), through the window's document path.
add_executable(adi_slow_device_tests tests/test_slow_device.cpp)
target_link_libraries(adi_slow_device_tests PRIVATE adi_core adi_warnings)
set(_adi_slow_device_parts 512 129)
foreach(_part IN LISTS _adi_slow_device_parts)
    add_test(NAME adi_slow_device_tests_${_part}
        COMMAND adi_slow_device_tests --part ${_part} ${_adi_slow_device_parts})
    set_tests_properties(adi_slow_device_tests_${_part} PROPERTIES COST 70)
endforeach()

add_executable(adi_session_tests tests/test_session.cpp)
target_link_libraries(adi_session_tests PRIVATE adi_core adi_warnings)
target_compile_definitions(adi_session_tests PRIVATE ADI_TRACK_ROUTING_SCHEMA="${CMAKE_CURRENT_SOURCE_DIR}/docs/format/pending/track-routing-1.31.sql")
add_test(NAME adi_session_tests COMMAND adi_session_tests)
add_executable(adi_external_tempo_tests tests/test_external_tempo.cpp)
target_link_libraries(adi_external_tempo_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_external_tempo_tests COMMAND adi_external_tempo_tests)

add_executable(adi_transport_info_tests tests/test_transport_info.cpp)
target_link_libraries(adi_transport_info_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_transport_info_tests COMMAND adi_transport_info_tests)

add_executable(adi_analyser_taps_tests tests/test_analyser_taps.cpp)
target_link_libraries(adi_analyser_taps_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_analyser_taps_tests COMMAND adi_analyser_taps_tests)

# ADR-0163: the mixer strip in the graph.
add_executable(adi_strip_meter_tests tests/test_strip_meter.cpp)
target_link_libraries(adi_strip_meter_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_strip_meter_tests COMMAND adi_strip_meter_tests)

add_executable(adi_main_loudness_tests tests/test_main_loudness.cpp)
target_link_libraries(adi_main_loudness_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_main_loudness_tests COMMAND adi_main_loudness_tests)

add_executable(adi_split_pan_tests tests/test_split_pan.cpp)
target_link_libraries(adi_split_pan_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_split_pan_tests COMMAND adi_split_pan_tests)

add_executable(adi_mixer_tests tests/test_mixer.cpp)
target_link_libraries(adi_mixer_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_mixer_tests COMMAND adi_mixer_tests)
# 305 s healthy in a Debug MSVC build (main, 2 November 2026); CI's --timeout 600 is there to
# catch a HANG, and twice in one day a slow shared runner ran everything at half speed and
# tipped this suite over it (#350, #362). Twenty minutes still names a hang; it no longer
# fails healthy work.
set_tests_properties(adi_mixer_tests PROPERTIES TIMEOUT 1200)

# Keep the master console renders in their own suite: the combined mixer suite
# exceeded CI's per-test timeout under MSVC Debug.
# Both targets use the same fixtures and checks, with no shorter audio renders.
# The checked-iterator MSVC Debug job must fit each suite in ctest's existing
# timeout. These are the original group/send sweeps, with unchanged renders.
add_executable(adi_group_summing_tests tests/test_mixer.cpp)
target_compile_definitions(adi_group_summing_tests PRIVATE ADI_TEST_GROUP_SUMMING=1)
target_link_libraries(adi_group_summing_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_group_summing_tests COMMAND adi_group_summing_tests)

add_executable(adi_master_summing_tests tests/test_mixer.cpp)
target_compile_definitions(adi_master_summing_tests PRIVATE ADI_TEST_MASTER_SUMMING=1)
target_link_libraries(adi_master_summing_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_master_summing_tests COMMAND adi_master_summing_tests)

# ADR-0165: plug-in parameter automation, the engine side.
add_executable(adi_param_automation_tests tests/test_param_automation.cpp)
target_link_libraries(adi_param_automation_tests PRIVATE adi_core adi_warnings Threads::Threads)
add_test(NAME adi_param_automation_tests COMMAND adi_param_automation_tests)

add_executable(adi_graph_workers_tests tests/test_graph_workers.cpp)
target_link_libraries(adi_graph_workers_tests PRIVATE adi_core adi_warnings Threads::Threads)
add_test(NAME adi_graph_workers_tests COMMAND adi_graph_workers_tests)

add_executable(adi_graph_tests tests/test_graph.cpp)
target_link_libraries(adi_graph_tests PRIVATE adi_core adi_warnings)
find_package(Threads REQUIRED)   # ADR-0123: one test renders on a second thread
target_link_libraries(adi_graph_tests PRIVATE Threads::Threads)
add_test(NAME adi_graph_tests COMMAND adi_graph_tests)

# ADR-0124: broadcasts in, ops out; the CLAP path renders on a second thread.
add_executable(adi_param_ops_tests tests/test_param_ops.cpp)
target_link_libraries(adi_param_ops_tests PRIVATE adi_core adi_warnings Threads::Threads)
add_test(NAME adi_param_ops_tests COMMAND adi_param_ops_tests)

add_executable(adi_applied_batches_tests tests/test_applied_batches.cpp)
target_link_libraries(adi_applied_batches_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_applied_batches_tests COMMAND adi_applied_batches_tests)

add_executable(adi_param_live_replay_tests tests/test_param_live_replay.cpp)
target_link_libraries(adi_param_live_replay_tests PRIVATE adi_core adi_warnings Threads::Threads)
add_test(NAME adi_param_live_replay_tests COMMAND adi_param_live_replay_tests)

add_executable(adi_gesture_tests tests/test_gesture.cpp)
target_link_libraries(adi_gesture_tests PRIVATE adi_core adi_warnings Threads::Threads)
add_test(NAME adi_gesture_tests COMMAND adi_gesture_tests)

add_executable(adi_gesture_graph_tests tests/test_gesture_graph.cpp)
target_link_libraries(adi_gesture_graph_tests PRIVATE adi_core adi_warnings Threads::Threads)
add_test(NAME adi_gesture_graph_tests COMMAND adi_gesture_graph_tests)

add_executable(adi_gesture_playback_tests tests/test_gesture_playback.cpp)
target_link_libraries(adi_gesture_playback_tests PRIVATE adi_core adi_warnings Threads::Threads)
add_test(NAME adi_gesture_playback_tests COMMAND adi_gesture_playback_tests)

add_executable(adi_quiet_gesture_tests tests/test_quiet_gesture.cpp)
target_link_libraries(adi_quiet_gesture_tests PRIVATE adi_core adi_warnings Threads::Threads)
add_test(NAME adi_quiet_gesture_tests COMMAND adi_quiet_gesture_tests)

add_executable(adi_ui_param_capture_tests tests/test_ui_param_capture.cpp)
target_link_libraries(adi_ui_param_capture_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_ui_param_capture_tests COMMAND adi_ui_param_capture_tests)

add_executable(adi_track_role_tests tests/test_track_roles.cpp)
target_link_libraries(adi_track_role_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_track_role_tests COMMAND adi_track_role_tests)

add_executable(adi_snapshot_routing_ids_tests tests/test_snapshot_routing_ids.cpp)
target_link_libraries(adi_snapshot_routing_ids_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_snapshot_routing_ids_tests COMMAND adi_snapshot_routing_ids_tests)

add_executable(adi_snapshot_audio_tests tests/test_snapshot_audio.cpp)
target_link_libraries(adi_snapshot_audio_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_snapshot_audio_tests COMMAND adi_snapshot_audio_tests)

add_executable(adi_media_peaks_tests tests/test_media_peaks.cpp)
target_link_libraries(adi_media_peaks_tests PRIVATE adi_core adi_warnings)
target_compile_definitions(adi_media_peaks_tests PRIVATE ADI_AUDIO_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/decode")
add_test(NAME adi_media_peaks_tests COMMAND adi_media_peaks_tests)

add_executable(adi_return_send_tap_tests tests/test_return_send_tap.cpp)
target_link_libraries(adi_return_send_tap_tests PRIVATE adi_core adi_warnings)
target_compile_definitions(adi_return_send_tap_tests PRIVATE ADI_SCHEMA_HISTORY_DIR="${CMAKE_CURRENT_SOURCE_DIR}/docs/format/history")
add_test(NAME adi_return_send_tap_tests COMMAND adi_return_send_tap_tests)

add_executable(adi_engine_tests tests/test_engine.cpp)
target_link_libraries(adi_engine_tests PRIVATE adi_core adi_warnings)
find_package(Threads REQUIRED)

# ADR-0154: the plug-in panel's rule and the Parameter List's search.
add_executable(adi_panel_tests tests/test_panel.cpp)
target_link_libraries(adi_panel_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_panel_tests COMMAND adi_panel_tests)

# ADR-0149: where application data lives, and the plugin capabilities registry.
add_executable(adi_plugin_registry_tests tests/test_plugin_registry.cpp)
target_link_libraries(adi_plugin_registry_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_plugin_registry_tests COMMAND adi_plugin_registry_tests)

add_executable(adi_param_edits_tests tests/test_param_edits.cpp)
target_link_libraries(adi_param_edits_tests PRIVATE adi_core adi_warnings Threads::Threads)
add_test(NAME adi_param_edits_tests COMMAND adi_param_edits_tests)

target_link_libraries(adi_engine_tests PRIVATE Threads::Threads)
add_test(NAME adi_engine_tests COMMAND adi_engine_tests)

add_executable(adi_automation_snapshot_tests tests/test_automation_snapshot.cpp)
target_link_libraries(adi_automation_snapshot_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_automation_snapshot_tests COMMAND adi_automation_snapshot_tests)

add_executable(adi_clip_details_tests tests/test_clip_details.cpp)
target_link_libraries(adi_clip_details_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_clip_details_tests COMMAND adi_clip_details_tests)


add_executable(adi_scale_context_tests tests/test_scale_context.cpp)
target_link_libraries(adi_scale_context_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_scale_context_tests COMMAND adi_scale_context_tests)


add_executable(adi_scale_timeline_tests tests/test_scale_timeline.cpp)
target_link_libraries(adi_scale_timeline_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_scale_timeline_tests COMMAND adi_scale_timeline_tests)



add_executable(adi_scala_import_tests tests/test_scala_import.cpp)
target_link_libraries(adi_scala_import_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_scala_import_tests COMMAND adi_scala_import_tests)



add_executable(adi_tuning_ops_tests tests/test_tuning_ops.cpp)
target_link_libraries(adi_tuning_ops_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_tuning_ops_tests COMMAND adi_tuning_ops_tests)

# ADR-0201: the UI's project-state cell, message thread only.
add_executable(adi_project_view_tests tests/test_project_view.cpp)
target_link_libraries(adi_project_view_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_project_view_tests COMMAND adi_project_view_tests)

# A second binary rather than a second file in adi_tests: the projection has no
# dependency on the blob layer and testing it in isolation keeps that true. If
# textproj ever needs blob.hpp to build its tests, that is worth noticing.
add_executable(adi_tests_textproj tests/test_textproj.cpp)
target_link_libraries(adi_tests_textproj PRIVATE adi_core adi_warnings)
add_test(NAME adi_tests_textproj COMMAND adi_tests_textproj)

# The store adapter. A separate suite from adi_tests_textproj on purpose: that
# one proves the pure layer needs no database, and folding a suite that opens
# .adi files into it would quietly destroy the property it exists to show.
add_executable(adi_textproj_store_tests tests/test_textproj_store.cpp)
target_link_libraries(adi_textproj_store_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_textproj_store_tests COMMAND adi_textproj_store_tests)

# Large generated documents are only made on explicit request.
add_executable(adi_large_song EXCLUDE_FROM_ALL tools/large_song.cpp)
target_link_libraries(adi_large_song PRIVATE adi_core adi_warnings Threads::Threads)

# ADR-0102: headless synthetic callback timings; opt in for Release measurements.
# The proposal and measurement limits are recorded in collab/linux.md.
option(ADI_BUILD_BENCHMARKS "Build headless diagnostic benchmarks" OFF)
if(ADI_BUILD_BENCHMARKS)
    add_executable(adi_block_benchmark tools/benchmark_blocks.cpp tools/benchmark_playback.cpp)
    target_link_libraries(adi_block_benchmark PRIVATE adi_core adi_settings adi_warnings)
    add_executable(adi_edit_placement_measure tools/measure_edit_placement.cpp)
    target_link_libraries(adi_edit_placement_measure PRIVATE adi_core adi_warnings Threads::Threads)
endif()

# ---------------------------------------------------------------------------
# Fuzzing — optional, clang-only, OFF by default.
#
# StreamReader is the only thing in the tree that parses bytes it did not write,
# so it is the only thing that can be handed a hostile file. Four defects were
# found in it by hand (ADR-0023); this target exists to find the fifth.
#
# Off by default and gated on clang so that the MSVC build, and any default
# build anywhere, is completely unaffected by its existence.
#
#   cmake -S adi_daw -B build -DADI_BUILD_FUZZERS=ON
#   python3 adi_daw/tests/fuzz_seeds.py build/fuzz_corpus
#   ./build/adi_fuzz_blob build/fuzz_corpus -max_total_time=300
#
# Targets are discovered: every tests/fuzz_<x>.cpp becomes adi_fuzz_<x>, built
# against src/adi/<x>.cpp. `cmake --build ... --target adi_fuzzers` builds them
# all.
#
# blob.cpp is compiled INTO this target rather than linked from adi_core: a
# sanitised binary linking unsanitised objects still runs, but the uninstrumented
# half is invisible to the fuzzer, which is the half being tested. It also keeps
# SQLite out of a target that has no use for it.
# ---------------------------------------------------------------------------
option(ADI_BUILD_FUZZERS "Build libFuzzer targets (clang only)" OFF)

if(ADI_BUILD_FUZZERS)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        message(FATAL_ERROR
            "ADI_BUILD_FUZZERS needs clang; this compiler is "
            "${CMAKE_CXX_COMPILER_ID}. Configure a separate build directory "
            "with CXX=clang++, or leave the option off.")
    endif()

    # Apple's clang is a Clang, but Apple ship it without the libFuzzer runtime:
    # the failure is a link error naming libclang_rt.fuzzer_osx.a, an hour after
    # you would rather have been told. Say so at configure time instead.
    if(APPLE AND CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
        message(FATAL_ERROR
            "Apple clang does not ship a libFuzzer runtime "
            "(libclang_rt.fuzzer_osx.a is absent from the Xcode toolchain).\n"
            "Use Homebrew LLVM, which does:\n"
            "    brew install llvm lld\n"
            "    cmake -S adi_daw -B build-fuzz -DADI_BUILD_FUZZERS=ON \\\n"
            "      -DCMAKE_CXX_COMPILER=/opt/homebrew/opt/llvm/bin/clang++ \\\n"
            "      -DCMAKE_C_COMPILER=/opt/homebrew/opt/llvm/bin/clang\n"
            "Homebrew LLVM emits objects Apple's ld rejects "
            "('invalid r_symbolnum'), so lld is not optional there.")
    endif()

    set(ADI_FUZZ_FLAGS -fsanitize=fuzzer,address,undefined -fno-omit-frame-pointer)

    # Discovered, not listed. A hardcoded target list is a list that stops
    # covering the tree the moment someone adds to it -- which is exactly what
    # happened to the -Werror gate when textproj.cpp arrived.
    #
    # Each tests/fuzz_<x>.cpp is built against src/adi/<x>.cpp. Compiling the
    # subject INTO the target rather than linking adi_core keeps every
    # instrumented byte instrumented: a sanitised binary linking unsanitised
    # objects still runs, but the uninstrumented half is invisible to the
    # fuzzer, and that half is the part being tested.
    file(GLOB ADI_FUZZ_HARNESSES CONFIGURE_DEPENDS "tests/fuzz_*.cpp")
    if(NOT ADI_FUZZ_HARNESSES)
        message(FATAL_ERROR "ADI_BUILD_FUZZERS is ON but tests/fuzz_*.cpp found nothing")
    endif()

    add_custom_target(adi_fuzzers)

    foreach(harness ${ADI_FUZZ_HARNESSES})
        get_filename_component(stem "${harness}" NAME_WE)          # fuzz_blob
        string(REGEX REPLACE "^fuzz_" "" subject "${stem}")         # blob
        set(subject_src "${CMAKE_CURRENT_SOURCE_DIR}/src/adi/${subject}.cpp")
        if(NOT EXISTS "${subject_src}")
            message(FATAL_ERROR
                "${harness} has no subject: expected src/adi/${subject}.cpp. "
                "A fuzz harness is named after what it fuzzes.")
        endif()

        add_executable(adi_${stem} "${harness}" "${subject_src}")
        target_include_directories(adi_${stem} PRIVATE src)
        target_link_libraries(adi_${stem} PRIVATE adi_warnings)
        target_compile_options(adi_${stem} PRIVATE ${ADI_FUZZ_FLAGS})
        target_link_options(adi_${stem} PRIVATE ${ADI_FUZZ_FLAGS})
        add_dependencies(adi_fuzzers adi_${stem})
        message(STATUS "fuzz target: adi_${stem} over src/adi/${subject}.cpp")
    endforeach()

    # Regenerated on every build: the seeds are the shapes of defects we have
    # already seen, and a stale corpus is a fuzzer told to stop looking there.
    add_custom_command(TARGET adi_fuzz_blob POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E echo "generating fuzz seed corpus"
        COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/tests/fuzz_seeds.py"
                "$<TARGET_FILE_DIR:adi_fuzz_blob>/fuzz_corpus/blob"
        VERBATIM)
endif()

# ---------------------------------------------------------------------------
# JUCE — optional, OFF by default. Step 6 infrastructure (ADR-0048).
#
# ADR-0036 built the engine headless on purpose, and those tests are how the
# snapshot handoff is proved. So JUCE must never become a hard dependency of
# adi_core: with ADI_WITH_JUCE=OFF the whole tree, all ten suites and every
# validator build and pass with no JUCE present at all. That is the property
# this option exists to protect, and CI keeps JUCE-off required on every ABI.
#
#   bash adi_daw/tools/fetch_external.sh --with-juce
#   cmake -S adi_daw -B build-juce -DADI_WITH_JUCE=ON
#   ./build-juce/adi_audio_probe --block 8192
# ---------------------------------------------------------------------------
if(ADI_WITH_JUCE)
    set(ADI_JUCE_DIR "${ADI_THIRD_PARTY}/JUCE")
    if(NOT EXISTS "${ADI_JUCE_DIR}/CMakeLists.txt")
        message(FATAL_ERROR
            "ADI_WITH_JUCE=ON but third_party/JUCE is absent. It is pinned and\n"
            "fetched separately because it is ~800MB unshallowed and no default\n"
            "build needs it:\n"
            "    bash adi_daw/tools/fetch_external.sh --with-juce")
    endif()

    # WTS-02: send Debug assertions to the window suite's logger. JUCE object
    # layouts depend on this flag, so all targets in a configuration must agree.
    add_compile_definitions("$<$<CONFIG:Debug>:JUCE_LOG_ASSERTIONS=1>")
    add_subdirectory("${ADI_JUCE_DIR}" "${CMAKE_BINARY_DIR}/third_party/JUCE" EXCLUDE_FROM_ALL SYSTEM)
    target_compile_definitions(juce_audio_formats INTERFACE JUCE_USE_OGGVORBIS=0 JUCE_USE_OPUS=0)
    include(src/juce/wasapi_input_loss.cmake)

    target_link_libraries(adi_plugin_scanner PRIVATE juce::juce_audio_processors_headless)
    target_compile_definitions(adi_plugin_scanner PRIVATE
        ADI_SCAN_WITH_VST3=1 JUCE_STANDALONE_APPLICATION=1
        JUCE_USE_CURL=0 JUCE_WEB_BROWSER=0 JUCE_DISABLE_JUCE_VERSION_PRINTING=1
        JUCE_PLUGINHOST_VST3=1 JUCE_PLUGINHOST_VST=0 JUCE_PLUGINHOST_AU=0
        JUCE_PLUGINHOST_LV2=0 JUCE_PLUGINHOST_LADSPA=0 JUCE_PLUGINHOST_ARA=0)
    target_compile_definitions(adi_scan_self_test_tests PRIVATE ADI_EXPECT_SCAN_VST3=1)
    get_target_property(_adi_scan_incs juce::juce_audio_processors_headless INTERFACE_INCLUDE_DIRECTORIES)
    if(_adi_scan_incs)
        target_include_directories(adi_plugin_scanner SYSTEM PRIVATE ${_adi_scan_incs})
    endif()

    # --- adi_audio_probe ---------------------------------------------------
    # Opens an audio device at a requested block size, reports what it actually
    # got, and closes. No graph, no processing. It exists to prove the
    # dependency configures, links and RUNS on clang/arm64 and MSVC before step
    # 6 depends on it, and to answer ADR-0042's question empirically: what block
    # sizes will a real driver give us?
    juce_add_console_app(adi_audio_probe PRODUCT_NAME "adi_audio_probe")
    target_sources(adi_audio_probe PRIVATE src/juce/audio_probe.cpp)
    target_compile_features(adi_audio_probe PRIVATE cxx_std_20)

    target_compile_definitions(adi_audio_probe PRIVATE
        JUCE_STANDALONE_APPLICATION=1
        JUCE_USE_CURL=0
        JUCE_WEB_BROWSER=0
        JUCE_DISPLAY_SPLASH_SCREEN=0   # we take the AGPL grant, not the free tier

        # ADR-0041: VST3 is the only host format, and every other one is set to
        # 0 EXPLICITLY rather than left to a default. A format enabled by a
        # default is one somebody has to keep compiling, and the ADR says not
        # behind a flag and not for testing.
        #
        # JUCE 9.0.2 also ships LV2 and LADSPA hosts, which ADR-0041 does not
        # name. They are off here for the same reason and the ADR should list
        # them.
        JUCE_PLUGINHOST_VST3=1
        JUCE_PLUGINHOST_VST=0
        JUCE_PLUGINHOST_AU=0
        JUCE_PLUGINHOST_LV2=0
        JUCE_PLUGINHOST_LADSPA=0
        JUCE_PLUGINHOST_ARA=0)

    # --- adi_vst3_probe ----------------------------------------------------
    # VST3 hosting, in the one job that has a plugin SDK. It asserts what can
    # be asserted with NO PLUGIN INSTALLED -- that the format manager carries
    # VST3 and nothing else (ADR-0041), that a description that resolves to
    # nothing yields a MissingDevice rather than a null (ADR-0011) -- and
    # scans and instantiates only when a plugin is actually there.
    juce_add_console_app(adi_vst3_probe PRODUCT_NAME "adi_vst3_probe")
    add_dependencies(adi_vst3_probe adi_plugin_scanner)
    target_sources(adi_vst3_probe PRIVATE
        src/juce/vst3_probe.cpp
        tests/test_plugin_editor_juce.cpp
        src/juce/vst3_host.cpp src/juce/editor_host_component.cpp
        src/juce/vst3_events.cpp)
    target_compile_features(adi_vst3_probe PRIVATE cxx_std_20)
    target_compile_definitions(adi_vst3_probe PRIVATE
        JUCE_STANDALONE_APPLICATION=1
        # The probe pumps the message loop to observe a plugin reporting a
        # latency change, which JUCE delivers on that thread. Console app,
        # no UI, so a modal loop is the whole program rather than a hazard.
        JUCE_MODAL_LOOPS_PERMITTED=1
        JUCE_USE_CURL=0
        JUCE_WEB_BROWSER=0
        JUCE_DISPLAY_SPLASH_SCREEN=0
        JUCE_PLUGINHOST_VST3=1
        JUCE_PLUGINHOST_VST=0
        JUCE_PLUGINHOST_AU=0
        JUCE_PLUGINHOST_LV2=0
        JUCE_PLUGINHOST_LADSPA=0
        JUCE_PLUGINHOST_ARA=0)
    target_link_libraries(adi_vst3_probe PRIVATE
        adi_core
        juce::juce_audio_processors
        juce::juce_audio_utils)
    get_target_property(_adi_proc_incs juce::juce_audio_processors
                        INTERFACE_INCLUDE_DIRECTORIES)
    if(_adi_proc_incs)
        target_include_directories(adi_vst3_probe SYSTEM PRIVATE ${_adi_proc_incs})
    endif()

    # --- adi_test_vst3: a VST3 whose edit controller IS reachable (ADR-0100) --
    # Every MPE synth on the development machine hides its controller, so the
    # host's capability probe and MpeMidi's IMidiMapping parameter path had
    # never run. This fixture is one class that is both component and
    # controller. Built against Steinberg's MIT VST3 SDK -- the copy JUCE
    # carries -- and nothing else.
    #
    # WINDOWS AND macOS. This said "only on Windows for now: a macOS bundle
    # needs an Info.plist and bundle entry points nobody here can test", which
    # was true when it was written and stopped being true when mac came back
    # to a Mac. The Info.plist is tests/fixtures/Info.plist.in, the entry
    # points are `bundleEntry`/`bundleExit` at the bottom of the fixture, and
    # the test is `adi_play --list` finding all three variants in the built
    # bundle. Without this, the macOS half of the render CI job could only
    # ever have covered CLAP.
    #
    # And Linux, where CI has no JUCE leg: the bundle is
    # Contents/<machine>-linux/<name>.so, and the entry points are
    # ModuleEntry/ModuleExit. It is how the VST3 host is run end to end on a
    # Linux machine rather than only on CI's two.
    if(WIN32 OR APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
        set(_adi_vst3sdk
            "${ADI_THIRD_PARTY}/JUCE/modules/juce_audio_processors_headless/format_types/VST3_SDK")
        # The SDK's own interface-id definitions, compiled WITHOUT our warning
        # wall: they are Steinberg's, and a warning in them is not ours to fix.
        add_library(adi_test_vst3_sdk OBJECT
            "${_adi_vst3sdk}/pluginterfaces/base/coreiids.cpp"
            "${_adi_vst3sdk}/pluginterfaces/base/funknown.cpp"
            "${_adi_vst3sdk}/public.sdk/source/vst/vstinitiids.cpp")
        target_include_directories(adi_test_vst3_sdk SYSTEM PRIVATE "${_adi_vst3sdk}")
        target_compile_features(adi_test_vst3_sdk PRIVATE cxx_std_20)
        # Linked into a MODULE, so position-independent: the default already
        # on Windows and macOS, not on Linux.
        set_target_properties(adi_test_vst3_sdk PROPERTIES POSITION_INDEPENDENT_CODE ON)

        add_library(adi_test_vst3 MODULE
            tests/fixtures/vst3_expression_synth.cpp
            $<TARGET_OBJECTS:adi_test_vst3_sdk>)
        target_include_directories(adi_test_vst3 SYSTEM PRIVATE "${_adi_vst3sdk}")
        target_compile_features(adi_test_vst3 PRIVATE cxx_std_20)
        # ole32 is for FUID's CoCreateGuid on Windows; the same code path uses
        # CFUUIDCreate on macOS, which is CoreFoundation.
        if(WIN32)
            target_link_libraries(adi_test_vst3 PRIVATE adi_warnings ole32)
        elseif(APPLE)
            target_link_libraries(adi_test_vst3 PRIVATE adi_warnings
                                  "-framework CoreFoundation")
        else()
            target_link_libraries(adi_test_vst3 PRIVATE adi_warnings)
        endif()
        set(ADI_FIXTURE_NAME "ADI Expression Test")
        set(_adi_fixture
            "${CMAKE_CURRENT_BINARY_DIR}/fixtures/${ADI_FIXTURE_NAME}.vst3")

        # The binary is built apart from its bundle: a file and a directory
        # cannot both be called "ADI Expression Test.vst3" in one folder.
        #
        # The two platforms put the binary in different places inside the
        # bundle and only one of them wants the .vst3 suffix ON THE BINARY --
        # on macOS the suffix belongs to the bundle directory and the
        # executable inside it is named by CFBundleExecutable, with no
        # extension at all.
        if(WIN32)
            set_target_properties(adi_test_vst3 PROPERTIES
                PREFIX "" SUFFIX ".vst3" OUTPUT_NAME "${ADI_FIXTURE_NAME}"
                LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/fixture_dll")
            add_custom_command(TARGET adi_test_vst3 POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E make_directory
                        "${_adi_fixture}/Contents/x86_64-win"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "$<TARGET_FILE:adi_test_vst3>"
                        "${_adi_fixture}/Contents/x86_64-win/")
        elseif(NOT APPLE)
            set_target_properties(adi_test_vst3 PROPERTIES
                PREFIX "" SUFFIX ".so" OUTPUT_NAME "${ADI_FIXTURE_NAME}"
                LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/fixture_dll")
            add_custom_command(TARGET adi_test_vst3 POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E make_directory
                        "${_adi_fixture}/Contents/${CMAKE_SYSTEM_PROCESSOR}-linux"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "$<TARGET_FILE:adi_test_vst3>"
                        "${_adi_fixture}/Contents/${CMAKE_SYSTEM_PROCESSOR}-linux/")
        else()
            configure_file(tests/fixtures/Info.plist.in
                           "${CMAKE_CURRENT_BINARY_DIR}/fixtures/Info.plist" @ONLY)
            set_target_properties(adi_test_vst3 PROPERTIES
                PREFIX "" SUFFIX "" OUTPUT_NAME "${ADI_FIXTURE_NAME}"
                LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/fixture_dll")
            # STRIP THE EXTENDED ATTRIBUTES, THEN AD-HOC SIGN. Both are
            # required on macOS and neither is optional folklore.
            #
            # A bundle built inside an iCloud-synced folder (this repository
            # lives under ~/Documents) inherits `com.apple.provenance` and
            # `com.apple.fileprovider.*`, and Gatekeeper then refuses to load
            # it with "is damaged and can't be opened. You should move it to
            # the Trash" -- one modal dialog PER SCAN ATTEMPT. The dylib is
            # fine; macOS simply will not open an unsigned bundle carrying
            # provenance it cannot account for.
            #
            # `codesign --sign -` is an ad-hoc signature: no certificate, no
            # identity, nothing to configure, and enough for a locally built
            # test fixture to load. It is NOT a substitute for real signing
            # when something ships.
            #
            # `|| true` on both: a machine without `xattr` or `codesign`
            # still gets a working build, and the failure mode there is the
            # one we already understand rather than a build that stops.
            add_custom_command(TARGET adi_test_vst3 POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E make_directory
                        "${_adi_fixture}/Contents/MacOS"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "${CMAKE_CURRENT_BINARY_DIR}/fixtures/Info.plist"
                        "${_adi_fixture}/Contents/Info.plist"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "$<TARGET_FILE:adi_test_vst3>"
                        "${_adi_fixture}/Contents/MacOS/"
                COMMAND xattr -cr "${_adi_fixture}" || true
                COMMAND codesign --force --deep --sign - "${_adi_fixture}" || true)
        endif()
        add_dependencies(adi_vst3_probe adi_test_vst3)
        target_compile_definitions(adi_vst3_probe PRIVATE ADI_TEST_VST3="${_adi_fixture}")

        juce_add_console_app(adi_vst3_key_tests PRODUCT_NAME "adi_vst3_key_tests")
        target_sources(adi_vst3_key_tests PRIVATE tests/test_vst3_key.cpp
            tests/test_plugin_editor_juce.cpp
            src/juce/vst3_host.cpp src/juce/editor_host_component.cpp src/juce/vst3_events.cpp)
        target_link_libraries(adi_vst3_key_tests PRIVATE adi_core juce::juce_audio_processors)
        target_include_directories(adi_vst3_key_tests SYSTEM PRIVATE ${_adi_proc_incs})
        target_compile_definitions(adi_vst3_key_tests PRIVATE
            ADI_SCAN_HELPER="$<TARGET_FILE:adi_plugin_scanner>" ADI_TEST_VST3="${_adi_fixture}"
            ADI_TEST_VST3_MODULE="$<TARGET_FILE:adi_test_vst3>"
            JUCE_STANDALONE_APPLICATION=1 JUCE_USE_CURL=0 JUCE_WEB_BROWSER=0
            JUCE_DISABLE_JUCE_VERSION_PRINTING=1 JUCE_PLUGINHOST_VST3=1 JUCE_PLUGINHOST_VST=0
            JUCE_PLUGINHOST_AU=0 JUCE_PLUGINHOST_LV2=0 JUCE_PLUGINHOST_LADSPA=0 JUCE_PLUGINHOST_ARA=0)
        target_compile_definitions(adi_vst3_key_tests PRIVATE
            ADI_TRACK_ROUTING_SCHEMA="${CMAKE_CURRENT_SOURCE_DIR}/docs/format/pending/track-routing-1.31.sql")
        if(TARGET adi_native_host_clap_fixture)
            target_compile_definitions(adi_vst3_key_tests PRIVATE ADI_OUTPUT_CLAP="${_adi_native_host_clap}")
            add_dependencies(adi_vst3_key_tests adi_native_host_clap_fixture)
        endif()
        add_dependencies(adi_vst3_key_tests adi_plugin_scanner adi_test_vst3)
        add_test(NAME adi_vst3_key_tests COMMAND adi_vst3_key_tests)

        add_executable(adi_vst3_scanner_tests tests/test_vst3_scanner.cpp)
        target_link_libraries(adi_vst3_scanner_tests PRIVATE adi_core juce::juce_audio_processors_headless)
        target_compile_definitions(adi_vst3_scanner_tests PRIVATE
            ADI_SCAN_HELPER="$<TARGET_FILE:adi_plugin_scanner>" ADI_TEST_VST3="${_adi_fixture}"
            JUCE_STANDALONE_APPLICATION=1 JUCE_USE_CURL=0 JUCE_WEB_BROWSER=0
            JUCE_DISABLE_JUCE_VERSION_PRINTING=1 JUCE_PLUGINHOST_VST3=1 JUCE_PLUGINHOST_VST=0
            JUCE_PLUGINHOST_AU=0 JUCE_PLUGINHOST_LV2=0 JUCE_PLUGINHOST_LADSPA=0 JUCE_PLUGINHOST_ARA=0)
        target_include_directories(adi_vst3_scanner_tests SYSTEM PRIVATE ${_adi_scan_incs})
        add_dependencies(adi_vst3_scanner_tests adi_plugin_scanner adi_test_vst3)
        add_test(NAME adi_vst3_scanner_tests COMMAND adi_vst3_scanner_tests)
        if(WIN32)
            # DEV-25's Windows path aliases and actual PE size/time replacement.
            # No installed plug-ins or audio driver; every candidate is owned.
            add_executable(adi_scanner_case_sequence_tests tests/test_scanner_case_sequence.cpp)
            target_link_libraries(adi_scanner_case_sequence_tests PRIVATE adi_core juce::juce_audio_processors_headless)
            get_target_property(_adi_scanner_case_defs adi_vst3_scanner_tests COMPILE_DEFINITIONS)
            target_compile_definitions(adi_scanner_case_sequence_tests PRIVATE ${_adi_scanner_case_defs}
                ADI_SCAN_MODULE="$<TARGET_FILE:adi_test_vst3>")
            target_include_directories(adi_scanner_case_sequence_tests SYSTEM PRIVATE ${_adi_scan_incs})
            add_dependencies(adi_scanner_case_sequence_tests adi_plugin_scanner adi_test_vst3)
            add_test(NAME adi_scanner_case_sequence_tests COMMAND adi_scanner_case_sequence_tests)
            set_tests_properties(adi_scanner_case_sequence_tests PROPERTIES TIMEOUT 45)
        endif()
    endif()

    # adi_core carries device_core.cpp and, through its PUBLIC include dir, the
    # engine seam. Linking it rather than recompiling the source means the probe
    # exercises exactly the DeviceCore that ships and that the ABI suites test.
    # ADR-0122: a project through a real device -- the session's proof by ear.
    # Links both hosts: VST3 through JUCE, CLAP through ours. The fixture VST3
    # is reachable with --fixture on Windows and macOS, the two platforms it
    # is built on.
    juce_add_console_app(adi_play PRODUCT_NAME "adi_play")
    add_dependencies(adi_play adi_plugin_scanner)
    target_sources(adi_play PRIVATE
        src/juce/play.cpp
        src/juce/juce_device_loader.cpp
        src/juce/vst3_host.cpp src/juce/editor_host_component.cpp
        src/juce/vst3_events.cpp)
    target_compile_features(adi_play PRIVATE cxx_std_20)
    target_compile_definitions(adi_play PRIVATE
        JUCE_STANDALONE_APPLICATION=1
        JUCE_MODAL_LOOPS_PERMITTED=1
        JUCE_USE_CURL=0
        JUCE_WEB_BROWSER=0
        JUCE_DISPLAY_SPLASH_SCREEN=0
        JUCE_PLUGINHOST_VST3=1
        JUCE_PLUGINHOST_VST=0
        JUCE_PLUGINHOST_AU=0
        JUCE_PLUGINHOST_LV2=0
        JUCE_PLUGINHOST_LADSPA=0
        JUCE_PLUGINHOST_ARA=0)
    target_link_libraries(adi_play PRIVATE
        adi_core
        adi_settings
        juce::juce_audio_processors
        juce::juce_audio_utils
        juce::juce_audio_devices)
    if(_adi_proc_incs)
        target_include_directories(adi_play SYSTEM PRIVATE ${_adi_proc_incs})
    endif()
    # Compile the real player into its channel regression test, with its CLI
    # entry point renamed by the test; never open a hardware driver.
    juce_add_console_app(adi_play_render_tests PRODUCT_NAME "adi_play_render_tests")
    add_dependencies(adi_play_render_tests adi_plugin_scanner)
    target_sources(adi_play_render_tests PRIVATE tests/test_play_render.cpp
        src/juce/juce_device_loader.cpp src/juce/vst3_host.cpp src/juce/editor_host_component.cpp src/juce/vst3_events.cpp)
    target_compile_features(adi_play_render_tests PRIVATE cxx_std_20)
    get_target_property(_adi_play_defs adi_play COMPILE_DEFINITIONS)
    target_compile_definitions(adi_play_render_tests PRIVATE ${_adi_play_defs})
    target_link_libraries(adi_play_render_tests PRIVATE adi_core adi_settings
        juce::juce_audio_processors juce::juce_audio_utils juce::juce_audio_devices)
    if(_adi_proc_incs)
        target_include_directories(adi_play_render_tests SYSTEM PRIVATE ${_adi_proc_incs})
    endif()
    add_test(NAME adi_play_render_tests COMMAND adi_play_render_tests)
    if(TARGET adi_test_vst3)
        add_dependencies(adi_play adi_test_vst3)
        target_compile_definitions(adi_play PRIVATE ADI_TEST_VST3="${_adi_fixture}")
        add_dependencies(adi_play_render_tests adi_test_vst3 adi_scan_cache_tests)
        target_compile_definitions(adi_play_render_tests PRIVATE
            ADI_CATALOGUE_FIXTURE="${_adi_fixture}"
            ADI_DISCOVERY_TEST_HELPER="$<TARGET_FILE:adi_scan_cache_tests>"
            ADI_CATALOGUE_SCANNER="$<TARGET_FILE:adi_plugin_scanner>")
        add_dependencies(adi_play_render_tests adi_catalogue_clap_fixture)
        target_compile_definitions(adi_play_render_tests PRIVATE ADI_CATALOGUE_CLAP="$<TARGET_FILE:adi_catalogue_clap_fixture>")
    endif()

    target_link_libraries(adi_audio_probe PRIVATE
        adi_core
        juce::juce_audio_devices
        juce::juce_audio_utils)

    # JUCE's own headers do not survive this tree's warning wall, and they are
    # not ours to fix. SYSTEM on add_subdirectory covers its sources; this
    # covers its headers where we include them.
    get_target_property(_adi_juce_incs juce::juce_audio_devices
                        INTERFACE_INCLUDE_DIRECTORIES)
    if(_adi_juce_incs)
        target_include_directories(adi_audio_probe SYSTEM PRIVATE ${_adi_juce_incs})
    endif()

    # ADR-0137: ASIO on Windows. JUCE 9 bundles the three ASIO SDK headers
    # (modules/juce_audio_devices/native/asio), dual-licensed by Steinberg
    # since October 2025 as its ASIO licence OR GPL-3.0; we take GPL-3.0,
    # which OPEN_SOURCE_POLICY.md authorises. Nothing is fetched. The targets
    # that open devices get it; the audio probe fails on Windows without it.
    if(WIN32)
        target_compile_definitions(adi_audio_probe PRIVATE JUCE_ASIO=1)
        target_compile_definitions(adi_play PRIVATE JUCE_ASIO=1)
    endif()

    # JUCE supplies module translation units through its link interfaces. Keep
    # our strict warning policy on our sources, as the scanner already does,
    # rather than applying it to those third-party module implementations.
    set(_adi_juce_owned_sources)
    foreach(_adi_juce_target IN ITEMS adi_vst3_probe adi_vst3_scanner_tests adi_vst3_key_tests adi_scanner_case_sequence_tests
                                    adi_play adi_play_render_tests adi_audio_probe)
        if(TARGET ${_adi_juce_target})
            get_target_property(_adi_juce_sources ${_adi_juce_target} SOURCES)
            foreach(_adi_juce_source IN LISTS _adi_juce_sources)
                if(_adi_juce_source MATCHES "^(src|tests)/")
                    list(APPEND _adi_juce_owned_sources "${_adi_juce_source}")
                endif()
            endforeach()
        endif()
    endforeach()
    list(REMOVE_DUPLICATES _adi_juce_owned_sources)
    set_source_files_properties(${_adi_juce_owned_sources} PROPERTIES
        COMPILE_OPTIONS "$<TARGET_PROPERTY:adi_warnings,INTERFACE_COMPILE_OPTIONS>")

    message(STATUS "adi: JUCE enabled (${ADI_JUCE_DIR})")
endif()

add_executable(adi_wav_file_tests tests/test_wav_file.cpp)
target_link_libraries(adi_wav_file_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_wav_file_tests COMMAND adi_wav_file_tests)

add_executable(adi_play_quantize_tests tests/test_play_quantize.cpp)
target_link_libraries(adi_play_quantize_tests PRIVATE adi_core adi_warnings Threads::Threads)
add_test(NAME adi_play_quantize_tests COMMAND adi_play_quantize_tests)

target_sources(adi_core PRIVATE src/adi/engine/launch_data.cpp)
add_executable(adi_launch_data_tests tests/test_launch_data.cpp)
target_link_libraries(adi_launch_data_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_launch_data_tests COMMAND adi_launch_data_tests)

target_sources(adi_core PRIVATE
    src/adi/recording_slot_commands.cpp
    src/adi/session_ops.cpp
    src/adi/session_performance_capture.cpp
    src/adi/engine/capture_scene.cpp
    src/adi/engine/clip_update_rate.cpp
    src/adi/engine/launch_ops.cpp
    src/adi/engine/launch_store.cpp
    src/adi/engine/launch_quantize.cpp
    src/adi/engine/launcher.cpp
    src/adi/engine/launch_audio.cpp
    src/adi/engine/launch_audio_runtime.cpp
    src/adi/engine/launch_gain_edits.cpp
    src/adi/engine/launch_paged_audio.cpp
    src/adi/engine/launch_follow_playback.cpp
    src/adi/engine/launch_capture.cpp
    src/adi/engine/launch_midi.cpp
    src/adi/engine/slot_recording.cpp)
foreach(_adi_launch_suite IN ITEMS
        launch_ops launch_store launch_quantize launch_gestures launcher launch_audio launch_audio_runtime
        launch_follow_playback launch_capture launch_gain_runtime launch_midi
        slot_recording slot_recording_commit clip_update_rate)
    add_executable(adi_${_adi_launch_suite}_tests tests/test_${_adi_launch_suite}.cpp)
    target_link_libraries(adi_${_adi_launch_suite}_tests PRIVATE adi_core adi_warnings)
    add_test(NAME adi_${_adi_launch_suite}_tests COMMAND adi_${_adi_launch_suite}_tests)
endforeach()
target_link_libraries(adi_clip_update_rate_tests PRIVATE adi_settings)
target_link_libraries(adi_launcher_tests PRIVATE Threads::Threads)
add_executable(adi_session_arrangement_isolation_tests tests/test_session_arrangement_isolation.cpp)
target_link_libraries(adi_session_arrangement_isolation_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_session_arrangement_isolation_tests COMMAND adi_session_arrangement_isolation_tests)
add_executable(adi_session_ops_tests tests/test_session_ops.cpp)
target_link_libraries(adi_session_ops_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_session_ops_tests COMMAND adi_session_ops_tests)
add_executable(adi_session_launch_persisted_tests tests/test_session_launch_persisted.cpp)
target_link_libraries(adi_session_launch_persisted_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_session_launch_persisted_tests COMMAND adi_session_launch_persisted_tests)
add_executable(adi_session_performance_graph_tests tests/test_session_performance_graph.cpp)
target_link_libraries(adi_session_performance_graph_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_session_performance_graph_tests COMMAND adi_session_performance_graph_tests)
add_executable(adi_capture_scene_tests tests/test_capture_scene.cpp)
target_link_libraries(adi_capture_scene_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_capture_scene_tests COMMAND adi_capture_scene_tests)
add_executable(adi_session_performance_capture_tests tests/test_session_performance_capture.cpp)
target_link_libraries(adi_session_performance_capture_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_session_performance_capture_tests COMMAND adi_session_performance_capture_tests)
add_executable(adi_session_scene_clock_tests tests/test_session_scene_clock.cpp)
target_link_libraries(adi_session_scene_clock_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_session_scene_clock_tests COMMAND adi_session_scene_clock_tests)
add_executable(adi_session_warp_integration_tests tests/test_session_warp_integration.cpp)
target_link_libraries(adi_session_warp_integration_tests PRIVATE adi_core adi_warnings)
set(_adi_session_warp_integration_parts launch tempo follow legato)
foreach(_part IN LISTS _adi_session_warp_integration_parts)
    add_test(NAME adi_session_warp_integration_tests_${_part}
        COMMAND adi_session_warp_integration_tests --part ${_part} ${_adi_session_warp_integration_parts})
    set_tests_properties(adi_session_warp_integration_tests_${_part} PROPERTIES COST 77)
endforeach()
add_executable(adi_session_r3_worker_tests tests/test_session_r3_worker.cpp)
target_link_libraries(adi_session_r3_worker_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_session_r3_worker_tests COMMAND adi_session_r3_worker_tests)
add_executable(adi_session_warp_overlay_delay_tests tests/test_session_warp_overlay_delay.cpp)
target_link_libraries(adi_session_warp_overlay_delay_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_session_warp_overlay_delay_tests COMMAND adi_session_warp_overlay_delay_tests)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_compile_definitions(adi_launch_audio_tests PRIVATE ADI_TEST_LAUNCH_WRAP_LOCKS=1)
    target_link_options(adi_launch_audio_tests PRIVATE
        -Wl,--wrap=pthread_mutex_lock -Wl,--wrap=pthread_mutex_trylock)
endif()

add_executable(adi_media_hash_tests tests/test_media_hash.cpp)
target_link_libraries(adi_media_hash_tests PRIVATE adi_core adi_warnings Threads::Threads)
target_compile_definitions(adi_media_hash_tests PRIVATE
    ADI_BLAKE3_VECTORS="${ADI_THIRD_PARTY}/BLAKE3/test_vectors/test_vectors.json")
add_test(NAME adi_media_hash_tests COMMAND adi_media_hash_tests)

add_executable(adi_zip_writer_tests tests/test_zip_writer.cpp)
target_link_libraries(adi_zip_writer_tests PRIVATE adi_core adi_warnings adi_miniz Threads::Threads)
add_test(NAME adi_zip_writer_tests COMMAND adi_zip_writer_tests)

# linux/collect-export: only this assignment's sources and test targets.
target_sources(adi_core PRIVATE src/adi/media/media_ops.cpp src/adi/media/collect_export.cpp src/adi/media/peaks.cpp src/adi/media/analysis_cache.cpp)
add_executable(adi_analysis_cache_tests tests/test_analysis_cache.cpp)
target_link_libraries(adi_analysis_cache_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_analysis_cache_tests COMMAND adi_analysis_cache_tests)
add_executable(adi_analysis_cache_trim_tests tests/test_analysis_cache_trim.cpp)
target_link_libraries(adi_analysis_cache_trim_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_analysis_cache_trim_tests COMMAND adi_analysis_cache_trim_tests)

target_sources(adi_core PRIVATE
    src/adi/audio/pitch_analysis.cpp src/adi/audio/pitch_edit.cpp
    src/adi/audio/pitch_render.cpp src/adi/audio/pitch_audition.cpp
    src/adi/audio/pitch_compare.cpp
    src/adi/audio/pitch_segments.cpp src/adi/audio/pitch_commands.cpp
    src/adi/media/clip_pitch.cpp src/adi/media/clip_pitch_render.cpp
    src/adi/pitch_edit_store.cpp src/adi/pitch_midi.cpp src/adi/pitch_midi_smf.cpp src/adi/pitch_clip_scale.cpp
    src/adi/pitch_geometry_commands.cpp src/adi/pitch_scale_timeline.cpp src/adi/pitch_flatten.cpp
    src/adi/pitch_reanalysis.cpp)
if(WIN32)
    target_link_libraries(adi_core PRIVATE advapi32)
endif()
add_executable(adi_pitch_analysis_tests tests/test_pitch_analysis.cpp)
target_link_libraries(adi_pitch_analysis_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_pitch_analysis_tests COMMAND adi_pitch_analysis_tests)
add_executable(adi_clip_pitch_tests tests/test_clip_pitch.cpp)
target_link_libraries(adi_clip_pitch_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_clip_pitch_tests COMMAND adi_clip_pitch_tests)
add_executable(adi_pitch_edit_tests tests/test_pitch_edit.cpp)
target_link_libraries(adi_pitch_edit_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_pitch_edit_tests COMMAND adi_pitch_edit_tests)
add_executable(adi_pitch_render_tests tests/test_pitch_render.cpp)
target_link_libraries(adi_pitch_render_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_pitch_render_tests COMMAND adi_pitch_render_tests)

set(ADI_PITCH_STAGED_SCHEMA "${CMAKE_CURRENT_SOURCE_DIR}/docs/format/pending/clip-pitch-edits-1.27.sql")
target_compile_definitions(adi_textproj_store_tests PRIVATE ADI_PITCH_SCHEMA_PATH="${ADI_PITCH_STAGED_SCHEMA}")
add_executable(adi_pitch_edit_store_tests tests/test_pitch_edit_store.cpp)
target_link_libraries(adi_pitch_edit_store_tests PRIVATE adi_core adi_warnings)
target_compile_definitions(adi_pitch_edit_store_tests PRIVATE ADI_PITCH_SCHEMA_PATH="${ADI_PITCH_STAGED_SCHEMA}")
add_test(NAME adi_pitch_edit_store_tests COMMAND adi_pitch_edit_store_tests)
add_executable(adi_pitch_clip_image_tests tests/test_pitch_clip_image.cpp)
target_link_libraries(adi_pitch_clip_image_tests PRIVATE adi_core adi_warnings)
target_compile_definitions(adi_pitch_clip_image_tests PRIVATE ADI_PITCH_STAGED_SCHEMA="${ADI_PITCH_STAGED_SCHEMA}")
add_test(NAME adi_pitch_clip_image_tests COMMAND adi_pitch_clip_image_tests)
add_executable(adi_clip_pitch_render_tests tests/test_clip_pitch_render.cpp)
target_link_libraries(adi_clip_pitch_render_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_clip_pitch_render_tests COMMAND adi_clip_pitch_render_tests)
add_executable(adi_pitch_playback_tests tests/test_pitch_playback.cpp)
target_link_libraries(adi_pitch_playback_tests PRIVATE adi_core adi_warnings)
target_compile_definitions(adi_pitch_playback_tests PRIVATE ADI_PITCH_STAGED_SCHEMA="${ADI_PITCH_STAGED_SCHEMA}")
add_test(NAME adi_pitch_playback_tests COMMAND adi_pitch_playback_tests)
add_executable(adi_pitch_compare_tests tests/test_pitch_compare.cpp)
target_link_libraries(adi_pitch_compare_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_pitch_compare_tests COMMAND adi_pitch_compare_tests)
add_executable(adi_pitch_midi_tests tests/test_pitch_midi.cpp)
target_link_libraries(adi_pitch_midi_tests PRIVATE adi_core adi_warnings)
target_compile_definitions(adi_pitch_midi_tests PRIVATE ADI_PITCH_SCHEMA_PATH="${ADI_PITCH_STAGED_SCHEMA}")
add_test(NAME adi_pitch_midi_tests COMMAND adi_pitch_midi_tests)
add_executable(adi_pitch_native_bend_tests tests/test_pitch_native_bend.cpp)
target_link_libraries(adi_pitch_native_bend_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_pitch_native_bend_tests COMMAND adi_pitch_native_bend_tests)
add_executable(adi_pitch_midi_smf_tests tests/test_pitch_midi_smf.cpp)
target_link_libraries(adi_pitch_midi_smf_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_pitch_midi_smf_tests COMMAND adi_pitch_midi_smf_tests)
add_executable(adi_pitch_segments_tests tests/test_pitch_segments.cpp)
target_link_libraries(adi_pitch_segments_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_pitch_segments_tests COMMAND adi_pitch_segments_tests)
add_executable(adi_pitch_commands_tests tests/test_pitch_commands.cpp)
target_link_libraries(adi_pitch_commands_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_pitch_commands_tests COMMAND adi_pitch_commands_tests)
add_executable(adi_pitch_geometry_commands_tests tests/test_pitch_geometry_commands.cpp)
target_link_libraries(adi_pitch_geometry_commands_tests PRIVATE adi_core adi_warnings)
target_compile_definitions(adi_pitch_geometry_commands_tests PRIVATE ADI_PITCH_SCHEMA_PATH="${ADI_PITCH_STAGED_SCHEMA}")
add_test(NAME adi_pitch_geometry_commands_tests COMMAND adi_pitch_geometry_commands_tests)
add_executable(adi_pitch_flatten_tests tests/test_pitch_flatten.cpp)
target_link_libraries(adi_pitch_flatten_tests PRIVATE adi_core adi_warnings)
target_compile_definitions(adi_pitch_flatten_tests PRIVATE ADI_PITCH_SCHEMA_PATH="${ADI_PITCH_STAGED_SCHEMA}")
add_test(NAME adi_pitch_flatten_tests COMMAND adi_pitch_flatten_tests)
add_executable(adi_pitch_clip_scale_tests tests/test_pitch_clip_scale.cpp)
target_link_libraries(adi_pitch_clip_scale_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_pitch_clip_scale_tests COMMAND adi_pitch_clip_scale_tests)
add_executable(adi_pitch_scale_timeline_tests tests/test_pitch_scale_timeline.cpp)
target_link_libraries(adi_pitch_scale_timeline_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_pitch_scale_timeline_tests COMMAND adi_pitch_scale_timeline_tests)
add_executable(adi_pitch_audition_tests tests/test_pitch_audition.cpp)
target_link_libraries(adi_pitch_audition_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_pitch_audition_tests COMMAND adi_pitch_audition_tests)
add_executable(adi_pitch_reanalysis_tests tests/test_pitch_reanalysis.cpp)
target_link_libraries(adi_pitch_reanalysis_tests PRIVATE adi_core adi_warnings)
target_compile_definitions(adi_pitch_reanalysis_tests PRIVATE ADI_PITCH_SCHEMA_PATH="${ADI_PITCH_STAGED_SCHEMA}")
add_test(NAME adi_pitch_reanalysis_tests COMMAND adi_pitch_reanalysis_tests)

add_executable(adi_media_ops_tests tests/test_media_ops.cpp)
target_compile_definitions(adi_media_ops_tests PRIVATE
    ADI_DECODE_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/decode")
target_link_libraries(adi_media_ops_tests PRIVATE adi_core adi_warnings)
if(WIN32)
    # SC-388: the suite proves a long path imports, so it carries the program's long-path mark too.
    target_sources(adi_media_ops_tests PRIVATE src/juce/long_paths.manifest)
endif()
add_test(NAME adi_media_ops_tests COMMAND adi_media_ops_tests)
add_executable(adi_collect_export_tests tests/test_collect_export.cpp)
target_link_libraries(adi_collect_export_tests PRIVATE adi_core adi_warnings adi_miniz)
add_dependencies(adi_collect_export_tests adi_tool)
target_compile_definitions(adi_collect_export_tests PRIVATE ADI_TOOL_PATH="$<TARGET_FILE:adi_tool>")
add_test(NAME adi_collect_export_tests COMMAND adi_collect_export_tests)

# No-clobber publication platform boundary.
target_sources(adi_core PRIVATE src/adi/media/publish_file.cpp)

# ADR-0147: app-scoped library index, independent from the .adi schema.
if(NOT EXISTS "${ADI_THIRD_PARTY}/utf8proc/utf8proc.c")
    message(FATAL_ERROR "Missing utf8proc; run tools/fetch_external.sh --build-only")
endif()
add_library(adi_utf8proc STATIC "${ADI_THIRD_PARTY}/utf8proc/utf8proc.c")
target_include_directories(adi_utf8proc SYSTEM PUBLIC "${ADI_THIRD_PARTY}/utf8proc")
target_compile_definitions(adi_utf8proc PUBLIC UTF8PROC_STATIC)

# TM-MD-04: static read-only sample tag parser, with its pinned header-only
# dependency. ADI already builds miniz, including the inflate calls used for
# compressed ID3 frames, so the metadata parser needs no system zlib.
set(_adi_taglib "${ADI_THIRD_PARTY}/taglib")
if(NOT EXISTS "${_adi_taglib}/CMakeLists.txt" OR
   NOT EXISTS "${_adi_taglib}/3rdparty/utfcpp/source/utf8.h")
    message(FATAL_ERROR "Missing TagLib or its UTF8-CPP submodule; run tools/fetch_external.sh --build-only")
endif()
function(adi_add_taglib)
    set(BUILD_SHARED_LIBS OFF)
    set(BUILD_TESTING OFF)
    set(BUILD_BINDINGS OFF)
    set(BUILD_EXAMPLES OFF)
    set(BUILD_FRAMEWORK OFF)
    set(WITH_APE ON)
    set(WITH_ASF OFF)
    set(WITH_DSF OFF)
    set(WITH_MATROSKA ON)
    set(WITH_MOD OFF)
    set(WITH_MP4 ON)
    set(WITH_RIFF ON)
    set(WITH_SHORTEN OFF)
    set(WITH_TRUEAUDIO OFF)
    set(WITH_VORBIS ON)
    set(WITH_ZLIB OFF)
    set(CMAKE_DISABLE_FIND_PACKAGE_utf8cpp TRUE)
    set(utf8cpp_INCLUDE_DIR "${_adi_taglib}/3rdparty/utfcpp/source")
    add_subdirectory("${_adi_taglib}" "${CMAKE_BINARY_DIR}/third_party/taglib" EXCLUDE_FROM_ALL SYSTEM)
endfunction()
adi_add_taglib()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_compile_definitions(tag PUBLIC _FILE_OFFSET_BITS=64)
endif()
set(_adi_taglib_zlib "${CMAKE_CURRENT_BINARY_DIR}/generated/taglib_zlib")
file(MAKE_DIRECTORY "${_adi_taglib_zlib}")
file(WRITE "${_adi_taglib_zlib}/zlib.h"
    "#pragma once\n#undef MINIZ_NO_ZLIB_COMPATIBLE_NAMES\n#include <miniz.h>\n")
set_property(SOURCE "${_adi_taglib}/taglib/toolkit/tzlib.cpp" TARGET_DIRECTORY tag
    APPEND PROPERTY COMPILE_DEFINITIONS HAVE_ZLIB)
target_include_directories(tag SYSTEM PRIVATE "${_adi_taglib_zlib}")
target_link_libraries(tag PRIVATE "$<BUILD_INTERFACE:adi_miniz>")
add_library(adi_sample_tags STATIC src/adi/library/sample_file_tags.cpp)
target_include_directories(adi_sample_tags PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_include_directories(adi_sample_tags SYSTEM PRIVATE "${_adi_taglib}/taglib"
    "${_adi_taglib}/taglib/toolkit" "${_adi_taglib}/taglib/mp4"
    "${_adi_taglib}/taglib/mpeg" "${_adi_taglib}/taglib/mpeg/id3v1"
    "${_adi_taglib}/taglib/mpeg/id3v2" "${_adi_taglib}/taglib/ape"
    "${_adi_taglib}/taglib/riff" "${_adi_taglib}/taglib/riff/wav")
target_link_libraries(adi_sample_tags PRIVATE tag adi_utf8proc adi_warnings)
target_link_libraries(adi_core PRIVATE adi_sample_tags)
add_executable(adi_sample_file_tags_tests tests/test_sample_file_tags.cpp)
target_include_directories(adi_sample_file_tags_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(adi_sample_file_tags_tests PRIVATE
    ADI_METADATA_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/decode")
target_link_libraries(adi_sample_file_tags_tests PRIVATE adi_sample_tags adi_warnings)
add_test(NAME adi_sample_file_tags_tests COMMAND adi_sample_file_tags_tests)

target_sources(adi_core PRIVATE src/adi/library/index.cpp src/adi/library/sample_settings.cpp src/adi/library/volume.cpp src/adi/library/platform.cpp)
target_sources(adi_core PRIVATE src/adi/ui/library_query.cpp src/adi/ui/project_library.cpp)
add_executable(adi_library_query_tests tests/test_library_query.cpp)
target_link_libraries(adi_library_query_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_library_query_tests COMMAND adi_library_query_tests)
add_executable(adi_sample_settings_tests tests/test_sample_settings.cpp)
target_link_libraries(adi_sample_settings_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_sample_settings_tests COMMAND adi_sample_settings_tests)
add_executable(adi_sample_defaults_tests tests/test_sample_defaults.cpp)
target_link_libraries(adi_sample_defaults_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_sample_defaults_tests COMMAND adi_sample_defaults_tests)


target_link_libraries(adi_core PRIVATE adi_utf8proc Threads::Threads)
add_executable(adi_library_tests tests/test_library.cpp)
target_link_libraries(adi_library_tests PRIVATE adi_core adi_warnings Threads::Threads)
add_test(NAME adi_library_tests COMMAND adi_library_tests)

# RUN_SERIAL: the index worker lowers its own priority, which on Windows is
# THREAD_MODE_BACKGROUND_BEGIN (CPU, I/O and memory). Beside 16 busy suites it
# took 137 s instead of 2 s and passed, so a parallel ctest timed it out.
# Keep a hang guard above the observed background-I/O delay. Hash start and
# cancellation are signalled by the worker, independent of this outer cap.
set_tests_properties(adi_library_tests PROPERTIES TIMEOUT 600)
if(NOT APPLE)
    set_tests_properties(adi_library_tests PROPERTIES RUN_SERIAL TRUE)
endif()

# ADR-0226's fixed-rate worker. Only the selected upstream sources build.
include(cmake/warp_tracker.cmake)
adi_add_qmdsp("${ADI_THIRD_PARTY}/qm-dsp" "${ADI_THIRD_PARTY}/mixxx-warp/lib/qm-dsp")
target_link_libraries(adi_core PRIVATE adi_qmdsp)
target_sources(adi_core PRIVATE
    src/adi/audio/sample_classification.cpp
    src/adi/audio/short_sample_warp.cpp
    src/adi/audio/spectral_onsets.cpp
    src/adi/audio/warp_analysis_pcm.cpp
    src/adi/audio/warp_beat_candidate.cpp
    src/adi/audio/warp_source_analysis.cpp
    src/adi/audio/warp_timing_cache.cpp
    src/adi/audio/warp_timing_map.cpp
    src/adi/library/analysis_worker.cpp
    src/adi/library/sample_analysis.cpp
    src/adi/library/sample_analysis_catalog.cpp
    src/adi/library/sample_descriptors.cpp
    src/adi/library/sample_query.cpp
    src/adi/library/sample_swap.cpp
    src/adi/library/sample_tonality.cpp
    src/adi/library/sample_warp_policy.cpp)
foreach(suite IN ITEMS sample_classification short_sample_warp library_analysis_worker
                       sample_analysis sample_descriptors sample_query browser_sample_query sample_tonality
                       spectral_onsets warp_timing_map warp_timing_cache warp_source_analysis)
    add_executable(adi_${suite}_tests tests/test_${suite}.cpp)
    target_link_libraries(adi_${suite}_tests PRIVATE adi_core adi_warnings)
    add_test(NAME adi_${suite}_tests COMMAND adi_${suite}_tests)
endforeach()
add_executable(adi_sample_swap_tests tests/test_sample_swap.cpp)
target_link_libraries(adi_sample_swap_tests PRIVATE adi_settings adi_warnings Threads::Threads)
add_test(NAME adi_sample_swap_tests COMMAND adi_sample_swap_tests)
# Keep the same isolation as adi_library_tests while this fixture exercises
# the background-priority index worker.
if(NOT APPLE)
    set_tests_properties(adi_sample_swap_tests PROPERTIES RUN_SERIAL TRUE)
endif()

# ADR-0151: worker-only clip conversion. Keep upstream tests/examples out of
# our suite count and leave the parent BUILD_TESTING value untouched.
function(adi_add_samplerate)
    set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
    # Its old cmake_minimum_required leaves CMP0077 unset. A fresh cache
    # otherwise lets include(CTest)'s option() erase our normal OFF variable.
    set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
    set(BUILD_TESTING OFF)
    set(LIBSAMPLERATE_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(LIBSAMPLERATE_INSTALL OFF CACHE BOOL "" FORCE)
    add_subdirectory("${ADI_THIRD_PARTY}/libsamplerate" "${CMAKE_BINARY_DIR}/libsamplerate" EXCLUDE_FROM_ALL)
endfunction()
adi_add_samplerate()
target_sources(adi_core PRIVATE src/adi/engine/transport.cpp src/adi/engine/clip_playback.cpp)
if(NOT EXISTS "${ADI_THIRD_PARTY}/link/include/ableton/Link.hpp" OR
   NOT EXISTS "${ADI_THIRD_PARTY}/link/modules/asio-standalone/include/asio.hpp")
    message(FATAL_ERROR "Missing pinned Link SDK/Asio; run tools/fetch_external.sh --build-only")
endif()
# Link4's config sets CMAKE_CXX_STANDARD=17. Keep that SDK-local value out of
# the ADI directory, including targets declared after this import (C++20).
function(adi_add_link_sdk)
    include("${ADI_THIRD_PARTY}/link/AbletonLinkConfig.cmake")
endfunction()
adi_add_link_sdk()
target_sources(adi_core PRIVATE src/adi/engine/link_session.cpp)
target_link_libraries(adi_core PRIVATE Ableton::Link)

add_executable(adi_audio_recording_tests tests/test_audio_recording.cpp)
target_link_libraries(adi_audio_recording_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_audio_recording_tests COMMAND adi_audio_recording_tests)

add_executable(adi_recording_commands_tests tests/test_recording_commands.cpp)
target_link_libraries(adi_recording_commands_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_recording_commands_tests COMMAND adi_recording_commands_tests)
target_link_libraries(adi_core PRIVATE samplerate)
add_executable(adi_edit_rows_tests tests/test_edit_rows.cpp)
target_link_libraries(adi_edit_rows_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_edit_rows_tests COMMAND adi_edit_rows_tests)

add_executable(adi_warp_import_tests tests/test_warp_import.cpp)
target_link_libraries(adi_warp_import_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_warp_import_tests COMMAND adi_warp_import_tests)

add_executable(adi_warp_actions_tests tests/test_warp_actions.cpp)
target_link_libraries(adi_warp_actions_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_warp_actions_tests COMMAND adi_warp_actions_tests)

add_executable(adi_warp_playback_tests tests/test_warp_playback.cpp)
target_link_libraries(adi_warp_playback_tests PRIVATE adi_core adi_warnings)
set(_adi_warp_playback_parts clips modes long edits)
foreach(_part IN LISTS _adi_warp_playback_parts)
    add_test(NAME adi_warp_playback_tests_${_part}
        COMMAND adi_warp_playback_tests --part ${_part} ${_adi_warp_playback_parts})
    set_tests_properties(adi_warp_playback_tests_${_part} PROPERTIES COST 30)
endforeach()

add_executable(adi_pitch_rates_tests tests/test_pitch_rates.cpp)
target_link_libraries(adi_pitch_rates_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_pitch_rates_tests COMMAND adi_pitch_rates_tests)

add_executable(adi_streaming_warp_playback_tests tests/test_streaming_warp_playback.cpp)
target_link_libraries(adi_streaming_warp_playback_tests PRIVATE adi_core adi_warnings)
set(_adi_streaming_warp_playback_parts ramp steady reverse export)
foreach(_part IN LISTS _adi_streaming_warp_playback_parts)
    add_test(NAME adi_streaming_warp_playback_tests_${_part}
        COMMAND adi_streaming_warp_playback_tests --part ${_part} ${_adi_streaming_warp_playback_parts})
    set_tests_properties(adi_streaming_warp_playback_tests_${_part} PROPERTIES COST 30)
endforeach()

foreach(suite streaming_warp_rates realtime_warp_r3 realtime_warp_alignment warp_launch)
    add_executable(adi_${suite}_tests tests/test_${suite}.cpp)
    target_link_libraries(adi_${suite}_tests PRIVATE adi_core adi_warnings)
    add_test(NAME adi_${suite}_tests COMMAND adi_${suite}_tests)
endforeach()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_compile_definitions(adi_streaming_warp_playback_tests PRIVATE ADI_TEST_WARP_WRAP_CALLBACK=1)
    target_link_options(adi_streaming_warp_playback_tests PRIVATE
        -Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc -Wl,--wrap=free
        -Wl,--wrap=posix_memalign -Wl,--wrap=pthread_mutex_lock -Wl,--wrap=pthread_mutex_trylock)
endif()

add_executable(adi_auto_warp_tests tests/test_auto_warp.cpp)
target_link_libraries(adi_auto_warp_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_auto_warp_tests COMMAND adi_auto_warp_tests)

add_executable(adi_warp_tests tests/test_warp.cpp)
target_link_libraries(adi_warp_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_warp_tests COMMAND adi_warp_tests)

add_executable(adi_time_edit_tests tests/test_time_edit.cpp)
target_link_libraries(adi_time_edit_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_time_edit_tests COMMAND adi_time_edit_tests)

add_executable(adi_clip_edit_tests tests/test_clip_edit.cpp)
target_link_libraries(adi_clip_edit_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_clip_edit_tests COMMAND adi_clip_edit_tests)

add_executable(adi_take_lane_ops_tests tests/test_take_lane_ops.cpp)
target_link_libraries(adi_take_lane_ops_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_take_lane_ops_tests COMMAND adi_take_lane_ops_tests)

add_executable(adi_edit_placement_tests tests/test_edit_placement.cpp)
target_link_libraries(adi_edit_placement_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_edit_placement_tests COMMAND adi_edit_placement_tests)

add_executable(adi_edit_plan_tests tests/test_edit_plan.cpp)
target_link_libraries(adi_edit_plan_tests PRIVATE adi_settings adi_core adi_warnings)
add_test(NAME adi_edit_plan_tests COMMAND adi_edit_plan_tests)

add_executable(adi_edit_plan_playback_tests tests/test_edit_plan_playback.cpp)
target_link_libraries(adi_edit_plan_playback_tests PRIVATE adi_core adi_warnings Threads::Threads)
add_test(NAME adi_edit_plan_playback_tests COMMAND adi_edit_plan_playback_tests)
set_tests_properties(adi_edit_plan_playback_tests PROPERTIES TIMEOUT 600)

add_executable(adi_material_commands_tests tests/test_material_commands.cpp)
target_link_libraries(adi_material_commands_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_material_commands_tests COMMAND adi_material_commands_tests)

add_executable(adi_clip_playback_tests tests/test_clip_playback.cpp)
target_link_libraries(adi_clip_playback_tests PRIVATE adi_core adi_warnings Threads::Threads)
set(_adi_clip_playback_parts rates split media edits)
foreach(_part IN LISTS _adi_clip_playback_parts)
    add_test(NAME adi_clip_playback_tests_${_part}
        COMMAND adi_clip_playback_tests --part ${_part} ${_adi_clip_playback_parts})
    set_tests_properties(adi_clip_playback_tests_${_part} PROPERTIES COST 50 TIMEOUT 600)
endforeach()
target_compile_definitions(adi_clip_playback_tests PRIVATE
    ADI_DECODE_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/decode")

# ADR-0207 d2: 64-bit summing at every mix point, Live's Fact Sheet case.
add_executable(adi_precision_tests tests/test_precision.cpp)
target_link_libraries(adi_precision_tests PRIVATE adi_core adi_warnings Threads::Threads)
add_test(NAME adi_precision_tests COMMAND adi_precision_tests)

# ADR-0156: one decoder for imported audio, into the decoding cache. The
# libraries' implementations compile once, as C, outside the warning wall;
# adi_core's clip worker asks the decoder for a playable file.
foreach(source
    dr_libs/dr_flac.h dr_libs/dr_mp3.h dr_libs/dr_wav.h
    ogg/include/ogg/ogg.h ogg/include/ogg/config_types.h.in ogg/src/bitwise.c ogg/src/framing.c
    vorbis/include/vorbis/vorbisfile.h vorbis/lib/vorbisfile.c)
    if(NOT EXISTS "${ADI_THIRD_PARTY}/${source}")
        message(FATAL_ERROR "Missing ${source}; run tools/fetch_external.sh --build-only")
    endif()
endforeach()
set(INCLUDE_INTTYPES_H 0)
set(INCLUDE_STDINT_H 1)
set(INCLUDE_SYS_TYPES_H 0)
set(SIZE16 int16_t)
set(USIZE16 uint16_t)
set(SIZE32 int32_t)
set(USIZE32 uint32_t)
set(SIZE64 int64_t)
set(USIZE64 uint64_t)
configure_file(
    "${ADI_THIRD_PARTY}/ogg/include/ogg/config_types.h.in"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/ogg/include/ogg/config_types.h"
    @ONLY)
add_library(adi_ogg STATIC
    "${ADI_THIRD_PARTY}/ogg/src/bitwise.c"
    "${ADI_THIRD_PARTY}/ogg/src/framing.c")
target_include_directories(adi_ogg SYSTEM PUBLIC
    "${ADI_THIRD_PARTY}/ogg/include"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/ogg/include")
# ogg_sync_pageseek (framing.c) computes oy->data + oy->returned when oy->data
# is NULL and returned == 0 on initial open before the first read; ASan and the
# rest of UBSan remain enabled on adi_ogg, and pinned upstream source is unedited.
if(CMAKE_C_COMPILER_ID MATCHES "Clang")
    target_compile_options(adi_ogg PRIVATE -fno-sanitize=pointer-overflow)
endif()
add_library(adi_vorbis STATIC
    "${ADI_THIRD_PARTY}/vorbis/lib/mdct.c"
    "${ADI_THIRD_PARTY}/vorbis/lib/smallft.c"
    "${ADI_THIRD_PARTY}/vorbis/lib/block.c"
    "${ADI_THIRD_PARTY}/vorbis/lib/envelope.c"
    "${ADI_THIRD_PARTY}/vorbis/lib/window.c"
    "${ADI_THIRD_PARTY}/vorbis/lib/lsp.c"
    "${ADI_THIRD_PARTY}/vorbis/lib/lpc.c"
    "${ADI_THIRD_PARTY}/vorbis/lib/analysis.c"
    "${ADI_THIRD_PARTY}/vorbis/lib/synthesis.c"
    "${ADI_THIRD_PARTY}/vorbis/lib/psy.c"
    "${ADI_THIRD_PARTY}/vorbis/lib/info.c"
    "${ADI_THIRD_PARTY}/vorbis/lib/floor1.c"
    "${ADI_THIRD_PARTY}/vorbis/lib/floor0.c"
    "${ADI_THIRD_PARTY}/vorbis/lib/res0.c"
    "${ADI_THIRD_PARTY}/vorbis/lib/mapping0.c"
    "${ADI_THIRD_PARTY}/vorbis/lib/registry.c"
    "${ADI_THIRD_PARTY}/vorbis/lib/codebook.c"
    "${ADI_THIRD_PARTY}/vorbis/lib/sharedbook.c"
    "${ADI_THIRD_PARTY}/vorbis/lib/lookup.c"
    "${ADI_THIRD_PARTY}/vorbis/lib/bitrate.c"
    "${ADI_THIRD_PARTY}/vorbis/lib/vorbisfile.c")
target_include_directories(adi_vorbis SYSTEM PUBLIC "${ADI_THIRD_PARTY}/vorbis/include")
target_include_directories(adi_vorbis PRIVATE "${ADI_THIRD_PARTY}/vorbis/lib")
target_link_libraries(adi_vorbis PUBLIC adi_ogg)
if(MSVC)
    target_compile_definitions(adi_vorbis PRIVATE
        _CRT_SECURE_NO_WARNINGS _CRT_SECURE_NO_DEPRECATE _CRT_NONSTDC_NO_DEPRECATE)
elseif(UNIX)
    target_link_libraries(adi_vorbis PRIVATE m)
endif()
# libvorbis 1.3.7 shifts into bit 31 of a signed int in vorbis_book_init_decode
# (sharedbook.c:425, fixed upstream after v1.3.7); ASan and the rest of UBSan
# remain enabled on adi_vorbis, and the pinned upstream source is unedited.
if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(adi_vorbis PRIVATE -fno-sanitize=shift-base)
endif()
add_library(adi_decoders STATIC src/adi/audio/decode_libs.c)
target_include_directories(adi_decoders SYSTEM PUBLIC "${ADI_THIRD_PARTY}/dr_libs")
target_link_libraries(adi_decoders PUBLIC adi_vorbis)
target_sources(adi_core PRIVATE src/adi/audio/decode.cpp src/adi/audio/progressive_decode.cpp)
target_link_libraries(adi_core PRIVATE adi_decoders)
add_executable(adi_decode_tests tests/test_decode.cpp)
target_link_libraries(adi_decode_tests PRIVATE adi_core adi_warnings)
target_compile_definitions(adi_decode_tests PRIVATE
    ADI_DECODE_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/decode")
add_test(NAME adi_decode_tests COMMAND adi_decode_tests)
set_tests_properties(adi_decode_tests PROPERTIES TIMEOUT 120)

add_executable(adi_decode_cache_consistency_tests tests/test_decode_cache_consistency.cpp)
target_link_libraries(adi_decode_cache_consistency_tests PRIVATE adi_core adi_warnings)
target_compile_definitions(adi_decode_cache_consistency_tests PRIVATE
    ADI_DECODE_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/decode")
add_test(NAME adi_decode_cache_consistency_tests COMMAND adi_decode_cache_consistency_tests)

add_executable(adi_decode_space_tests tests/test_decode_space.cpp)
target_link_libraries(adi_decode_space_tests PRIVATE adi_core adi_warnings)
target_compile_definitions(adi_decode_space_tests PRIVATE
    ADI_DECODE_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/decode")
add_test(NAME adi_decode_space_tests COMMAND adi_decode_space_tests)
set_tests_properties(adi_decode_space_tests PROPERTIES TIMEOUT 120)

add_executable(adi_pcm_stream_tests tests/test_pcm_stream.cpp)
target_link_libraries(adi_pcm_stream_tests PRIVATE adi_core adi_warnings)
target_compile_definitions(adi_pcm_stream_tests PRIVATE
    ADI_PCM_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/decode"
    ADI_PCM_EXTRA_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/pcm_stream")
add_test(NAME adi_pcm_stream_tests COMMAND adi_pcm_stream_tests)
add_executable(adi_progressive_decode_tests tests/test_progressive_decode.cpp)
target_link_libraries(adi_progressive_decode_tests PRIVATE adi_core adi_warnings)
target_compile_definitions(adi_progressive_decode_tests PRIVATE
    ADI_DECODE_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/decode"
    ADI_PCM_EXTRA_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/pcm_stream")
add_test(NAME adi_progressive_decode_tests COMMAND adi_progressive_decode_tests)


# ADR-0155: immutable MIDI clip schedules, emitted before graph forwarding.
target_sources(adi_core PRIVATE src/adi/engine/midi_clips.cpp)
target_sources(adi_core PRIVATE src/adi/engine/midi_controllers.cpp)
target_sources(adi_core PRIVATE src/adi/engine/midi_memory.cpp)
target_sources(adi_core PRIVATE src/adi/midi_capture.cpp)
add_executable(adi_midi_clips_tests tests/test_midi_clips.cpp)
target_compile_definitions(adi_midi_clips_tests PRIVATE
    ADI_NOTE_VARIATION_SCHEMA="${CMAKE_CURRENT_SOURCE_DIR}/docs/format/pending/note-variations-1.45.sql"
    ADI_CUSTOM_CONTROLLER_LAYOUT_SCHEMA="${CMAKE_CURRENT_SOURCE_DIR}/docs/format/pending/track-custom-controller-layouts-1.51.sql"
    ADI_CONTROLLER_LAYOUT_SCHEMA="${CMAKE_CURRENT_SOURCE_DIR}/docs/format/pending/track-controller-layouts-1.37.sql")
target_link_libraries(adi_midi_clips_tests PRIVATE adi_core adi_warnings Threads::Threads)
set(_adi_midi_clips_parts notes inputs engine session)
foreach(_part IN LISTS _adi_midi_clips_parts)
    add_test(NAME adi_midi_clips_tests_${_part}
        COMMAND adi_midi_clips_tests --part ${_part} ${_adi_midi_clips_parts})
    set_tests_properties(adi_midi_clips_tests_${_part} PROPERTIES COST 65)
endforeach()

# ADR-0159: the curve formulas of SPEC §6.3.2, one evaluator for every reader.
target_sources(adi_core PRIVATE src/adi/engine/curves.cpp)
add_executable(adi_transport_tests tests/test_transport.cpp)
target_link_libraries(adi_transport_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_transport_tests COMMAND adi_transport_tests)
add_executable(adi_link_session_tests tests/test_link_session.cpp)
target_link_libraries(adi_link_session_tests PRIVATE adi_core adi_warnings)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_compile_definitions(adi_link_session_tests PRIVATE ADI_TEST_LINK_WRAP_LOCKS=1)
    target_link_options(adi_link_session_tests PRIVATE -Wl,--wrap=pthread_mutex_lock -Wl,--wrap=pthread_mutex_trylock)
endif()
add_test(NAME adi_link_session_tests COMMAND adi_link_session_tests)

target_sources(adi_core PRIVATE src/adi/engine/link_playback.cpp)
add_executable(adi_midi_clock_continuity_tests tests/test_midi_clock_continuity.cpp)
target_link_libraries(adi_midi_clock_continuity_tests PRIVATE adi_core adi_warnings Threads::Threads)
set(_adi_midi_clock_continuity_parts f32 f64)
foreach(_part IN LISTS _adi_midi_clock_continuity_parts)
    add_test(NAME adi_midi_clock_continuity_tests_${_part}
        COMMAND adi_midi_clock_continuity_tests --part ${_part} ${_adi_midi_clock_continuity_parts})
    set_tests_properties(adi_midi_clock_continuity_tests_${_part} PROPERTIES COST 88)
endforeach()

foreach(suite render_slices clip_candidate_ready link_playback strip_lane_bindings)
    add_executable(adi_${suite}_tests tests/test_${suite}.cpp)
    target_link_libraries(adi_${suite}_tests PRIVATE adi_core adi_warnings Threads::Threads)
    add_test(NAME adi_${suite}_tests COMMAND adi_${suite}_tests)
endforeach()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_compile_definitions(adi_link_playback_tests PRIVATE ADI_TEST_LINK_WRAP_LOCKS=1)
    target_link_options(adi_link_playback_tests PRIVATE -Wl,--wrap=pthread_mutex_lock -Wl,--wrap=pthread_mutex_trylock)
endif()
add_executable(adi_automation_splice_store_tests tests/test_automation_splice_store.cpp)
target_link_libraries(adi_automation_splice_store_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_automation_splice_store_tests COMMAND adi_automation_splice_store_tests)

add_executable(adi_automation_splice_tests tests/test_automation_splice.cpp)
target_link_libraries(adi_automation_splice_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_automation_splice_tests COMMAND adi_automation_splice_tests)

add_executable(adi_curves_tests tests/test_curves.cpp)
target_link_libraries(adi_curves_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_curves_tests COMMAND adi_curves_tests)
# Step 7.1 (ADR-0180): the UI's two seams, headless. No JUCE -- the read half is
# a shared_ptr over engine::Snapshot and the write half wraps OpJournal, so this
# builds and runs on every ABI like the rest of the suite.
add_executable(adi_ui_seams_tests tests/test_ui_seams.cpp)
target_link_libraries(adi_ui_seams_tests PRIVATE adi_core adi_warnings)
# A signed overflow in the window's pure edits (DF-W35 b: an id counted past INT64_MAX) traps here
# instead of passing unseen; trap mode needs no sanitizer runtime.
# GCC takes -fsanitize-trap=<group> from version 13; older GCC has -fsanitize-undefined-trap-on-error (DF-W39).
if(NOT MSVC)
    include(CheckCXXCompilerFlag)
    set(CMAKE_REQUIRED_FLAGS "-fsanitize=signed-integer-overflow")
    check_cxx_compiler_flag("-fsanitize-trap=signed-integer-overflow" ADI_HAS_SANITIZE_TRAP_GROUP)
    check_cxx_compiler_flag("-fsanitize-undefined-trap-on-error" ADI_HAS_SANITIZE_TRAP_ON_ERROR)
    unset(CMAKE_REQUIRED_FLAGS)
    if(ADI_HAS_SANITIZE_TRAP_GROUP)
        target_compile_options(adi_ui_seams_tests PRIVATE -fsanitize=signed-integer-overflow
                                                          -fsanitize-trap=signed-integer-overflow)
    elseif(ADI_HAS_SANITIZE_TRAP_ON_ERROR)
        target_compile_options(adi_ui_seams_tests PRIVATE -fsanitize=signed-integer-overflow
                                                          -fsanitize-undefined-trap-on-error)
    endif()
endif()
add_test(NAME adi_ui_seams_tests COMMAND adi_ui_seams_tests)
# Step 7.2 (ADR-0080 via ADR-0180 2.3): MainSplit's panel->slot map. Pure
# arithmetic, so it is tested without a window -- which is where a layout is
# actually wrong.
add_executable(adi_panel_layout_tests tests/test_panel_layout.cpp)
target_link_libraries(adi_panel_layout_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_panel_layout_tests COMMAND adi_panel_layout_tests)
# ADR-0159 part two: automation read into the engine, not yet played.
target_sources(adi_core PRIVATE src/adi/engine/automation.cpp
    src/adi/engine/automation_clips.cpp)
add_executable(adi_automation_tests tests/test_automation.cpp)
target_link_libraries(adi_automation_tests PRIVATE adi_core adi_warnings Threads::Threads)
add_test(NAME adi_automation_tests COMMAND adi_automation_tests)

add_executable(adi_gain_stage_tests tests/test_gain_stage.cpp)
target_link_libraries(adi_gain_stage_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_gain_stage_tests COMMAND adi_gain_stage_tests)

# ADR-0071/0205: queued offline master renders, isolated and published without replacement.
add_executable(adi_render_queue_tests tests/test_render_queue.cpp)
target_compile_definitions(adi_render_queue_tests PRIVATE ADI_TRACK_ROUTING_SCHEMA="${CMAKE_CURRENT_SOURCE_DIR}/docs/format/pending/track-routing-1.31.sql")
target_link_libraries(adi_render_queue_tests PRIVATE adi_core adi_warnings)
if(TARGET FLAC::FLAC)
    target_link_libraries(adi_render_queue_tests PRIVATE FLAC::FLAC)
    target_compile_definitions(adi_render_queue_tests PRIVATE ADI_HAVE_FLAC=1)
endif()
add_test(NAME adi_render_queue_tests COMMAND adi_render_queue_tests)
# SC-414 compares the time of two renders. Beside other suites the comparison
# measures the neighbours: it failed that way on Linux and Windows and passed
# by itself on the same commit.
set_tests_properties(adi_render_queue_tests PROPERTIES RUN_SERIAL TRUE)

target_sources(adi_core PRIVATE src/adi/ui/export_destination.cpp)
add_executable(adi_export_destination_tests tests/test_export_destination.cpp)
target_link_libraries(adi_export_destination_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_export_destination_tests COMMAND adi_export_destination_tests)
add_executable(adi_heavy_job_playback_tests tests/test_heavy_job_playback.cpp)
target_link_libraries(adi_heavy_job_playback_tests PRIVATE adi_core adi_warnings Threads::Threads)
add_test(NAME adi_heavy_job_playback_tests COMMAND adi_heavy_job_playback_tests)
add_executable(adi_foreground_export_exclusion_tests tests/test_foreground_export_exclusion.cpp)
target_link_libraries(adi_foreground_export_exclusion_tests PRIVATE adi_core adi_warnings Threads::Threads)
add_test(NAME adi_foreground_export_exclusion_tests COMMAND adi_foreground_export_exclusion_tests)

# SC-479 tested the immutable render snapshot and a second plug-in load.
add_executable(adi_export_while_playing_tests tests/test_export_while_playing.cpp)
target_link_libraries(adi_export_while_playing_tests PRIVATE adi_core adi_warnings Threads::Threads)
add_test(NAME adi_export_while_playing_tests COMMAND adi_export_while_playing_tests)
add_executable(adi_background_render_budget_tests tests/test_background_render_budget.cpp)
target_link_libraries(adi_background_render_budget_tests PRIVATE adi_core adi_warnings Threads::Threads)
add_test(NAME adi_background_render_budget_tests COMMAND adi_background_render_budget_tests)
# Each track render waits while it advances (up to ten minutes); a shared
# macOS runner at background priority took 86 s for one of the four jobs.
set_tests_properties(adi_background_render_budget_tests PROPERTIES LABELS performance RUN_SERIAL TRUE TIMEOUT 1200)

add_executable(adi_normalization_tests tests/test_normalization.cpp)
target_link_libraries(adi_normalization_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_normalization_tests COMMAND adi_normalization_tests)

add_executable(adi_offline_capture_tests tests/test_offline_capture.cpp)
target_link_libraries(adi_offline_capture_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_offline_capture_tests COMMAND adi_offline_capture_tests)

add_executable(adi_audio_memory_tests tests/test_audio_memory.cpp)
target_link_libraries(adi_audio_memory_tests PRIVATE adi_core adi_warnings Threads::Threads)
add_test(NAME adi_audio_memory_tests COMMAND adi_audio_memory_tests)

add_executable(adi_audio_memory_capture_tests tests/test_audio_memory_capture.cpp)
target_link_libraries(adi_audio_memory_capture_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_audio_memory_capture_tests COMMAND adi_audio_memory_capture_tests)


add_executable(adi_controller_maps_tests tests/test_controller_maps.cpp)
target_link_libraries(adi_controller_maps_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_controller_maps_tests COMMAND adi_controller_maps_tests)

add_executable(adi_smf_tests tests/test_smf.cpp)
target_link_libraries(adi_smf_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_smf_tests COMMAND adi_smf_tests)



# One file per device owns its DSP, built-in registration unit and tests.
# CONFIGURE_DEPENDS makes adding/removing a module trigger reconfiguration.
file(GLOB ADI_DEVICE_MODULES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/devices/*.cmake")
foreach(ADI_DEVICE_MODULE IN LISTS ADI_DEVICE_MODULES)
    include("${ADI_DEVICE_MODULE}")
endforeach()

# Step 7: headless state and the optional JUCE window shell.
include(src/juce/ui_shell.cmake)
if(TARGET adi_app)
    target_link_libraries(adi_app PRIVATE adi_control)
endif()
include(cmake/stereo_envelope_meter.cmake)
include(cmake/triggered_scope.cmake)
# WTS-01, win's weekly headless proof of the one usable session (ADR-0248 d2, d12). Off by default: it
# reports the session's open steps and known defects, so it is not part of every pull request's gate.
option(ADI_ACCEPTANCE "Build the WTS-01 session acceptance suite (ctest -L acceptance)" OFF)
if(ADI_ACCEPTANCE)
    include(cmake/acceptance.cmake)
endif()

add_executable(adi_mp4_aac_tests tests/test_mp4_aac.cpp)
target_link_libraries(adi_mp4_aac_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_mp4_aac_tests COMMAND adi_mp4_aac_tests)

add_executable(adi_ni_stems_tests tests/test_ni_stems.cpp)
target_link_libraries(adi_ni_stems_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_ni_stems_tests COMMAND adi_ni_stems_tests)

add_executable(adi_aac_import_tests tests/test_aac_import.cpp)
target_link_libraries(adi_aac_import_tests PRIVATE adi_core adi_warnings)
target_compile_definitions(adi_aac_import_tests PRIVATE
    ADI_AAC_IMPORT_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/aac_import")
add_test(NAME adi_aac_import_tests COMMAND adi_aac_import_tests)

add_executable(adi_separated_stems_tests tests/test_separated_stems.cpp)
target_link_libraries(adi_separated_stems_tests PRIVATE adi_core adi_control adi_warnings)
add_test(NAME adi_separated_stems_tests COMMAND adi_separated_stems_tests)

add_executable(adi_note_transforms_tests tests/test_note_transforms.cpp)
target_link_libraries(adi_note_transforms_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_note_transforms_tests COMMAND adi_note_transforms_tests)

add_executable(adi_note_diff_tests tests/test_note_diff.cpp)
target_link_libraries(adi_note_diff_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_note_diff_tests COMMAND adi_note_diff_tests)
add_executable(adi_midi_tools_tests tests/test_midi_tools.cpp)
target_link_libraries(adi_midi_tools_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_midi_tools_tests COMMAND adi_midi_tools_tests)

add_executable(adi_note_diff_compat_tests tests/test_note_diff_compat.cpp)
target_link_libraries(adi_note_diff_compat_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_note_diff_compat_tests COMMAND adi_note_diff_compat_tests)

add_executable(adi_note_overlap_tests tests/test_note_overlap.cpp)
target_link_libraries(adi_note_overlap_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_note_overlap_tests COMMAND adi_note_overlap_tests)

add_executable(adi_note_overlap_ops_tests tests/test_note_overlap_ops.cpp)
target_link_libraries(adi_note_overlap_ops_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_note_overlap_ops_tests COMMAND adi_note_overlap_ops_tests)

add_executable(adi_note_overlap_playback_tests tests/test_note_overlap_playback.cpp)
target_link_libraries(adi_note_overlap_playback_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_note_overlap_playback_tests COMMAND adi_note_overlap_playback_tests)

add_executable(adi_controller_lanes_tests tests/test_controller_lanes.cpp)
target_link_libraries(adi_controller_lanes_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_controller_lanes_tests COMMAND adi_controller_lanes_tests)

add_executable(adi_history_policy_tests tests/test_history_policy.cpp)
target_link_libraries(adi_history_policy_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_history_policy_tests COMMAND adi_history_policy_tests)

add_executable(adi_freeze_capture_tests tests/test_freeze_capture.cpp)
target_link_libraries(adi_freeze_capture_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_freeze_capture_tests COMMAND adi_freeze_capture_tests)

add_executable(adi_freeze_fingerprint_tests tests/test_freeze_fingerprint.cpp)
target_link_libraries(adi_freeze_fingerprint_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_freeze_fingerprint_tests COMMAND adi_freeze_fingerprint_tests)

add_executable(adi_freeze_commands_tests tests/test_freeze_commands.cpp)
target_link_libraries(adi_freeze_commands_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_freeze_commands_tests COMMAND adi_freeze_commands_tests)

add_executable(adi_freeze_group_tests tests/test_freeze_group.cpp)
target_link_libraries(adi_freeze_group_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_freeze_group_tests COMMAND adi_freeze_group_tests)

add_executable(adi_undo_sequence_tests tests/test_undo_sequences.cpp)
target_link_libraries(adi_undo_sequence_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_undo_sequence_tests COMMAND adi_undo_sequence_tests sequences)
add_test(NAME adi_undo_walk_tests COMMAND adi_undo_sequence_tests walks)
add_test(NAME adi_undo_walk_budget_tests COMMAND adi_undo_sequence_tests budget)
set_tests_properties(adi_undo_sequence_tests adi_undo_walk_tests adi_undo_walk_budget_tests
    PROPERTIES TIMEOUT 600)

add_executable(adi_undo_declared_reads_tests tests/test_undo_declared_reads.cpp)
target_link_libraries(adi_undo_declared_reads_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_undo_declared_reads_tests COMMAND adi_undo_declared_reads_tests)
# Declared reads (ADR-0272 d5). The seven formerly pending witnesses are now
# normal passing regression tests. Names are written out for tools/validate_ci.py.
add_test(NAME adi_undo_declared_reads_insert_session_access
         COMMAND adi_undo_declared_reads_tests --case insert-session-access)
add_test(NAME adi_undo_declared_reads_delete_session_access
         COMMAND adi_undo_declared_reads_tests --case delete-session-access)
add_test(NAME adi_undo_declared_reads_insert_legacy_loop_replay
         COMMAND adi_undo_declared_reads_tests --case insert-legacy-loop-replay)
add_test(NAME adi_undo_declared_reads_delete_legacy_loop_replay
         COMMAND adi_undo_declared_reads_tests --case delete-legacy-loop-replay)
add_test(NAME adi_undo_declared_reads_drag_loop
         COMMAND adi_undo_declared_reads_tests --case drag-loop)
add_test(NAME adi_undo_declared_reads_drag_metronome
         COMMAND adi_undo_declared_reads_tests --case drag-metronome)
add_test(NAME adi_undo_declared_reads_drag_punch
         COMMAND adi_undo_declared_reads_tests --case drag-punch)

add_executable(adi_track_bounce_tests tests/test_track_bounce.cpp)
target_link_libraries(adi_track_bounce_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_track_bounce_tests COMMAND adi_track_bounce_tests)

add_executable(adi_history_compaction_tests tests/test_history_compaction.cpp)
target_link_libraries(adi_history_compaction_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_history_compaction_tests COMMAND adi_history_compaction_tests)

add_executable(adi_history_stored_tests tests/test_history_stored.cpp)
target_link_libraries(adi_history_stored_tests PRIVATE adi_core adi_warnings adi_miniz Threads::Threads)
add_test(NAME adi_history_stored_tests COMMAND adi_history_stored_tests)

add_executable(adi_group_selection_tests tests/test_group_selection.cpp)
target_link_libraries(adi_group_selection_tests PRIVATE adi_warnings)
target_compile_features(adi_group_selection_tests PRIVATE cxx_std_20)
add_test(NAME adi_group_selection_tests COMMAND adi_group_selection_tests)

add_executable(adi_history_retention_fuzz_tests tests/test_history_retention_fuzz.cpp)
target_link_libraries(adi_history_retention_fuzz_tests PRIVATE adi_core adi_warnings Threads::Threads)
set(_adi_history_retention_fuzz_parts long seed1 seed2 seed3)
foreach(_part IN LISTS _adi_history_retention_fuzz_parts)
    add_test(NAME adi_history_retention_fuzz_tests_${_part}
        COMMAND adi_history_retention_fuzz_tests --part ${_part} ${_adi_history_retention_fuzz_parts})
    set_tests_properties(adi_history_retention_fuzz_tests_${_part} PROPERTIES COST 543 TIMEOUT 1500)
endforeach()

add_executable(adi_midi_controllers_tests tests/test_midi_controllers.cpp)
target_link_libraries(adi_midi_controllers_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_midi_controllers_tests COMMAND adi_midi_controllers_tests)

add_executable(adi_automation_edits_tests tests/test_automation_edits.cpp)
target_link_libraries(adi_automation_edits_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_automation_edits_tests COMMAND adi_automation_edits_tests)

add_executable(adi_row_ids_tests tests/test_row_ids.cpp)
target_link_libraries(adi_row_ids_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_row_ids_tests COMMAND adi_row_ids_tests)

add_executable(adi_automation_lanes_tests tests/test_automation_lanes.cpp)
target_link_libraries(adi_automation_lanes_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_automation_lanes_tests COMMAND adi_automation_lanes_tests)
add_executable(adi_automation_range_undo_tests tests/test_automation_range_undo.cpp)
target_link_libraries(adi_automation_range_undo_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_automation_range_undo_tests COMMAND adi_automation_range_undo_tests)


add_executable(adi_automation_shapes_tests tests/test_automation_shapes.cpp)
target_link_libraries(adi_automation_shapes_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_automation_shapes_tests COMMAND adi_automation_shapes_tests)



add_executable(adi_automation_recording_tests tests/test_automation_recording.cpp)
target_link_libraries(adi_automation_recording_tests PRIVATE adi_core adi_warnings Threads::Threads)
add_test(NAME adi_automation_recording_tests COMMAND adi_automation_recording_tests)
add_executable(adi_replace_operator_new_tests tests/test_replace_operator_new.cpp)
target_link_libraries(adi_replace_operator_new_tests PRIVATE adi_warnings)
add_test(NAME adi_replace_operator_new_tests COMMAND adi_replace_operator_new_tests)




add_executable(adi_automation_write_policy_tests tests/test_automation_write_policy.cpp)
target_link_libraries(adi_automation_write_policy_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_automation_write_policy_tests COMMAND adi_automation_write_policy_tests)





add_executable(adi_clip_envelopes_tests tests/test_clip_envelopes.cpp)
target_link_libraries(adi_clip_envelopes_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_clip_envelopes_tests COMMAND adi_clip_envelopes_tests)






add_executable(adi_send_automation_tests tests/test_send_automation.cpp)
target_link_libraries(adi_send_automation_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_send_automation_tests COMMAND adi_send_automation_tests)



add_executable(adi_midi_memory_tests tests/test_midi_memory.cpp)
target_link_libraries(adi_midi_memory_tests PRIVATE adi_core adi_warnings Threads::Threads)
add_test(NAME adi_midi_memory_tests COMMAND adi_midi_memory_tests)

# The scanner is mandatory beside each executable that discovers plug-ins.
# Always run the copy target when building a consumer: a helper-only change
# must replace its old copy even when the consumer does not need relinking.
# TARGET_FILE_DIR is a component expression (CMP0112 NEW), so this introduces
# no reverse target dependency/cycle. No UI source is modified here.
if(ADI_WITH_JUCE)
    foreach(_adi_scan_consumer IN ITEMS adi_vst3_probe adi_play adi_play_render_tests adi_app)
        if(TARGET ${_adi_scan_consumer})
            add_custom_target(adi_scanner_beside_${_adi_scan_consumer}
                COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${_adi_scan_consumer}>"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:adi_plugin_scanner>"
                    "$<TARGET_FILE_DIR:${_adi_scan_consumer}>/$<TARGET_FILE_NAME:adi_plugin_scanner>"
                DEPENDS adi_plugin_scanner VERBATIM)
            add_dependencies(${_adi_scan_consumer} adi_scanner_beside_${_adi_scan_consumer})
        endif()
    endforeach()
endif()




add_executable(adi_midi_capture_input_tests tests/test_midi_capture_input.cpp)
target_link_libraries(adi_midi_capture_input_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_midi_capture_input_tests COMMAND adi_midi_capture_input_tests)





add_executable(adi_midi_capture_tests tests/test_midi_capture.cpp)
target_link_libraries(adi_midi_capture_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_midi_capture_tests COMMAND adi_midi_capture_tests)
# Test modules from the director's research are available on Windows hosting builds.
if(ADI_WITH_JUCE)
    include(tests/research_intake/plugins/targets.cmake)
endif()
include(tests/research_intake/df_e21/targets.cmake)
