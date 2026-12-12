# SPDX-License-Identifier: GPL-3.0-or-later
# Windows capture-position overlay for JUCE 9.0.7 (ae9ad0d7b). The shared
# fetched tree, public JUCE headers and other backend sources stay pristine.
if(NOT WIN32)
    return()
endif()

function(adi_wasapi_replace name before after)
    string(FIND "${${name}}" "${before}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "Pinned JUCE capture overlay anchor changed")
    endif()
    string(REPLACE "${before}" "${after}" replaced "${${name}}")
    set(${name} "${replaced}" PARENT_SCOPE)
endfunction()

function(adi_wasapi_overlay)
    set(module_dir "${ADI_JUCE_DIR}/modules/juce_audio_devices")
    set(original_module "${module_dir}/juce_audio_devices.cpp")
    set(original_native "${module_dir}/native/juce_WASAPI_windows.cpp")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${original_module}" "${original_native}")

    file(READ "${original_module}" module_text)
    file(READ "${original_native}" native_text)
    string(REPLACE "\r\n" "\n" module_text "${module_text}")
    string(REPLACE "\r\n" "\n" native_text "${native_text}")
    string(SHA256 module_hash "${module_text}")
    string(SHA256 native_hash "${native_text}")
    if(NOT module_hash STREQUAL "51efed3d547eb430e4ceb6fd7ee002c26ff9f431662f1efb929dd4606d4a9c8f" OR
       NOT native_hash STREQUAL "591f112418f96991b68ce3633c9eb58423605a60baf54d51395284228ac88654")
        message(FATAL_ERROR "Pinned JUCE 9.0.7 WASAPI sources changed; review the capture overlay")
    endif()

    set(overlay "${CMAKE_CURRENT_BINARY_DIR}/juce-wasapi-input-loss")
    set(generated_module "${overlay}/juce_audio_devices.cpp")
    set(generated_native "${overlay}/juce_WASAPI_windows.cpp")
    # Preserve include resolution when relocating JUCE's amalgamation; only
    # the WASAPI implementation and this callback bridge are substituted.
    string(REGEX REPLACE "#([ \t]*)include \"([^\"\n]+)\"" "#\\1include \"${module_dir}/\\2\""
        module_text "${module_text}")
    adi_wasapi_replace(module_text "#include \"${module_dir}/native/juce_WASAPI_windows.cpp\""
        "#include \"${CMAKE_CURRENT_FUNCTION_LIST_DIR}/wasapi_input_loss.hpp\"\n  #include \"${generated_native}\"")

    # The private SDK-compatible enum in JUCE 9.0.7 has only its first two bits.
    adi_wasapi_replace(native_text "    AUDCLNT_BUFFERFLAGS_SILENT = 2\n"
        "    AUDCLNT_BUFFERFLAGS_SILENT = 2,\n    AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR = 4\n")

    adi_wasapi_replace(native_text [=[        xruns = 0;

        if (! check (client->Start()))]=] [=[        xruns = 0;
        packetClock = {};
        inputLoss.prepare (static_cast<std::size_t> (queue.getSize()), static_cast<std::size_t> (userBufferSizeIn));

        if (! check (client->Start()))]=])

    adi_wasapi_replace(native_text [=[        DWORD flags = 0;

        while (check (captureClient->GetBuffer (&inputData, &numSamplesAvailable, &flags, nullptr, nullptr)) && numSamplesAvailable > 0)
        {
            if ((flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) != 0)
                xruns++;

            if (numSamplesAvailable > (UINT32) queue.getRemainingSpace())]=] [=[        DWORD flags = 0;
        UINT64 devicePosition = 0;

        while (check (captureClient->GetBuffer (&inputData, &numSamplesAvailable, &flags, &devicePosition, nullptr)) && numSamplesAvailable > 0)
        {
            const ::adi::device::wasapi::PacketPosition position {
                devicePosition, (flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) == 0,
                (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) != 0 };
            const auto loss = packetClock.inspect (position);
            if (loss.missing != 0)
            {
                // Fill only prepared room, holding the packet until every
                // missing native position preceding it has been emitted.
                const auto count = (std::min) (loss.missing, static_cast<std::uint64_t> (queue.getRemainingSpace()));
                if (count > 0)
                {
                    for (const auto& block : queue.write (static_cast<int> (count)))
                    {
                        zeromem (addBytesToPointer (reservoir.getData(), block.getStart() * bytesPerFrame),
                                 static_cast<std::size_t> (block.getLength()) * static_cast<std::size_t> (bytesPerFrame));
                        inputLoss.write (static_cast<std::size_t> (block.getStart()), static_cast<std::size_t> (block.getLength()),
                                         ::adi::engine::InputLoss::Missing);
                    }
                    packetClock.addMissing (count, position.first);
                }
                if (count != loss.missing)
                {
                    captureClient->ReleaseBuffer (0);
                    return;
                }
            }

            if (numSamplesAvailable > (UINT32) queue.getRemainingSpace())]=])

    adi_wasapi_replace(native_text [=[            auto offset = 0;

            for (const auto& block : queue.write ((int) numSamplesAvailable))]=] [=[            if (position.discontinuity)
                xruns++;

            auto offset = 0;

            for (const auto& block : queue.write ((int) numSamplesAvailable))]=])
    adi_wasapi_replace(native_text [=[                offset += block.getLength();
            }

            captureClient->ReleaseBuffer (numSamplesAvailable);]=] [=[                inputLoss.write (static_cast<std::size_t> (block.getStart()), static_cast<std::size_t> (block.getLength()),
                                 ::adi::engine::InputLoss::None);
                if (offset == 0 && block.getLength() != 0 && loss.first != ::adi::engine::InputLoss::None)
                    inputLoss.flag (static_cast<std::size_t> (block.getStart()), loss.first);
                offset += block.getLength();
            }

            packetClock.accept (position, numSamplesAvailable);
            captureClient->ReleaseBuffer (numSamplesAvailable);]=])

    adi_wasapi_replace(native_text [=[        auto offset = jmax (0, bufferSize - queue.getNumReadable());

        if (offset > 0)
            for (int i = 0; i < numDestBuffers; ++i)
                zeromem (destBuffers[i], (size_t) offset * sizeof (float));]=] [=[        auto offset = jmax (0, bufferSize - queue.getNumReadable());
        inputLoss.beginCallback (static_cast<std::size_t> (bufferSize), static_cast<std::size_t> (offset));

        if (offset > 0)
        {
            packetClock.forgetPosition();
            for (int i = 0; i < numDestBuffers; ++i)
                zeromem (destBuffers[i], (size_t) offset * sizeof (float));
        }]=])
    adi_wasapi_replace(native_text [=[            offset += block.getLength();
        }
    }

    ComSmartPtr<IAudioCaptureClient> captureClient;]=] [=[            inputLoss.read (static_cast<std::size_t> (block.getStart()), static_cast<std::size_t> (block.getLength()),
                            static_cast<std::size_t> (offset));
            offset += block.getLength();
        }

    }

    void markUnmeasuredInputBoundary() noexcept
    {
        inputLoss.markSuppressedCallback();
        packetClock.forgetPosition();
    }

    std::span<const ::adi::engine::InputLoss> callbackInputLoss() const noexcept { return inputLoss.callback(); }

    ComSmartPtr<IAudioCaptureClient> captureClient;
    ::adi::device::wasapi::PacketClock packetClock;
    ::adi::device::wasapi::LossBuffer inputLoss;]=])

    adi_wasapi_replace(native_text [=[        ins.clear();
        outs.clear();

        while (! threadShouldExit())]=] [=[        ins.clear();
        outs.clear();
        ::adi::device::wasapi::SkippedCallbacks skippedCallbacks;

        while (! threadShouldExit())]=])
    adi_wasapi_replace(native_text [=[            const auto loadedFlags = flags.load (std::memory_order_acquire);

            if ((loadedFlags & (flagShutdown]=] [=[            const auto loadedFlags = flags.load (std::memory_order_acquire);
            if ((loadedFlags & flagStarted) == 0)
                skippedCallbacks = {};

            if ((loadedFlags & (flagShutdown]=])
    adi_wasapi_replace(native_text [=[                    callback->audioDeviceIOCallbackWithContext (ins.getArrayOfReadPointers(),]=] [=[                    const auto skipped = skippedCallbacks.deliver();
                    if (inputDeviceActive && skipped.unmeasured)
                        inputDevice->markUnmeasuredInputBoundary();
                    const ::adi::device::wasapi::ScopedInputLoss lossScope (
                        inputDeviceActive ? inputDevice->callbackInputLoss() : std::span<const ::adi::engine::InputLoss>{},
                        skipped.frames);
                    callback->audioDeviceIOCallbackWithContext (ins.getArrayOfReadPointers(),]=])
    adi_wasapi_replace(native_text [=[                else
                {
                    outs.clear();
                }
            }

            if (outputDeviceActive)]=] [=[                else
                {
                    if ((loadedFlags & flagStarted) != 0)
                        skippedCallbacks.skip (bufferSize);
                    outs.clear();
                }
            }

            if (outputDeviceActive)]=])

    file(GENERATE OUTPUT "${generated_module}" CONTENT "${module_text}")
    file(GENERATE OUTPUT "${generated_native}" CONTENT "${native_text}")

    foreach(property IN ITEMS INTERFACE_SOURCES INTERFACE_JUCE_MODULE_SOURCES)
        get_target_property(sources juce_audio_devices "${property}")
        list(FIND sources "${original_module}" index)
        if(index EQUAL -1)
            message(FATAL_ERROR "Pinned JUCE audio-device module source target changed")
        endif()
        list(REMOVE_AT sources ${index})
        list(INSERT sources ${index} "${generated_module}")
        set_property(TARGET juce_audio_devices PROPERTY "${property}" "${sources}")
    endforeach()
    target_include_directories(juce_audio_devices SYSTEM INTERFACE "${PROJECT_SOURCE_DIR}/src")
endfunction()

adi_wasapi_overlay()
