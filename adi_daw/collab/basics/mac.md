# Mac checks, 27 November 2026

Local Apple Silicon check with macOS 26.6.2, Xcode 27.0 / Apple Clang 21.0.0, CMake 4.3.3 and Ninja 1.13.2.

## Main baseline

Baseline `00f1f369f3566c0c833390f8af5f0df9ed50f1cf`.

- Apple Silicon Debug with Ninja, JUCE and Pd enabled, `ADI_WERROR=ON` and `ADI_ACCEPTANCE=ON`. All 50 non-test build targets completed. Used line-table debug information and batches of test executables to fit the local disk.
- All five repository validators passed. The native `adi_tool` layouts agree with SPEC §6.3. A separate JUCE-off Debug build of `adi_tool` with hardened libc++ and warnings as errors produced arm64 and x86_64 slices. Its format layouts also agree with SPEC §6.3.
- All 291 registered CTest suites passed. This includes 31/31 window and mixer suites and 3/3 from `ctest -L acceptance`, including the VST3 session on macOS.
- A separate native Debug Ninja check of the same pinned commit used the macOS GUI workflow’s Pd-off configuration with JUCE, warnings as errors, and `ADI_ACCEPTANCE=ON`. All 28 workflow targets built, including the ADI app. The exact workflow CTest filter passed all 27 peerless window and mixer checks in an isolated `ADI_HOME`.
- A native `--no-audio --smoke-output` launch rendered a 1200 × 720 image and exited 0. At shutdown, JUCE reported 47 instances each of `CoreGraphicsPixelData`, `MemoryBlock` and `ImagePixelData` still live, reported at the pinned JUCE's `modules/juce_core/memory/juce_LeakedObjectDetector.h:116`. The 47 reports match the 47 preview swatches cached in function-local static arrays at `src/juce/ui_analysis.cpp:64–71` and populated at `src/juce/ui_analysis.cpp:1120–1125`. The same diagnostics appeared in passing window suites. The cache lifetime is shared code in the mixview seat.

## Landing stacks and chains

