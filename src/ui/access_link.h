// The way from a program that asks what is in a window to the window's thread, and back.
//
// Which thread is which: UI Automation calls our elements (ui/access_element.h) on threads of its own
// choosing - one of its own in this process when another program asks, and the window's own thread in the
// middle of a call that we have made to it (an event being raised, WM_GETOBJECT being answered). Widgets
// belong to the window's thread. So an element holds no widget: it holds this link and the number of
// what it stands for, and everything it wants to know is a question that is asked here and answered on
// the window's thread, by Accessibility.
#pragma once

#include <deque>
#include <unordered_set>

#include "core/common.h"
#include "ui/access_info.h"

namespace ui {

class Accessibility;
class AccessElement;

constexpr UINT WM_APP_ACCESS = WM_APP + 2;   // to the window: a question is waiting (see also WM_APP_POST)

// What an element stands for: the window itself (0), a widget by the number it was given, or a part of
// it. Numbers are not given out twice, so one that has gone is never taken for another.
struct AccessTarget {
    u32 widget = 0;
    Part part;
    bool isWindow() const { return widget == 0; }
    bool operator==(const AccessTarget&) const = default;
};

class AccessLink {
public:
    AccessLink(Accessibility& owner, HWND window);
    AccessLink(const AccessLink&) = delete;
    AccessLink& operator=(const AccessLink&) = delete;

    // Any thread. Has the question answered on the window's thread and waits for that, a few seconds at
    // most: whoever asks must not hang because this window does. The answer is written only when it has
    // come in time. The question must own what it needs (no references into the caller).
    template <class Answer>
    HRESULT ask(std::function<HRESULT(Accessibility&, Answer&)> question, Answer& answer) {
        struct Reply {
            Answer value{};
            HRESULT result = E_FAIL;
        };
        const auto reply = std::make_shared<Reply>();   // (on its own: a caller that has given up is not written to)
        const HRESULT ran = run(
            [reply, question = std::move(question)](Accessibility& a) { reply->result = question(a, reply->value); });
        if (FAILED(ran)) return ran;
        answer = std::move(reply->value);
        return reply->result;
    }

    // ---- the window's thread
    void runWaiting();                                // answers what has been asked (WM_APP_ACCESS)
    Accessibility* owner() const { return owner_; }   // null: the window has gone
    void cut();                                       // the window goes: nothing is answered any more

    // ---- the elements there are, for as long as somebody holds them. Any thread.
    void add(AccessElement* e);
    void remove(AccessElement* e);
    // Those of these widgets; null: all there are. Each has been taken hold of (AddRef) for the caller.
    std::vector<AccessElement*> hold(const std::vector<u32>* widgets);

private:
    using Job = std::function<void(Accessibility&)>;
    struct Call {
        Job job;
        std::atomic<bool> done{false};
    };
    HRESULT run(Job job);

    const DWORD thread_;     // the window's
    Accessibility* owner_;   // that thread only

    std::mutex mu_;   // for all that follows
    HWND window_;
    std::deque<std::shared_ptr<Call>> waiting_;
    std::unordered_set<AccessElement*> elements_;
};

}   // namespace ui
