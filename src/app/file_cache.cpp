#include "app/file_cache.h"

#include "app/file_loader.h"
#include "ui/canvas.h"
#include "ui/widget.h"

namespace app {

using namespace tw;

namespace {

constexpr ULONGLONG kRetryMs = 30'000;   // before a file is looked up again after memory ran out
// from here on files that nobody has asked about for a while are forgotten
constexpr size_t kManyFiles = 3000;
constexpr ULONGLONG kUnusedMs = 10 * 60'000;
constexpr DWORD kStopMs = 250;

struct KeyView {
    std::wstring_view path, package;
};
struct Key {
    std::wstring path, package;
    operator KeyView() const { return KeyView{path, package}; }
};
// The lists ask for every row of every frame, so asking builds no text: the names are compared as
// they are, without regard to case.
struct KeyHash {
    using is_transparent = void;
    size_t operator()(const KeyView& k) const {
        u64 h = 1469598103934665603ull;
        for (const std::wstring_view part : {k.path, k.package}) {
            for (wchar_t ch : part) {
                // (Letters outside ASCII all count the same here: which of them are equal is for
                // equalsI to say.)
                const u64 c = ch >= 128 ? 128 : ch >= L'A' && ch <= L'Z' ? ch + 32 : ch;
                h = (h ^ c) * 1099511628211ull;
            }
            h = (h ^ 0xFF) * 1099511628211ull;
        }
        return (size_t)h;
    }
};
struct KeyEqual {
    using is_transparent = void;
    bool operator()(const KeyView& a, const KeyView& b) const {
        return equalsI(a.path, b.path) && equalsI(a.package, b.package);
    }
};

struct Entry {
    FileFacts facts;
    ULONGLONG usedAt = 0;
    ULONGLONG detailsAfter = 0, signatureAfter = 0;   // not to be asked for again before then
};

}   // namespace

struct FileCache::Impl : std::enable_shared_from_this<FileCache::Impl> {
    Impl(FileCache& cache, ui::ImageStore& store) : pictures(store), owner(&cache) {}

    ui::ImageStore& pictures;
    FileCache* owner;   // null once that has gone
    std::unique_ptr<FileLoader> loader;
    std::unordered_map<Key, std::unique_ptr<Entry>, KeyHash, KeyEqual> files;
    const FileFacts nothing;   // about a file without a path
    int iconPx = 16;
    // goes up when the icon size changes: icons asked for before that are of the wrong one
    u32 iconRound = 0;
    int defaultIcon = 0, blankIcon = 0;
    // (when it could not be had, it is not asked for again until the size changes)
    bool defaultAsked = false;

    Entry& entry(const KeyView& key) {
        auto it = files.find(key);
        if (it == files.end())
            it = files.emplace(Key{std::wstring(key.path), std::wstring(key.package)}, std::make_unique<Entry>()).first;
        it->second->usedAt = GetTickCount64();
        return *it->second;
    }

    bool ask(FileLoader::Kind kind, const KeyView& key) {
        FileLoader::Job job;
        job.kind = kind;
        job.path = key.path;
        job.package = key.package;
        job.iconPx = iconPx;
        job.tag = iconRound;
        return loader->request(std::move(job));
    }

    void askDetails(const KeyView& key, Entry& e) {
        const ULONGLONG now = GetTickCount64();
        if (e.facts.loaded || e.facts.queued || now < e.detailsAfter) return;
        e.facts.queued = ask(FileLoader::Kind::Details, key);
        // Windows has no thread to give: rows have no icons for now
        if (!e.facts.queued) e.detailsAfter = now + kRetryMs;
    }

    void askDefaultIcon() {
        if (defaultAsked) return;
        defaultAsked = ask(FileLoader::Kind::DefaultIcon, {});
    }

    int addPicture(IconPixels& px) { return pictures.add(std::move(px)); }

    void dropPicture(int& id) {
        if (id) pictures.remove(id);
        id = 0;
    }

    // On the UI thread, from the message loop. (The window that runs it goes before the cache does, so
    // the pictures are still there.)
    void take(FileLoader::Result& r) {
        if (r.job.kind == FileLoader::Kind::DefaultIcon) {
            if (r.job.tag == iconRound && r.hasIcon)
                defaultIcon = addPicture(r.icon);
            else if (r.job.tag == iconRound && !r.done)
                defaultAsked = false;
        } else {
            const auto it = files.find(KeyView{r.job.path, r.job.package});
            if (it == files.end()) return;   // forgotten meanwhile
            if (r.job.kind == FileLoader::Kind::Signature)
                takeSignature(*it->second, r);
            else
                takeDetails(it->first, *it->second, r);
        }
        if (files.size() > kManyFiles) forgetUnused();
        if (owner && owner->onUpdated) owner->onUpdated();
    }

