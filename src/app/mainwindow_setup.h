// What is installed on this computer, what Ctrl+Shift+Esc starts, and whether the file this copy was
// started from has been replaced by another build.
//
// All of that is in the registry and on the disk, which the window's thread never waits for. A look
// is taken in the background, at the start, every few seconds and after every change made from here;
// the window shows what the last one found.
#pragma once

#include "app/lane.h"
#include "core/install.h"

namespace app {

struct InstallView {
    std::wstring folder;             // where an installed copy lives, whether or not there is one
    tw::InstalledCopy copy;          // the installed copy, if there is one
    bool runningInstalled = false;   // this process was started from it
    tw::TaskManagerStandIn key;      // what Ctrl+Shift+Esc starts
    bool autoStart = false;          // a copy starts when the user signs in

    bool opensTaskWarden() const {
        return key.role == tw::TaskManagerRole::Installed || key.role == tw::TaskManagerRole::OtherCopy;
    }
    bool opensNothing() const { return key.role == tw::TaskManagerRole::MissingCopy; }

    static InstallView read();   // for a background thread
};

// For the About box: which copy this is, whether it is the installed one, what Ctrl+Shift+Esc opens.
// `replaced`: another file has taken the place of this copy's; `replacedBy`: which build that is, when it can be read.
std::wstring describeThisCopy(const InstallView* view, bool replaced, const std::optional<tw::BuildId>& replacedBy);
// What Ctrl+Shift+Esc does now, in one short sentence.
std::wstring describeTaskManagerKey(const InstallView& view);

class InstallWatch {
public:
    // Runs on the UI thread after every look. `justReplaced`: this look was the one that found the
    // file of this copy replaced.
    using Looked = std::function<void(bool justReplaced)>;
    explicit InstallWatch(Looked looked) : looked_(std::move(looked)) {}
    ~InstallWatch() { *alive_ = false; }
    InstallWatch(const InstallWatch&) = delete;
    InstallWatch& operator=(const InstallWatch&) = delete;

    void look();                                               // in the background
    void take(InstallView view) { view_ = std::move(view); }   // found by a step that has just changed something
    const InstallView* view() const { return view_ ? &*view_ : nullptr; }   // null: not looked yet

    // Another file has taken the place of the one this copy was started from; and which build that is, which
    // need not be a later one than this. (Nothing: its file could not be read.)
    bool replaced() const { return replaced_; }
    const std::optional<tw::BuildId>& replacedBy() const { return replacedBy_; }

private:
    struct FileStamp {
        bool exists = false;
        tw::u64 written = 0, size = 0;
        bool operator==(const FileStamp&) const = default;
        static FileStamp of(const std::wstring& path);
    };

    Looked looked_;
    std::optional<InstallView> view_;
    bool replaced_ = false;
    std::optional<tw::BuildId> replacedBy_;
    // The file this copy was started from, as the first look found it (used on the lane only). When
    // an install replaces it under us - the running copy steps aside under another name and carries
    // on - the file at our path is another one.
    std::shared_ptr<std::optional<FileStamp>> ownFile_ = std::make_shared<std::optional<FileStamp>>();
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    Lane lane_{L"" TW_PRODUCT_NAME L" install watch"};
};

}   // namespace app
