// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/engine/host.hpp"
#include "adi/engine/late_blocks.hpp"
#include "adi/engine/session.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/store.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <chrono>
#include <string_view>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <thread>
namespace {std::atomic<unsigned> allocations{0},frees{0};}
// Every form of operator new and delete is replaced, each new freed by its own delete: a suite that
// replaced only some of them freed the runtime's other forms with free (the alloc-dealloc mismatch of
// DF-E123). The suite counts through the header's hooks.
#define ADI_TEST_COUNT_REPLACED_DELETE
#include "replace_operator_new.hpp"
void adi::test::countReplacedNew() noexcept {
    if(adi::audio::onAudioThread)++allocations;
}
void adi::test::countReplacedDelete(void* p) noexcept {
    if(p && adi::audio::onAudioThread)++frees;
}
namespace {
using namespace adi;using namespace adi::engine;
int checks=0,failures=0;void check(bool good,const char* label){++checks;if(!good){++failures;std::printf("FAIL: %s\n",label);}}
struct Counts{std::atomic<unsigned> begins{0},destroyed{0},destroyedOnCallback{0},bad{0},calls{0},seen{0};};
struct Clock final:GraphTransportState {
    Counts& counts;TransportInfo info;
    Clock(Counts& c,double bpm):counts(c){info.bpm=bpm;info.playing=true;}
    ~Clock()override{++counts.destroyed;if(audio::onAudioThread)++counts.destroyedOnCallback;}
    const TransportInfo* beginBlock()const noexcept override{++counts.begins;return &info;}
};
struct Tag final:Node {
    Counts& counts;const double bpm;
    Tag(Counts& c,double value):counts(c),bpm(value){}
    bool processesDouble()const noexcept override{return true;}
    void process(const NodeIo& io)noexcept override{++counts.calls;if(bpm==100)counts.seen.fetch_or(1);if(bpm==200)counts.seen.fetch_or(2);if(!io.transport || io.transport->bpm!=bpm)++counts.bad;for(int c=0;c<io.channels;++c)for(int f=0;f<io.frames;++f){const auto at=io.blockOffset+f;if(io.wide())io.out64[c][at]=bpm/1000;else io.out[c][at]=static_cast<float>(bpm/1000);}}
};
rows::Model model(){rows::Model out;rows::Track source;source.id=1;source.kind="audio";source.name="Source";out.tracks.push_back(source);rows::Track main;main.id=9;main.kind="master";main.name="Main";out.tracks.push_back(main);return out;}
RealizeOptions options(Tag& node){RealizeOptions out;out.sourcesFor=[&node](std::int64_t track){return track==1?std::vector<Node*>{&node}:std::vector<Node*>{};};return out;}
struct Buffer {
    std::array<float,128> narrow{};std::array<double,128> wide{};float* output[2]{narrow.data(),narrow.data()+64};double* output64[2]{wide.data(),wide.data()+64};AudioIo io;
    explicit Buffer(Precision precision){io.frames=64;io.numOut=2;if(precision==Precision::Float64)io.out64=output64;else io.out=output;}
    double first()const{return io.out64?wide[0]:narrow[0];}
};
void lifetime() {
    for(auto width:{Precision::Float32,Precision::Float64}){
        Counts counts;Tag a(counts,100),b(counts,200),c(counts,300),d(counts,400);GraphHost host;host.setPrecision(width);host.setFadeFrames(0);host.setLatencyHeadroom(0);Buffer buffer(width);const auto rows=model();
        auto first=std::make_shared<Clock>(counts,100);const auto* firstPointer=first.get();std::weak_ptr<Clock> firstWeak=first;check(host.rebuild(rows,options(a),48000,64,{},first),"first actual graph and its transport state prepare together");first.reset();{audio::CallbackScope callback;host.process(buffer.io);}check(host.renderedTransportState()==firstPointer && counts.begins==1 && counts.bad==0 && std::abs(buffer.first()-.1)<1e-7,"actual graph nodes and rendered-state accessor observe the same acquired clock");
        auto second=std::make_shared<Clock>(counts,200);std::weak_ptr<Clock> secondWeak=second;check(host.rebuild(rows,options(b),48000,64,{},second),"second graph prepares without disturbing the audio reader");second.reset();auto third=std::make_shared<Clock>(counts,300);std::weak_ptr<Clock> thirdWeak=third;const auto* thirdPointer=third.get();check(host.rebuild(rows,options(c),48000,64,{},third),"a later graph can supersede an unheard generation");third.reset();
        check(host.renderedTransportState()==firstPointer,"new owner publications cannot change the clock of the graph last rendered by the audio reader");
        check(host.collect()==0 && !firstWeak.expired() && !secondWeak.expired(),"the old audio generation and skipped graph retain their clock until the reader advances");const auto before=counts.begins.load();const auto alloc=allocations.load(),free=frees.load(),io=audio::callbackFileIo.load();{audio::CallbackScope callback;host.process(buffer.io);}check(counts.begins==before+1 && counts.bad==0 && host.renderedTransportState()==thirdPointer && std::abs(buffer.first()-.3)<1e-7,"a skipped graph never applies its clock and the selected graph applies exactly once");check(allocations==alloc && frees==free && audio::callbackFileIo==io,"graph swap and transport-state acquisition allocate/free/read no files on callback");
        check(host.collect()==2 && firstWeak.expired() && secondWeak.expired() && !thirdWeak.expired() && counts.destroyedOnCallback==0,"owner reclamation retires exact graph-clock pairs, including skipped generations");
        auto refused=std::make_shared<Clock>(counts,400);std::weak_ptr<Clock> refusedWeak=refused;auto broken=rows;broken.tracks.pop_back();check(!host.rebuild(broken,options(d),48000,64,{},refused),"an invalid graph refuses its transport publication too");refused.reset();{audio::CallbackScope callback;host.process(buffer.io);}check(refusedWeak.expired() && host.renderedTransportState()==thirdPointer && counts.bad==0 && std::abs(buffer.first()-.3)<1e-7,"failed publication retains the actually running graph-clock pair");
        TransportInfo caller;caller.bpm=400;buffer.io.transport=&caller;check(host.rebuild(rows,options(d),48000,64),"legacy host rebuild can omit transport context");{audio::CallbackScope callback;host.process(buffer.io);}check(host.renderedTransportState()==nullptr && counts.bad==0 && std::abs(buffer.first()-.4)<1e-7,"absent graph context preserves the caller's original transport metadata");check(host.collect()==1 && thirdWeak.expired() && counts.destroyedOnCallback==0,"clearing context retires the previous clock only on its owner");
    }
}
struct Shape final:device::DeviceInstance {
    device::DeviceIdentity id;std::atomic<std::uint64_t> epoch{0};const device::DeviceIdentity& identity()const noexcept override{return id;}bool loaded()const noexcept override{return true;}bool processesDouble()const noexcept override{return true;}std::uint64_t shapeEpoch()const noexcept override{return epoch.load();}
    void process(const NodeIo& io)noexcept override{for(int c=0;c<io.channels;++c)for(int f=0;f<io.frames;++f){const auto at=io.blockOffset+f;if(io.wide())io.out64[c][at]=io.in64[c][at];else io.out[c][at]=io.in[c][at];}}
};
void deviceHost() {
    Counts counts;Tag source(counts,120);GraphHost graph;graph.setFadeFrames(0);device::DeviceHost devices;auto instance=std::make_unique<Shape>();auto* shape=instance.get();devices.add(std::move(instance),"Shape",1);auto rows=model();device::DeviceHost::RebuildSpec spec;spec.model=[&]{return &rows;};spec.sourcesFor=options(source).sourcesFor;spec.maxFrames=64;spec.transportState=std::make_shared<Clock>(counts,120);devices.attachHost(graph,std::move(spec));check(devices.rebuildNow(),"DeviceHost forwards the owner clock into the initial real graph");Buffer buffer(Precision::Float32);{audio::CallbackScope callback;graph.process(buffer.io);}const auto* clock=graph.renderedTransportState();check(clock && counts.bad==0,"device-host graph nodes consume their attached transport generation");const auto published=graph.stats().published;shape->epoch.fetch_add(1);for(int t=0;t<=500;t+=100)(void)devices.tick(t);{audio::CallbackScope callback;graph.process(buffer.io);}check(graph.stats().published>published && graph.renderedTransportState()==clock && counts.bad==0,"a native shape-coalescer rebuild retains the matching clock instead of dropping context");
}
void nativeSession() {
    for(auto width:{Precision::Float32,Precision::Float64}) {
        Counts counts;Tag first(counts,100),second(counts,200);test::TempDirectory temp{"transport_generation","session"};StoreError error{};auto store=Store::createEmpty(temp.path()/"song.adi",error);if(!store)throw std::runtime_error("project");store->db().exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'audio','Source',0),(9,'master','Main',1);INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,100,0)");Session session;Tag* selected=&first;session.setSourcesFor([&](std::int64_t id){return id==1?std::vector<Node*>{selected}:std::vector<Node*>{};});SessionSpec spec{2,48000,64};spec.precision=width;session.graph().setFadeFrames(0);if(!session.load(*store,{},spec))throw std::runtime_error(session.error());
        std::atomic<bool> started{false},finish{false};std::uint64_t blocks=0;bool callbackClean=true;std::thread driver([&]{Buffer buffer(width);const auto a=allocations.load(),f=frees.load(),io=audio::callbackFileIo.load();started=true;while(!finish.load()){audio::CallbackScope callback;session.process(buffer.io);++blocks;}callbackClean=a==allocations.load() && f==frees.load() && io==audio::callbackFileIo.load();});while(!started.load())std::this_thread::yield();bool refreshed=true;for(int i=0;i<200;++i){selected=(i%2)==0?&second:&first;store->db().exec((i%2)==0?"UPDATE tempo_map SET bpm=200":"UPDATE tempo_map SET bpm=100");refreshed=session.refresh(*store) && refreshed;(void)session.tick(i*100);std::this_thread::yield();}finish=true;driver.join();check(refreshed && blocks>0 && counts.calls>0 && counts.seen==3,"actual native Session refreshes and audio render observe both source generations at both widths");check(counts.bad==0,"every native callback sees the clock belonging to its actually rendered source graph");check(callbackClean,"concurrent native graph-clock swaps allocate/free/read no files on callback");
    }
}
void foreignContext() {
    Counts counts;Tag source(counts,400);test::TempDirectory temp{"transport_generation","foreign"};StoreError error{};auto store=Store::createEmpty(temp.path()/"song.adi",error);if(!store)throw std::runtime_error("foreign project");store->db().exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'audio','Source',0),(9,'master','Main',1)");Session session;if(!session.load(*store,{},SessionSpec{2,48000,64}))throw std::runtime_error(session.error());auto clock=std::make_shared<Clock>(counts,400);check(session.graph().rebuild(model(),options(source),48000,64,{},clock),"a caller may install a different transport-state type through the public graph host");Buffer buffer(Precision::Float32);const auto a=allocations.load(),f=frees.load();{audio::CallbackScope callback;session.process(buffer.io);}check(counts.bad==0 && std::abs(buffer.first()-.4)<1e-7 && a==allocations.load() && f==frees.load(),"Session renders a foreign graph clock safely without treating its storage as native metronome state");
}
std::atomic<std::uint64_t> processingClock{0};
std::uint64_t testProcessingTime() noexcept {
    return processingClock.fetch_add(100, std::memory_order_relaxed);
}
    struct Signal final : Node {
        [[nodiscard]] bool canProcessOnWorker() const noexcept override { return true; }
        void process(const NodeIo &io) noexcept override {
            for (int channel = 0; channel < io.channels; ++channel)
                std::fill_n(io.out[channel] + io.blockOffset, io.frames, 0.125f);
        }
    };

