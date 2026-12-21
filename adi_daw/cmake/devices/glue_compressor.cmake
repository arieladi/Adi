# SPDX-License-Identifier: GPL-3.0-or-later
# SC-88, DEV-22. Live 12 comparison awaits devices reading 19.
target_sources(adi_core PRIVATE src/adi/dsp/glue_compressor.cpp)
add_executable(adi_glue_compressor_tests tests/test_glue_compressor.cpp)
target_link_libraries(adi_glue_compressor_tests PRIVATE adi_core adi_warnings)
add_test(NAME adi_glue_compressor_tests COMMAND adi_glue_compressor_tests)
if(ADI_WITH_PD)
    target_sources(adi_pd_builtins PRIVATE src/adi/pd_builtins/glue_compressor_tilde.cpp)
endif()