    void takeDetails(const Key& key, Entry& e, FileLoader::Result& r) {
        e.facts.queued = false;
        if (!r.done) {
            e.detailsAfter = GetTickCount64() + kRetryMs;
            return;
        }
        e.facts.description = std::move(r.version.description);
        e.facts.company = std::move(r.version.company);
        e.facts.version = std::move(r.version.fileVersion);
        // the size of icons has changed since it was asked for: once more, at the right one
        if (r.job.tag != iconRound) {
            askDetails(key, e);
            return;
        }
        dropPicture(e.facts.icon);
        if (r.hasIcon) e.facts.icon = addPicture(r.icon);
        e.facts.loaded = true;
    }

    void takeSignature(Entry& e, FileLoader::Result& r) {
        e.facts.signQueued = false;
        if (!r.done) {
            e.signatureAfter = GetTickCount64() + kRetryMs;
            return;
        }
        e.facts.sign = r.signature.state == SignState::Unknown ? SignState::Error : r.signature.state;
        e.facts.signer = std::move(r.signature.signer);
    }

    // The program sits in the notification area for weeks, and some machines run a new executable
    // from a new folder every few seconds.
    void forgetUnused() {
        const ULONGLONG now = GetTickCount64();
        for (auto it = files.begin(); it != files.end();) {
            Entry& e = *it->second;
            if (e.facts.queued || e.facts.signQueued || now - e.usedAt < kUnusedMs) {
                ++it;
                continue;
            }
            dropPicture(e.facts.icon);
            it = files.erase(it);
        }
    }
};

FileCache::FileCache(ui::ImageStore& pictures) : impl_(std::make_shared<Impl>(*this, pictures)) {
    // A result may arrive when there is no cache any more: it only knows it weakly.
    impl_->loader =
        std::make_unique<FileLoader>([cache = std::weak_ptr<Impl>(impl_)](std::shared_ptr<FileLoader::Result> r) {
            ui::Window::postMain([cache, r = std::move(r)] {
                if (const auto self = cache.lock()) self->take(*r);
            });
        });
}

FileCache::~FileCache() {
    impl_->owner = nullptr;
    shutdown();
}

void FileCache::shutdown() {
    impl_->loader->stop(kStopMs);
}

const FileFacts& FileCache::facts(std::wstring_view path, std::wstring_view package) {
    if (path.empty()) return impl_->nothing;
    const KeyView key{path, package};
    Entry& e = impl_->entry(key);
    impl_->askDetails(key, e);
    return e.facts;
}

int FileCache::icon(std::wstring_view path, std::wstring_view package) {
    ui::ImageStore& store = impl_->pictures;
    if (!path.empty()) {
        const KeyView key{path, package};
        Entry& e = impl_->entry(key);
        if (e.facts.icon && !store.contains(e.facts.icon)) {   // the store has given it up for others: once more
            e.facts.icon = 0;
            e.facts.loaded = false;
        }
        impl_->askDetails(key, e);
        if (e.facts.icon) return e.facts.icon;
    }
    if (impl_->defaultIcon && !store.contains(impl_->defaultIcon)) {
        impl_->defaultIcon = 0;
        impl_->defaultAsked = false;
    }
    impl_->askDefaultIcon();
    if (impl_->defaultIcon) return impl_->defaultIcon;
    if (!impl_->blankIcon || !store.contains(impl_->blankIcon)) {
        IconPixels blank;
        blank.w = blank.h = 1;
        blank.bgra.assign(4, 0);
        impl_->blankIcon = impl_->addPicture(blank);
    }
    return impl_->blankIcon;
}

void FileCache::requestSignature(std::wstring_view path, std::wstring_view package) {
    if (path.empty()) return;
    const KeyView key{path, package};
    Entry& e = impl_->entry(key);
    const ULONGLONG now = GetTickCount64();
    if (e.facts.sign != SignState::Unknown || e.facts.signQueued || now < e.signatureAfter) return;
    e.facts.signQueued = impl_->ask(FileLoader::Kind::Signature, key);
    if (!e.facts.signQueued) e.signatureAfter = now + kRetryMs;
}

void FileCache::setIconSize(int px) {
    px = std::clamp(px, 16, 64);
    if (px == impl_->iconPx) return;
    impl_->iconPx = px;
    ++impl_->iconRound;
    impl_->defaultAsked = false;
    impl_->dropPicture(impl_->defaultIcon);
    for (auto& [key, e] : impl_->files) {
        impl_->dropPicture(e->facts.icon);
        // (one that is being looked up is asked for again when it comes back: see takeDetails)
        e->facts.loaded = false;
    }
}

}   // namespace app