| Branch | Head | Built | Suites and failures |
|---|---|---|---|
| `origin/land/basics-1127b` | `2ab946f3892dbef49cb822b507f3bfe3a42deb4f` | Yes | Window and mixer 31/31, acceptance 3/3. This head and the main baseline differ only in the Mac queue prompt. The dedicated `adi_session_tests` suite also passed on this exact head. |
| `origin/land/basics-1127a` | `b6753499d60f6e31a811fdec47897a23acee2488` | Yes | Passed 122/122. Affected suites 88/88, window and mixer 31/31, acceptance 3/3. The dedicated `adi_session_tests` suite also passed on this exact head. |
| `origin/land/basics-1127c` | `e73d84ce7669eff2cd1d19a93b6ba5ca0040e628` | No | Apple Clang at `src/adi/ui/project_document.cpp:184:48` reported `implicit conversion from 'const std::int64_t' (aka 'const long long') to 'long double' may lose precision [-Werror,-Wimplicit-int-float-conversion]`. The build stopped before suites could start. `90f4091d` has the explicit conversion on the newer landing head. |
| `origin/land/basics-1127d` | `c351a856939074d3fd086d55c07b87b3c2fa3b8d` | No | Apple Clang at `src/adi/ui/project_document.cpp:183:48` reported `implicit conversion from 'const std::int64_t' (aka 'const long long') to 'long double' may lose precision [-Werror,-Wimplicit-int-float-conversion]`. The build stopped before suites could start. `90f4091d` has the explicit conversion on the newer landing head. |
| `origin/basics/recording-chain` | `45f0a9b0deafbfa5b444b02929e1a231586a65b8` | No | Apple Clang at `src/adi/ui/project_document.cpp:184:48` reported `implicit conversion from 'const std::int64_t' (aka 'const long long') to 'long double' may lose precision [-Werror,-Wimplicit-int-float-conversion]`. The build stopped before suites could start. `90f4091d` has the explicit conversion on the newer landing head. |
| `origin/basics/tracks-chain` | `35b782d6858d4f0a7bb3cfef6103e4a4208ea6d9` | No | Apple Clang at `src/adi/ui/project_document.cpp:184:48` reported `implicit conversion from 'const std::int64_t' (aka 'const long long') to 'long double' may lose precision [-Werror,-Wimplicit-int-float-conversion]`. The build stopped before suites could start. `90f4091d` has the explicit conversion on the newer landing head. |
| `origin/land/basics-1127d` | `90f4091d241d1ae4b8690e74fafd1124d4611f0c` | Yes | Passed 46/46. The explicit conversion clears the Apple Clang build failure. Affected suites 12/12, window and mixer 31/31, acceptance 3/3. The dedicated `adi_session_tests` suite also passed on this exact head. |
| `origin/basics/mac-chain` | `c5d82c47e1a11200d49c359eaabe0a2f05943903` | App only | SC-392 bundle regression passed after failing on the old bundle. Acceptance 3/3, window and mixer 31/32. The existing SC-246 Cue Volume checks failed at `tests/test_ui_shell.cpp:11207` and `:11215`. The full build was blocked by missing `DeviceBridge::lastError` at `src/juce/play.cpp:832`, `:852` and `:853` in the merged landing. The dedicated `adi_session_tests` suite also passed on this exact head. |
| `origin/land/basics-1127e` | `9a9c3f380d147f0cae4998c297c4802f7b8e6f00` | App only | The player calls the removed `DeviceBridge::lastError` member at `src/juce/play.cpp:832`, `:852` and `:853`. These unconditional C++ calls also fail with the other compilers. The independently built shell suite failed both SC-246 Cue Volume checks at `tests/test_ui_shell.cpp:11207` and `:11215` on Apple Clang. The dedicated `adi_session_tests` suite also passed on this exact head. The app and independent window, acceptance and affected suites passed 40/41. The shell suite reproduced the same two Cue Volume comparisons. Clip playback passed after restoring the local cache reserve. |
| `origin/basics/mac-chain` | `78dac0fdac2758c600fd3ebb2b20252e11161eb8` | App only | SC-246 now accepts sub-step rounding from Apple arm64 fused arithmetic. The exact landing had failed both slider checks. This app build passed 32/32 window and mixer suites and 3/3 acceptance tests. The separate player member error remains in the landing. The dedicated `adi_session_tests` suite also passed on this exact head. |
| `origin/land/basics-1127d` | `569c921edbef1797524b9b43a69e51eee63828bf` | Yes | Passed 37/37, including affected suites 3/3, window and mixer 31/31, acceptance 3/3. The dedicated `adi_session_tests` suite also passed on this exact head. |
| `origin/basics/look-chain` | `f8f32f63673086ee31a66cd246fc6e8cb9e6a15f` | Yes | Passed 34/34, including window and mixer 31/31, acceptance 3/3. The dedicated `adi_session_tests` suite also passed on this exact head. |
| `origin/basics/look-chain` | `3ddd7c56f6bc79080eca4c84295f8a09be1f6002` | Yes | Passed 34/34, including window and mixer 31/31, acceptance 3/3. The dedicated `adi_session_tests` suite also passed on this exact head. |
| `origin/basics/look-chain` | `587573d1eb96257abefa30addcb3198d50c46d48` | Yes | Passed 35/35, including affected suites 1/1, window and mixer 31/31, acceptance 3/3. The dedicated `adi_session_tests` suite also passed on this exact head. |
| `origin/basics/look-chain` | `26569ddf93070751febe68d8e829dbfc0caac374` | Yes | Passed 34/34, including window and mixer 31/31, acceptance 3/3. The dedicated `adi_session_tests` suite also passed on this exact head. |
| `origin/basics/speed-chain` | `859d65b5ffc9cca992eab8d3ad7ec879e10db36f` | No | Apple libc++ rejected `std::atomic<std::shared_ptr<const WarpResult>>` at `src/adi/audio/warp.hpp:74`. It instantiated the primary template and reported that the atomic value type must be trivially copyable. The build stopped before suites could start. |
| `origin/basics/speed-chain` | `607e34fe20ee20edb7a95dbc0539226e990878a2` | No | Apple libc++ hit the same trivially-copyable assertion from `std::atomic<std::shared_ptr<const WarpResult>>` at `src/adi/audio/warp.hpp:74`. The build stopped before suites could start. |
| `origin/basics/speed-chain` | `c17e59046d2c17c650ac5912f2a6f682d4ccc984` | No | Apple libc++ hit the same trivially-copyable assertion from `std::atomic<std::shared_ptr<const WarpResult>>` at `src/adi/audio/warp.hpp:74`. The build stopped before suites could start. |
| `origin/basics/mac-chain` | `f308acf2852abaa4967780ce7bf95524e467e060` | App only | SC-194 `4679066f` publishes each immutable Warp result once with a release/acquire ready flag. The fixed speed head passed all 59 selected suites after a default-settings disk-headroom retry. The Mac integration preserved the MIDI reuse and monitoring behavior and passed all 40 app, window, session and affected checks. |
| `origin/basics/recording-chain` | `73e75feb220e6ba339e8bdc1ded796372267d15e` | App only | Full build failed at the unconditional calls to removed `DeviceBridge::lastError` in `src/juce/play.cpp:832`, `:852` and `:853`. App and selected suites 42/43. The shell suite failed both SC-246 Cue Volume comparison checks. The tolerance fix is on the Mac chain. Clip playback passed on the exact head after restoring the local cache reserve. It originally reported `decode.no_space`. |
| `origin/basics/recording-chain` | `e57cf44e72b88f37a118bf6333639039b7a13c37` | App only | Full build failed at the unconditional calls to removed `DeviceBridge::lastError` in `src/juce/play.cpp:832`, `:852` and `:853`. App and selected suites 45/46. Four window tests timed out while the Mac slept. Three passed when rerun awake. The shell reproduced both SC-246 Cue Volume comparison failures, fixed on the Mac chain. |
| `origin/basics/recording-chain` | `2c16932dd3164d4477ede8c50b2f363e153e8f6a` | App only | Full build failed where `src/juce/play.cpp:832`, `:852` and `:853` call the removed `DeviceBridge::lastError`. Of 44 selected suites, 42 passed. The shell reproduced both SC-246 Cue Volume comparison failures. `tests/test_audio_recording.cpp:836` failed to compile with `loop variable invalidLoop creates a copy from type adi::engine::AudioRecordingLoop const [-Werror,-Wrange-loop-construct]`. The same type and loop reproduced the warning under upstream Clang and GCC. Transport, Link session and Shaper session passed when built independently. |
| `origin/land/basics-1127e` | `357647ae56347e501f361ec0ab151093a0222107` | Yes | All 50 production targets built, including `adi_play`. Passed 44/44 on retest, including window and mixer 32/32, acceptance 3/3, and affected suites 9/9. `adi_play_render_tests` and the macOS bundle declaration passed. Clip playback first reported `decode.no_space` and passed unchanged after clearing generated build files to restore the cache reserve. |
| `origin/land/basics-1127f` | `3ca5a798d4433c89fab2a1ea140594299842486f` | App only | Full build failed at the unconditional calls to removed `DeviceBridge::lastError` in `src/juce/play.cpp:832`, `:852` and `:853`. App and selected suites 47/47. Recording test blocked at `tests/test_audio_recording.cpp:836` by `loop variable 'invalidLoop' creates a copy` under `-Werror,-Wrange-loop-construct`. The same type and loop fail with upstream Clang and GCC. The standalone VST3 host and editor probe passed. |
| `origin/basics/speed-chain` | `d15f1852dafa96a1c9582d9a0ce97450f83d79d6` | No | Apple libc++ rejected `std::atomic<std::shared_ptr<const WarpResult>>` at `src/adi/audio/warp.hpp:74`: the atomic value type must be trivially copyable. The build stopped before suites could start. Mac fix `4679066f` remains available. With `4679066f` applied in the scratch checkout, the player built and the Warp playback, session and CLI render suites passed on this head. |
| `origin/basics/plugins-chain` | `4db65adb666564eb62eb87601a139dda1d009e47` | Production targets only | Passed 56/56, including affected suites 21/21, window and mixer 32/32, acceptance 3/3. Clip playback passed unchanged after generated build files were cleared to restore the local cache reserve. Recording test blocked at `tests/test_audio_recording.cpp:836` by `loop variable 'invalidLoop' creates a copy` under `-Werror,-Wrange-loop-construct`. The same type and loop fail with upstream Clang and GCC. The standalone VST3 host and editor probe passed. |
| `origin/basics/recording-chain` | `8680cacbae73412a93a59d15e7f3cc4f6b6bf083` | Production targets only | Passed 49/49, including affected suites 14/14, window and mixer 32/32, acceptance 3/3. Clip playback passed unchanged after generated build files were cleared to restore the local cache reserve. Recording test blocked at `tests/test_audio_recording.cpp:836` by `loop variable 'invalidLoop' creates a copy` under `-Werror,-Wrange-loop-construct`. The same type and loop fail with upstream Clang and GCC. The standalone VST3 host and editor probe passed. |
| `origin/basics/recording-chain` | `051c294e8686a6dcbfde7981d499b435e0222fda` | App only | Full build failed at the unconditional calls to removed `DeviceBridge::lastError` in `src/juce/play.cpp:832`, `:852` and `:853`. App and selected suites 43/44. Clip playback passed unchanged after generated build files were cleared to restore the local cache reserve. The shell suite failed both SC-246 Cue Volume comparison checks. The tolerance fix is on the Mac chain. Recording test blocked at `tests/test_audio_recording.cpp:836` by `loop variable 'invalidLoop' creates a copy` under `-Werror,-Wrange-loop-construct`. The same type and loop fail with upstream Clang and GCC. |
| `origin/basics/recording-chain` | `c2cc49bd57648d402520f5439a813cba5fb637e1` | App only | Full build failed at the unconditional calls to removed `DeviceBridge::lastError` in `src/juce/play.cpp:832`, `:852` and `:853`. App and selected suites 40/41. The shell suite failed both SC-246 Cue Volume comparison checks. The tolerance fix is on the Mac chain. Recording test blocked at `tests/test_audio_recording.cpp:836` by `loop variable 'invalidLoop' creates a copy` under `-Werror,-Wrange-loop-construct`. The same type and loop fail with upstream Clang and GCC. |
| `origin/basics/plugins-chain` | `5f0e646b22868b0c1a505ed1d3d70654a6c8f4d4` | App only | Full build failed at the unconditional calls to removed `DeviceBridge::lastError` in `src/juce/play.cpp:832`, `:852` and `:853`. App and selected suites 47/48. The shell suite failed both SC-246 Cue Volume comparison checks. The tolerance fix is on the Mac chain. The standalone VST3 host and editor probe passed. |
| `origin/basics/look-chain` | `4080cd3a62ab963d2d478be30169ee9915ecf6aa` | App only | Full build failed at the unconditional calls to removed `DeviceBridge::lastError` in `src/juce/play.cpp:832`, `:852` and `:853`. App and selected suites 36/37. The shell suite failed both SC-246 Cue Volume comparison checks. The tolerance fix is on the Mac chain. |
| `origin/basics/look-chain` | `c5f204b82889f3fd5e35f95b64e9779acd4c6d8a` | App only | Full build failed at the unconditional calls to removed `DeviceBridge::lastError` in `src/juce/play.cpp:832`, `:852` and `:853`. App and selected suites 36/37. The shell suite failed both SC-246 Cue Volume comparison checks. The tolerance fix is on the Mac chain. |
| `origin/basics/look-chain` | `107f1cec5c240d1b1f6c849410043b29b96228d6` | Production targets only | All 50 production targets built. Passed 41/41 runnable checks, including window and mixer 32/32, acceptance 3/3 and affected suites 6/6. Recording test blocked at `tests/test_audio_recording.cpp:836` by `loop variable 'invalidLoop' creates a copy` under `-Werror,-Wrange-loop-construct`. The same type and loop fail with upstream Clang and GCC. |
| `origin/land/basics-1127f` | `02eabd46fdf2c1587f643b0d51367c14e60c7f47` | Production targets only | Passed 41/41, including affected suites 6/6, window and mixer 32/32, acceptance 3/3. Recording test blocked at `tests/test_audio_recording.cpp:836` by `loop variable 'invalidLoop' creates a copy` under `-Werror,-Wrange-loop-construct`. The same type and loop fail with upstream Clang and GCC. |
| `origin/land/basics-1127f` | `ae1f90f17d642854f9d3b84a3db17f6a3c1f515e` | Production targets only | Passed 35/35, including affected suites 3/3, window and mixer 32/32. Recording test blocked at `tests/test_audio_recording.cpp:836` by `loop variable 'invalidLoop' creates a copy` under `-Werror,-Wrange-loop-construct`. The same type and loop fail with upstream Clang and GCC. The standalone VST3 host and editor probe passed. The window parity validator passed. |
| `origin/land/basics-1127g` | `66a8d0a9ec7f60fdd6f257adc6be51bcd1738d36` | Production targets only | Passed 54/54, including affected suites 19/19, window and mixer 32/32, acceptance 3/3. Recording test blocked at `tests/test_audio_recording.cpp:836` by `loop variable 'invalidLoop' creates a copy` under `-Werror,-Wrange-loop-construct`. The same type and loop fail with upstream Clang and GCC. The standalone VST3 host and editor probe passed. |
| `origin/land/basics-1127g` | `d307da1949fb568bf926e8dc5eb56de8bf26ac18` | Production targets only | Passed 35/35, including affected suites 3/3, window and mixer 32/32. Recording test blocked at `tests/test_audio_recording.cpp:836` by `loop variable 'invalidLoop' creates a copy` under `-Werror,-Wrange-loop-construct`. The same type and loop fail with upstream Clang and GCC. The window parity validator passed. |
| `origin/basics/look-chain` | `040e4116fdd1cdaf20b745eda9c8f3a7e265eaa1` | Production targets only | Passed 39/39, including affected suites 7/7, window and mixer 32/32. Recording test blocked at `tests/test_audio_recording.cpp:836` by `loop variable 'invalidLoop' creates a copy` under `-Werror,-Wrange-loop-construct`. The same type and loop fail with upstream Clang and GCC. |
| `origin/basics/recording-chain` | `284e16458d4386be0c1d876c02ec421ff16a8185` | Production targets only | Passed 44/44, including affected suites 9/9, window and mixer 32/32, acceptance 3/3. Recording test blocked at `tests/test_audio_recording.cpp:836` by `loop variable 'invalidLoop' creates a copy` under `-Werror,-Wrange-loop-construct`. The same type and loop fail with upstream Clang and GCC. |
| `origin/basics/recording-chain` | `71252c4f156d072876b41bab386219d3a2d82cab` | Production targets only | Passed 40/40, including affected suites 5/5, window and mixer 32/32, acceptance 3/3. Recording test blocked at `tests/test_audio_recording.cpp:836` by `loop variable 'invalidLoop' creates a copy` under `-Werror,-Wrange-loop-construct`. The same type and loop fail with upstream Clang and GCC. |
| `origin/land/basics-1127f` | `869078ae293100dd58ae2c5a2e733c3566f5c31b` | Yes | Passed 37/37, including affected suites 5/5, window and mixer 32/32. |
| `origin/basics/look-chain` | `77f611a51345739db40f589414323384f8d310d2` | Production targets only | Passed 36/36, including affected suites 4/4, window and mixer 32/32. Recording test blocked at `tests/test_audio_recording.cpp:836` by `loop variable 'invalidLoop' creates a copy` under `-Werror,-Wrange-loop-construct`. The same type and loop fail with upstream Clang and GCC. |
| `origin/basics/look-chain` | `0350536107712187d11eccadd637195ca183f775` | Production targets only | Passed 35/35, including affected suites 3/3, window and mixer 32/32. Recording test blocked at `tests/test_audio_recording.cpp:836` by `loop variable 'invalidLoop' creates a copy` under `-Werror,-Wrange-loop-construct`. The same type and loop fail with upstream Clang and GCC. |
| `origin/basics/look-chain` | `2affb764e927c8e992f4f6df651f92df581f5cde` | Production targets only | Passed 35/35, including affected suites 3/3, window and mixer 32/32. Recording test blocked at `tests/test_audio_recording.cpp:836` by `loop variable 'invalidLoop' creates a copy` under `-Werror,-Wrange-loop-construct`. The same type and loop fail with upstream Clang and GCC. |
| `origin/basics/look-chain` | `9b50a04d4f43988b28cffdbcb1b2b0309ff7f8e1` | Production targets only | Passed 36/36, including affected suites 4/4, window and mixer 32/32. Recording test blocked at `tests/test_audio_recording.cpp:836` by `loop variable 'invalidLoop' creates a copy` under `-Werror,-Wrange-loop-construct`. The same type and loop fail with upstream Clang and GCC. |
| `origin/basics/look-chain` | `8a670768637878ecb9a959e9cd670f5e0883d2e3` | Production targets only | Passed 48/48, including affected suites 13/13, window and mixer 32/32, acceptance 3/3. Recording test blocked at `tests/test_audio_recording.cpp:836` by `loop variable 'invalidLoop' creates a copy` under `-Werror,-Wrange-loop-construct`. The same type and loop fail with upstream Clang and GCC. |
| `origin/basics/look-chain` | `6fd1d48a14e052299462fa9ce50f4cb9024a72b3` | Production targets only | Passed 35/35, including affected suites 3/3, window and mixer 32/32. Recording test blocked at `tests/test_audio_recording.cpp:836` by `loop variable 'invalidLoop' creates a copy` under `-Werror,-Wrange-loop-construct`. The same type and loop fail with upstream Clang and GCC. |
| `origin/basics/look-chain` | `5c3b9050b4a6de13e2ae8120132338776047bf91` | Production targets only | Passed 35/35, including affected suites 3/3, window and mixer 32/32. Recording test blocked at `tests/test_audio_recording.cpp:836` by `loop variable 'invalidLoop' creates a copy` under `-Werror,-Wrange-loop-construct`. The same type and loop fail with upstream Clang and GCC. |
| `origin/basics/look-chain` | `fbd630402924b7714630e1f42872cb5d95509337` | Production targets only | Passed 35/35, including affected suites 3/3, window and mixer 32/32. Recording test blocked at `tests/test_audio_recording.cpp:836` by `loop variable 'invalidLoop' creates a copy` under `-Werror,-Wrange-loop-construct`. The same type and loop fail with upstream Clang and GCC. |
| `origin/basics/look-chain` | `8ebf288fa4dc1731fad6a5197b390631c0189069` | Production targets only | Passed 35/35, including affected suites 3/3, window and mixer 32/32. Recording test blocked at `tests/test_audio_recording.cpp:836` by `loop variable 'invalidLoop' creates a copy` under `-Werror,-Wrange-loop-construct`. The same type and loop fail with upstream Clang and GCC. |
| `origin/basics/mac-chain` | `caa33c5356a7e96a680f8d6011a8a6f7fbceda94` | App only | M4 `6a14eabc` releases the mixview palette image cache during JUCE shutdown. The app passed 38/38, including window and mixer 32/32, acceptance 3/3 and session 3/3. Native smoke exited without leak diagnostics. The main merge also passed the engine-owned recording and session suites with the default reserve. Clip and Warp playback, including both compressed identity cases, passed with a 512 MiB scratch test reserve because local free space was below the 2 GiB default. |
| `origin/land/basics-1127g` | `007397e7ec8daa73889a53d93e49b21fe306f215` | App only | The app passed 37/37, including window and mixer 32/32 and recording and session 5/5. The recording test compiles with Apple Clang warnings as errors. Relative to d307da19, this revision only changes that test to take each loop item by reference. |
| `origin/land/basics-1127h` | `5cd62ffc4c295bbca77f25c5a692ed834a269fb8` | App only | The landing carries the M4 palette image teardown fix. The app passed all 35 window, mixer and session checks, including the Apple image-leak check. Native smoke exited 0 without leak diagnostics. Built on a temporary RAM volume because the local drive was below the space required for the native build. |
| `origin/land/basics-1127i` | `ed0f2aa18795792818fd3581793c6030e2a2a9b1` | No | An Apple Clang 21 syntax build of the exact committed header failed at `src/adi/audio/warp.hpp:74:52`. Apple libc++ requires a trivially copyable type for `std::atomic<std::shared_ptr<const WarpResult>>`. Both Warp files match the earlier failing speed heads. Mac fix `4679066f` is available. This build error gates the runtime suites. The strict Ninja core compile reproduced the same diagnostic. With `4679066f` applied in the scratch checkout, all 50 production targets built and the head passed 53/53 checks, including window and mixer 33/33, acceptance 3/3 and affected suites 17/17. |
| `origin/basics/recording-chain` | `d1f309b3830a677e5106b598834f3524a3890da8` | Yes | Passed 49/49, including 32 window and mixer, 3 acceptance, and 14 affected checks. The standalone VST3 host and editor probe passed. |
| `origin/basics/speed-chain` | `ec76ee758c840d3bc47d614924b3932b06f45c47` | No | Apple libc++ rejected `std::atomic<std::shared_ptr<const WarpResult>>` at `src/adi/audio/warp.hpp:74` with a trivially-copyable requirement. The build stopped before the suites could start. The Warp source matches the earlier failing speed head and Mac fix `4679066f` is available. |
| `origin/basics/clips-chain` | `84aeae3dc979e85acb60f613efee06cd54e94499` | Yes | Passed 47/47, including 32 window and mixer, 3 acceptance, and 12 affected and session checks. |
| `origin/basics/tracks-chain` | `7bd59032cefacc0b7837a728e1c65b8afd5bf3b4` | No | The strict Ninja core compile stopped at `src/adi/audio/warp.hpp:74`. Apple libc++ reported the trivially-copyable requirement for `std::atomic<std::shared_ptr<const WarpResult>>`. The build error gates the runtime suites. Published Mac fix `4679066f` addresses this declaration. With `4679066f` applied in the scratch checkout, all 50 production targets built and 44/44 checks passed, including window and mixer 33/33, acceptance 3/3, and affected and session 8/8. |
| `origin/land/basics-1127i` | `2c59ae005192a2d6540deebefc6952e9e0c62859` | Yes | This head carries the SC-194 Apple libc++ fix. All 50 production targets built. Passed 53/53, including window and mixer 33/33, acceptance 3/3, and affected and session 17/17. |
| `origin/basics/clips-chain` | `ee2964cf657a9d058cd86e0ff1ccfbcb0764b81b` | Yes | All 50 production targets built. Passed 41/41, including window and mixer 32/32, acceptance 3/3, and affected and session 6/6. |
| `origin/basics/tracks-chain` | `24ab441d99bdf1309a1899eaddf69554fa01b8cb` | Yes | All 50 production targets built. Passed 46/46, including window and mixer 33/33, acceptance 3/3, and affected and session 10/10. This head incorporates the Apple libc++ WarpTask fix from 1127i and the Mixer View sends change. |
| `origin/basics/tracks-chain` | `c5ffe712a46c0d444c7b9a39ad02e0ede6cb6eb3` | Yes | All 50 production targets built. Passed 40/40, including window and mixer 33/33, acceptance 3/3, and affected and session 4/4. The shell suite exercises Arrangement Main Cue Out and Cue Volume, shared settings across views, and complete stereo output pairs. |
| `origin/basics/tracks-chain` | `03da2ac8633f61ddc350711292d33303934c71cf` | Yes | All 50 production targets built. Passed 40/40, including window and mixer 33/33, acceptance 3/3, and affected and session 4/4. The shell suite exercises assigning track colors to main clips, take lanes, and nested group contents, with one Undo. |
| `origin/basics/tracks-chain` | `572400342667a00082a01f8e17f0a2695869192d` | Yes | All 50 production targets built. Passed 41/41, including window and mixer 33/33, acceptance 3/3, and affected and session 5/5. The shell suite covers focused Monitor reset and the Track Activator accent for Monitor In. |
| `origin/basics/analysers-chain` | `ab3547fd0ffefe837a6a8a1332fed2329461f97b` | Yes | All 50 production targets built. Passed 40/40, including window and mixer 33/33, acceptance 3/3, and affected and session 4/4. Checks include Auto Gain cross-rate DSP, envelope metering, shared analysis, and the spectrum slope. |
| `origin/basics/clips-chain` | `aaad35490a8e714709300efc42b2e8ca42001f66` | Yes | All 50 production targets built. Passed 40/40, including window and mixer 32/32, acceptance 3/3, and affected and session 5/5. The shell suite exercises the Sample Editor waveform, marker and loop drags, insert point, and ruler zoom. |
| `origin/land/basics-1127i` | `cb7273acd59a6943d530b46c787b8706e747b65b` | Yes | All 50 production targets built. Passed 53/53, including window and mixer 33/33, acceptance 3/3, and affected and session 17/17. Reran the landing checks on the exact merged documentation revision. All five repository validators also passed. |
| `origin/basics/clips-chain` | `3983e95868b7de4015e2139786cf6a5f5b9e5530` | Yes | All 50 production targets built. Passed 43/43, including window and mixer 32/32, acceptance 3/3, and affected and session 8/8. Checks cover manual source BPM, Warp without detected onsets, and half and double retiming. |
| `origin/basics/midi-chain` | `3d9ff5be41dfe430992febf226827c67e9752b27` | Yes | All 50 production targets built. Passed 54/54, including window and mixer 32/32, acceptance 3/3, and affected and session 19/19. The standalone VST3 probe also passed. |
| `origin/basics/tracks-chain` | `e2fd2cf6fa34c8aae1171ecef917be7f80b3253b` | Yes | All 50 production targets built. Passed 40/40, including window and mixer 33/33, acceptance 3/3, and affected and session 4/4. The shell suite covers the Cmd-arrow reorder shortcut, nested group boundaries, and one Undo with synthetic JUCE keys. |
| `origin/basics/analysers-chain` | `43c4a5bee93149715a683a0b3ebd3cd49abb5055` | Yes | All 50 production targets built. Passed 40/40, including window and mixer 33/33, acceptance 3/3, and affected and session 4/4. The window suites cover Filled Spectrum traces, local reset, and Mix View and Info rendering. |
| `origin/land/basics-1127j` | `e0f00f0d86e5c2dc9c3d247c353ed4ce9ba731a0` | Yes | All 50 production targets built. Passed 40/40, including window and mixer 33/33, acceptance 3/3, and affected and session 4/4. Includes the Analysers stack and ADR-0262. The shared analysis and window checks exercise spectrum, goniometer, third-octave bands, period scope, and color waveform. All five repository validators also passed. |
| `origin/basics/analysers-chain` | `6e1b969551379fc4d3f49451b9a22390c4fa351e` | Yes | All 50 production targets built. Passed 40/40, including window and mixer 33/33, acceptance 3/3, and affected and session 4/4. Checks cover the passive stereo analysis tap, meter DSP, and Main meter rendering. |
| `origin/basics/analysers-chain` | `ff0e566b46a7f797b8c520fe6f7685906cc52f4b` | Yes | All 50 production targets built. Passed 39/39, including window and mixer 33/33, acceptance 3/3, and affected and session 3/3. The shared spectrum suite checks rendered Phase goniometer traces, four-frame persistence, freeze, and clear. |
| `origin/basics/analysers-chain` | `31d621d0c743bb769ead41d771cb7d5973b737d0` | Yes | All 50 production targets built. Passed 39/39, including window and mixer 33/33, acceptance 3/3, and affected and session 3/3. Shared analysis and window checks cover Third-Octave Bands, held peak markers, and the resampled mono period scope. |
| `origin/basics/analysers-chain` | `d83ec6f3447ba0d7314493399846e65e7e4978f6` | Yes | All 50 production targets built. Passed 39/39, including window and mixer 33/33, acceptance 3/3, and affected and session 3/3. Shared analysis and window checks cover the two-second color waveform, frequency bands, scrolling, freeze, and clear. |
| `origin/basics/midi-chain` | `2d12f83a3a0305fb7dd22afa15d1a88b4bfb5b6f` | Yes | All 50 production targets built. Passed 54/54, including window and mixer 33/33, acceptance 3/3, and affected and session 18/18. This merge includes the speed landing and the MIDI Clip View fixture. The standalone VST3 probe also passed. |
| `origin/basics/plugins-chain` | `1e5f0c78cd1cb6325f68bfa43725eaa88cfdd42e` | Yes | All 50 production targets built. Passed 41/41, including window and mixer 33/33, acceptance 3/3, and affected and session 5/5. The plug-in checks cover VST3 program selection and preset-file loading. The standalone VST3 probe also passed. |
| `origin/basics/clips-chain` | `981baad23b87aaafc15b80678a0a89568b623118` | Yes | All 50 production targets built. Passed 56/56, including window and mixer 33/33, acceptance 3/3, and affected and session 20/20. This revision integrates the speed landing and canonicalizes the VST3 fixture path for the CLI render check. |
| `origin/basics/clips-chain` | `58017abdace734bad68713e723559e7078698b8f` | Yes | All 50 production targets built. Passed 42/42, including window and mixer 33/33, acceptance 3/3, and affected and session 6/6. Clip and window checks cover Reverse Clip(s), selected ranges, loop repeats, and Undo. |
| `origin/basics/browser-chain` | `da5adae5a60d15a38ca3d6d3844a44a21d6bb06b` | No | Strict Apple Clang build stopped at `src/juce/ui_main.cpp:1138:13` in the Quit callback. `error: lambda capture 'this' is not used [-Werror,-Wunused-lambda-capture]`. The app build gated the runtime suites. The existing author fix `a7d02bcfe` removes the unused capture and qualifies the static JUCE `quit()` call. |
| `origin/basics/browser-chain` | `0cb6389f161984b93807752ae09498d3639fe713` | No | Exact-head strict `adi_app` compile reproduced `src/juce/ui_main.cpp:1138:13`: `error: lambda capture 'this' is not used [-Werror,-Wunused-lambda-capture]`. A minimal upstream Clang Linux-target compile reproduced the diagnostic. The author fix `a7d02bcfe` first appears in Browser head `e6ff43de`. |
| `origin/basics/browser-chain` | `e6ff43de1bfadf7abf7ac2a8a45f290d43852ec7` | Yes | The author Quit callback fix restored all 51 production targets. Passed 38/39, including session and all three acceptance checks. `adi_ui_shell_tests` ended with `4344 checks, 6 failures`: `root-default`, `root-playing`, `root-swapped`, `arrangement`, and `live-parity` each differed by 614 pixels, and `root-default-midgrey` by 611. Every difference is in the unmasked Browser labels One Shot and Sampler at y=85–116. The Mac and reference images show the same strings with different platform-font rasterization. The full shell suite passed on this head with the test-only mask published as `8af1e0fe`. |
| `origin/basics/browser-chain` | `d205b620e9dee141c5f33f9cc6479954d1fb4e33` | Yes | All 51 production targets built. Passed 39/40, including all session, library and acceptance checks. `adi_ui_shell_tests`: `4358 checks, 6 failures`. The six exact PNG comparisons reproduce the same Browser device-label rasterization differences as `e6ff43de` (614 pixels each, 611 in Mid grey). The Places fixture completed. |
| `origin/basics/mac-chain` | `8af1e0fe812b2b3b50a26f54d69196580585b0c4` | Yes | All 50 production targets built. Passed 41/41, including window and mixer 33/33, acceptance 3/3, and affected and session 5/5. Browser device labels compare independently of platform font rasterization. The main merge retains both the compressed identity playback regression and the armed Auto MIDI refresh guard. |
| `origin/basics/browser-chain` | `2a3da1da434ff40b1f0fb91c7fb0c9e8908cace2` | Yes | All 51 production targets built. Passed 39/40. `adi_ui_shell_tests`: `4374 checks, 6 failures`. The six rendered reference checks repeat the Browser label rasterization differences confirmed on `e6ff43de` (614 pixels each, 611 in Mid grey). Mac test fix `8af1e0fe` addresses those label comparisons. The shell and library checks exercise expandable folders in indexed and read-only Places, including empty folders and keyboard navigation. |
| `origin/basics/browser-chain` | `7a1e22ab922299e2e1523f815fea9441913e85a4` | Yes | All 51 production targets built. Passed 39/40. `adi_ui_shell_tests`: `4388 checks, 6 failures`. The six rendered reference checks repeat the Browser label rasterization differences confirmed on `e6ff43de` (614 pixels each, 611 in Mid grey). Mac test fix `8af1e0fe` addresses those label comparisons. The sample audition checks cover decoded audio, Cue gain and channels, and isolation from concurrent recording. |
| `origin/basics/tracks-chain` | `7c7106df33a39ef129eb2563763ce415a4752a49` | Yes | All 50 production targets built. Passed 41/41, including window and mixer 33/33, acceptance 3/3, and affected and session 5/5. The shell suite covers Browser sample drops over Sampler controls, Undo, and preserving device drops. This revision also includes the Analysers landing. |
| `origin/land/basics-1127j` | `229ddcc0f3a2c8bd43174b802dda1b00ca204ad4` | Yes | All 50 production targets built. Passed 40/40, including window and mixer 33/33, acceptance 3/3, and affected and session 4/4. Reran the landing checks with the documentation update for ADR-0262. All five repository validators also passed. |
| `origin/land/basics-1127k` | `0a4d4c9fec9dce21303250ae88c40ca51d3efd13` | Yes | All 51 production targets built. Initial pass 68/70: `adi_clip_playback_tests` reported `decode.no_space` and `adi_warp_playback_tests` reported `FAIL a reopened project reuses the complete prepared warp`. After removing generated test executables and restoring 4.1 GiB free, both unchanged suites passed under the default cache reserve, for 70/70 across the exact-head run and retry. All five repository validators and the standalone VST3 probe passed. |
| `origin/land/basics-1127k` | `5787d7ab856fdcc820b73c8cde3b49e423373957` | Yes | All 51 production targets built. Passed 39/39, including window and mixer 33/33, acceptance 3/3, and affected and session 3/3. The Settings folder chooser revision changes a local variable to fix MSVC C4458. The Mac shell suite covers the chooser. |
| `origin/basics/tracks-chain` | `3e7ad45b5c4fb12e8bfd49eaf3767b9fa296918b` | Yes | All 50 production targets built. Passed 39/39, including window and mixer 33/33, acceptance 3/3, and affected and session 3/3. Checks cover saving and recalling device default presets, panel layouts, replacement, and explicit preset precedence. |
| `origin/basics/tracks-chain` | `e1fdf54abba2f90da307ea9f4ef1b157a25f5eeb` | Yes | All 50 production targets built. Passed 40/40, including window and mixer 33/33, acceptance 3/3, and affected and session 4/4. The shell suite covers Device Chain keyboard navigation, Cmd+V and menu Paste at the chain end, stale selection handling, and Undo. |
| `origin/basics/clips-chain` | `20e01f6ed46cd8d1c11fafabdff672866e326a9c` | Yes | All 50 production targets built. Passed 46/46 across the run and retry, including audio-drop overlap replacement and Undo. Initially `adi_clip_playback_tests` emitted `decode.no_space` and `adi_warp_playback_tests` failed to reuse a prepared warp on reopen. Both passed unchanged at 2.7 GiB free after pruning generated test binaries, with the default cache reserve. |
| `origin/basics/clips-chain` | `1d928b03ac2da45892959507a541df940624e669` | Yes | All 50 production targets built and all 33 window and mixer checks passed. The initial acceptance link stopped with `ld: write() failed, errno=28 (No space left on device)`. After removing generated build outputs, the unchanged head passed all three acceptance checks and four affected and session checks, for 40/40 across the run and recovery. |
| `origin/basics/clips-chain` | `4afaf19af84fbb72fedf99dc92a1732489772750` | Yes | All 50 production targets built. Passed 40/40, including window and mixer 33/33, acceptance 3/3, and affected and session 4/4. Checks cover editing an active loop when Warp is turned off, legacy single-pass playback, and waveform mapping. A scratch regression failed in `adi_ui_document_tests`: `Legacy waveform first column: 207–257 frames, expected 7–57` for an invalid legacy loop whose offset is past the saved physical End. The existing playback fixture resets to source frame 7. The waveform offset calculation is shared code. |
| `origin/basics/clips-chain` | `1d3847aba929436f3b6da7de42fb953d3f92bb40` | Yes | All 50 production targets built. Passed 36/36 across the run and retry, including 33 window and mixer and three affected and session checks. The shell suite covers Sample Editor zoom history and Cmd+I. Clip playback initially reported `decode.no_space` and passed unchanged after clearing generated files and restoring 2.4 GiB free. |
| `origin/basics/clips-chain` | `dee12a86a9fd5df89389c1adc58730bc69d8b968` | Yes | All 50 production targets built. Passed 37/37 across the run and retry, including 33 window and mixer and four affected and session suites. The shell suite covers Sample Editor scrub and Play routing. On the initial run, `adi_warp_playback_tests` reported `FAIL a reopened project reuses the complete prepared warp`. The unchanged clip and Warp playback tests both passed when rerun serially at 2.3 GiB free after clearing generated binaries. |
| `origin/land/basics-1127k` | `d2d5b4a4c1cc74a8d72c02083e70562308550f63` | Yes | All 51 production targets built. Passed 38/38, including window and mixer 33/33, acceptance 3/3 and affected and session 2/2. The strict Debug shell and appearance suites passed. A separate macOS Release CMake configure verified that both the shell library and test compile with NDEBUG and omit JUCE_LOG_ASSERTIONS. An executable probe using the exact `AssertionWatch`, the pinned JUCE core, and the same conditional definition printed `AssertionWatch logged 0 assertion(s), shell check expects 1` and exited 1 in Release. Debug logged one and exited 0. The unconditional shell check at `tests/test_ui_shell.cpp:21424–21426` runs before submode selection. This is shared optimized-build test behavior. |
| `origin/basics/clips-chain` | `6732fe3900f501670f60438f2e9ea1836be2eb0b` | Yes | All 50 production targets built. Passed 37/37 across the run and retries, including 33 window and mixer and four affected and session suites. The initial clip test reported `decode.no_space`. Clip playback passed unchanged after the first storage cleanup. Warp initially and on the first retry reported `FAIL a reopened project reuses the complete prepared warp`. The unchanged Warp executable passed alone after removing the rest of the generated build outputs and restoring 2.9 GiB free. The shell and Warp actions checks cover six modes and stored transpose for Re-Pitch. |
| `origin/basics/clips-chain` | `9dd3e871dd2d0998e2c96a399949a7484f217ec6` | Yes | All 50 production targets built. Passed 37/37, including window and mixer 33/33 and affected and session 4/4. The shell and media checks cover Sample Editor source details and revealing exact source media through the Browser. |
| `origin/basics/clips-chain` | `ef907c196090930c8a7a175e840a5667b3d333d3` | Yes | All 50 production targets built. Passed 40/40, including window and mixer 33/33 and affected and session 7/7. Checks cover clip Pitch and Detune, unwarped PCM and FLAC transposition, and matching waveform timing. |
| `origin/basics/clips-chain` | `4491344e3f8008301c8f11b46df59a2a7478e941` | Yes | All 50 production targets built. Passed 38/38, including window and mixer 33/33 and affected and session 5/5. The shell and Warp suites cover adding, dragging, and deleting interior Warp markers while retaining fixed endpoints. |
| `origin/basics/browser-chain` | `f2c761cd85dc60015503117ee41596134fb9f7c4` | Yes | All 51 production targets built. Passed 36/37. `adi_ui_shell_tests`: `4394 checks, 6 failures`. The six rendered reference checks repeat the Browser label rasterization differences confirmed on `e6ff43de` (614 pixels each, 611 in Mid grey). Mac test fix `8af1e0fe` addresses those label comparisons. The shell suite covers preview footer visibility, stable list height, and the reset when switching lists or entering Hot-Swap. |
| `origin/basics/browser-chain` | `f23561dc80f72fec46d3a3ef88c30acab5067a65` | Yes | All 51 production targets built. Passed 37/38. `adi_ui_shell_tests`: `4403 checks, 6 failures`. The six rendered reference checks repeat the Browser label rasterization differences confirmed on `e6ff43de` (614 pixels each, 611 in Mid grey). Mac test fix `8af1e0fe` addresses those label comparisons. Tests with injected output masks cover sparse Cue Out pairs, routing isolation, and removal of the missing-pair notice after reconnect. |
| `origin/land/basics-1127e` | `ca1c6870df649473bad03d1cbedecce82fce2159` | Yes | All 50 production targets built. Passed 40/40 runnable checks, including window and mixer 31/31, acceptance 3/3 and affected and session 6/6. Exact earlier landing revision recovered from the public push activity. |
| `origin/land/basics-1127e` | `561ed0c2600cca329fde21b2ad9b47ce4a2c91c3` | App and runnable targets | The player used the missing `DeviceBridge::lastError` member at `src/juce/play.cpp:832`, `:852`, and `:853`. Its shared fix is `357647ae`. Passed 40/41 runnable checks including Settings, session and all three acceptance suites. The shell reported `3569 checks, 2 failures` for the exact SC-246 Cue Volume comparisons, fixed by `78dac0fd`, and reported 50 live instances each of `CoreGraphicsPixelData`, `MemoryBlock`, and `ImagePixelData` at shutdown. |
| `origin/land/basics-1127k` | `2eaab0bc9044eda02480ed70f6654df8276fcb55` | Yes | All 51 production targets built. Passed 49/49 runnable checks, including window and mixer 33/33, acceptance 3/3 and affected and session 13/13. Includes the serial library suite, the Release assertion guard, and decimal parsing fallback. The Release configuration and all five repository validators passed. A separate strict native Ninja Release build with JUCE on, Pd off and an isolated `ADI_HOME` passed `adi_ui_shell_tests` with `4295 checks, 0 failures` in 9.98 s. The earlier deliberate assertion was absent. The test emitted three non-failing notices about missing Mac keymap goldens. |
| `origin/land/basics-1127k` | `fdeba8fea7da1218e785865adef69566bd32c777` | Yes | All 51 production targets built. Passed 49/49 runnable checks, including window and mixer 33/33, acceptance 3/3 and affected and session 13/13. Exact earlier landing merge recovered from the push activity. All five repository validators passed. |
| `origin/land/basics-1127e` | `4535b93afe8f4ef4104da23a74bea2b3627b2d6e` | App and runnable targets | The app and runnable production targets built. `adi_play` stopped at `src/juce/play.cpp` lines 832, 852, 853 with `error: no member named 'lastError'`. The shared bridge defect was fixed upstream by `357647ae`. Passed 42/42 runnable checks, including window and mixer 32/32, acceptance 3/3 and affected and session 7/7. This revision includes the peerless window test changes. |
| `origin/land/basics-1127i` | `956d36454316d2e48635b891a3c679f62f077fd0` | Yes | All 50 production targets built. Passed 38/38 runnable checks, including window and mixer 33/33, acceptance 3/3 and affected and session 2/2. The changed parity floor data passed the repository validators. |
| `origin/basics/browser-chain` | `6286d5a3777fa8a82ddd9b53e91c3b192820d9b7` | Yes | All 51 production targets built. Passed 39/40 runnable checks. `adi_ui_shell_tests` reported `4419 checks, 9 failures`. Six repeats are the known device name comparisons. `devices`, `mixer`, and `mixer-view` each differed by 8,020 pixels. The same mask of 21 Browser content text rows differs in all three images, and all pixels outside those rows match the updated references. |
| `origin/basics/look-chain` | `02bf4001cfa4ea57fdeca474c6c6ab356e768c11` | App and runnable targets | The strict player build stopped at `src/juce/play.cpp:832:74`, `:852:16`, and `:853:62` with `error: no member named 'lastError' in 'adi::device::DeviceBridge'`. Passed 41/42 runnable checks including window and mixer 30/31, acceptance 3/3, and affected and session 8/8. The recording suite compiled and passed. The shell failed both exact SC-246 Cue Volume comparisons, fixed by `78dac0fd`. |
| `origin/basics/look-chain` | `842c8114503fd15fee8d1406c949e66048157247` | App and runnable targets | The strict player build stopped at `src/juce/play.cpp:832:74`, `:852:16`, and `:853:62` with the missing `DeviceBridge::lastError` member. Passed 34/35 runnable checks including window and mixer 30/31 and affected and session 4/4. Recording compiled and passed. The shell reproduced both exact SC-246 Cue Volume comparisons, fixed by `78dac0fd`. |
| `origin/land/basics-1127k` | `8590aea4e9ff54c43ee6b0d45bd93bb05fd9c6c0` | Yes | All 51 production targets built. Passed 40/40 runnable checks, including window and mixer 33/33, acceptance 3/3 and affected and session 4/4. Verified Save a Copy media rebasing and project replacement on Mac. The new canonical path branch is Windows-only. |