// Optional paired benchmark, not a wall-clock assertion in CI.
int timingCost() {
    std::array<Signal, 48> nodes;
    SumNode output;
    Graph graph;
    const auto sink = graph.addNode(output, {}, 17);
    for (int track = 0; track < 16; ++track) {
        NodeId previous = -1;
        for (int j = 0; j < 3; ++j) {
            const auto index = 3 * track + j;
            auto& node = nodes[static_cast<std::size_t>(index)];
            if (j) node.setProcessingDeviceId(index);
            const auto id = graph.addNode(node, {}, track + 1);
            if (j && !graph.connect(previous, id)) return 1;
            previous = id;
        }
        if (!graph.connect(previous, sink)) return 1;
    }
    graph.setOutput(sink);
    graph.prepare(48000, 64);
    Buffer buffer(Precision::Float32);
    auto batch = [&](bool measure) {
        const auto start = std::chrono::steady_clock::now();
        for (int n = 0; n < 256; ++n) {
            const auto serial = ++buffer.io.renderBlock;
            if (measure) graph.beginTrackTiming(serial);
            graph.process(buffer.io);
            if (measure) graph.finishTrackTiming(serial);
        }
        return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / 256;
    };
    batch(false);
    batch(true);
    std::array<double, 51> delta{};
    for (std::size_t i = 0; i < delta.size(); ++i) {
        const auto first = batch(i % 2 == 0);
        const auto second = batch(i % 2 != 0);
        delta[i] = i % 2 ? second - first : first - second;
    }
    std::sort(delta.begin(), delta.end());
    const double cost = delta[delta.size() / 2];
    std::printf("Median paired cost per 64 frames: %.3f us (%.3f%% of 48 kHz deadline)\n", cost, cost * .075);
    return graph.trackProcessingTime()->devices.size() == 32 ? 0 : 1;
}

