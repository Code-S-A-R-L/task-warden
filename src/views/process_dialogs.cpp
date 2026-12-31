#include "views/process_dialogs.h"

#include "ui/widget_window.h"
#include "views/page_context.h"
#include "views/view_tasks.h"

namespace app {

using namespace tw;
using namespace ui;

// ================================================================ window finder
FinderButton::FinderButton() : Button(L"", icon::Target, Button::Style::Subtle) {
    tip = L"Find a window's process: press here, drag onto any window and release  (Esc cancels)";
    accessName = L"Find a window's process";
}

bool FinderButton::onMouseDown(const MouseEvent& e) {
    if (e.button != MouseButton::Left) return false;
    searching_ = true;
    setChecked(true);
    SetCursor(LoadCursorW(nullptr, IDC_CROSS));
    return true;
}

void FinderButton::stopSearching() {
    searching_ = false;
    setChecked(false);
}

void FinderButton::onCaptureLost() {
    stopSearching();
}

void FinderButton::onMouseUp(const MouseEvent& e) {
    if (!searching_) return;
    stopSearching();
    if (bounds.contains(e.pos)) {
        if (Window* w = window()) w->toast(L"Keep the button pressed, drag onto another window and release");
        return;
    }
    POINT at{};
    if (!GetCursorPos(&at)) return;   // (the pointer is on a desktop that is not ours to look at)
    const u32 pid = processFromPoint(at);
    if (pid && pid != GetCurrentProcessId() && onPick) onPick(pid);
}

HCURSOR FinderButton::cursor(Point) {
    return searching_ ? LoadCursorW(nullptr, IDC_CROSS) : nullptr;
}

void FinderButton::press() {
    Window* w = window();
    if (w && isEnabledInTree())
        w->toast(L"This needs the mouse: press the button, drag onto another window and release");
}

// (It looks switched on while the mouse is dragged. That is no state anybody could switch.)
void FinderButton::describe(PartInfo& out) const {
    Button::describe(out);
    out.checked.reset();
    out.pressable = true;
}

// ================================================================ affinity
namespace {

class AffinityDialog : public Dialog {
public:
    AffinityDialog(Background& work, const ActionTarget& target, u64 mask, u64 systemMask)
        : work_(work), target_(target.ref) {
        title = format(L"Processor affinity \u2014 %s (PID %u)", target.name.c_str(), target.ref.pid);
        all_ = add<Checkbox>(L"All processors", mask == systemMask);
        all_->onChange = [this](bool on) {
            for (auto& [bit, box] : boxes_)
                box->setChecked(on);
        };
        for (int bit = 0; bit < 64; ++bit) {
            if (!(systemMask & (1ull << bit))) continue;
            Checkbox* box = add<Checkbox>(format(L"CPU %d", bit), (mask & (1ull << bit)) != 0);
            box->onChange = [this](bool) {
                syncAll();
            };
            boxes_.push_back({bit, box});
        }
        // At most eight lines, so that the dialog fits the smallest window for any number of processors.
        columns_ = boxes_.size() > 32 ? 8 : 4;
        width = columns_ > 4 ? 680.f : 460.f;
        const int lines = ((int)boxes_.size() + columns_ - 1) / columns_;
        bodyHeight = kFirstLine + (float)lines * kLineHeight + 4.f;
        addButton(L"Cancel", Button::Style::Standard, nullptr)->scriptId = L"cancel";
        apply_ = addButton(L"Apply", Button::Style::Accent, [this] { return apply(); });
        apply_->scriptId = L"confirm";
        onEnter = [this] {
            return apply();
        };
    }
    ~AffinityDialog() override { *alive_ = false; }

    void layoutBody(const Rect& body) override {
        all_->setBounds(Rect{body.x, body.y, body.w, kBoxHeight});
        const float columnWidth = body.w / (float)columns_;
        for (size_t i = 0; i < boxes_.size(); ++i) {
            const float x = body.x + (float)((int)i % columns_) * columnWidth,
                        y = body.y + kFirstLine + (float)((int)i / columns_) * kLineHeight;
            boxes_[i].second->setBounds(Rect{x, y, columnWidth - 6, kBoxHeight});
        }
    }

private:
    static constexpr float kFirstLine = 34.f, kLineHeight = 28.f, kBoxHeight = 24.f;

    void syncAll() {
        all_->setChecked(std::all_of(boxes_.begin(), boxes_.end(), [](const auto& b) { return b.second->checked; }));
    }

    // Never closes the dialog itself: that happens when it has worked. If it does not, the choice
    // is still there to be changed.
    bool apply() {
        u64 mask = 0;
        for (auto& [bit, box] : boxes_)
            if (box->checked) mask |= 1ull << bit;
        if (!mask) {
            if (Window* w = window()) w->toast(L"Select at least one processor", true);
            return false;
        }
        if (!apply_->enabled) return false;   // on its way
        work_.run(
            alive_, [target = target_, mask] { return setProcessAffinity(target, mask); },
            [this](std::wstring* error) {
                apply_->setEnabled(true);
                Window* w = window();
                if (!w) return;
                if (error && error->empty()) {
                    w->toast(L"Affinity updated");
                    close();
                } else {
                    w->toast(L"Could not set affinity: " + (error ? *error : std::wstring(kNoMeans)), true);
                }
            });
        apply_->setEnabled(false);
        return false;
    }

    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    Background& work_;
    ProcRef target_;
    Checkbox* all_ = nullptr;
    Button* apply_ = nullptr;
    std::vector<std::pair<int, Checkbox*>> boxes_;   // processor number, and its box
    int columns_ = 4;
};

}   // namespace

void requestAffinityDialog(const PageContext& cx, const ActionTarget& target) {
    struct Setting {
        u64 mask = 0, system = 0;
        std::wstring error;
    };
    cx.work.run(
        [ref = target.ref] {
            Setting s;
            s.error = action::affinity(ref, s.mask, s.system).text;
            return s;
        },
        [&cx, target](Setting* s) {
            if (s && s->error.empty())
                cx.host.window().pushOverlay(std::make_unique<AffinityDialog>(cx.work, target, s->mask, s->system));
            else
                cx.host.say(L"Cannot read the affinity of " + target.name + L": " +
                                (s ? s->error : std::wstring(kNoMeans)),
                            true);
        });
}

}   // namespace app
