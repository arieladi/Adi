// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "adi/engine/link_session.hpp"
#include "adi/engine/process.hpp"
#include "adi/engine/session.hpp"
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>

namespace adi { class Store; }
namespace adi::engine {

// The driver returns value packets to the serialized document owner. There is
// no Store, graph preparation, allocation or cross-thread Transport access in
// process(). The caller transports copies through its normal driver mailbox.
class LinkPlayback final {
public:
    struct Preparation {
        std::uint64_t serial=0, generation=0;
        std::int64_t capturedMicros=0, boundaryTick=0;
        std::optional<double> tempo;
        bool reset=false,live=false;
        [[nodiscard]] explicit operator bool()const noexcept{return serial!=0;}
    };
    struct Result {
        LinkFrame frame;
        Preparation preparation;
        bool valid=false,waiting=false,started=false,stopped=false;
        std::int32_t startOffset=-1,stopOffset=-1;
        double phaseErrorFrames=0;
    };
    LinkPlayback(Session& session,LinkSession& link);
    // Owner only, after the driver has stopped using this adapter.
    ~LinkPlayback();
    // Driver only, between calls. The position used by the next quantized start.
    [[nodiscard]] bool setLaunchTick(std::int64_t tick)noexcept;
    // buffer.outputLatencyMicros is PHYSICAL driver latency only; this adapter
    // adds the actually pinned graph's compensation exactly once.
    [[nodiscard]] Result process(const AudioIo&,const LinkBuffer&,const LinkCommand& = {})noexcept;
    // Deterministic native-consumer seam. The frame uses a synthetic clock and
    // its timestamps already include both latencies.
    [[nodiscard]] Result processCaptured(const AudioIo&,const LinkFrame&,double quantum=4,
                                        const LinkCommand& = {})noexcept;
    // Serialized document owner. A poll returns true only on publication.
    // Poll the newest packet on each owner tick, including an empty packet when
    // the driver wants no preparation, to retire obsolete work. Synthetic
    // captures use the caller's clock. Live captures must stay fresh on the
    // Link clock until publication. Neither path waits for worker readiness.
    [[nodiscard]] bool prepare(const Store&,const Preparation&,std::int64_t nowMicros);
private:
    [[nodiscard]] Result consume(Session::RenderBlock&,const AudioIo&,const LinkFrame&,
                                 double quantum,const LinkCommand&,bool live)noexcept;
    Session& session_;
    LinkSession& link_;
    const std::shared_ptr<std::atomic<std::uint64_t>> requested_;
    std::atomic<std::uint64_t> prepared_{0};
    std::optional<Preparation> ownerPreparation_; // owner only
    Preparation pending_;
    std::int64_t launchTick_=0,lastChange_=0,launchMicros_=0,stopMicros_=0;
    bool linked_=false,haveChange_=false,pendingStart_=false,pendingStop_=false,anchored_=false,pendingLocal_=false;
    bool haveEnd_=false;
    std::int64_t expectedSample_=0;
    std::optional<std::int64_t> repairTick_;
    std::optional<double> deferredStartBeat_;
    std::uint64_t expectedRevision_=0,lastGeneration_=0;
    double beatOffset_=0,performedBeat_=0,endBeat_=0,pendingLinkTempo_=0;
};
} // namespace adi::engine
