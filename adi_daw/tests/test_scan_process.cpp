// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/scan_process.hpp"
#include "adi/audio/io_audit.hpp"
#include "temp_directory.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <new>
#include <stdexcept>
#include <thread>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#else
#include <signal.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
namespace { std::atomic<unsigned> allocations{0}; }
namespace {
// MSVC's Debug CRT (_ITERATOR_DEBUG_LEVEL 2) allocates an iterator proxy whenever a
// std::string or std::vector is constructed, so a result object returned from the
// callback path costs one allocation per container there and none on the other
// CRTs. The refusal check below allows exactly what an empty result costs on this
// CRT, measured once before the baseline is read.
template<class Result> unsigned emptyResultCost(){const auto before=allocations.load();{adi::audio::CallbackScope scope;Result empty;(void)empty;}return allocations.load()-before;}
}
void* operator new(std::size_t n) {if(adi::audio::onAudioThread)++allocations;if(void* p=std::malloc(n?n:1))return p;throw std::bad_alloc();}
void* operator new[](std::size_t n) {return operator new(n);}
void operator delete(void* p) noexcept {std::free(p);}
void operator delete[](void* p) noexcept {operator delete(p);}
void operator delete(void* p,std::size_t) noexcept {operator delete(p);}
void operator delete[](void* p,std::size_t) noexcept {operator delete(p);}
namespace {
using namespace adi::scan;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
constexpr std::uint64_t streamedBytes = 12U*1024U*1024U+137U;
fs::path fromUtf8(const std::string& value) {return fs::path(std::u8string(value.begin(),value.end()));}
int checks = 0, failures = 0;
void check(bool ok, const char* label) {++checks;if(!ok){++failures;std::printf("FAIL: %s\n",label);}}
// A descendant that outlived its runner writes its marker once the test says
// so, never on a timer: the test releases every grandchild only after its
// runProcess call has returned, so a marker means the runner left it alive,
// however slowly a loaded machine schedules either process. Still alive 20 s
// on with no release, its runner never returned (it waited for this
// descendant's inherited pipe to close): that is an escape too, and the
// marker it writes then fails the check rather than letting it pass.
void markWhenReleased(const fs::path& marker,const fs::path& release) {
    const auto limit=std::chrono::steady_clock::now()+20s;
    std::error_code ignored;
    while(std::chrono::steady_clock::now()<limit && !fs::exists(release,ignored))std::this_thread::sleep_for(5ms);
    std::ofstream(marker)<<"escaped";
}
#if defined(_WIN32)
class ScanTestEvent {
public:
    ScanTestEvent(const std::string& name, bool create) {
        const std::wstring native(name.begin(), name.end());
        if (create) {
            handle = CreateEventW(nullptr, TRUE, FALSE, native.c_str());
            if (handle && GetLastError() == ERROR_ALREADY_EXISTS) {
                CloseHandle(handle);
                handle = nullptr;
            }
        } else {
            handle = OpenEventW(EVENT_MODIFY_STATE | SYNCHRONIZE, FALSE, native.c_str());
        }
        if (!handle) throw std::runtime_error("cannot open fixture event");
    }
    ~ScanTestEvent() { CloseHandle(handle); }
    ScanTestEvent(const ScanTestEvent&) = delete;
    ScanTestEvent& operator=(const ScanTestEvent&) = delete;
    HANDLE handle = nullptr;
};

constexpr auto pipePayloadBytes = 2U * 1024U * 1024U;

int pausedReaderFixture(const std::string& prefix) {
    ScanTestEvent ready(prefix + ".ready", false);
    ScanTestEvent go(prefix + ".go", false);
    ScanTestEvent writing(prefix + ".writing", false);
    ScanTestEvent done(prefix + ".done", false);
    const std::string payload(pipePayloadBytes, 'z');
    if (!SetEvent(ready.handle) || WaitForSingleObject(go.handle, 15000) != WAIT_OBJECT_0 ||
        !SetEvent(writing.handle)) return 96;
    if (std::fwrite(payload.data(), 1, payload.size(), stdout) != payload.size() ||
        std::fflush(stdout) != 0 || !SetEvent(done.handle)) return 97;
    return 0;
}

int pausedReaderStress(const fs::path& self) {
    constexpr int iterations = 200;
    const auto stem = "Local\\ADI.ScannerPause." + std::to_string(GetCurrentProcessId()) + "." +
                      std::to_string(GetTickCount64()) + ".";
    const std::string expected(pipePayloadBytes, 'z');
    int passed = 0;
    for (int trial = 0; trial < iterations; ++trial) {
        const auto prefix = stem + std::to_string(trial);
        ScanTestEvent ready(prefix + ".ready", true);
        ScanTestEvent go(prefix + ".go", true);
        ScanTestEvent writing(prefix + ".writing", true);
        ScanTestEvent done(prefix + ".done", true);
        std::atomic<bool> cancel{false};
        ProcessOptions options;
        options.timeout = 20s;
        options.cancel = &cancel;
        ProcessResult reply;
        std::jthread owner([&] { reply = runProcess(self, {"--fixture", "paused-reader", prefix}, options); });

        DWORD previous = static_cast<DWORD>(-1);
        DWORD resume = static_cast<DWORD>(-1);
        BOOL released = FALSE;
        DWORD childWriting = WAIT_FAILED;
        DWORD finishedWhilePaused = WAIT_FAILED;
        if (WaitForSingleObject(ready.handle, 10000) == WAIT_OBJECT_0) {
            // Only the runner thread created for this disposable probe. Use
            // pre-opened handles and bounded native waits until it is resumed.
            previous = SuspendThread(owner.native_handle());
            if (previous == 0) {
                released = SetEvent(go.handle);
                if (released) {
                    childWriting = WaitForSingleObject(writing.handle, 5000);
                    if (childWriting == WAIT_OBJECT_0) finishedWhilePaused = WaitForSingleObject(done.handle, 500);
                }
            }
            if (previous != static_cast<DWORD>(-1)) resume = ResumeThread(owner.native_handle());
        }
        const bool blocked = previous == 0 && resume == 1 && released &&
                             childWriting == WAIT_OBJECT_0 && finishedWhilePaused == WAIT_TIMEOUT;
        if (!blocked) cancel = true;
        owner.join();
        if (blocked && reply.succeeded() && reply.output == expected) {
            ++passed;
        } else {
            std::printf("FAIL: trial %d blocked=%d status=%d stdout=%zu bytes\n", trial + 1,
                        int(blocked), static_cast<int>(reply.status), reply.output.size());
        }
        if ((trial + 1) % 25 == 0) {
            std::printf("paused reader: %d/%d exact, %d attempted\n", passed, iterations, trial + 1);
            std::fflush(stdout);
        }
    }
    return passed == iterations ? 0 : 1;
}
#endif
int fixture(int argc, char** argv) {
    const std::string mode = argc > 2 ? argv[2] : "";
#if defined(_WIN32)
    if (mode == "paused-reader" && argc == 4) return pausedReaderFixture(argv[3]);
#endif
    if(mode=="echo") {for(int i=3;i<argc;++i)std::printf("%zu:%s\n",std::strlen(argv[i]),argv[i]);return 0;}
    if(mode=="binary") {const std::array<unsigned char,5> data{0,1,127,128,255};std::fwrite(data.data(),1,data.size(),stdout);return 0;}
    if(mode=="large") {const std::string bytes(2U*1024U*1024U,'z');return std::fwrite(bytes.data(),1,bytes.size(),stdout)==bytes.size()?0:93;}
    if(mode=="stream-large") {
        std::array<unsigned char,4093> bytes{};
        for(std::uint64_t offset=0;offset<streamedBytes;) {
            const auto count=static_cast<std::size_t>(std::min<std::uint64_t>(bytes.size(),streamedBytes-offset));
            for(std::size_t i=0;i<count;++i)bytes[i]=static_cast<unsigned char>((offset+i)%251U);
            if(std::fwrite(bytes.data(),1,count,stdout)!=count)return 93;
            offset+=count;
        }
        return 0;
    }
    if(mode=="stream-handshake") {
        std::printf("first");std::fflush(stdout);
        const auto until=std::chrono::steady_clock::now()+3s;
        while(!fs::exists(fromUtf8(argv[3]))) {
            if(std::chrono::steady_clock::now()>=until)return 96;
            std::this_thread::sleep_for(2ms);
        }
        std::printf("last");return 0;
    }
    if(mode=="stdin") {std::printf("%s",std::getchar()==EOF?"eof":"unexpected");return 0;}
    if(mode=="closed-stdio") {
        for(int fd=0;fd<3;++fd) {
#if defined(_WIN32)
            _close(fd);
#else
            ::close(fd);
#endif
        }
        const auto result=runProcess(fs::absolute(fromUtf8(argv[0])),{"--fixture","echo","nested"});
        return result.succeeded() && result.output=="6:nested\n"?0:94;
    }
    if(mode=="binary-exit" || mode=="binary-crash") {
        const std::array<unsigned char,5> bytes{0,1,127,128,255};
        std::fwrite(bytes.data(),1,bytes.size(),stdout);std::fflush(stdout);
    }
    if(mode=="exit" || mode=="binary-exit") return 23;
    if(mode=="crash" || mode=="binary-crash") {
#if defined(_WIN32)
        SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
        TerminateProcess(GetCurrentProcess(),0xC0000005UL);
#else
        rlimit limit{0,0};setrlimit(RLIMIT_CORE,&limit);raise(SIGABRT);
#endif
        return 99;
    }
    if(mode=="flood") {const std::string bytes(4096,'x');for(;;)if(std::fwrite(bytes.data(),1,bytes.size(),stdout)!=bytes.size())return 1;}
    if(mode=="stderr") {const std::string bytes(4096,'!');for(int i=0;i<512;++i)std::fwrite(bytes.data(),1,bytes.size(),stderr);std::printf("ok");return 0;}
    if(mode=="sleep") {std::this_thread::sleep_for(10s);return 0;}
    if(mode=="delayed-marker") {if(argc<5)return 91;markWhenReleased(fromUtf8(argv[3]),fromUtf8(argv[4]));return 0;}
    if(mode=="tree" || mode=="exit-tree") {
        if(argc<5)return 91;
#if defined(_WIN32)
        // Intentionally bypass the runner in this controlled child so the
        // grandchild inherits its job, as a plug-in's helper normally does.
        const auto self=fs::absolute(fromUtf8(argv[0])).wstring();
        const auto marker=fromUtf8(argv[3]).wstring();
        const auto release=fromUtf8(argv[4]).wstring();
        std::wstring command=L"\""+self+L"\" --fixture delayed-marker \""+marker+L"\" \""+release+L"\"";
        STARTUPINFOW startup{};startup.cb=sizeof startup;PROCESS_INFORMATION info{};
        if(!CreateProcessW(self.c_str(),command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&info))return 90;
        CloseHandle(info.hThread);CloseHandle(info.hProcess);
#else
        const pid_t child=fork();if(child<0)return 90;
        if(child==0){markWhenReleased(fromUtf8(argv[3]),fromUtf8(argv[4]));_exit(0);}
#endif
        std::printf("ready");std::fflush(stdout);
        if(mode=="tree") std::this_thread::sleep_for(10s);
        return 0;
    }
    return 91;
}
std::string utf8(const fs::path& path) {const auto bytes=path.u8string();return {bytes.begin(),bytes.end()};}
void contract(const fs::path& self) {
    const std::vector<std::string> exact{"--fixture","echo","","space value","quote\"value","trailing\\","$() `x`; & | >","line\nbreak","caf\xc3\xa9"};
    const auto echoed=runProcess(self,exact);
    check(echoed.succeeded() && echoed.output=="0:\n11:space value\n11:quote\"value\n9:trailing\\\n14:$() `x`; & | >\n10:line\nbreak\n5:caf\xc3\xa9\n","arguments retain empty/space/quote/backslash/metacharacter/newline/UTF-8 bytes without shell expansion");
    const auto binary=runProcess(self,{"--fixture","binary"});
    const std::array<char,5> expected{0,1,127,static_cast<char>(128),static_cast<char>(255)};
    check(binary.succeeded() && binary.output==std::string(expected.data(),expected.size()),"stdout retains binary bytes including NUL");
    const auto large=runProcess(self,{"--fixture","large"});
    check(large.succeeded() && large.output==std::string(2U*1024U*1024U,'z'),"output exceeding pipe capacity is drained completely before success");
    const auto input=runProcess(self,{"--fixture","stdin"});
    check(input.succeeded() && input.output=="eof","child stdin is disconnected from the application");
    check(runProcess(self,{"--fixture","closed-stdio"}).succeeded(),"runner also works inside a child with all standard descriptors closed");
    const auto exited=runProcess(self,{"--fixture","exit"});
    check(exited.status==ProcessStatus::Exited && exited.exitCode==23 && !exited.succeeded(),"nonzero child exit is distinct from crash and success");
    const auto crashed=runProcess(self,{"--fixture","crash"});
    check(crashed.status==ProcessStatus::Crashed && !crashed.succeeded(),"actual crashing child is contained and classified");
    check(runProcess(self,{"--fixture","stderr"}).output=="ok","large stderr cannot fill a pipe or contaminate stdout");
    check(runProcess(self.parent_path()/"missing scanner executable",{}).status==ProcessStatus::LaunchFailed,"missing absolute executable reports launch failure");
#if defined(_WIN32)
    {
        // Text and a bare MZ stub both take CreateProcessW's 16-bit path, whose modal
        // dialog never returns unattended (PR #694). The launcher refuses them first.
        adi::test::TempDirectory images("scanner","images");
        const auto text=images.path()/"text-helper.exe",stub=images.path()/"stub-helper.exe";
        std::ofstream(text)<<"candidate";
        {std::ofstream out(stub,std::ios::binary);const std::array<char,64> header{'M','Z'};out.write(header.data(),header.size());}
        const auto start=std::chrono::steady_clock::now();
        const auto fromText=runProcess(text,{"--scan"}),fromStub=runProcess(stub,{"--scan"});
        check(fromText.status==ProcessStatus::LaunchFailed && fromText.osError==static_cast<std::uint32_t>(ERROR_BAD_EXE_FORMAT) &&
              fromStub.status==ProcessStatus::LaunchFailed && fromStub.osError==static_cast<std::uint32_t>(ERROR_BAD_EXE_FORMAT) &&
              std::chrono::steady_clock::now()-start<10s,"a file that is not a PE image is refused before CreateProcessW");
    }
#endif
    check(runProcess("relative-program",{}).status==ProcessStatus::Invalid,"relative executable never searches PATH");
    check(runProcess(self,{std::string("bad\0argument",12)}).status==ProcessStatus::Invalid,"embedded argument NUL refuses before launch");
    check(runProcess(self,std::vector<std::string>(257,"x")).status==ProcessStatus::Invalid,"argument count is bounded");
    check(runProcess(self,{std::string(128U*1024U,'x')}).status==ProcessStatus::Invalid,"aggregate argument bytes are bounded");
    ProcessOptions options;
    bool invalid=true;
    for(const auto limit:std::array<std::size_t,2>{0,8U*1024U*1024U+1}) {options.maximumOutput=limit;invalid=invalid && runProcess(self,{},options).status==ProcessStatus::Invalid;}
    options={};for(const auto timeout:std::array{0ms,300001ms}) {options.timeout=timeout;invalid=invalid && runProcess(self,{},options).status==ProcessStatus::Invalid;}
    check(invalid,"zero/oversized output and deadline bounds refuse");
    options={};options.maximumOutput=4096;
    const auto limited=runProcess(self,{"--fixture","flood"},options);
    check(limited.status==ProcessStatus::OutputLimit && limited.output.size()<=4096,"continuous child stdout is killed at the explicit byte bound");
    options={};options.timeout=40ms;const auto start=std::chrono::steady_clock::now();
    check(runProcess(self,{"--fixture","sleep"},options).status==ProcessStatus::TimedOut && std::chrono::steady_clock::now()-start<2s,"hung child is terminated and reaped near its deadline");
    std::atomic<bool> cancel{true};options={};options.cancel=&cancel;
    check(runProcess(self,{"--fixture","echo","must not run"},options).status==ProcessStatus::Cancelled,"already-cancelled request never starts a child");
    cancel=false;std::thread cancellation([&]{std::this_thread::sleep_for(40ms);cancel=true;});
    const auto cancelled=runProcess(self,{"--fixture","sleep"},options);cancellation.join();
    check(cancelled.status==ProcessStatus::Cancelled,"live cancellation terminates and reaps a running child");
    const auto cost=emptyResultCost<ProcessResult>();
    const auto allocated=allocations.load(),io=adi::audio::callbackFileIo.load();
    {adi::audio::CallbackScope callback;const auto result=runProcess(self,exact);if(result.status!=ProcessStatus::CallbackRefused)++failures;}
    check(allocations==allocated+cost && adi::audio::callbackFileIo==io,"callback refuses before allocation or file I/O");
    adi::test::TempDirectory temp("scanner","tree");
    const auto unicodeSelf=temp.path()/fromUtf8("scanner caf\xc3\xa9 with spaces")/self.filename();
    fs::create_directories(unicodeSelf.parent_path());fs::copy_file(self,unicodeSelf);
    const auto unicodeRun=runProcess(unicodeSelf,{"--fixture","echo","identity"});
    check(unicodeRun.succeeded() && unicodeRun.output=="8:identity\n","absolute executable path retains spaces and Unicode");
    options={};options.maximumOutput=5;
    check(runProcess(self,{"--fixture","binary"},options).succeeded(),"output exactly at its byte limit remains valid");
    options.maximumOutput=4;
    check(runProcess(self,{"--fixture","binary"},options).status==ProcessStatus::OutputLimit,"one byte over the output boundary refuses whole success");
    // The deadline proves something only if the child had already started its
    // grandchild and said "ready" before it: a child killed before that has no
    // descendant to leave behind. A loaded runner can take longer than 80 ms to
    // get that far (macOS CI, ctest --parallel), so a run that timed out with
    // nothing said is discarded and repeated with a longer deadline. Every
    // grandchild, discarded runs' too, is released only after its runner has
    // returned, and must not have survived to write its marker.
    std::vector<fs::path> markers,releases;
    ProcessResult tree;
    for(const auto timeout:std::array{80ms,500ms,3000ms}) {
        const auto attempt=std::to_string(markers.size());
        markers.push_back(temp.path()/("timeout marker "+attempt));releases.push_back(temp.path()/("timeout release "+attempt));
        options={};options.timeout=timeout;
        tree=runProcess(self,{"--fixture","tree",utf8(markers.back()),utf8(releases.back())},options);
        if(!(tree.status==ProcessStatus::TimedOut && tree.output.empty()))break;
    }
    const auto exitMarker=temp.path()/"exit marker",exitRelease=temp.path()/"exit release";
    const auto exitTree=runProcess(self,{"--fixture","exit-tree",utf8(exitMarker),utf8(exitRelease)});
    for(const auto& release:releases)std::ofstream(release)<<"go";
    std::ofstream(exitRelease)<<"go";
    std::this_thread::sleep_for(500ms);
    bool treeEscaped=false;for(const auto& marker:markers)treeEscaped=treeEscaped||fs::exists(marker);
    check(tree.status==ProcessStatus::TimedOut && tree.output=="ready" && !treeEscaped,"timeout terminates child descendants as well as their inherited output writer");
    check(exitTree.succeeded() && exitTree.output=="ready" && !fs::exists(exitMarker),"normal exit terminates remaining descendants without waiting for inherited-pipe EOF");
#if defined(_WIN32)
    DWORD handlesBefore=0;GetProcessHandleCount(GetCurrentProcess(),&handlesBefore);
#endif
    bool repeated=true;
    for(unsigned i=0;i<24;++i) {const auto result=runProcess(self,{"--fixture","echo","again"});repeated=repeated && result.succeeded() && result.output=="5:again\n";}
    check(repeated,"repeated children preserve exact stdout without stale status or output");
    std::array<bool,4> independent{};std::array<std::thread,4> owners;
    for(std::size_t index=0;index<owners.size();++index)owners[index]=std::thread([&,index]{
        independent[index]=true;
        for(unsigned turn=0;turn<6;++turn) {
            const auto result=runProcess(self,{"--fixture","echo",std::to_string(index)});
            independent[index]=independent[index] && result.succeeded() && result.output=="1:"+std::to_string(index)+"\n";
        }
    });
    for(auto& owner:owners)owner.join();
    check(independent[0] && independent[1] && independent[2] && independent[3],"concurrent owners retain independent process groups, arguments and outputs");
#if defined(_WIN32)
    DWORD handlesAfter=0;GetProcessHandleCount(GetCurrentProcess(),&handlesAfter);
    check(handlesBefore==handlesAfter,"repeated children retain no process/thread/pipe/job handles");
#else
    int status=0;errno=0;const auto remaining=waitpid(-1,&status,WNOHANG);
    check(remaining==-1 && errno==ECHILD,"all directly spawned children are reaped, including failed runs");
#endif
}
void streamedContract(const fs::path& self) {
    ProcessStreamOptions options;options.maximumOutput=5;
    std::vector<std::byte> bytes;
    const ProcessOutputConsumer collect=[&](std::span<const std::byte> chunk) {
        bytes.insert(bytes.end(),chunk.begin(),chunk.end());return true;
    };
    const std::vector<std::byte> expected{std::byte{0},std::byte{1},std::byte{127},std::byte{128},std::byte{255}};
    const auto binary=runProcessStream(self,{"--fixture","binary"},collect,options);
    check(binary.succeeded() && binary.bytesDelivered==5 && bytes==expected,"stream preserves binary/NUL bytes at the exact byte bound");
    bytes.clear();options.maximumOutput=4;
    const auto over=runProcessStream(self,{"--fixture","binary"},collect,options);
    check(over.status==ProcessStatus::OutputLimit && over.bytesDelivered<=4 && bytes.size()==over.bytesDelivered,"crossing stream chunk is not delivered past its byte bound");
    unsigned calls=0;
    const ProcessOutputConsumer counted=[&](std::span<const std::byte>) {++calls;return true;};
    options.maximumOutput=0;
    bool invalid=runProcessStream(self,{"--fixture","binary"},counted,options).status==ProcessStatus::Invalid;
    options.maximumOutput=5;
    invalid=invalid && runProcessStream(self,{},ProcessOutputConsumer{},options).status==ProcessStatus::Invalid;
    invalid=invalid && runProcessStream("relative-program",{},counted,options).status==ProcessStatus::Invalid;
    invalid=invalid && runProcessStream(self,{std::string("bad\0argument",12)},counted,options).status==ProcessStatus::Invalid;
    for(const auto timeout:std::array{0ms,300001ms}) {
        options.timeout=timeout;
        invalid=invalid && runProcessStream(self,{},counted,options).status==ProcessStatus::Invalid;
    }
    check(invalid && calls==0,"stream rejects empty consumer/zero budget and preserves argument/deadline validation");
    options={};options.maximumOutput=std::numeric_limits<std::uint64_t>::max();
    check(runProcessStream(self,{"--fixture","binary"},counted,options).succeeded(),"stream byte budget is explicit uint64 without signed narrowing");
    options.maximumOutput=streamedBytes;
    std::uint64_t received=0;bool pattern=true,nonempty=true;std::size_t largest=0;
    const auto large=runProcessStream(self,{"--fixture","stream-large"},[&](std::span<const std::byte> chunk) {
        nonempty=nonempty && !chunk.empty();largest=std::max(largest,chunk.size());
        for(const auto byte:chunk) {pattern=pattern && std::to_integer<unsigned>(byte)==received%251U;++received;}
        return true;
    },options);
    check(large.succeeded() && received==streamedBytes && large.bytesDelivered==received && pattern && nonempty && largest<=4096,"more than 8 MiB streams in bounded chunks with exact byte order and no aggregate consumer buffer");
    options.maximumOutput=4096;received=0;
    const auto limited=runProcessStream(self,{"--fixture","flood"},[&](std::span<const std::byte> chunk) {received+=chunk.size();return true;},options);
    check(limited.status==ProcessStatus::OutputLimit && limited.bytesDelivered==received && received<=4096,"continuous streamed output stops at the total budget without accumulating it");
    options.maximumOutput=std::numeric_limits<std::uint64_t>::max();options.timeout=80ms;
    const auto floodStart=std::chrono::steady_clock::now();
    const auto flood=runProcessStream(self,{"--fixture","flood"},counted,options);
    check(flood.status==ProcessStatus::TimedOut && std::chrono::steady_clock::now()-floodStart<2s,"continuous streamed output cannot starve the deadline check");
    options.timeout=30s;
    adi::test::TempDirectory temp("scanner","stream");
    const auto handshake=temp.path()/"consumer acknowledgement";
    std::string fragments;
    options.maximumOutput=64;
    const auto incremental=runProcessStream(self,{"--fixture","stream-handshake",utf8(handshake)},[&](std::span<const std::byte> chunk) {
        fragments.append(reinterpret_cast<const char*>(chunk.data()),chunk.size());
        if(fragments=="first") {std::ofstream out(handshake);out<<"received before child exit";if(!out)return false;}
        return true;
    },options);
    check(incremental.succeeded() && fragments=="firstlast" && incremental.bytesDelivered==9,"consumer receives output while the child is still running, before it can produce its tail");
#if defined(_WIN32)
    DWORD handlesBefore=0;GetProcessHandleCount(GetCurrentProcess(),&handlesBefore);
#endif
    bool failuresContained=true;
    // The tree fixtures take main's (marker, release) pair: each grandchild is released only after its
    // runner returned, so a marker means it escaped (see markWhenReleased).
    std::array<fs::path,3> markers,releases;
    for(unsigned mode=0;mode<markers.size();++mode) {
        markers[mode]=temp.path()/("consumer failure "+std::to_string(mode));
        releases[mode]=temp.path()/("consumer failure release "+std::to_string(mode));
        unsigned invoked=0;
        const auto start=std::chrono::steady_clock::now();
        const auto result=runProcessStream(self,{"--fixture","tree",utf8(markers[mode]),utf8(releases[mode])},[&](std::span<const std::byte>) -> bool {
            ++invoked;
            if(mode==1)throw std::runtime_error("owned consumer failure");
            if(mode==2)throw 7;
            return false;
        },options);
        failuresContained=failuresContained && result.status==ProcessStatus::ConsumerFailed &&
            result.bytesDelivered==0 && invoked==1 && std::chrono::steady_clock::now()-start<2s;
    }
    for(const auto& release:releases)std::ofstream(release)<<"go";
    std::this_thread::sleep_for(600ms);
    for(const auto& marker:markers)failuresContained=failuresContained && !fs::exists(marker);
    check(failuresContained,"refusal and standard/nonstandard consumer exceptions kill/wait child and contain descendants");
    options.maximumOutput=streamedBytes;received=0;unsigned accepted=0;
    const auto partial=runProcessStream(self,{"--fixture","stream-large"},[&](std::span<const std::byte> chunk) {
        if(accepted==3)return false;
        ++accepted;received+=chunk.size();return true;
    },options);
    check(partial.status==ProcessStatus::ConsumerFailed && accepted==3 && received>0 && partial.bytesDelivered==received,"failure retains only whole acknowledged chunks, never claims provisional bytes are complete");
    options.maximumOutput=64;
    for(const auto* mode:std::array{"binary-exit","binary-crash"}) {
        bytes.clear();const auto result=runProcessStream(self,{"--fixture",mode},collect,options);
        const auto wanted=std::strcmp(mode,"binary-exit")==0?ProcessStatus::Exited:ProcessStatus::Crashed;
        check(result.status==wanted && !result.succeeded() && result.bytesDelivered==5 && bytes==expected,
              "delivered bytes remain provisional after nonzero exit or real crash");
    }
    std::atomic<bool> cancel{true};options.cancel=&cancel;calls=0;
    check(runProcessStream(self,{"--fixture","binary"},counted,options).status==ProcessStatus::Cancelled && calls==0,"pre-cancelled stream does not launch or call consumer");
    cancel=false;
    const auto during=runProcessStream(self,{"--fixture","binary"},[&](std::span<const std::byte>) {cancel=true;return true;},options);
    check(during.status==ProcessStatus::Cancelled && during.bytesDelivered==5,"cancellation set during consumer is checked before successful completion");
    cancel=false;std::thread cancellation([&]{std::this_thread::sleep_for(40ms);cancel=true;});
    const auto waiting=runProcessStream(self,{"--fixture","sleep"},counted,options);cancellation.join();
    check(waiting.status==ProcessStatus::Cancelled && waiting.bytesDelivered==0,"stream cancellation while waiting terminates and waits for its child");
    options.cancel=nullptr;options.timeout=100ms;
    const auto slow=runProcessStream(self,{"--fixture","binary"},[](std::span<const std::byte>) {std::this_thread::sleep_for(150ms);return true;},options);
    check(slow.status==ProcessStatus::TimedOut,"stream deadline is checked after cooperative consumer returns");
    options.timeout=30s;
    const auto exitMarker=temp.path()/"stream exit marker",exitRelease=temp.path()/"stream exit release";
    fragments.clear();
    const auto exitTree=runProcessStream(self,{"--fixture","exit-tree",utf8(exitMarker),utf8(exitRelease)},[&](std::span<const std::byte> chunk) {
        fragments.append(reinterpret_cast<const char*>(chunk.data()),chunk.size());return true;
    },options);
    std::ofstream(exitRelease)<<"go";
    std::this_thread::sleep_for(600ms);
    check(exitTree.succeeded() && fragments=="ready" && !fs::exists(exitMarker),"stream normal exit drains output then contains descendants holding inherited stdout");
    const auto allocated=allocations.load(),io=adi::audio::callbackFileIo.load();calls=0;
    const std::vector<std::string> args{"--fixture","binary"};
    {adi::audio::CallbackScope callback;const auto result=runProcessStream(self,args,counted,options);if(result.status!=ProcessStatus::CallbackRefused)++failures;}
    check(allocations==allocated && adi::audio::callbackFileIo==io && calls==0,"stream callback refusal performs no allocation, I/O or consumer call");
    std::array<bool,4> independent{};std::array<std::thread,4> owners;
    for(std::size_t index=0;index<owners.size();++index)owners[index]=std::thread([&,index]{
        independent[index]=true;
        for(unsigned turn=0;turn<6;++turn) {
            std::vector<std::byte> actual;
            const auto result=runProcessStream(self,{"--fixture","binary"},[&](std::span<const std::byte> chunk) {actual.insert(actual.end(),chunk.begin(),chunk.end());return true;},options);
            independent[index]=independent[index] && result.succeeded() && actual==expected && result.bytesDelivered==5;
        }
    });
    for(auto& owner:owners)owner.join();
    check(independent[0] && independent[1] && independent[2] && independent[3],"concurrent stream owners keep delivery and process ownership independent");
#if defined(_WIN32)
    DWORD handlesAfter=0;GetProcessHandleCount(GetCurrentProcess(),&handlesAfter);
    check(handlesBefore==handlesAfter,"stream successes/failures/exceptions retain no process/thread/pipe/job handles");
#else
    int status=0;errno=0;const auto remaining=waitpid(-1,&status,WNOHANG);
    check(remaining==-1 && errno==ECHILD,"stream children, including consumer failures, are all reaped");
#endif
}
} // namespace
int entry(int argc,char** argv) {
    if(argc>1 && std::strcmp(argv[1],"--fixture")==0)return fixture(argc,argv);
#if defined(_WIN32)
    if (argc == 2 && std::strcmp(argv[1], "--paused-reader-stress") == 0) {
        try {
            return pausedReaderStress(fs::absolute(fromUtf8(argv[0])));
        } catch (const std::exception& error) {
            std::printf("EXCEPTION: %s\n", error.what());
            return 1;
        }
    }
#endif
    if(argc>1)return 95;
    try {const auto self=fs::absolute(fromUtf8(argv[0]));contract(self);streamedContract(self);}catch(const std::exception& error){++failures;std::printf("EXCEPTION: %s\n",error.what());}
    std::printf("%d checks, %d failures\n",checks,failures);return failures?1:0;
}

#if defined(_WIN32)
int wmain(int argc,wchar_t** argv) {
    _setmode(_fileno(stdout),_O_BINARY);
    std::vector<std::string> values;values.reserve(static_cast<std::size_t>(argc));
    for(int i=0;i<argc;++i) {
        const int bytes=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,argv[i],-1,nullptr,0,nullptr,nullptr);
        if(bytes<=0)return 92;
        std::string value(static_cast<std::size_t>(bytes),'\0');
        if(WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,argv[i],-1,value.data(),bytes,nullptr,nullptr)!=bytes)return 92;
        value.pop_back();values.push_back(std::move(value));
    }
    std::vector<char*> pointers;for(auto& value:values)pointers.push_back(value.data());
    return entry(argc,pointers.data());
}
#else
int main(int argc,char** argv) {return entry(argc,argv);}
#endif
