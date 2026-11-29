// SPDX-License-Identifier: GPL-3.0-or-later
#include "juce/wasapi_input_loss.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <limits>

int main() {
    using adi::device::wasapiInputLoss;
    using adi::device::wasapiSkippedFrames;
    using adi::device::wasapi::LossBuffer;
    using adi::device::wasapi::PacketClock;
    using adi::device::wasapi::ScopedInputLoss;
    using adi::device::wasapi::SkippedCallbacks;
    using adi::engine::InputLoss;
    int checks = 0, failures = 0;
    const auto check = [&](bool condition, const char* description) {
        ++checks;
        if (!condition) {
            ++failures;
            std::printf("FAIL: %s\n", description);
        }
    };

    PacketClock clock;
    check(clock.inspect({100, true, true}).first == InputLoss::None,
          "the first packet establishes a position despite a startup discontinuity flag");
    clock.accept({100, true, true}, 4);
    check(clock.inspect({104, true, false}).missing == 0, "adjacent PCM positions are continuous");
    check(clock.inspect({111, true, true}).missing == 7, "native sample positions measure a seven-frame gap");
    clock.addMissing(3, 111);
    check(clock.inspect({111, true, true}).missing == 4,
          "a packet deferred by the reservoir owing four more frames does not repeat the first three");
    clock.addMissing(4, 111);
    auto loss = clock.inspect({111, true, true});
    check(loss.missing == 0 && loss.first == InputLoss::None,
          "the deferred packet can follow the last known zero without duplicating its discontinuity flag");
    clock.accept({111, true, true}, 9);
    check(clock.inspect({120, true, true}).first == InputLoss::Unmeasured,
          "a flag without a positional gap has unknown length");
    loss = clock.inspect({90, true, false});
    check(loss.missing == 0 && loss.first == InputLoss::Unmeasured,
          "a backwards native position cannot establish missing frames");
    loss = clock.inspect({600, false, true});
    check(loss.missing == 0 && loss.first == InputLoss::Unmeasured,
          "a packet with a timestamp error has unknown length even when its counter jumped forward");
    clock.forgetPosition();
    check(clock.inspect({600, true, false}).missing == 0,
          "synthetic zero padding invalidates a previous native position before a future comparison");
    clock.accept({std::numeric_limits<std::uint64_t>::max(), true, false}, 2);
    check(clock.inspect({20, true, false}).missing == 0, "an unrepresentable end position is not subtracted");

    LossBuffer buffer;
    buffer.prepare(8, 8);
    buffer.write(6, 2, InputLoss::None);
    buffer.write(0, 3, InputLoss::Missing);
    buffer.write(3, 1, InputLoss::None);
    buffer.flag(3, InputLoss::Unmeasured);
    buffer.beginCallback(7, 1);
    buffer.read(6, 2, 1);
    buffer.read(0, 4, 3);
    const std::array expected{InputLoss::Unmeasured, InputLoss::None, InputLoss::None,
                              InputLoss::Missing, InputLoss::Missing, InputLoss::Missing, InputLoss::Unmeasured};
    check(std::ranges::equal(buffer.callback(), expected),
          "PCM and loss arrays share wraparound and destination offsets after a padded prefix");
    SkippedCallbacks callbacks;
    callbacks.skip(64);
    check(callbacks.deliver().frames == 0, "there is no discontinuity before the first callback");
    callbacks.skip(64);
    callbacks.skip(96);
    const auto skipped = callbacks.deliver();
    check(skipped.frames == 160 && !skipped.unmeasured && callbacks.deliver().frames == 0,
          "suppressed logical callbacks are counted exactly and reported once");
    callbacks.skip(std::numeric_limits<std::int32_t>::max());
    callbacks.skip(1);
    const auto overflow = callbacks.deliver();
    check(overflow.frames == 0 && overflow.unmeasured, "an overflowing callback total has no fabricated length");

    check(wasapiInputLoss().empty() && wasapiSkippedFrames() == 0,
          "other callbacks see no WASAPI metadata");
    {
        const ScopedInputLoss scope(buffer.callback(), skipped.frames);
        check(std::ranges::equal(wasapiInputLoss(), expected) && wasapiSkippedFrames() == 160,
              "the callback borrows the exact projected mask and exact suppressed-frame count");
    }
    check(wasapiInputLoss().empty() && wasapiSkippedFrames() == 0,
          "the scoped callback drops the borrowed evidence before scratch reuse");
    buffer.beginCallback(2, 0);
    buffer.read(6, 2, 0);
    buffer.markSuppressedCallback();
    check(buffer.callback()[0] == InputLoss::Unmeasured && buffer.callback()[1] == InputLoss::None,
          "a suppressed callback marks the next delivery boundary as unmeasured");

    std::printf("%s -- %d checks, %d failure(s)\n", failures ? "FAILED" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