void lateBlockCauses() {
    LateBlocks history;
    AudioIo io;
    io.frames = 64;
    BlockWork work;
    work.peaks = {5, {7, 900}, {3, 31, 800}};
    const auto before = allocations.load(), freed = frees.load(), files = audio::callbackFileIo.load();
    {
        audio::CallbackScope callback;
        check(!history.record(io, 1000, 1000, work), "meeting the deadline leaves no late block");
        check(history.record(io, 1600, 1000, work), "an overrun keeps this block's peaks");
    }
    const auto &first = history.read();
    check(first.size == 1 && first.blocks[0].cause == LateCause::Processing &&
              first.blocks[0].peaks.track.track == 7 && first.blocks[0].peaks.device.track == 3 &&
              first.blocks[0].peaks.device.device == 31 && first.blocks[0].elapsedNs == 1600,
          "SC-676: distinguish the heaviest track from the track hosting the slowest device");
    work.rebuildNs = 10;
    history.record(io, 1600, 1000, work);
    check(history.read().blocks[0].cause == LateCause::Processing, "a cheap graph swap cannot explain the miss");
    work.rebuildNs = 1100;
    history.record(io, 1600, 1000, work);
    check(history.read().blocks[0].cause == LateCause::Graph, "a costly graph handover explains the miss");
    work.disk = true;
    history.record(io, 500, 1000, work);
    check(history.read().blocks[0].cause == LateCause::Disk, "missing disk pages can cause a gap below deadline");
    work.disk = false;
    io.unmeasuredInputGap = true;
    history.record(io, 500, 1000, work);
    check(history.read().blocks[0].cause == LateCause::Device, "an unmeasured driver gap is device evidence");
    io.unmeasuredInputGap = false;
    const std::array loss{InputLoss::None, InputLoss::Missing};
    io.inputLoss = {loss, 0};
    check(history.record(io, 10, 1000, work) && history.read().blocks[0].cause == LateCause::Device,
          "sample-positioned driver loss also reaches the history");
    {
        audio::CallbackScope callback;
        for (int i = 1; i <= 20; ++i) history.dropout(i * 64, 64);
    }
    const auto &last = history.read();
    check(last.size == 8 && last.blocks[0].sample == 1280 && last.blocks[7].sample == 832 &&
              last.blocks[0].cause == LateCause::Device && !last.blocks[0].peaks.block,
          "a slow reader gets the newest eight gaps in order without stale device or track timings");
    check(before == allocations.load() && freed == frees.load() && files == audio::callbackFileIo.load(),
          "the callback records and wraps without allocation, reclamation or file I/O");
    history.reset();
    check(!history.read().size, "a device restart discards the old stream's late blocks");
    std::atomic<bool> done{false};
    std::thread driver([&] {
        audio::CallbackScope callback;
        for (int i = 1; i <= 4096; ++i) history.dropout(i * 64, 64);
        done.store(true, std::memory_order_release);
    });
    bool intact = true;
    std::int64_t newest = 0;
    do {
        const auto &view = history.read();
        if (!view.size) continue;
        intact = intact && view.blocks[0].sample >= newest;
        newest = view.blocks[0].sample;
        for (std::size_t i = 1; i < view.size; ++i)
            intact = intact && view.blocks[i].sample + 64 == view.blocks[i - 1].sample;
    } while (!done.load(std::memory_order_acquire));
    driver.join();
    check(intact && history.read().blocks[0].sample == 4096 * 64,
          "concurrent owner reads see whole, ordered late histories, including the last publication");
}

