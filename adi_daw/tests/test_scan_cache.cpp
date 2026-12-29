// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/plugin_scanner.hpp"
#include "adi/scan_batch.hpp"
#include "adi/scan_stamp.hpp"
#include "adi/scan_stamp_decimal.hpp"
#include "adi/media/blake3.hpp"
#include "temp_directory.hpp"
#include "test_groups.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <chrono>
#include <limits>
#include <span>
#include <cstdio>
#include <fstream>
#include <future>
#include <iterator>
#include <thread>
#include <cstdlib>
#include <vector>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#endif

namespace {
using namespace adi;using namespace adi::scan;namespace fs=std::filesystem;
int checks=0,failures=0;
void check(bool ok,const char* label){++checks;if(!ok){++failures;std::printf("FAIL: %s\n",label);}}
std::string utf8(const fs::path& path){const auto bytes=path.u8string();return {bytes.begin(),bytes.end()};}
fs::path native(const std::string& value){return fs::path(std::u8string(value.begin(),value.end()));}
std::int64_t clock() noexcept{return 123;}
// A probe whose child is meant to time out. The ceiling is the subject of those checks, so it
// cannot wait for an event; it is long enough for a child on a loaded machine to start and write
// its launch marker, which the checks count. The "hang" child sleeps far past it.
constexpr std::chrono::milliseconds kHangTimeout{3000};
// Deadlock guard for waits that end on an event (a marker, a sibling arriving).
constexpr std::chrono::seconds kEventCeiling{30};
fs::path marker(const fs::path& path){return native(utf8(path)+".launches");}
fs::path binary(const fs::path& path){return fs::is_directory(path)?path/"Contents"/"test.clap":path;}
std::size_t launches(const fs::path& path){std::ifstream in(marker(path));return static_cast<std::size_t>(std::count(std::istreambuf_iterator<char>(in),{},'\n'));}
void write(const fs::path& path,const std::string& value){std::ofstream out(path,std::ios::binary);out<<value;if(!out)throw std::runtime_error("fixture write");}
std::string content(const fs::path& path){std::ifstream in(path,std::ios::binary);return {std::istreambuf_iterator<char>(in),{}};}
#if defined(_WIN32)
bool makeJunction(const fs::path& link,const fs::path& target) {
    // Both paths belong to this test's exclusive TempDirectory. Mount-point
    // reparse data creates a native directory junction without symlink privilege.
    const auto print=fs::canonical(target).wstring();const auto substitute=L"\\??\\"+print;
    struct MountPoint {
        DWORD tag=IO_REPARSE_TAG_MOUNT_POINT;WORD bytes=0,reserved=0;
        WORD substituteOffset=0,substituteBytes=0,printOffset=0,printBytes=0;
        wchar_t names[2048]{};
    } data;
    static_assert(offsetof(MountPoint,names)==16);
    if(substitute.size()+print.size()+2>=2048)return false;
    data.substituteBytes=static_cast<WORD>(substitute.size()*sizeof(wchar_t));
    data.printOffset=static_cast<WORD>(data.substituteBytes+sizeof(wchar_t));
    data.printBytes=static_cast<WORD>(print.size()*sizeof(wchar_t));
    data.bytes=static_cast<WORD>(8+data.printOffset+data.printBytes+sizeof(wchar_t));
    std::copy(substitute.begin(),substitute.end(),data.names);
    std::copy(print.begin(),print.end(),data.names+substitute.size()+1);
    fs::create_directory(link);
    const auto handle=CreateFileW(link.c_str(),GENERIC_WRITE,0,nullptr,OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_BACKUP_SEMANTICS,nullptr);
    if(handle==INVALID_HANDLE_VALUE)return false;
    DWORD returned=0;const bool ok=DeviceIoControl(handle,FSCTL_SET_REPARSE_POINT,&data,
        static_cast<DWORD>(8+data.bytes),nullptr,0,&returned,nullptr)!=FALSE;
    CloseHandle(handle);return ok;
}
#endif
struct Fixture {
    test::TempDirectory temp{"scan_cache","owner"};
    Config config;std::string error;
    explicit Fixture(const fs::path& self){config.executable=self;config.registry=temp.path()/"registry.sqlite";config.clock=clock;}
    fs::path candidate(const char* name="module.clap",const char* value="v1") {
        const auto path=temp.path()/name;write(path,value);return path;
    }
    std::unique_ptr<Scanner> scanner(){auto s=Scanner::open(config,error);if(!s)throw std::runtime_error(error);return s;}
    std::unique_ptr<PluginRegistry> registry(){auto r=PluginRegistry::open(config.registry,error);if(!r)throw std::runtime_error(error);return r;}
};
void nativeTimeCounts(const fs::path& self) {
    using adi::scan::detail::tickDecimal;
    check(tickDecimal(0)=="0" && tickDecimal(1)=="1" && tickDecimal(-1)=="-1","native tick decimal preserves zero and sign");
    check(tickDecimal(std::numeric_limits<std::int8_t>::min())=="-128" &&
          tickDecimal(std::numeric_limits<std::int8_t>::max())=="127","small signed rep boundaries remain exact");
    check(tickDecimal(std::numeric_limits<std::int64_t>::min())=="-9223372036854775808" &&
          tickDecimal(std::numeric_limits<std::int64_t>::max())=="9223372036854775807","native tick decimal does not negate the signed minimum");
    check(tickDecimal(INT64_C(134395527812363862))=="134395527812363862" &&
          tickDecimal(INT64_C(134395527812363863))=="134395527812363863","Windows epoch-sized raw ticks retain a one-tick difference without nanosecond multiplication");
#if defined(__SIZEOF_INT128__)
    __extension__ using Wide=__int128;
    const Wide half=Wide{1}<<126;const Wide maximum=(half-1)+half;const Wide minimum=-maximum-1;
    check(tickDecimal(maximum)=="170141183460469231731687303715884105727" &&
          tickDecimal(minimum)=="-170141183460469231731687303715884105728","wide file-clock signed extrema remain exact");
    const Wide above64=Wide{1}<<64;
    check(tickDecimal(above64)=="18446744073709551616" &&
          tickDecimal(above64+1)=="18446744073709551617" &&
          tickDecimal(-above64)=="-18446744073709551616","wide native ticks are not narrowed to 64 bits");
#endif
#if defined(_WIN32)
    Fixture f(self);const auto path=fs::canonical(f.candidate("timestamp.clap","unchanged bytes"));
    using Duration=fs::file_time_type::duration;
    const fs::file_time_type original{Duration{INT64_C(134395527812363862)}};
    fs::last_write_time(path,original);
    check(fs::last_write_time(path)==original,"Windows fixture retains the exact original native file-clock count");
    const std::string helperHash(64,'a');std::string error,legacyBytes;
    const auto field=[&](const std::string& value){legacyBytes+=std::to_string(value.size())+":"+value+"\n";};
    // Independent reference to the pre-conversion stamp format. Do not use the
    // new decimal helper to generate its own expected bytes.
    field("adi.scan.success-stamp/1");field(std::to_string(kPacketSchema));field("clap");field(helperHash);
    field(utf8(path));field(utf8(path.filename()));field(utf8(fs::canonical(path)));
    field(std::to_string(fs::file_size(path)));field(std::to_string(original.time_since_epoch().count()));
    const auto legacy=media::blake3Bytes(std::as_bytes(std::span(legacyBytes.data(),legacyBytes.size())));
    const auto before=candidateStamp("clap",path,helperHash,error);
    check(before && legacy && *before==legacy.hex,"Windows stamp preserves the original raw-tick decimal field exactly");
    fs::last_write_time(path,original+Duration{1});
    const auto changed=candidateStamp("clap",path,helperHash,error);
    check(fs::last_write_time(path)==original+Duration{1} && before && changed && *before!=*changed && content(path)=="unchanged bytes","one native tick alone changes the stamp without content or size changes");
    fs::last_write_time(path,original);
    check(candidateStamp("clap",path,helperHash,error)==before,"restoring the native tick count restores exactly the original stamp");
#else
    (void)self;
#endif
}
int helper(const std::vector<std::string>& args) {
    const auto path=native(args[3]);std::ofstream(marker(path),std::ios::app)<<"launch\n";
    const auto module=binary(path);if(!fs::exists(module))return 65;
    // Owned protocol fixture can vary a reply without changing the module stamp.
    // This is not represented as a native plug-in factory enumeration.
    const auto response=native(utf8(path)+".reply");
    const auto version=content(fs::exists(response)?response:module);
    if (version == "parallel-gate") {
        const auto deadline = std::chrono::steady_clock::now() + kEventCeiling;
        for (;;) {
            unsigned arrivals = 0;
            for (unsigned peer = 0; peer < 4; ++peer) {
                const auto sibling = path.parent_path() / ("peer-" + std::to_string(peer) + ".clap");
                if (launches(sibling) == 1) ++arrivals;
            }
            if (arrivals == 4) break;
            if (std::chrono::steady_clock::now() >= deadline) return 65;
            std::this_thread::sleep_for(std::chrono::milliseconds{10});
        }
    }
    if(version=="reject")return 65;
    if(version=="bad-request")return 64;
    if(version=="channel-setup")return 74;
    if(version=="channel-write")return 75;
    if(version=="channel-partial-write") {
        std::fputs("{\"format\":",stdout);
        return 75;
    }
    if(version=="unsupported")return 78;
    if(version=="hang"){write(native(utf8(path)+".ready"),"ready");std::this_thread::sleep_for(std::chrono::seconds(60));}
    if(version=="crash" || (version=="flaky" && launches(path)==1)) {
#if defined(_WIN32)
        TerminateProcess(GetCurrentProcess(),0xC0000005UL);
#else
        std::abort();
#endif
        return 66;
    }
    if(version=="change-fail"){write(module,"changed failed module");return 65;}
    if(version=="mutate")write(module,"mutated during child");
    Plugin plugin;plugin.id="org.adi.cache";plugin.name="Cache fixture";plugin.version=version;
    if(args[2]=="vst3")plugin.data="format validation fixture";
    std::string error;auto packet=encodeMetadata(args[2],args[3],version=="empty"?std::vector<Plugin>{}:std::vector<Plugin>{plugin},error);
    if(!packet)return 65;
    std::fwrite(packet->data(),1,packet->size(),stdout);return 0;
}
void reuseAndChanges(const fs::path& self) {
    nativeTimeCounts(self);
    Fixture f(self);const auto path=f.candidate();auto scanner=f.scanner();
    const auto a=scanner->probe("clap",path),b=scanner->probe("clap",path);
    scanner.reset();scanner=f.scanner();const auto c=scanner->probe("clap",path);
    check(a.state==State::Ready && !a.cacheHit && b.state==State::Ready && b.cacheHit &&
          c.state==State::Ready && c.cacheHit && launches(path)==1,"three unchanged probes across reopen launch exactly one real child");
    check(c.plugins.size()==1 && c.plugins.front().version=="v1","cache rehydrates the full validated descriptor");
    const auto originalTime=fs::last_write_time(path);
    fs::last_write_time(path,originalTime+std::chrono::seconds(3));
    const auto timestamp=scanner->probe("clap",path);
    check(timestamp.state==State::Ready && !timestamp.cacheHit && launches(path)==2,"timestamp-only change triggers one child");
    const auto retainedTime=fs::last_write_time(path);write(path,"v2-larger");fs::last_write_time(path,retainedTime);
    const auto size=scanner->probe("clap",path);
    check(size.state==State::Ready && !size.cacheHit && size.plugins.front().version=="v2-larger" && launches(path)==3,"size-only change with restored timestamp replaces cached descriptors");
    const auto sibling=f.candidate("sibling.clap");scanner->probe("clap",sibling);
    check(scanner->probe("clap",path).cacheHit && launches(path)==3 && launches(sibling)==1,"adding a module does not reprobe unchanged siblings");
    fs::create_directory(f.temp.path()/"alias");
    const auto dotted=f.temp.path()/"alias"/".."/path.filename();
    auto slash=utf8(path);std::replace(slash.begin(),slash.end(),'\\','/');
    check(scanner->probe("clap",dotted).cacheHit && scanner->probe("clap",native(slash)).cacheHit && launches(path)==3,"dot and alternate separator aliases share the canonical success");
    const auto link=f.temp.path()/"module-link.clap";std::error_code ec;fs::create_symlink(path,link,ec);
    if(!ec)check(scanner->probe("clap",link).cacheHit && launches(path)==3,"native file symlink shares canonical cache identity");
    else std::printf("SKIP: native symlink unavailable (%s)\n",ec.message().c_str());
#if defined(_WIN32)
    auto casing=utf8(path);for(char& ch:casing)if(ch>='a' && ch<='z')ch=static_cast<char>(ch-'a'+'A');
    check(scanner->probe("clap",native(casing)).cacheHit && launches(path)==3,"Windows case-equivalent path shares canonical cache identity");
#endif
    auto registry=f.registry();registry->blockScan("clap",utf8(fs::canonical(path)),"manual",124,f.error);
    check(scanner->probe("clap",path).state==State::Quarantined && launches(path)==3,"a manual block beats an otherwise warm success cache");
    registry->unblockScan("clap",utf8(fs::canonical(path)),f.error);
    check(!scanner->probe("clap",path).cacheHit && launches(path)==4,"explicit re-enable discards cached success and performs a new child scan");
}
void refreshMetadata(const fs::path& self) {
    Fixture f(self);const auto path=f.candidate();auto reuse=f.scanner();auto registry=f.registry();
    check(reuse->probe("clap",path).state==State::Ready && launches(path)==1,"refresh setup seeds one successful child");
    const auto time=fs::last_write_time(path);const auto size=fs::file_size(path);
    write(native(utf8(path)+".reply"),"v2 refreshed reply");
    check(reuse->probe("clap",path).plugins.front().version=="v1" && launches(path)==1,
          "ordinary reuse ignores the test reply override while candidate stamp is unchanged");
    f.config.cacheMode=ScanCacheMode::Refresh;auto refresh=f.scanner();
    const auto result=refresh->probe("clap",path);
    check(result.state==State::Ready && !result.cacheHit && result.plugins.front().version=="v2 refreshed reply" && launches(path)==2 &&
          fs::last_write_time(path)==time && fs::file_size(path)==size,"explicit refresh probes an unchanged successful candidate and replaces metadata");
    auto peer=refresh->openPeer(f.error);if(!peer)throw std::runtime_error(f.error);
    check(peer->probe("clap",path).state==State::Ready && launches(path)==3,"refresh cache mode survives worker-peer creation");
    check(reuse->probe("clap",path).cacheHit && launches(path)==3,"default reuse consumes the newly validated packet without a child");
    const auto rejected=f.candidate("rejected.clap","reject");reuse->probe("clap",rejected);
    check(reuse->probe("clap",rejected).failureCacheHit && launches(rejected)==1,"deterministic failure remains cached under the default policy");
    write(native(utf8(rejected)+".reply"),"recovered");
    check(refresh->probe("clap",rejected).state==State::Ready && launches(rejected)==2 && reuse->probe("clap",rejected).cacheHit,
          "refresh retries a same-stamp deterministic rejection and replaces it with validated success");
    write(native(utf8(rejected)+".reply"),"empty");
    const auto empty=refresh->probe("clap",rejected),negative=reuse->probe("clap",rejected);
    check(empty.state==State::Failed && !empty.failureCacheHit && negative.state==State::Failed && negative.failureCacheHit &&
          registry->scanBlocks(f.error)->empty() && launches(rejected)==3,"fresh empty metadata becomes a negative result, never quarantine or old success");
    write(native(utf8(rejected)+".reply"),"channel-write");
    check(refresh->probe("clap",rejected).state==State::Unavailable && reuse->probe("clap",rejected).failureCacheHit && launches(rejected)==4,
          "abandoning refresh preserves the previous deterministic negative result");
    SQLite::Database db(utf8(f.config.registry),SQLite::OPEN_READWRITE);
    db.exec("CREATE TRIGGER refuse_refresh BEFORE INSERT ON plugin_scan_blocks WHEN NEW.state='pending' BEGIN SELECT RAISE(ABORT,'refresh denied'); END");
    check(refresh->probe("clap",path).state==State::Quarantined && reuse->probe("clap",path).cacheHit && launches(path)==3,
          "refresh requires durable admission even while ordinary warm reuse remains read-only");
}
void refreshSafety(const fs::path& self) {
    Fixture f(self);const auto path=f.candidate();auto reuse=f.scanner();reuse->probe("clap",path);
    auto registry=f.registry();SQLite::Database db(utf8(f.config.registry),SQLite::OPEN_READWRITE);
    const auto packet=[&] {return db.execAndGet("SELECT packet FROM plugin_scan_cache").getString();};
    const auto before=packet();f.config.cacheMode=ScanCacheMode::Refresh;
    std::atomic<bool> cancel{false};f.config.process.cancel=&cancel;auto refresh=f.scanner();
    for(const auto* reason:{"bad-request","channel-setup","channel-write","unsupported"}) {
        write(native(utf8(path)+".reply"),reason);const auto result=refresh->probe("clap",path);
        check(result.state==State::Unavailable && packet()==before && registry->scanBlocks(f.error)->empty() && reuse->probe("clap",path).cacheHit,
              "infrastructure-abandoned refresh retains the previous good packet and no candidate penalty");
    }
    write(native(utf8(path)+".reply"),"new valid metadata");
    struct Late {
        std::atomic<bool>* cancel=nullptr;PluginRegistry* registry=nullptr;bool mutate=false;
        static bool validate(const std::vector<Plugin>&,const std::string& path,void* context,std::string& error) {
            auto& late=*static_cast<Late*>(context);
            if(late.cancel)late.cancel->store(true);
            if(late.mutate)write(native(path),"changed during fresh validation");
            return !late.registry || late.registry->blockScan("clap",path,"late refresh block",124,error);
        }
    } late{&cancel};
    const auto launched=launches(path);cancel=true;
    check(refresh->probe("clap",path).state==State::Cancelled && launches(path)==launched && packet()==before,
          "already-cancelled refresh never launches or changes cached success");
    cancel=false;const auto cancelled=refresh->probe("clap",path,Late::validate,&late);cancel=false;
    check(cancelled.state==State::Cancelled && cancelled.plugins.empty() && launches(path)==launched+1 && packet()==before &&
          registry->scanBlocks(f.error)->empty() && reuse->probe("clap",path).cacheHit,"late fresh-validation cancellation preserves existing good metadata");
    late.registry=registry.get();const auto blocked=refresh->probe("clap",path,Late::validate,&late);cancel=false;
    check(blocked.state==State::Quarantined && blocked.plugins.empty() && registry->scanBlocks(f.error)->front().state==ScanBlockState::Blocked,
          "late manual block remains authoritative even when refreshed validation also cancels");
    const auto count=launches(path);write(path,"changed under manual block");
    check(refresh->probe("clap",path).state==State::Quarantined && launches(path)==count,
          "refresh cannot retire a manual block even after a reliable file change");
    registry->unblockScan("clap",utf8(fs::canonical(path)),f.error);
    reuse->probe("clap",path);auto pending=registry->beginScan("clap",utf8(fs::canonical(path)),125,f.error);
    if(!pending)throw std::runtime_error(f.error);
    const auto pendingCount=launches(path);
    check(refresh->probe("clap",path).state==State::Quarantined && launches(path)==pendingCount &&
          registry->finishScan(*pending,ScanDisposition::Abandoned,"",126,f.error),"refresh refuses a live pending owner and leaves its ticket completable");
    const auto stablePacket=packet();late={nullptr,nullptr,true};
    check(refresh->probe("clap",path,Late::validate,&late).state==State::Unavailable && packet()==stablePacket &&
          registry->scanBlocks(f.error)->empty(),"a changed-during-refresh candidate cannot publish under the old stamp");
    const auto afterChange=reuse->probe("clap",path);
    check(afterChange.state==State::Ready && !afterChange.cacheHit,"a stored old packet is never reused for the changed candidate");
    const auto stableAgain=packet();db.exec("CREATE TRIGGER refuse_refresh_cache BEFORE INSERT ON plugin_scan_cache BEGIN SELECT RAISE(ABORT,'cache denied'); END");
    const auto failed=refresh->probe("clap",path);
    check(failed.state==State::Quarantined && failed.plugins.empty() && packet()==stableAgain &&
          registry->scanBlocks(f.error)->front().state==ScanBlockState::Pending,"failed refresh publication rolls back packet replacement and preserves its pending owner");
}
void refreshStrikes(const fs::path& self) {
    Fixture f(self);f.config.cacheMode=ScanCacheMode::Refresh;
    auto refresh=f.scanner();auto registry=f.registry();
    auto hangConfig=f.config;hangConfig.process.timeout=kHangTimeout;
    auto hangRefresh=Scanner::open(hangConfig,f.error);if(!hangRefresh)throw std::runtime_error(f.error);
    for(const auto* reason:{"crash","hang"}) {
        auto& active=std::string(reason)=="hang"?*hangRefresh:*refresh;
        const auto path=f.candidate((std::string(reason)+".clap").c_str(),reason);
        const auto first=active.probe("clap",path),second=active.probe("clap",path),third=active.probe("clap",path);
        check(first.failureStrikes==1 && second.failureStrikes==2 && third.state==State::Quarantined && third.failureCacheHit && launches(path)==2,
              "explicit refresh does not bypass two crash/timeout strikes");
        fs::last_write_time(path,fs::last_write_time(path)+std::chrono::seconds(3));write(native(utf8(path)+".reply"),"healthy");
        check(refresh->probe("clap",path).state==State::Ready && launches(path)==3,
              "reliable changed stamp still retires only the typed automatic block during refresh");
    }
    const auto candidate=f.candidate();
    check(!registry->beginStampedScan("clap",utf8(fs::canonical(candidate)),std::string(64,'a'),125,f.error,static_cast<ScanCacheMode>(999)),
          "invalid registry cache mode refuses before admission");
    Fixture invalid(self);invalid.config.cacheMode=static_cast<ScanCacheMode>(999);
    check(!Scanner::open(invalid.config,invalid.error) && !fs::exists(invalid.config.registry),"invalid scanner cache mode refuses before registry creation");
}
// SC-319: the user's Rescan lifts every Blocked row, so a plug-in that crashed or timed out twice
// is probed by a fresh child; a Pending row (a scan another owner is running) stays.
void rescanLiftsBlocks(const fs::path& self) {
    Fixture f(self);
    auto scanner=f.scanner();auto registry=f.registry();
    auto hangConfig=f.config;hangConfig.process.timeout=kHangTimeout;
    auto hangScanner=Scanner::open(hangConfig,f.error);if(!hangScanner)throw std::runtime_error(f.error);
    const auto crash=f.candidate("lift-crash.clap","crash"),hang=f.candidate("lift-hang.clap","hang");
    scanner->probe("clap",crash);scanner->probe("clap",crash);
    hangScanner->probe("clap",hang);hangScanner->probe("clap",hang);
    check(scanner->probe("clap",crash).state==State::Quarantined && scanner->probe("clap",hang).state==State::Quarantined &&
          launches(crash)==2 && launches(hang)==2,"two crashes and two timeouts block both");
    const auto pending=registry->beginScan("clap",utf8(f.temp.path()/"another-owner-scanning.clap"),10,f.error);
    check(static_cast<bool>(pending),"another owner's scan holds a pending row");
    check(registry->blockScan("clap",utf8(f.temp.path()/"manually-blocked.clap"),"manual",11,f.error),
          "and the user blocked one by hand");
    const auto lifted=registry->unblockBlockedScans(f.error);
    check(lifted && *lifted==2,"the Rescan lifts the two blocked plug-ins");
    const auto rows=registry->scanBlocks(f.error);
    check(rows && rows->size()==2 && rows->front().state==ScanBlockState::Pending &&
          rows->back().state==ScanBlockState::Blocked && rows->back().reason=="manual",
          "and leaves the pending row and the manual block alone");
    const auto again=scanner->probe("clap",crash);
    check(again.state==State::Failed && again.failureStrikes==1 && launches(crash)==3,
          "the crashing plug-in is tried by a fresh child, its strikes counted from one again");
    write(native(utf8(hang)+".reply"),"healthy");
    check(scanner->probe("clap",hang).state==State::Ready && launches(hang)==3,
          "a plug-in that only timed out (its licence box answered since) now scans");
    const auto none=registry->unblockBlockedScans(f.error);
    check(none && *none==0,"nothing blocked: nothing lifted");
}
void validationAndRaces(const fs::path& self) {
    Fixture f(self);const auto path=f.candidate();auto scanner=f.scanner();scanner->probe("clap",path);
    {
        SQLite::Database db(utf8(f.config.registry),SQLite::OPEN_READWRITE);
        db.exec("UPDATE plugin_scan_cache SET packet='{bad json'");
    }
    const auto repaired=scanner->probe("clap",path);
    check(repaired.state==State::Ready && !repaired.cacheHit && launches(path)==2,"corrupt cache packet is never trusted and is replaced through a real child");
    {
        SQLite::Database db(utf8(f.config.registry),SQLite::OPEN_READWRITE);
        db.exec("UPDATE plugin_scan_cache SET packet=replace(packet,'\"schema\":1','\"schema\":2')");
    }
    const auto future=scanner->probe("clap",path);
    check(future.state==State::Ready && !future.cacheHit && launches(path)==3,
          "unsupported stored protocol schema is discarded rather than rehydrated");
    struct Late {
        PluginRegistry* registry=nullptr;bool mutate=false;std::atomic<bool>* cancel=nullptr;
        static bool validate(const std::vector<Plugin>&,const std::string& path,void* raw,std::string& error) {
            auto& late=*static_cast<Late*>(raw);
            if(late.cancel){late.cancel->store(true);return true;}
            if(late.mutate){write(native(path),"changed during owner validation");return true;}
            return late.registry->blockScan("clap",path,"late explicit block",124,error);
        }
    };
    auto registry=f.registry();Late late{registry.get()};
    check(scanner->probe("clap",path,Late::validate,&late).state==State::Quarantined && launches(path)==3,
          "late block during cache validation prevents metadata publication without child launch");
    registry->unblockScan("clap",utf8(fs::canonical(path)),f.error);
    scanner->probe("clap",path);late.mutate=true;
    const auto changed=scanner->probe("clap",path,Late::validate,&late);
    check(changed.state==State::Unavailable && changed.plugins.empty() && registry->scanBlocks(f.error)->empty(),
          "change during cache validation abandons admission without stale metadata or quarantine");
    check(!scanner->probe("clap",path).cacheHit,"changed cache-hit candidate is probed again next time");
    const auto childChange=f.candidate("changing.clap","mutate");
    const auto changedChild=scanner->probe("clap",childChange);
    check(changedChild.state==State::Unavailable && changedChild.plugins.empty() && launches(childChange)==1 &&
          registry->scanBlocks(f.error)->empty(),"a child changing its candidate cannot publish a success stamp");
    const auto next=scanner->probe("clap",childChange);
    check(next.state==State::Ready && !next.cacheHit && launches(childChange)==2 &&
          next.plugins.front().version=="mutated during child","stable replacement succeeds on a later explicit probe");
    std::atomic<bool> cancel{false};f.config.process.cancel=&cancel;auto cancellable=f.scanner();late.cancel=&cancel;
    check(cancellable->probe("clap",path,Late::validate,&late).state==State::Cancelled &&
          registry->scanBlocks(f.error)->empty(),"cancellation during cached format validation publishes nothing and leaves no pending ticket");
}
void readOnlyWarmSuccess(const fs::path& self) {
    Fixture f(self);const auto path=f.candidate();auto scanner=f.scanner();
    check(scanner->probe("clap",path).state==State::Ready && launches(path)==1,
          "read-only warm fixture first populates success through a real child");
    SQLite::Database db(utf8(f.config.registry),SQLite::OPEN_READWRITE);
    db.exec("CREATE TRIGGER refuse_pending BEFORE INSERT ON plugin_scan_blocks "
            "WHEN NEW.state='pending' BEGIN SELECT RAISE(ABORT,'pending write forbidden'); END");
    const auto before=db.execAndGet("PRAGMA data_version").getInt64();
    const auto sequence=db.execAndGet("SELECT seq FROM sqlite_sequence WHERE name='plugin_scan_blocks'").getInt64();
    const auto warm=scanner->probe("clap",path);
    check(warm.state==State::Ready && warm.cacheHit && launches(path)==1 &&
          db.execAndGet("PRAGMA data_version").getInt64()==before &&
          db.execAndGet("SELECT seq FROM sqlite_sequence WHERE name='plugin_scan_blocks'").getInt64()==sequence,
          "warm success performs no registry write or child launch while pending INSERT is forbidden");
    scanner.reset();scanner=f.scanner();const auto reopened=scanner->probe("clap",path);
    check(reopened.state==State::Ready && reopened.cacheHit && launches(path)==1,
          "read-only warm success survives Scanner reopen and still launches only the original child");
    const auto cold=f.candidate("cold.clap");
    check(scanner->probe("clap",cold).state==State::Quarantined && launches(cold)==0,
          "positive control proves the INSERT trigger still refuses a cold admission before child launch");
    db.exec("DROP TRIGGER refuse_pending");
    auto registry=f.registry(),foreign=f.registry();
    const auto canonical=utf8(fs::canonical(path));
    const auto stamp=db.execAndGet("SELECT stamp FROM plugin_scan_cache").getString();
    const auto read=registry->readScanSuccess("clap",canonical,stamp,f.error);
    check(read && registry->confirmScanSuccess(*read,f.error) && !foreign->confirmScanSuccess(*read,f.error),
          "a bounded warm receipt confirms only on the registry connection that read it");
    db.exec("INSERT INTO plugin_scan_failures(format,path,stamp,kind,reason,strikes,block_id,updated_utc) "
            "SELECT format,path,stamp,'rejected','late rejection',0,NULL,124 FROM plugin_scan_cache");
    check(read && !registry->confirmScanSuccess(*read,f.error) &&
          !registry->readScanSuccess("clap",canonical,stamp,f.error),
          "typed negative result excludes an otherwise matching success from both read observations");
    const auto negative=scanner->probe("clap",path);
    check(negative.state==State::Failed && negative.failureCacheHit && !negative.cacheHit && launches(path)==1,
          "ordinary typed-negative precedence remains authoritative over a stale positive without child launch");
}
void warmRowRecheck(const fs::path& self) {
    for(const auto* mutation : {"DELETE FROM plugin_scan_cache",
            "UPDATE plugin_scan_cache SET updated_utc=updated_utc+1",
            "UPDATE plugin_scan_cache SET stamp='aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa'",
            "UPDATE plugin_scan_cache SET packet=replace(packet,'Cache fixture','Cache changed')"}) {
        Fixture f(self);const auto path=f.candidate();auto scanner=f.scanner();
        check(scanner->probe("clap",path).state==State::Ready,"row-recheck fixture is populated");
        SQLite::Database db(utf8(f.config.registry),SQLite::OPEN_READWRITE);
        db.exec("CREATE TRIGGER refuse_pending BEFORE INSERT ON plugin_scan_blocks "
                "WHEN NEW.state='pending' BEGIN SELECT RAISE(ABORT,'pending write forbidden'); END");
        struct Mutation {
            SQLite::Database* db;const char* sql;bool called=false;
            static bool validate(const std::vector<Plugin>&,const std::string&,void* raw,std::string&) {
                auto& change=*static_cast<Mutation*>(raw);change.called=true;change.db->exec(change.sql);return true;
            }
        } change{&db,mutation};
        const auto result=scanner->probe("clap",path,Mutation::validate,&change);
        check(change.called && result.state==State::Quarantined && !result.cacheHit && result.plugins.empty() && launches(path)==1,
              "cache deletion, update value, stamp or packet change during validation cannot publish the old receipt; ticket fallback is enforced");
    }
    Fixture f(self);const auto path=f.candidate();auto scanner=f.scanner();scanner->probe("clap",path);
    auto registry=f.registry();
    struct Pending {
        PluginRegistry* registry;std::optional<ScanTicket> ticket;
        static bool validate(const std::vector<Plugin>&,const std::string& path,void* raw,std::string& error) {
            auto& race=*static_cast<Pending*>(raw);race.ticket=race.registry->beginScan("clap",path,124,error);
            return race.ticket.has_value();
        }
    } pending{registry.get(),{}};
    const auto result=scanner->probe("clap",path,Pending::validate,&pending);
    const auto blocks=registry->scanBlocks(f.error);
    check(pending.ticket && result.state==State::Quarantined && result.plugins.empty() && launches(path)==1 &&
          blocks && blocks->size()==1 && blocks->front().state==ScanBlockState::Pending,
          "a competing pending ticket inserted by the validator defeats warm publication and is never completed by this owner");
    if(pending.ticket)registry->finishScan(*pending.ticket,ScanDisposition::Abandoned,"",125,f.error);
    std::atomic<bool> cancel{false};f.config.process.cancel=&cancel;auto cancellable=f.scanner();
    struct BlockCancel {
        PluginRegistry* registry;std::atomic<bool>* cancel;
        static bool validate(const std::vector<Plugin>&,const std::string& path,void* raw,std::string& error) {
            auto& race=*static_cast<BlockCancel*>(raw);
            const bool blocked=race.registry->blockScan("clap",path,"late manual block and cancel",126,error);
            race.cancel->store(true);return blocked;
        }
    } blocked{registry.get(),&cancel};
    const auto cancelled=cancellable->probe("clap",path,BlockCancel::validate,&blocked);
    check(cancelled.state==State::Quarantined && cancelled.plugins.empty() && launches(path)==1,
          "late manual quarantine remains authoritative when format validation also requests cancellation");
    for(const bool manual : {false,true}) {
        Fixture change(self);const auto module=change.candidate();auto owner=change.scanner();
        owner->probe("clap",module);auto competing=change.registry();
        struct BlockMutation {
            PluginRegistry* registry;bool manual;
            static bool validate(const std::vector<Plugin>&,const std::string& path,void* raw,std::string& error) {
                auto& race=*static_cast<BlockMutation*>(raw);
                const bool accepted=race.manual?race.registry->blockScan("clap",path,"late manual block",124,error):
                    race.registry->beginScan("clap",path,124,error).has_value();
                write(native(path),"changed while another owner blocks");return accepted;
            }
        } race{competing.get(),manual};
        const auto changed=owner->probe("clap",module,BlockMutation::validate,&race);
        const auto retained=competing->scanBlocks(change.error);
        check(changed.state==State::Quarantined && changed.plugins.empty() && launches(module)==1 &&
              retained && retained->size()==1 && retained->front().state==
                  (manual?ScanBlockState::Blocked:ScanBlockState::Pending),
              "late manual/pending state beats simultaneous candidate instability without completing another owner's row");
    }
}
void stampsAndTransaction(const fs::path& self) {
    Fixture f(self);auto scanner=f.scanner();const auto bundle=f.temp.path()/"Bundle.vst3";
    fs::create_directories(bundle/"Contents");write(binary(bundle),"bundle1");
    const auto metadata=bundle/"Contents"/"moduleinfo.json";write(metadata,"{}");
    const auto validate=+[](const std::vector<Plugin>& plugins,const std::string&,void*,std::string&){return plugins.size()==1 && plugins.front().data=="format validation fixture";};
    check(scanner->probe("vst3",bundle,validate).state==State::Ready && scanner->probe("vst3",bundle,validate).cacheHit,
          "bundle success packet is format-validated on initial and cached reads");
    const auto directoryTime=fs::last_write_time(bundle);const auto moduleTime=fs::last_write_time(binary(bundle));
    write(binary(bundle),"bundle2-larger");fs::last_write_time(binary(bundle),moduleTime);fs::last_write_time(bundle,directoryTime);
    check(!scanner->probe("vst3",bundle,validate).cacheHit && launches(bundle)==2,"bundle module size invalidates even with directory and module timestamps restored");
    const auto metaTime=fs::last_write_time(metadata);write(metadata,"{changed}");fs::last_write_time(metadata,metaTime);
    check(!scanner->probe("vst3",bundle,validate).cacheHit && launches(bundle)==3,"moduleinfo content size is included independently of bundle time");
    const std::string hash(64,'a');std::string error;
    const auto clap=candidateStamp("clap",binary(bundle),hash,error),vst=candidateStamp("vst3",binary(bundle),hash,error);
    const auto otherBuild=candidateStamp("clap",binary(bundle),std::string(64,'b'),error);
    check(clap && vst && otherBuild && *clap!=*vst && *clap!=*otherBuild,"format and actual helper build digest are distinct fingerprint inputs");
    const auto mac=f.temp.path()/"Relocated.vst3";fs::create_directories(mac/"Contents"/"MacOS");
    const auto macBinary=mac/"Contents"/"MacOS"/"Relocated";write(macBinary,"extensionless code");
    // candidateStamp's input is canonical (Scanner::probe resolves it first). The
    // temp folder need not be: a Windows runner's is an 8.3 alias (RUNNER~1), and
    // the walk refuses a bundle whose resolved root lies outside the path given.
    const auto macCanonical=fs::canonical(mac);
    const auto macStamp=candidateStamp("vst3",macCanonical,hash,error);const auto macTime=fs::last_write_time(macBinary);
    write(macBinary,"extensionless code changed");fs::last_write_time(macBinary,macTime);
    const auto macChanged=candidateStamp("vst3",macCanonical,hash,error);
    check(macStamp && macChanged && *macStamp!=*macChanged,"relocated macOS-style bundle stamps its extensionless Contents/MacOS binary");
    const auto mixed=f.temp.path()/"CaseLayout.vst3";
    fs::create_directories(mixed/"cOnTenTs"/"mAcOs");
    const auto mixedBinary=mixed/"cOnTenTs"/"mAcOs"/"CaseLayout";
    write(mixedBinary,"extensionless binary");
    write(mixed/"cOnTenTs"/"readme","ordinary resource");
    const auto mixedCanonical=fs::canonical(mixed);
    const auto mixedBefore=candidateStamp("vst3",mixedCanonical,hash,error);
    write(mixed/"cOnTenTs"/"readme","new ordinary resource");
    const auto assetChanged=candidateStamp("vst3",mixedCanonical,hash,error);
    write(mixedBinary,"new version of the extensionless binary");
    const auto binaryChanged=candidateStamp("vst3",mixedCanonical,hash,error);
    check(mixedBefore && assetChanged && binaryChanged && *mixedBefore==*assetChanged &&
          *mixedBefore!=*binaryChanged,
          "mixed-case macOS bundle layout stamps the extensionless executable and skips an ordinary asset");
    const auto path=utf8(fs::canonical(binary(bundle)));auto registry=f.registry();
    auto ticket=registry->beginScan("clap",path,1,error);if(!ticket)throw std::runtime_error(error);
    auto other=f.registry();
    check(!other->finishCachedScan(*ticket,hash,"{}",2,error),"foreign connection cannot publish a ticket's success cache");
    other->blockScan("clap",path,"newer user choice",3,error);
    check(!registry->finishCachedScan(*ticket,hash,"{}",4,error),"stale cached completion does not clear a newer block");
    registry->unblockScan("clap",path,error);ticket=registry->beginScan("clap",path,5,error);
    if(!ticket)throw std::runtime_error(error);
    if(!registry->finishCachedScan(*ticket,hash,"previous complete packet",5,error))throw std::runtime_error(error);
    ticket=registry->beginScan("clap",path,5,error);if(!ticket)throw std::runtime_error(error);
    {
        SQLite::Database db(utf8(f.config.registry),SQLite::OPEN_READWRITE);
        db.exec("CREATE TRIGGER refuse_cache BEFORE INSERT ON plugin_scan_cache BEGIN SELECT RAISE(ABORT,'injected'); END");
    }
    check(!registry->finishCachedScan(*ticket,hash,"{}",6,error),"late SQL failure refuses atomic cache publication");
    const auto blocks=registry->scanBlocks(error);
    check(blocks && blocks->size()==1 && blocks->front().state==ScanBlockState::Pending,"failed cache transaction restores the pending ticket for retry");
    check(registry->cachedScan(*ticket,hash,error)==std::optional<std::string>("previous complete packet"),
          "failed replacement keeps the preceding complete cached packet");
    {
        SQLite::Database db(utf8(f.config.registry),SQLite::OPEN_READWRITE);db.exec("DROP TRIGGER refuse_cache");
    }
    check(registry->finishCachedScan(*ticket,hash,"{}",7,error),"same ticket can complete after its transaction rollback");
    ticket=registry->beginScan("clap",path,8,error);if(!ticket)throw std::runtime_error(error);
    check(registry->cachedScan(*ticket,hash,error)==std::optional<std::string>("{}") &&
          !registry->cachedScan(*ticket,std::string(64,'b'),error),"cache lookup requires the exact stamp under an admitted ticket");
    check(!registry->finishCachedScan(*ticket,hash,std::string(PluginRegistry::kMaximumScanPacket+1,'x'),9,error),
          "oversized cache write is refused before changing ticket ownership");
    registry->finishScan(*ticket,ScanDisposition::Abandoned,"",10,error);
}
void migration(const fs::path& self) {
    Fixture f(self);auto registry=f.registry();const auto path=utf8(f.candidate());
    registry->remember("clap","legacy",engine::RouteChoice::MpeMidi,42,f.error);
    registry->blockScan("clap",path,"preserved v2 block",43,f.error);registry.reset();
    {
        SQLite::Database db(utf8(f.config.registry),SQLite::OPEN_READWRITE);
        db.exec("DROP TABLE plugin_scan_cache");db.exec("PRAGMA user_version=2");
    }
    registry=f.registry();const auto blocks=registry->scanBlocks(f.error);
    check(registry->route("clap","legacy")==engine::RouteChoice::MpeMidi && blocks && blocks->size()==1 &&
          blocks->front().reason=="preserved v2 block" && blocks->front().updatedUtc==43,"v2 migration preserves authored routes and all existing quarantine semantics");
    SQLite::Database db(utf8(f.config.registry),SQLite::OPEN_READONLY);
    check(db.execAndGet("PRAGMA user_version").getInt()==3 && db.execAndGet("SELECT count(*) FROM plugin_scan_cache").getInt()==0,
          "v2 migration adds an empty v3 cache atomically");
}
void helperIdentity(const fs::path& self) {
    Fixture f(self);const auto path=f.candidate();auto scanner=f.scanner();
    check(scanner->probe("clap",path).state==State::Ready && launches(path)==1,"helper identity baseline is a real successful child");
#if defined(_WIN32)
    const auto copy=f.temp.path()/"second-helper.exe";
#else
    const auto copy=f.temp.path()/"second-helper";
#endif
    fs::copy_file(self,copy);f.config.executable=copy;scanner=f.scanner();
    check(scanner->probe("clap",path).cacheHit && launches(path)==1,"identical helper bytes at another path retain the same cache build identity");
    std::ofstream(copy,std::ios::binary|std::ios::app)<<"new helper build overlay";
    const auto changed=scanner->probe("clap",path);
    check(changed.state==State::Ready && !changed.cacheHit && launches(path)==2,"changed helper build invalidates success even within one Scanner lifetime");
    scanner.reset();scanner=f.scanner();
    check(scanner->probe("clap",path).cacheHit && launches(path)==2,"new helper build's success persists across reopen");
}
void uncacheableBundle(const fs::path& self) {
    Fixture f(self);auto scanner=f.scanner();const auto empty=f.temp.path()/"empty.vst3";
    fs::create_directory(empty);
    check(scanner->probe("clap",empty).state==State::Failed && launches(empty)==1,
          "empty malformed bundle still reaches its isolated child instead of aborting discovery as unavailable");
    const auto large=f.temp.path()/"large.clap";fs::create_directories(large/"Contents");write(binary(large),"bounded child");
    check(scanner->probe("clap",large).state==State::Ready && launches(large)==1,
          "the original version seeds a positive cache row");
    for(unsigned i=0;i<4097;++i)write(large/"Contents"/(std::to_string(i)+".dll"),"");
    const auto result=scanner->probe("clap",large);
    check(result.state==State::Ready && !result.cacheHit && !result.cacheWarning.empty() && launches(large)==2,
          "unreliable oversized fingerprint is explicit uncached discovery, not an unavailable plug-in");
    SQLite::Database read(utf8(f.config.registry),SQLite::OPEN_READONLY);
    check(read.execAndGet("SELECT count(*) FROM plugin_scan_cache").getInt64()==0,
          "a fresh unstamped success retires the old version from the positive catalogue");
    check(scanner->probe("clap",large).state==State::Ready && launches(large)==3,
          "unstampable result is not reused as a weak cache entry");
    write(binary(large),"reject");const auto uncachedNegative=scanner->probe("clap",large);
    check(uncachedNegative.state==State::Failed && !uncachedNegative.cacheWarning.empty() &&
        !uncachedNegative.failureCacheHit && scanner->probe("clap",large).state==State::Failed &&
        launches(large)==5 && f.registry()->scanBlocks(f.error)->empty(),
        "unstampable deterministic failure remains uncached and never quarantines the candidate");
    const auto outside=f.temp.path()/"external";fs::create_directory(outside);write(outside/"test.clap","external module");
    const auto linked=f.temp.path()/"linked.clap";fs::create_directory(linked);std::error_code ec;
    fs::create_directory_symlink(outside,linked/"Contents",ec);
    if(!ec) {
        const auto external=scanner->probe("clap",linked);
        check(external.state==State::Ready && !external.cacheHit && !external.cacheWarning.empty(),
              "external internal-directory link still reaches child but is not traversed for the cache");
    } else std::printf("SKIP: directory symlink unavailable (%s)\n",ec.message().c_str());
}
void negativeCache(const fs::path& self) {
    Fixture f(self);auto scanner=f.scanner();auto registry=f.registry();
    const auto rejected=f.candidate("rejected.clap","reject");
    const auto first=scanner->probe("clap",rejected),second=scanner->probe("clap",rejected);
    scanner.reset();scanner=f.scanner();const auto third=scanner->probe("clap",rejected);
    check(first.state==State::Failed && first.failureStrikes==0 && second.state==State::Failed &&
        second.failureCacheHit && third.failureCacheHit && launches(rejected)==1 && second.error==first.error,
        "unchanged deterministic failure reuses exact diagnostic across reopen with one real child");
    check(registry->scanBlocks(f.error)->empty(),"deterministic negative result never appears in quarantine");
    const auto empty=f.candidate("no-classes.clap","empty");
    const auto empty1=scanner->probe("clap",empty),empty2=scanner->probe("clap",empty);
    check(empty1.state==State::Failed && empty2.state==State::Failed && empty2.failureCacheHit &&
        empty2.failureStrikes==0 && empty2.plugins.empty() && launches(empty)==1 && registry->scanBlocks(f.error)->empty(),
        "decoded empty class list is a reusable negative result with no quarantine or crash strikes");
    const auto pending=registry->beginScan("clap",utf8(fs::canonical(empty)),123,f.error);
    const auto whilePending=scanner->probe("clap",empty);
    check(pending && whilePending.state==State::Quarantined && !whilePending.failureCacheHit && launches(empty)==1,
        "another owner's live pending ticket wins over matching negative metadata");
    if(pending)registry->finishScan(*pending,ScanDisposition::Abandoned,"",124,f.error);
    check(scanner->probe("clap",empty).failureCacheHit && launches(empty)==1,
        "abandoned competing attempt leaves the prior negative cache intact");
    const auto vstEmpty=f.candidate("no-classes.vst3","empty");
    const auto accept=+[](const std::vector<Plugin>&,const std::string&,void*,std::string&){return true;};
    scanner->probe("vst3",vstEmpty,accept);const auto vstNegative=scanner->probe("vst3",vstEmpty,accept);
    check(vstNegative.state==State::Failed && vstNegative.failureCacheHit && launches(vstEmpty)==1 &&
        registry->scanBlocks(f.error)->empty(),"empty VST3-format metadata is negative-cached before any format validator can accept it");
    fs::last_write_time(rejected,fs::last_write_time(rejected)+std::chrono::seconds(3));
    check(scanner->probe("clap",rejected).state==State::Failed && launches(rejected)==2,
        "timestamp-only change releases only the typed automatic negative result");
    const auto time=fs::last_write_time(rejected);write(rejected,"recovered larger");fs::last_write_time(rejected,time);
    check(scanner->probe("clap",rejected).state==State::Ready && launches(rejected)==3,
        "size-only change recovers a failed module without explicit re-enable");
    const auto good=f.candidate("formerly-good.clap","good");const auto originalTime=fs::last_write_time(good);
    scanner->probe("clap",good);write(good,"reject");
    check(scanner->probe("clap",good).state==State::Failed,"replacement failure follows earlier success");
    write(good,"good");fs::last_write_time(good,originalTime);const auto restored=scanner->probe("clap",good);
    check(restored.state==State::Ready && !restored.cacheHit && launches(good)==3,
        "a recorded failure deletes stale positive metadata even if original stamp is later restored");
    const auto changing=f.candidate("changing-failure.clap","change-fail");
    check(scanner->probe("clap",changing).state==State::Unavailable && launches(changing)==1 &&
        scanner->probe("clap",changing).state==State::Ready && launches(changing)==2,
        "changed-during-failure result is abandoned and cannot poison the replacement stamp");
    registry->blockScan("clap",utf8(fs::canonical(rejected)),"manual",124,f.error);
    write(rejected,"another replacement");const auto manual=scanner->probe("clap",rejected);
    check(manual.state==State::Quarantined && !manual.failureCacheHit && launches(rejected)==3,
        "changed reliable stamp never clears a manual block");
}
void strikesAndAbandonment(const fs::path& self) {
    Fixture f(self);auto scanner=f.scanner();auto registry=f.registry();
    const auto crash=f.candidate("crash.clap","crash");
    const auto first=scanner->probe("clap",crash);
    check(first.state==State::Failed && first.failureStrikes==1 && launches(crash)==1 && registry->scanBlocks(f.error)->empty(),
        "first contained crash records one strike without a durable blocking marker");
    scanner.reset();scanner=f.scanner();const auto second=scanner->probe("clap",crash),third=scanner->probe("clap",crash);
    check(second.state==State::Failed && second.failureStrikes==2 && third.state==State::Quarantined &&
        third.failureCacheHit && third.failureStrikes==2 && launches(crash)==2,
        "second unchanged crash across reopen blocks a third real child");
    fs::last_write_time(crash,fs::last_write_time(crash)+std::chrono::seconds(3));
    const auto reset=scanner->probe("clap",crash);
    check(reset.state==State::Failed && reset.failureStrikes==1 && launches(crash)==3,
        "reliable changed stamp resets two crash strikes before the new attempt");
    write(crash,"healthy replacement");
    check(scanner->probe("clap",crash).state==State::Ready && launches(crash)==4,
        "changed formerly crashing module recovers automatically");
    const auto flaky=f.candidate("flaky.clap","flaky");scanner->probe("clap",flaky);
    check(scanner->probe("clap",flaky).state==State::Ready && scanner->probe("clap",flaky).cacheHit && launches(flaky)==2,
        "successful second same-stamp attempt clears first strike and caches metadata");
    f.config.process.timeout=kHangTimeout;auto shortScan=f.scanner();
    const auto hang=f.candidate("hang.clap","hang");
    const auto timeout1=shortScan->probe("clap",hang),timeout2=shortScan->probe("clap",hang),timeout3=shortScan->probe("clap",hang);
    check(timeout1.failureStrikes==1 && timeout2.failureStrikes==2 && timeout3.failureCacheHit && launches(hang)==2,
        "two deadline failures reap two children then reuse the negative result");
    const auto unavailable=f.candidate("unsupported.clap","unsupported");
    check(scanner->probe("clap",unavailable).state==State::Unavailable &&
        scanner->probe("clap",unavailable).state==State::Unavailable && launches(unavailable)==2,
        "unsupported helper capability is not a cached candidate failure or strike");
    const auto cancelled=f.candidate("cancel.clap","hang");
    const auto cancelReady=native(utf8(cancelled)+".ready");
    std::atomic<bool> cancel{false},probeDone{false},sawReady{false};
    f.config.process.cancel=&cancel;f.config.process.timeout=kEventCeiling;auto cancellable=f.scanner();
    std::thread cancellation([&]{
        const auto deadline=std::chrono::steady_clock::now()+kEventCeiling;
        while(!probeDone.load(std::memory_order_relaxed)) {
            if(fs::exists(cancelReady)){sawReady.store(true,std::memory_order_relaxed);cancel.store(true,std::memory_order_relaxed);return;}
            if(std::chrono::steady_clock::now()>=deadline){cancel.store(true,std::memory_order_relaxed);return;}
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    });
    const auto result=cancellable->probe("clap",cancelled);
    probeDone.store(true,std::memory_order_relaxed);cancellation.join();
    SQLite::Database db(utf8(f.config.registry),SQLite::OPEN_READWRITE);
    SQLite::Statement failed(db,"SELECT count(*) FROM plugin_scan_failures WHERE path=?");failed.bind(1,utf8(fs::canonical(cancelled)));failed.executeStep();
    check(sawReady.load(std::memory_order_relaxed),"cancellation child signalled ready before cancel fired");
    check(result.state==State::Cancelled && result.failureStrikes==0 && launches(cancelled)==1 && failed.getColumn(0).getInt()==0,
        "cancellation reaps the child without a cached result or crash strike");
    const auto coldBusy=f.candidate("busy-cold.clap","healthy");
    const auto before=launches(crash);db.exec("BEGIN IMMEDIATE");
    const auto warm=scanner->probe("clap",crash);
    const auto busy=scanner->probe("clap",coldBusy);db.exec("ROLLBACK");
    check(warm.state==State::Ready && warm.cacheHit && launches(crash)==before,
        "a committed matching success remains readable under an unrelated WAL writer without a ticket");
    check(busy.state==State::Quarantined && busy.plugins.empty() && launches(coldBusy)==0,
        "busy registry admission for a cache miss launches no child and returns no success metadata");
}
void infrastructureFailures(const fs::path& self) {
    Fixture f(self);
    auto scanner = f.scanner();
    auto registry = f.registry();
    for (const auto* reason : {"bad-request", "channel-setup", "channel-write", "channel-partial-write", "unsupported"}) {
        const auto path = f.temp.path() / (std::string(reason) + ".clap");
        write(path, reason);
        const auto first = scanner->probe("clap", path);
        const auto second = scanner->probe("clap", path);
        const auto blocks = registry->scanBlocks(f.error);
        check(first.state == State::Unavailable && second.state == State::Unavailable &&
              !first.failureCacheHit && !second.failureCacheHit &&
              first.failureStrikes == 0 && second.failureStrikes == 0 &&
              blocks && blocks->empty() && launches(path) == 2,
              "helper infrastructure failure remains retriable without marking the candidate");
    }
}
void retryAliases(const fs::path& self) {
    Fixture f(self);auto scanner=f.scanner();auto registry=f.registry();const auto path=f.candidate();
    fs::create_directory(f.temp.path()/"alias");auto slash=utf8(path);std::replace(slash.begin(),slash.end(),'\\','/');
    std::vector<fs::path> aliases{f.temp.path()/"alias"/".."/path.filename(),native(slash)};
#if defined(_WIN32)
    auto casing=utf8(path);for(char& ch:casing)if(ch>='a' && ch<='z')ch=static_cast<char>(ch-'a'+'A');aliases.push_back(native(casing));
#endif
    const auto link=f.temp.path()/"retry-link.clap";std::error_code ec;fs::create_symlink(path,link,ec);
    if(!ec)aliases.push_back(link);else std::printf("SKIP: retry symlink unavailable (%s)\n",ec.message().c_str());
#if defined(_WIN32)
    const auto junction=f.temp.path()/"owned-junction";
    const bool junctionMade=makeJunction(junction,f.temp.path());
    check(junctionMade && fs::canonical(junction/path.filename())==fs::canonical(path),
        "native Windows junction is created without symlink privilege and resolves to the owned module");
    if(junctionMade)aliases.push_back(junction/path.filename());
#endif
    bool passed=true;std::size_t count=0;
    for(const auto& alias:aliases) {
        registry->blockScan("clap",utf8(fs::canonical(path)),"manual retry",124,f.error);
        passed=passed && scanner->retry("clap",alias,f.error);
        const auto result=scanner->probe("clap",path);++count;
        passed=passed && result.state==State::Ready && !result.cacheHit && launches(path)==count;
    }
    check(passed,"explicit retry resolves supported separator/dot/case/link aliases to the probe identity");
#if defined(_WIN32)
    // Remove this owned reparse point itself, never recursively follow it.
    check(RemoveDirectoryW(junction.c_str())!=FALSE && fs::exists(path),
        "junction retry used the canonical block and cleanup removes only the junction, retaining its target");
#endif
    write(path,"reject");scanner->probe("clap",path);
    check(scanner->retry("clap",path,f.error) && scanner->probe("clap",path).state==State::Failed && launches(path)==count+2,
        "explicit retry discards matching negative metadata and runs a fresh child");
    check(!scanner->retry("au",path,f.error) && !scanner->retry("clap",f.temp.path()/"missing",f.error),
        "retry refuses unsupported formats and missing paths without lexical alias guessing");
}
void failureTransactions(const fs::path& self) {
    Fixture f(self);auto registry=f.registry();const auto path=utf8(f.candidate());const std::string stamp(64,'a');
    auto ticket=registry->beginScan("clap",path,1,f.error);if(!ticket)throw std::runtime_error(f.error);
    registry->finishCachedScan(*ticket,stamp,"old complete packet",2,f.error);
    ticket=registry->beginScan("clap",path,3,f.error);if(!ticket)throw std::runtime_error(f.error);
    SQLite::Database db(utf8(f.config.registry),SQLite::OPEN_READWRITE);
    db.exec("CREATE TRIGGER refuse_failure BEFORE INSERT ON plugin_scan_failures BEGIN SELECT RAISE(ABORT,'injected'); END");
    check(!registry->finishFailedScan(*ticket,stamp,ScanFailureKind::Rejected,"reject",4,f.error) &&
        registry->cachedScan(*ticket,stamp,f.error)==std::optional<std::string>("old complete packet") &&
        registry->scanBlocks(f.error)->front().state==ScanBlockState::Pending,
        "late negative-cache SQL failure rolls back its block, stale-positive deletion and exact pending ticket");
    db.exec("DROP TRIGGER refuse_failure");auto other=f.registry();
    check(!other->finishFailedScan(*ticket,stamp,ScanFailureKind::Crashed,"crash",4,f.error),
        "foreign connection cannot consume strikes or complete a ticket");
    other->blockScan("clap",path,"late manual",5,f.error);
    check(!registry->finishFailedScan(*ticket,stamp,ScanFailureKind::Rejected,"reject",6,f.error) &&
        !registry->beginStampedScan("clap",path,std::string(64,'b'),7,f.error),
        "late manual block defeats negative completion and changed-stamp retry");
    registry->unblockScan("clap",path,f.error);ticket=registry->beginScan("clap",path,8,f.error);
    if(!ticket)throw std::runtime_error(f.error);
    registry->finishFailedScan(*ticket,stamp,ScanFailureKind::Crashed,"crash",9,f.error);
    ticket=registry->beginScan("clap",path,9,f.error);if(!ticket)throw std::runtime_error(f.error);
    registry->finishFailedScan(*ticket,stamp,ScanFailureKind::Crashed,"crash",9,f.error);
    // An early v3/manual writer knows only this UPDATE; even same text/time must
    // retire automatic ownership so future stamped admission cannot clear it.
    db.exec("UPDATE plugin_scan_blocks SET reason=reason,updated_utc=updated_utc");
    check(!registry->beginStampedScan("clap",path,std::string(64,'b'),10,f.error) &&
        db.execAndGet("SELECT count(*) FROM plugin_scan_failures").getInt()==0,
        "legacy/manual SQL block updates retire typed ownership even when every value stays the same");
    registry->unblockScan("clap",path,f.error);ticket=registry->beginScan("clap",path,11,f.error);
    if(!ticket)throw std::runtime_error(f.error);
    registry->finishFailedScan(*ticket,stamp,ScanFailureKind::Crashed,"crash",12,f.error);
    auto admission=registry->beginStampedScan("clap",path,stamp,13,f.error);
    check(admission && admission->ticket && !registry->beginStampedScan("clap",path,std::string(64,'b'),14,f.error),
        "an interrupted second attempt remains pending even if a different reliable stamp appears");
    registry->unblockScan("clap",path,f.error);registry.reset();other.reset();
    db.exec("DROP TRIGGER scan_failure_block_update; DROP TRIGGER scan_failure_block_insert; "
        "DROP TRIGGER scan_failure_block_delete; DROP TRIGGER scan_failure_success_insert; DROP TABLE plugin_scan_failures");
    registry=f.registry();
    const int version = db.execAndGet("PRAGMA user_version").getInt();
    const int failureTables =
        db.execAndGet("SELECT count(*) FROM sqlite_master WHERE name='plugin_scan_failures'").getInt();
    check(version == 3 && failureTables == 1,
          "early success-only v3 registry gains the additive failure table transactionally without version bump");
}
void waitsForRegistryWriter(const fs::path& self) {
    using namespace std::chrono_literals;
    Fixture f(self);
    auto registry = f.registry();
    const auto path = utf8(fs::canonical(f.candidate()));
    const std::string stamp(64, 'a');
    SQLite::Database competing(utf8(f.config.registry), SQLite::OPEN_READWRITE);
    competing.exec("CREATE TABLE test_writer_receipts (sequence INTEGER)");
    const auto withWriter = [&](auto work) {
        SQLite::Transaction write(competing, SQLite::TransactionBehavior::IMMEDIATE);
        competing.exec("INSERT INTO test_writer_receipts VALUES (1)");
        std::promise<void> ready;
        auto started = ready.get_future();
        auto result = std::async(std::launch::async, [&] {
            ready.set_value();
            return work();
        });
        started.wait();
        const bool waited = result.wait_for(100ms) == std::future_status::timeout;
        write.commit();
        return std::pair(waited, result.get());
    };
    const auto [waitedForOpen, opened] = withWriter([&] {
        return PluginRegistry::open(f.config.registry,f.error);
    });
    check(waitedForOpen && opened,"schema admission waits for another writer and opens the current registry");
    const auto [waitedForAdmission, admitted] = withWriter([&] {
        return registry->beginStampedScan("clap", path, stamp, 1, f.error);
    });
    check(waitedForAdmission && admitted && admitted->ticket,
          "stamped admission waits for another registry writer and receives a valid ticket");
    const auto ticket = admitted && admitted->ticket ? admitted->ticket
                                                     : registry->beginScan("clap", path, 1, f.error);
    if (!ticket) throw std::runtime_error(f.error);
    const auto [waitedForCompletion, completed] = withWriter([&] {
        return registry->finishFailedScan(*ticket, stamp, ScanFailureKind::Rejected, "fixture rejection", 2, f.error);
    });
    const auto blocks = registry->scanBlocks(f.error);
    check(waitedForCompletion && completed == 0 && blocks && blocks->empty(),
          "typed failure completion waits for the writer and releases its pending ticket");
}

void parallelProbeGate(const fs::path& self) {
    Fixture f(self);
    std::vector<fs::path> paths;
    for (unsigned i = 0; i < 4; ++i)
        paths.push_back(f.candidate(("peer-" + std::to_string(i) + ".clap").c_str(), "parallel-gate"));
    const auto probe = [&](Scanner& scanner, std::size_t i) { return scanner.probe("clap", paths[i]); };
    f.config.workers = 4;
    for (const bool warm : {false, true}) {
        std::size_t next = 0;
        const auto visit = [&](std::size_t i, const Result& result) {
            const bool ordered = i == next++;
            return ordered && result.state == State::Ready && result.cacheHit == warm &&
                   result.path == utf8(fs::canonical(paths[i]));
        };
        const auto completed = scan::detail::visitProbes(paths.size(), f.config, probe, visit, f.error);
        check(completed && next == paths.size() &&
                  std::all_of(paths.begin(), paths.end(), [](const auto& path) { return launches(path) == 1; }),
              warm ? "four warm probes reuse the results in original order without any new child"
                   : "four cold children are concurrently alive at the gate and publish in input order");
    }
}

// SC-651: the count and the name of the candidate probed next change together. When the next name is
// asked for, the count still pairs with the name before it, never the new count with the old name.
void progressNamesWithCount(const fs::path& self) {
    Fixture f(self);
    BatchProgress progress;
    f.config.progress = &progress;
    f.config.workers = 1;
    bool paired = true;
    const auto name = [&](std::size_t i) {
        if (i > 0)
            paired = paired && progress.seen() == std::pair<std::size_t, std::string>(i - 1, "named-" + std::to_string(i - 1));
        return "named-" + std::to_string(i);
    };
    const auto probe = [](Scanner&, std::size_t) { return Result{}; };
    const auto visit = [](std::size_t, const Result&) { return true; };
    const auto completed = scan::detail::visitProbes(3, f.config, probe, visit, f.error, nullptr, name);
    check(completed && paired && progress.seen() == std::pair<std::size_t, std::string>(3, "named-2"),
          "SC-651: the count and the next candidate's name are published together");
}

int entry(std::vector<std::string>& args) {
    if(args.size()==4 && args[1]=="--scan")return helper(args);
    try {
        const auto self = fs::absolute(native(args[0]));
        std::vector<char*> argv;
        for (auto& arg : args) argv.push_back(arg.data());
        test::Groups groups(static_cast<int>(argv.size()), argv.data(), checks);
        if (groups.begin("refresh", "reuseAndChanges")) reuseAndChanges(self);
        if (groups.begin("refresh", "refreshMetadata")) refreshMetadata(self);
        if (groups.begin("refresh", "refreshSafety")) refreshSafety(self);
        if (groups.begin("strikes", "refreshStrikes")) refreshStrikes(self);
        if (groups.begin("rescan", "rescanLiftsBlocks")) rescanLiftsBlocks(self);
        if (groups.begin("strikes", "validationAndRaces")) validationAndRaces(self);
        if (groups.begin("registry", "readOnlyWarmSuccess")) readOnlyWarmSuccess(self);
        if (groups.begin("refresh", "warmRowRecheck")) warmRowRecheck(self);
        if (groups.begin("registry", "stampsAndTransaction")) stampsAndTransaction(self);
        if (groups.begin("registry", "migration")) migration(self);
        if (groups.begin("registry", "helperIdentity")) helperIdentity(self);
        if (groups.begin("registry", "uncacheableBundle")) uncacheableBundle(self);
        if (groups.begin("registry", "negativeCache")) negativeCache(self);
        if (groups.begin("abandon", "strikesAndAbandonment")) strikesAndAbandonment(self);
        if (groups.begin("registry", "infrastructureFailures")) infrastructureFailures(self);
        if (groups.begin("registry", "retryAliases")) retryAliases(self);
        if (groups.begin("registry", "failureTransactions")) failureTransactions(self);
        if (groups.begin("registry", "waitsForRegistryWriter")) waitsForRegistryWriter(self);
        if (groups.begin("rescan", "parallelProbeGate")) parallelProbeGate(self);
        if (groups.begin("rescan", "progressNamesWithCount")) progressNamesWithCount(self);
        if (!groups.complete()) return 2;
    }
    catch(const std::exception& e){++failures;std::printf("EXCEPTION: %s\n",e.what());}
    std::printf("%d checks, %d failures\n",checks,failures);return failures?1:0;
}
} // namespace
#if defined(_WIN32)
int wmain(int argc,wchar_t** argv) {
    std::vector<std::string> args;
    for(int i=0;i<argc;++i){const auto bytes=fs::path(argv[i]).u8string();args.emplace_back(bytes.begin(),bytes.end());}
    return entry(args);
}
#else
int main(int argc,char** argv){std::vector<std::string> args;for(int i=0;i<argc;++i)args.emplace_back(argv[i]);return entry(args);}
#endif
