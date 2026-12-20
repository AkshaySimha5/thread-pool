#pragma once
// Optional thread pinning for the throughput benchmarks (Stage 11), chosen
// with the environment variable BENCH_PIN:
//
//   unset    no pinning: Windows places the threads (as in Stages 1 to 10)
//   same     the submitting thread and every worker on one L3 group, one
//            thread per physical core (first logical processor of each)
//   cross    the submitting thread on the first L3 group, the workers on
//            the second, so every hand-off crosses between the groups
//
// The pools are not changed: the benchmark lists the process's threads
// before and after constructing a pool, and the new ones are its workers.
// Windows only; elsewhere BENCH_PIN is ignored and nothing is pinned.
#include <cstddef>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#endif

namespace bench::pin {

enum class Mode { none, same, cross };

inline Mode mode_from_env() {
#if defined(_WIN32)
    char v[16] = {};
    const DWORD n = GetEnvironmentVariableA("BENCH_PIN", v, sizeof(v));
    if (n == 0 || n >= sizeof(v)) return Mode::none;
    const std::string s(v, n);
    if (s == "same") return Mode::same;
    if (s == "cross") return Mode::cross;
    return Mode::none;
#else
    return Mode::none;  // pinning is implemented for Windows only
#endif
}

inline const char* name(Mode m) {
    switch (m) {
        case Mode::same: return "pin=same";
        case Mode::cross: return "pin=cross";
        default: return "pin=none";
    }
}

#if defined(_WIN32)

// Logical processor numbers, one per physical core, grouped by L3 cache.
// Processor group 0 only (fine up to 64 logical processors).
inline std::vector<std::vector<unsigned>> cores_by_l3() {
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationAll, nullptr, &len);
    std::vector<char> buf(len);
    auto* first = reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data());
    if (len == 0 || !GetLogicalProcessorInformationEx(RelationAll, first, &len)) return {};

    std::vector<KAFFINITY> l3_masks;
    std::vector<KAFFINITY> core_masks;
    for (char* p = buf.data(); p < buf.data() + len;) {
        auto* e = reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(p);
        if (e->Relationship == RelationProcessorCore && e->Processor.GroupMask[0].Group == 0) {
            core_masks.push_back(e->Processor.GroupMask[0].Mask);
        }
        if (e->Relationship == RelationCache && e->Cache.Level == 3 && e->Cache.GroupMask.Group == 0) {
            l3_masks.push_back(e->Cache.GroupMask.Mask);
        }
        p += e->Size;
    }
    std::vector<std::vector<unsigned>> groups(l3_masks.size());
    for (KAFFINITY core : core_masks) {
        unsigned lp = 0;
        while (((core >> lp) & 1u) == 0) ++lp;  // first logical processor of the core
        for (std::size_t g = 0; g < l3_masks.size(); ++g) {
            if ((l3_masks[g] >> lp) & 1u) groups[g].push_back(lp);
        }
    }
    return groups;
}

inline std::vector<DWORD> thread_ids() {
    std::vector<DWORD> ids;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return ids;
    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    const DWORD pid = GetCurrentProcessId();
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID == pid) ids.push_back(te.th32ThreadID);
    }
    CloseHandle(snap);
    return ids;
}

// Pins the calling (submitting) thread and the threads created since
// `before` was taken; restores the calling thread's mask on destruction.
// error() is non-empty if the layout could not be applied.
class Pinning {
public:
    Pinning(Mode mode, const std::vector<DWORD>& before, std::size_t workers) {
        if (mode == Mode::none) return;
        const auto groups = cores_by_l3();
        if (groups.size() < 2) { error_ = "fewer than two L3 groups"; return; }

        std::vector<DWORD> created;
        for (DWORD id : thread_ids()) {
            bool old = false;
            for (DWORD b : before) old = old || (b == id);
            if (!old) created.push_back(id);
        }
        if (created.size() != workers) { error_ = "could not identify the worker threads"; return; }

        const std::vector<unsigned>& home = groups[0];
        const std::vector<unsigned>& other = mode == Mode::same ? groups[0] : groups[1];
        const std::size_t offset = mode == Mode::same ? 1 : 0;  // core 0 is the submitter's
        if (offset + workers > other.size()) { error_ = "more workers than cores in the group"; return; }

        submitter_old_ = SetThreadAffinityMask(GetCurrentThread(), KAFFINITY{1} << home[0]);
        if (submitter_old_ == 0) { error_ = "SetThreadAffinityMask failed (submitter)"; return; }
        for (std::size_t i = 0; i < workers; ++i) {
            HANDLE h = OpenThread(THREAD_SET_INFORMATION | THREAD_QUERY_INFORMATION, FALSE, created[i]);
            const bool ok = h != nullptr &&
                SetThreadAffinityMask(h, KAFFINITY{1} << other[offset + i]) != 0;
            if (h != nullptr) CloseHandle(h);
            if (!ok) { error_ = "SetThreadAffinityMask failed (worker)"; return; }
        }
    }
    ~Pinning() {
        if (submitter_old_ != 0) SetThreadAffinityMask(GetCurrentThread(), submitter_old_);
    }
    Pinning(const Pinning&) = delete;
    Pinning& operator=(const Pinning&) = delete;

    const std::string& error() const noexcept { return error_; }

private:
    DWORD_PTR submitter_old_ = 0;
    std::string error_;
};

#else  // not Windows: pinning is not implemented, BENCH_PIN is ignored

using ThreadIdList = std::vector<unsigned long>;
inline ThreadIdList thread_ids() { return {}; }

class Pinning {
public:
    Pinning(Mode, const ThreadIdList&, std::size_t) {}
    const std::string& error() const noexcept { return error_; }

private:
    std::string error_;
};

#endif

}  // namespace bench::pin