void trackProcessingTiming() {
    Signal a, b, c;
    SumNode output;
    Graph graph;
    a.setProcessingDeviceId(31);
    b.setProcessingDeviceId(32);
    const auto sa = graph.addNode(a, {}, 7), sb = graph.addNode(b, {}, 7);
    const auto sc = graph.addNode(c, {}, 0), sink = graph.addNode(output);
    check(graph.connect(sa, sink) && graph.connect(sb, sink) && graph.connect(sc, sink),
          "track timing fixture feeds three scheduled nodes into a shared output");
    graph.setOutput(sink);
    graph.prepare(48000, 64);
    Buffer buffer(Precision::Float32);
    const auto alloc = allocations.load(), free = frees.load(), io = audio::callbackFileIo.load();
    {
        audio::CallbackScope callback;
        graph.beginTrackTiming(21, testProcessingTime);
        buffer.io.renderBlock = 21;
        buffer.io.frames = 20;
        graph.process(buffer.io);
        buffer.io.frames = 44;
        graph.process(buffer.io);
        graph.finishTrackTiming(21);
    }
    const auto timed = graph.trackProcessingTime();
    check(timed && timed->block == 21 && timed->frames == 64 && timed->tracks.size() == 2 &&
              timed->tracks[0].track == 0 && timed->tracks[0].nanoseconds == 200 &&
              timed->tracks[1].track == 7 && timed->tracks[1].nanoseconds == 400,
          "owner receives exact node totals by track after both slices of one physical block");
    check(timed && timed->devices.size() == 2 && timed->devices[0].track == 7 &&
              timed->devices[0].device == 31 && timed->devices[0].nanoseconds == 200 &&
              timed->devices[1].device == 32 && timed->devices[1].nanoseconds == 200,
          "each device has its own total over both callback slices");
    check(alloc == allocations.load() && free == frees.load() && io == audio::callbackFileIo.load(),
          "track timing performs no allocation, reclamation or file I/O on the audio thread");
    graph.beginTrackTiming(23, testProcessingTime);
    buffer.io.renderBlock = 23;
    graph.process(buffer.io);
    const auto peaks = graph.finishTrackTiming(23);
    const auto latest = graph.trackProcessingTime();
    check(latest && latest->totalFrames == 108 && latest->tracks[1].totalNanoseconds == 600 &&
              peaks.block == 23 && peaks.track.track == 7 && peaks.track.nanoseconds == 200 &&
              peaks.device.track == 7 && peaks.device.nanoseconds == 100,
          "the window can average skipped blocks while the driver sees just this block's peaks");
    check(graph.setParallelRendering(2, 1, 2), "enable the real worker path on timed slots");
    graph.prepare(48000, 64);
    {
        audio::CallbackScope callback;
        buffer.io.renderBlock = 0;
        buffer.io.frames = 64;
        graph.process(buffer.io); // make the source nodes audible before dispatch
        graph.beginTrackTiming(22, testProcessingTime);
        buffer.io.renderBlock = 22;
        graph.process(buffer.io);
        graph.finishTrackTiming(22);
    }
    const auto parallel = graph.trackProcessingTime();
    check(parallel && parallel->block == 22 && parallel->frames == 64 &&
              parallel->tracks.size() == 2 &&
              parallel->tracks[0].nanoseconds >= 100 && parallel->tracks[1].nanoseconds >= 200 &&
              graph.stats().parallelLevels > 0,
          "worker-enabled timing counts every assigned slot after the render barrier");

    Counts counts;
    Tag tag(counts, 100);
    GraphHost host;
    TransportInfo clock;
    clock.bpm = 100;
    buffer.io.transport = &clock;
    check(host.rebuild(model(), options(tag), 48000, 64) && !host.trackProcessingTime(),
          "track profiling is idle before the owner enables it");
    host.setTrackTimingEnabled(true);
    {
        audio::CallbackScope callback;
        auto block = host.beginRender();
        buffer.io.frames = 11;
        check(block.process(buffer.io), "first hosted audio slice renders");
        buffer.io.frames = 53;
        check(block.process(buffer.io), "second hosted audio slice renders");
    }
    const auto published = host.trackProcessingTime();
    check(published && published->frames == 64 && published->tracks.size() == 2 &&
              published->tracks[0].track == 1 && published->tracks[1].track == 9 &&
              counts.bad == 0 && std::abs(buffer.first() - .1) < 1e-7,
          "GraphHost publishes the complete physical block with explicit track IDs and original PCM");
    {
        audio::CallbackScope callback;
        auto idle = host.beginRender();
        (void)idle;
    }
    const auto afterIdle = host.trackProcessingTime();
    check(published && afterIdle && afterIdle->block == published->block,
          "acquiring an empty physical block keeps the last completed reading");
    check(host.rebuild(model(), options(tag), 48000, 64), "replace the timed graph");
    {
        BlockWork work;
        host.process(buffer.io);
        check(published && work.peaks.block == host.lastProcessingPeaks().block && work.peaks.block > published->block &&
                  work.peaks.track.nanoseconds && work.rebuildNs,
              "SC-676: the driver's scope collects the actual graph swap and the same block's peaks");
    }
    host.setTrackTimingEnabled(false);
    check(!host.trackProcessingTime(), "disabling track timing hides the last reading immediately");
}
}
int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--timing-cost") return timingCost();
    try{lifetime();deviceHost();nativeSession();foreignContext();trackProcessingTiming();lateBlockCauses();}catch(const std::exception& e){++failures;std::printf("EXCEPTION: %s\n",e.what());}std::printf("%d checks, %d failures\n",checks,failures);return failures?1:0;}
