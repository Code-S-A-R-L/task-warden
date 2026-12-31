// The lookups lane: a thread that answers what the sampler wants to know but the kernel cannot say.
// Which services a process hosts is known to the Service Control Manager, which name belongs to a SID
// to the security authority (LSA). Either can be slow or never answer. The sampler hands its
// questions over and picks the answers up later; a stuck service costs a blank column, never a
// frozen list.
#pragma once

#include "core/common.h"
#include "core/process_facts.h"

namespace tw {

class LookupLane {
public:
    // process id -> the names of the services it hosts, sorted
    using ServiceMap = std::unordered_map<u32, std::shared_ptr<const std::vector<std::wstring>>>;

    struct OwnerQuestion {
        u32 pid = 0, session = 0;
        u64 createTime = 0;
        std::vector<u8> sid;   // the user of its token; empty when the process cannot be opened
        // the part of Windows it is, by its file and its place, if it is one
        const facts::CoreProgram* core = nullptr;
        u8 attempts = 0;   // rounds that failed with it
    };
    struct OwnerAnswer {
        u32 pid = 0;
        u64 createTime = 0;
        // as text, when `user` and `domain` are what Windows calls it; else empty
        std::wstring sid;
        std::wstring user, domain;
        // SYSTEM, LOCAL SERVICE or NETWORK SERVICE (only said without a SID, and never when
        // inferred)
        bool systemAccount = false;
        // from the program file, not from Windows (see ProcIdentity::userInferred)
        bool inferred = false;
    };
    struct Answers {
        std::vector<OwnerAnswer> owners;
        std::shared_ptr<const ServiceMap> services;   // the latest map; null while there is none
    };

    LookupLane() = default;
    // Asks the thread to end and gives it a moment. A thread that is stuck in a call is left behind
    // with everything it uses, which goes when the call returns or the process ends.
    ~LookupLane();
    LookupLane(const LookupLane&) = delete;
    LookupLane& operator=(const LookupLane&) = delete;

    // Starts the thread, which fetches the service map at once. False when Windows cannot provide a
    // thread: owners and services then stay blank, and nothing below may be called.
    bool start();
    bool running() const { return state_ != nullptr; }

    void askServices();                                       // a fresh service map, please
    void askOwners(std::vector<OwnerQuestion>&& questions);   // (left as they are when there is no memory to take them)
    // adds what has been answered since the last time; never waits for a call
    void take(Answers& out);
    // Waits until every question is answered - and, with `services`, until the first service map has
    // been fetched or refused - but no longer than `ms`.
    void waitForAnswers(u32 ms, bool services);

private:
    struct State;
    std::shared_ptr<State> state_;   // shared with the thread
    std::thread thread_;
};

}   // namespace tw
