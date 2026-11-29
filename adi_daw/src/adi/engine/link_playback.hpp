// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "adi/engine/link_driver_offer.hpp"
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
    using CaptureClock = LinkCaptureClock;
    struct Preparation {
        std::uint64_t serial=0, generation=0;
        std::int64_t capturedMicros=0, boundaryTick=0;
        std::optional<double> tempo;
        bool reset=false;
        CaptureClock captureClock=CaptureClock::Supplied;
        std::uint64_t adapter=0;
        [[nodiscard]] explicit operator bool()const noexcept{return serial!=0;}
        friend bool operator==(const Preparation&, const Preparation&) = default;
    };
    struct Result {
        LinkFrame frame;
        Preparation preparation;
        bool valid=false,waiting=false,started=false,stopped=false;
        std::int32_t startOffset=-1,stopOffset=-1;
        double phaseErrorFrames=0;
    };
    LinkPlayback(Session& session,LinkSession& link)noexcept;
    ~LinkPlayback();
    // Driver only, between calls. The position used by the next quantized start.
    [[nodiscard]] bool setLaunchTick(std::int64_t tick)noexcept;
    // buffer.outputLatencyMicros is PHYSICAL driver latency only; this adapter
    // adds the actually pinned graph's compensation exactly once.
    [[nodiscard]] Result process(const AudioIo&,const LinkBuffer&,const LinkCommand& = {})noexcept;
    // Caller-supplied capture with both latencies already included. The
    // preparation packet uses the supplied clock while rendering the real Session.
    [[nodiscard]] Result processCaptured(const AudioIo&,const LinkFrame&,double quantum=4,
                                        const LinkCommand& = {})noexcept;
    // Serialized document owner. nowMicros uses the packet's capture clock.
    // SDK packets must also remain current on the Link clock through publication.
    [[nodiscard]] bool prepare(const Store&,const Preparation&,std::int64_t nowMicros);
private:
    friend struct LinkPlaybackTestAccess;
    [[nodiscard]] Result consumeWithOffer(Session::RenderBlock&,const AudioIo&,const LinkFrame&,
                                          double quantum,const LinkCommand&,CaptureClock,bool validInput) noexcept;
    [[nodiscard]] Result consume(Session::RenderBlock&,const AudioIo&,const LinkFrame&,
                                 double quantum,const LinkCommand&,CaptureClock,bool reoffer = false)noexcept;
    [[nodiscard]] static LinkCaptureKey key(const Preparation&) noexcept;
    [[nodiscard]] bool settleSubmitted(const Store&, const Preparation&, std::int64_t nowMicros);
    Session& session_;
    LinkSession& link_;
    const std::uint64_t incarnation_;
    std::atomic<std::uint64_t> requested_{0},prepared_{0},reofferSerial_{0};
    Preparation pending_;
    std::int64_t launchTick_=0,lastChange_=0,launchMicros_=0,stopMicros_=0;
    bool linked_=false,haveChange_=false,pendingStart_=false,pendingStop_=false,anchored_=false,pendingLocal_=false;
    bool haveEnd_=false, havePhysicalEnd_=false;
    std::int64_t expectedSample_=0;
    std::optional<std::int64_t> repairTick_;
    std::uint64_t expectedRevision_=0,lastGeneration_=0;
    double beatOffset_=0,performedBeat_=0,endBeat_=0,pendingLinkTempo_=0;
    Preparation retryPacket_;
    Session::LinkSourceRetry retrySource_;
    std::shared_ptr<LinkFirstSlice> submitted_;
    std::optional<LinkCaptureKey> lastSubmitted_;
    // Test context outlives this owner and its unpublished source worker.
    const ClipPlayback::RequestSnapshotProbeForTest* retryProbeForTest_ = nullptr;
};
} // namespace adi::engine