## Nine-step window walk

All nine steps were exercised. Five findings and the recording and reopen retests are documented in [the walk report](https://github.com/arieladi/Adi/blob/walk/macos/adi_daw/collab/walk/2026-11-27-macos.md).

## Accessibility permission

macOS initially denied Accessibility and event posting to the shell session. After approval in System Settings, both system preflight checks returned true.

## For the director

macOS granted the rebuilt app audio-input authorization. The live retest recorded and played the BlackHole tone at 440 Hz and about −29.03 dBFS RMS per channel.

A separate launch of the newer `1127e` bundle prompted for fresh audio-input approval before its window opened. The live SC-20 waveform retest remains pending.

The host returned `No space left on device` during standing fetches. Clearing generated ADI binaries and JUCE build helpers restored fetches, and a temporary RAM volume supplied space for the 1127h native build. After the drive filled again, I switched to read-only Git ref polling.

The Mac restarted at 11:06 local time and cleared the temporary checkout and build artifacts. I restored the watch from the pushed report. macOS still granted Accessibility and event posting after the restart.

## Director test build, 30 November 2026

- Built `origin/main` at `787c4ebe3c26a46237809fd7234c1e52d12427fc` as a native Apple Silicon arm64 Release app with JUCE and Pd enabled.
- The app is at `~/Applications/ADI Director Test/ADI.app` and its bundle contains 62.9 MiB (65,975,758 bytes). Open that copy in Finder. It uses `~/Applications/ADI Director Test/Director Data 2026-11-30` as its `ADI_HOME`, which was created empty. Verified the bundle on disk and left it closed for the director.

### Headless suites

**370 passed, 0 failed, 0 skipped.** Ran CTest with the native Debug configuration, JUCE off, Pd on, and acceptance enabled. WTS-01 session acceptance passed. The two suites labeled `performance` were excluded by the filter. Both `adi_agent_log_tests` and `adi_agent_runtime_tests` passed.

The test executables and fixtures are in `~/Applications/ADI Director Test/Headless Tests 2026-11-30` (8.9 GiB). Removed the Release intermediates and headless compiler objects. Free disk after cleanup and testing was **11.6 GiB**.

## Director test build, 1 December 2026

Apple Silicon Mac, macOS 26.6.2, Xcode 27.0 / Apple Clang 21.0.0, CMake 4.3.3, Ninja 1.13.2.

- **Commit tested:** `origin/main` at `21e5aaab6637ca905edcdedcf6abc94c8e0b62eb` ("Merge pull request #859 from arieladi/land/basics-1201a"). External code from `tools/fetch_external.sh --with-juce` (JUCE 9.0.5 `d60b7a780`, libpd 0.16.1 `ba0dc6326`).
- **Build:** one Ninja tree, `CMAKE_BUILD_TYPE=Release`, `CMAKE_OSX_ARCHITECTURES=arm64`, `ADI_WITH_JUCE=ON`, `ADI_WITH_PD=ON`, `ADI_ACCEPTANCE=ON`. All 2,092 steps built. The app, every test suite and the VST3 proofs below come from that tree.
- **App:** `~/Applications/ADI Director Test/ADI.app` replaced the 30 November app. arm64 only, 66,611,806 bytes (63.5 MiB). Its `Info.plist` sets `LSEnvironment` `ADI_HOME` to `~/Applications/ADI Director Test/Director Data 2026-12-01`, which was created empty. The bundle is re-signed ad hoc and `codesign --verify --deep --strict` passes. `Director Data 2026-11-30` and its two songs were left as they were. Not launched.
- **For the director:** open `ADI.app` in that folder from Finder. Launching it this way picks up the new settings folder by itself. The first time this build opens a song saved by an earlier build, it upgrades the file from format 1.23 to 1.24. Before it does, it writes a copy named `Before upgrade from 1.23-<time>.adi` next to the song (`Store::copyBeforeMigration`, `kSchemaMinor = 24`).
- **Space:** before building I deleted `Headless Tests 2026-11-30` (8.9 GiB of test programs and intermediates). Its CTest log and XML, plus the 30 November Release build log, are kept in `Previous Test Reports 2026-11-30`. Free space was 18 GiB before the build, so the build fit.

### Headless suite

`ctest -LE performance --parallel 8` registered 400 suites with JUCE and acceptance on. It excluded the two `performance` suites and included the 7 `pending` and 2 `acceptance` suites.

**Run 1: 392 passed, 8 failed.** The 50× `adi_agent_log_tests` loop below ran at the same time. This was the first launch of every new binary, and the run took 397 s.

| Suite | Its message |
|---|---|
| `adi_agent_log_tests` | `FAIL all three child writers append successfully` · `child first said: append 1 of 8 failed after 0 ms: the lock could not be opened or taken: last system error 2 (No such file or directory)` (the same for child second) · `FAIL competing processes lose no entries` · `FAIL every appended entry has a distinct chronological position` |
| `adi_scan_self_test_tests` | `FAIL: positive control proves the actual helper loads the owned CLAP exactly once when explicitly scanned` · `FAIL: three unchanged actual-helper probes including reopen retain one module initialization` · `FAILED -- helper self-test: 16 checks, 2 failure(s)` |
| `adi_audiogridder_transport_tests` | `subprocess.TimeoutExpired: ... adi_audiogridder_transport_tests 1 duplicate-binding timed out after 2 seconds` |
| `adi_remote_session_tests` | `Catalogue runtime could not be loaded for the render. server #7: Fixture: Catalogue runtime [clap] uid org.adi.catalogue.runtime: server plug-in VST3-12ab: TCP operation timed out` · `render` child exit status 1 |
| `adi_remote_tcp_playback_tests` | `actual = messages.get(timeout=8)` → `_queue.Empty` |
| `adi_native_plugin_transport_tests` | `subprocess.TimeoutExpired: ... adi_native_plugin_transport_tests 1 loopback timed out after 2 seconds` |
| `adi_native_plugin_host_tests` | `Native host test [clap] uid org.adi.test.native-host: server plug-in org.adi.test.native-host: TCP operation timed out` · `client` child exit status 1 |
| `adi_play_render_tests` | `DISCOVERY_OPERATION {"error":"worker reaches adoption","passed":false}` (203.8 s) |

**Rerun of those 8, one at a time:** 7 passed. Only `adi_agent_log_tests` failed again, with the same message. Its cause and fix are below.

**Run 2, the whole suite again with nothing else running: 399 passed, 1 failed.** All 8 suites from run 1 passed, including `adi_agent_log_tests`. The run took 100 s.

| Suite | Its message |
|---|---|
| `adi_ui_document_tests` | `FAIL the background Bounce starts loading from its pin before the source edit` |

That check waits at most 10 s for the background render dispatch (`tests/test_ui_document.cpp:7168`). The suite then passed 5 of 5 runs on its own, in 19–21 s each. I did not change it.

The seven first-run failures other than `adi_agent_log_tests` hit fixed 2–10 s budgets for a child or a TCP loopback. They all passed with nothing else running. They are timing failures under load, not reproduced failures. That macOS checks each new binary on its first launch would fit the slow first run, but I did not prove it.

### a. Plug-in suites that had only run on Windows: PASS

Each ran alone from the JUCE Release tree. The fixture `fixtures/ADI Expression Test.vst3` is built for macOS by `adi_test_vst3`.

| Suite | Result | Output |
|---|---|---|
| `adi_vst3_key_tests` | **PASS** | `211 checks, 0 failures` |
| `adi_vst3_scanner_tests` | **PASS** | `14 checks, 0 failures` |
| `adi_play_render_tests` | **PASS** (18.5 s) | `PASS -- known VST3 identities and paths require no discovery during instance load` · `PASS -- persistent catalogue hydrates real VST3/CLAP without helper and fails closed on corrupt/blocked metadata` · `DISCOVERY_OPERATION {... "cold_vst3_classes":3, ... "passed":true}` · `DISCOVERY_REFRESH {... "passed":true}` · `ok -- 0.02 s rendered offline; master peak -18.1 dBFS`. Its usage text prints the line `FAILED -- plug-in discovery: plug-in catalogue does not exist` from a negative CLI case, and the suite passes. |
| `adi_acceptance_wts01_vst3` | **PASS** | `WTS01 vst3: 0 FAIL` |
| `adi_scan_self_test_tests` (built with `ADI_SCAN_WITH_VST3=1`) | **PASS** alone, FAIL in run 1 (above) | `SELF_TEST_PACKET {... "formats":["clap","vst3"] ...}` |
| `adi_vst3_probe` (not a CTest) | **PASS** | `PASS -- 331 checks, 0 failure(s)` against the installed Surge XT VST3, including `state is byte-identical across a save/load/save round trip`, 610 parameters, and `JUCE editor: 19 checks, 0 failures` |
| `adi_play --list --fixture` (not a CTest) | **PASS** | It lists all three fixture classes, `ADI Test Plain`, `ADI Test NoteExpr` and `ADI Test MPE`, from the built bundle. It also lists 44 installed VST3 entries out of `68 plugins`, and exits 0. |

`adi_scanner_case_sequence_tests` also loads the VST3 fixture, but `CMakeLists.txt` builds it only `if(WIN32)`, so it cannot run on a Mac. The other suites that name `.vst3` (`adi_scan_cache`, `adi_scan_prune`, `adi_scan_catalogue`, `adi_browser_catalogue`, `adi_builtin_devices`, `adi_mix_document`, `adi_settings`, `adi_tracked_render_queue`, `adi_ui_shell`) only use synthetic paths. They load no VST3, and all of them passed in both full runs.

### b. `adi_agent_log_tests` 50 times: FAIL, fixed on `mac/agent-log-create-race`

The suite ran 50 times in a row on the `main` build while run 1 was going. **41 passed and 9 failed** (runs 4, 7, 9, 10, 20, 24, 32, 36 and 42). Every failure was the same: a child writer's first append fails at 0 ms.

```
[separate processes share one ordered timeline]
  FAIL  all three child writers append successfully
    child second: exited, exit code 3, signal 0, system error 0
    child second said: append 1 of 8 failed after 0 ms: the lock could not be opened or taken: last system error 2 (No such file or directory), possibly left by an earlier step that succeeded
  FAIL  competing processes lose no entries
    16 entries: 8 from first, 0 from second, 8 from third
  FAIL  every appended entry has a distinct chronological position
FAIL -- 31 checks, 3 failure(s)
```

**Cause.** I added temporary logging to each step of `tryLock` (`src/adi/control/consent_file.cpp`). The call that fails is `openat(folder, "<hash>.sqlite.lock", O_RDWR|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK|O_CREAT, 0600)`, and it returns `ENOENT`. The folder is already open and verified at that point, and nothing deletes the lock. A 30-line C program with no ADI code reproduces it. Three forked processes each open one new name with `O_CREAT` in a fresh folder per round:

- With `O_NOFOLLOW`: 8 `ENOENT` in 10,000 rounds.
- Without `O_NOFOLLOW`: 2 `ENOENT` in 10,000 rounds.
- With `O_CREAT|O_EXCL`, then a plain open on `EEXIST`: **0 in 20,000 rounds.**

So on macOS, a non-exclusive create that races another process creating the same name can fail as if the folder were missing.

**Fix.** Branch `mac/agent-log-create-race`, commit `e33f35cb60830288c2bf8215a01d73d5b4bec9d7`, pushed, based on `21e5aaab6`. `openLockFile` creates the lock with `O_CREAT|O_EXCL`. On `EEXIST` it opens the existing file without `O_CREAT`. It retries, up to 32 times, if the file vanished between the two steps. Flags, mode and the ownership checks are otherwise unchanged. Windows is untouched.

**Its test.** `adi_agent_log_tests` gains `[processes creating one lock file at the same instant]`. In each of 50 rounds, four children wait for the same agreed microsecond and then take the lock. Busy is fine; failing to open is not.

- **Without the fix:** this check failed 3 of 3 runs, with 146–150 of 200 children reporting `the lock could not be opened: errno 2 (No such file or directory)`.
- **With the fix, Release and `ADI_WERROR=ON`:** `adi_agent_log_tests` passed **50 of 50**. The other suites that use this lock also passed: `adi_consent_tests`, `adi_agent_runtime_tests`, `adi_app_control_tests`, `adi_control_mcp_tests`, `adi_loopback_bridge_tests`, `adi_plugin_admission_tests` and `adi_rpc_permissions_tests`.

The fix is not on `main` yet, and the installed app is built without it.

### c. `basics/navigation-log` "For win": Mac checks

All navigation commits named there are in the tested `main`: `ec45f941`, `938217f0`, `bdb5ab59`, `7d303e7e`, `855ff7fe` and `c51e41a0`.

Done without hands, on this Mac, from the same Release JUCE tree. The suites drive these features with synthesized JUCE events (wheel, magnify, ruler drags, locator keys, Delete, value controls, the spectrogram crosshair and Info box, the Clip View scale row and Note Editor themes):

| Suite | Result |
|---|---|
| `adi_ui_shell_tests` | PASS in both runs |
| `adi_ui_shared_analysis_tests` | PASS, `777 checks, 0 failures` |
| `adi_ui_window_state_tests` | PASS, `207 checks, 0 failures` |
| `adi_ui_document_tests` | PASS in run 1 and 5 of 5 alone; failed once in run 2 (see above) |

These need the director's hands and eyes in `ADI.app`. I could not do them, because the director launches the app:

1. Real trackpad pinch zoom at the pointer over lanes, track names, both rulers, the scrub area and Overview.
2. Option-pinch resizing the track under the pointer.
3. Control-wheel zooming at the pointer. Command-wheel zooming around the selection.
4. With a real Mac mouse: one wheel notch zooms ×1.6, and Shift-wheel pans sideways and pauses Follow.
5. Physical Cmd-click resetting a value control. Control-click opening context menus. Pressing or releasing Shift during a value drag.
6. Pen-tablet cursor behaviour on value controls.
7. Keyboard focus after the metronome menu opens a level editor.
8. Pointer polling and Info box clicks over the compact spectrogram. The three new Clip View controls (Scale, Root, Name) at his display scale.
9. In Live on his Mac, for Win: the scale chooser while Scale Mode is off, and the selection span after moving disjoint clips.

The remaining items in that section are design notes and rulings for Win, not Mac checks.

### Files and space after

- `~/Applications/ADI Director Test/Build 2026-12-01` holds the test programs, fixtures and CTest files (5.8 GiB). Rerun it with `ctest --test-dir "…/Build 2026-12-01" -LE performance`. I deleted its object files, static libraries and the duplicate app bundle, and confirmed a suite still runs. I also removed the scratch fix build, the worktree, and the temporary logging in `consent_file.cpp`.
- Logs are next to it: `ctest-full.log`/`.xml` (run 1), `ctest-rerun.log`, `ctest-full2.log`/`.xml` (run 2), `agent-log-50.log`, and `proofs/`.
- **Free disk after: 11.9 GiB.**

## Microphone permission, 1 December 2026

**The fault.** On the director's Mac, ADI's audio input and its settings were greyed out. macOS never asked for microphone access, so nothing could be recorded.

**Diagnosis**, on the installed `ADI.app` built from `21e5aaab6`:

- `Info.plist` has `NSMicrophoneUsageDescription`: "ADI uses audio input to record audio tracks."
- The signature is `flags=0x2(adhoc)`, with no hardened runtime and no entitlements. So `com.apple.security.device.audio-input` was not required for this build.
- The TCC database could not be read (`authorization denied`; it needs Full Disk Access). So whether ADI is listed under Privacy & Security > Microphone is unconfirmed.
- `log show --predicate 'subsystem == "com.apple.TCC"' --last 1h` shows the fault:
  - `Failed to match existing code requirement for subject org.adi.daw and service kTCCServiceMicrophone`: an earlier build's record does not match this ad hoc signature.
  - Every launch made only `service=kTCCServiceMicrophone, preflight=yes`, answered `authValue=1` (not determined).
  - No request ever showed the prompt.
- **The dead end:** ADI asked only at Record, but no input opens while access is undecided. Input Config then stays grey, no armed track needs an input, and Record never reaches the request.

**Fix.** Branch `basics/mac-permissions`, commit `6f54d1c502e8726e96e8002e1710f5e0e2a70124`, based on `origin/main` `21e5aaab6` and pushed. It changes 8 files, +296/−10.

- **The three launch prompts.** ADI asks once per interactive launch, never in a test, probe or smoke run:
  1. **Microphone** (`AVCaptureDevice requestAccessForMediaType:`): asked while undecided. If granted, the input kept in Settings > Audio opens at once. A Record pressed during the prompt carries on with the answer.
  2. **Local Network** (macOS 15+): needed by Ableton Link and the network plug-in server browse. The `Info.plist` gains `NSLocalNetworkUsageDescription` ("ADI uses the local network for Ableton Link and to find plug-in servers."). One browse of at most 300 ms at launch brings macOS's question forward.
  3. **Documents folder:** the default projects folder is `~/Documents/ADI/Projects`, which macOS protects. ADI reads it once at launch so macOS asks then, not at the first save. This is skipped when `ADI_HOME` isolates the launch.

  MIDI needs no permission on macOS (CoreMIDI; ADI has no Bluetooth MIDI pairing). Files chosen in an open or save dialog need none either.
- **Settings > Audio is never a silent dead end.** While access is not granted, a **Microphone Access** line stands under Audio Input Device:
  - Undecided: "ADI has not been allowed to use the microphone yet, so no audio input can open." with **Allow Microphone**.
  - Refused: "Microphone access is off for ADI, so no audio input can open or record. Turn ADI on in Privacy & Security > Microphone, then reopen ADI." with **Open System Settings**, which opens `x-apple.systempreferences:com.apple.preference.security?Privacy_Microphone`.
  - The settings panel re-lays its rows when the line comes or goes.
- **Signing:** `juce_add_gui_app` gains `HARDENED_RUNTIME_ENABLED TRUE` and `HARDENED_RUNTIME_OPTIONS com.apple.security.device.audio-input`. JUCE writes it to `adi_app_artefacts/JuceLibraryCode/adi_app.entitlements`, and a build signed with `--options runtime` must use `--entitlements` with that file. The Ninja build stays ad hoc.

**Tests.** Release arm64, JUCE and Pd on, `ADI_WERROR=ON`, all targets built:

- `adi_ui_shell_tests`: **6,344 checks, 0 failures**. The 7 new checks cover:
  - the launch rule
  - the three notices
  - Allow Microphone asking
  - a grant removing the line
  - a refusal showing Open System Settings
  - that button opening the pane, and saying so when it cannot
  - the panel's rows following the page
- `adi_ui_microphone_usage_tests`, plus the new `adi_ui_local_network_usage_tests` and `adi_ui_audio_input_entitlement_tests` (prints `true`): PASS.
- All **24** `adi_ui_*` CTest suites: **24 passed, 0 failed**, including the four real-process Export probes.

**Live test on this Mac** (MacBook Air, macOS 26.6.2). It used the branch's build with a separate empty `ADI_HOME` (`Permission Test Data 2026-12-01`):

1. `tccutil reset Microphone org.adi.daw` replied `Successfully reset Microphone approval status for org.adi.daw`.
2. The first launch quit after 0.1 s because the director's ADI was still open (one instance per user). After he quit it, the second launch ran.
3. 23:21:40, at launch: `AUTHREQ_CTX … service=kTCCServiceMicrophone, preflight=no`. The real request, so **the prompt appeared at launch**.
4. 23:21:43: the director clicked Allow, logged as `AUTHREQ_RESULT … authValue=2, authReason=2` (allowed by the user).
5. Recording from the MacBook microphone (mono, 48 kHz, Float32) worked:

| Take | Length | Level |
|---|---|---|
| `1 Audio 0001.wav` | 4.85 s | peak 0.0 dBFS (clipped), RMS −8.5 dBFS |
| `1 Audio 0002.wav` | 7.84 s | peak −23.4 dBFS, RMS −36.7 dBFS |
| `3 Audio 0001.wav` | 3.30 s | silent, −90.3 dBFS throughout |
| `3 Audio 0002.wav` | 0.69 s | silent, −90.3 dBFS throughout |

Track 3's input was not checked.

Not shown on this Mac:

- Local Network: `nehelper` evaluated ADI at 23:21:40, at the launch browse. Whether macOS showed its Local Network question is not in the log, and the director did not report one.
- Documents: the check is skipped under `ADI_HOME`, so it was not exercised.
- The installed `~/Applications/ADI Director Test/ADI.app` is still the build from `21e5aaab6`, without this fix.

PR requested · `6f54d1c502e8726e96e8002e1710f5e0e2a70124`

## Director test build, 2 December 2026

- **Waited for the fix to reach main.** `git merge-base --is-ancestor origin/basics/mac-permissions origin/main` returned 1 at 07:09 and in the 20-minute checks at 07:29, 07:49 and 08:09, all against main `ceab69be2`. It returned 0 at 08:29, when main reached `d8ddab5947ea80102c59e5e2dc713c75bbac1a78` (Merge pull request #862, land/basics-1202b).
- **Commit tested:** `d8ddab5947ea80102c59e5e2dc713c75bbac1a78`, built Release, arm64, `ADI_WITH_JUCE=ON`, `ADI_WITH_PD=ON`, `ADI_ACCEPTANCE=ON`, with JUCE 9.0.5 `d60b7a780` and libpd 0.16.1 `ba0dc6326`. The build passed.
- **Space:** deleted the 1 December test build `Build 2026-12-01` (5.8 GiB). Its CTest logs, XML and `proofs/` are in `Previous Test Reports 2026-12-01`. The settings folders and the director's songs were not touched.

### Signing: the hardened runtime needs a second entitlement

Signed as asked, with the hardened runtime and only `com.apple.security.device.audio-input`, ADI would load no plug-ins. A small host that only `dlopen`s, signed ad hoc three ways, shows it:

| Signature | Surge XT (VST3) | Vital (CLAP) | ADI's test VST3 |
|---|---|---|---|
| ad hoc, no hardened runtime | loaded | loaded | loaded |
| hardened runtime, audio-input only | **refused**: code signature not valid for use in process | **refused** | **refused** |
| hardened runtime, audio-input + `com.apple.security.cs.disable-library-validation` | loaded | loaded | loaded |

- **Fix, with its test:** branch `basics/mac-plugin-signing`, commit `3357e9dd36fc1395795393b7c56fd4851496e394`, based on `basics/mac-permissions` `6f54d1c5` and pushed.
  - It adds `com.apple.security.cs.disable-library-validation` to `HARDENED_RUNTIME_OPTIONS`.
  - New test `adi_ui_hardened_plugin_load_tests`: a loader signed with `--options runtime` and the generated `adi_app.entitlements` must load the fixture VST3. It passes. With the audio-input entitlement alone it prints `REFUSED` and exits 1.
  - `adi_ui_shell_tests` and the three bundle checks pass on that branch.
  - It is not on main yet. **PR requested · `3357e9dd36fc1395795393b7c56fd4851496e394`**
- **The director's app is signed with both keys.** The entitlements were main's `adi_app.entitlements` plus `disable-library-validation`, kept at `~/Applications/ADI Director Test/ADI.entitlements`. `adi_plugin_scanner` was signed first, then the app, each `codesign --force --sign - --options runtime --entitlements ADI.entitlements`.
  - Both show `flags=0x10002(adhoc,runtime)` and both entitlements, and `codesign --verify --deep --strict` passes.
  - The installed, hardened `adi_plugin_scanner --scan` read Surge XT (VST3) and Vital (CLAP) normally, with exit 0.

### App

- **Installed:** `~/Applications/ADI Director Test/ADI.app` replaced the 1 December app. arm64, 67,414,180 bytes (64.3 MiB). Not launched.
- **Settings folder:** `Info.plist` `LSEnvironment` sets `ADI_HOME` to `~/Applications/ADI Director Test/Director Data 2026-12-02`, created empty. `Director Data 2026-11-30`, `Director Data 2026-12-01` and `Permission Test Data 2026-12-01` were left as they were.
- **For the director:** open that `ADI.app` from Finder (or `open ~/Applications/"ADI Director Test/ADI.app"` in a new Terminal window), and quit any other ADI first. It opens with `Director Data 2026-12-02` by itself.
  - On first launch, macOS can ask three times. Allow each:
    1. **Microphone**, needed to record.
    2. **Local Network**, for Ableton Link and network plug-in servers.
    3. **Documents**: ADI checks this only when it runs without its own settings folder, so this copy, which runs with one, should not ask.
  - Songs saved by builds before format 1.24 are upgraded on first open, after a copy `Before upgrade from 1.<n>-<time>.adi` is written beside them.

### Headless suite

`ctest -LE performance --parallel 8` ran 403 suites, the 2 `performance` suites excluded. Before the run I deleted the build's object files and static libraries. I also deleted the build-tree `ADI.app`, then put back a copy of the installed one (the same binary, re-signed) for the bundle checks and the Export probes.

**398 passed, 5 failed** (294 s):

| Suite | Its message |
|---|---|
| `adi_audiogridder_transport_tests` | `subprocess.TimeoutExpired: … adi_audiogridder_transport_tests 1 duplicate-binding timed out after 2 seconds` |
| `adi_remote_session_tests` | `Catalogue runtime could not be loaded for the render. server #7: Fixture: Catalogue runtime [clap] uid org.adi.catalogue.runtime: server plug-in VST3-12ab: TCP operation timed out` · `render` exit status 1 |
| `adi_remote_tcp_playback_tests` | `actual = messages.get(timeout=8)` → `_queue.Empty` |
| `adi_native_plugin_transport_tests` | `subprocess.TimeoutExpired: … adi_native_plugin_transport_tests 1 loopback timed out after 2 seconds` |
| `adi_native_plugin_host_tests` | `Native host test [clap] uid org.adi.test.native-host: server plug-in org.adi.test.native-host: TCP operation timed out` · `client` exit status 1 |

Rerun one at a time, **all 5 passed** (0.06–0.66 s).

These five loopback-TCP suites failed the same way in the first parallel run of 1 December's fresh build, and passed alone then too. Only the first parallel run of newly built programs has failed them, on both days. A first-contact network check of each new binary would fit, but I have not proved it.

All acceptance suites passed. So did the microphone-permission checks now on main (`adi_ui_shell_tests`, `adi_ui_microphone_usage_tests`, `adi_ui_local_network_usage_tests`, `adi_ui_audio_input_entitlement_tests`).

### After

I deleted the test programs. The logs are in `~/Applications/ADI Director Test/Test Reports 2026-12-02`: `ctest-full.log`/`.xml`, `ctest-rerun.log`/`.xml`, the build, configure and fetch logs.

**Free disk after: 16.5 GiB.**
