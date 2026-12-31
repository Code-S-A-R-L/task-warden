// Looks up what program files say about themselves - version information, icon, signature - on
// threads of its own, in the order asked. Knows nothing of windows or pages: a result is handed to a
// function, on the thread that made it.
#pragma once

#include "core/fileinfo.h"

namespace app {

class FileLoader {
public:
    enum class Kind : tw::u8 {
        Details,       // version information, and the icon
        DefaultIcon,   // the icon Windows shows for programs without one
        Signature,
    };
    struct Job {
        Kind kind = Kind::Details;
        std::wstring path, package;   // package: the full name of the app package the file belongs to, if it does
        int iconPx = 16;
        tw::u32 tag = 0;   // the caller's: comes back with the result
    };
    struct Result {
        Job job;
        bool done = false;   // false: given up, for want of memory. Asking again later may work
        tw::VersionInfo version;
        bool hasIcon = false;
        tw::IconPixels icon;
        tw::SignatureInfo signature;
    };
    // Called once for every job, unless the loader was stopped first.
    using Deliver = std::function<void(std::shared_ptr<Result>)>;

    explicit FileLoader(Deliver deliver);
    ~FileLoader();
    FileLoader(const FileLoader&) = delete;
    FileLoader& operator=(const FileLoader&) = delete;

    // The threads are started by the first job there is for them. False: Windows has none to give;
    // the job is not kept.
    bool request(Job job);
    // Drops what is waiting and waits a moment for what is being looked up. A file on a dead network
    // share can keep a thread for minutes: such a thread is left behind.
    void stop(tw::u32 waitMs);

private:
    struct State;
    static void serve(std::shared_ptr<State> st, size_t lane);
    std::shared_ptr<State> st_;   // shared with the threads, which may outlive this object
};

}   // namespace app
