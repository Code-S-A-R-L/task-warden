// Keeps what the lists show about program files (views/program_files.h says what that is, and what each
// question means). Belongs to the UI thread; the looking up is done by a FileLoader (app/file_loader.h)
// on threads of its own.
#pragma once

#include "views/program_files.h"

namespace ui {
class ImageStore;
}

namespace app {

class FileCache final : public ProgramFiles {
public:
    // `pictures`: where the icons go, for whoever draws them. It has to last longer than this does.
    explicit FileCache(ui::ImageStore& pictures);
    ~FileCache() override;
    FileCache(const FileCache&) = delete;
    FileCache& operator=(const FileCache&) = delete;

    const FileFacts& facts(std::wstring_view path, std::wstring_view package = {}) override;
    int icon(std::wstring_view path, std::wstring_view package = {}) override;
    void requestSignature(std::wstring_view path, std::wstring_view package = {}) override;
    void setIconSize(int px);   // for the scale things are drawn at; another one has them all read anew
    void shutdown();
    std::function<void()> onUpdated;   // something has arrived

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;   // shared with results on their way back
};

}   // namespace app
