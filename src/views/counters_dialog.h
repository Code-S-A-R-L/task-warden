// The "Add counters" dialog of the Counters page: performance objects on the left, the counters of the
// selected one in the middle, its instances on the right.
#pragma once

#include "views/grid.h"

namespace app {

class Background;   // views/view_tasks.h

// A counter, by name and as the performance library writes it.
struct CounterPath {
    std::wstring path, object, instance, counter;
};

class CounterDialog : public ui::Dialog {
public:
    enum class Added { Yes, AlreadyThere, Full };
    struct Host {
        std::function<Added(const CounterPath&)> add;
        std::function<void()> addedAll;   // after a number of calls of add()
        size_t mostCounters = 0;          // the page takes no more than this
    };
    CounterDialog(const PageContext& cx, Host host);
    ~CounterDialog() override { *alive_ = false; }

    void layoutBody(const ui::Rect& body) override;
    void paintBody(ui::Canvas& c, const ui::Rect& body) override;
    std::wstring bodyText() const override;

private:
    std::wstring explanation() const;   // what is written under the lists
    void loadObjects();
    void loadItems();
    void explain();
    void addSelected();
    void takeAdded(const std::vector<CounterPath>& paths);
    void say(std::wstring text, bool bad);

    Background& work_;
    Host host_;
    ui::TextBox* filter_ = nullptr;
    Grid *objects_ = nullptr, *counters_ = nullptr, *instances_ = nullptr;
    ui::Rect explainRect_;
    bool loadingObjects_ = true;
    std::wstring status_;   // beside the filter: what adding has come to
    bool statusBad_ = false;

    // What is looked up is what was selected last. One look-up of a kind is under way at a time;
    // when its answer is about something that is not selected any more, the next one follows.
    std::wstring object_;   // the selected object
    bool itemsBusy_ = false;
    std::wstring counter_;   // the selected counter, and what is shown about it
    std::wstring explained_;
    bool explainBusy_ = false;
    bool adding_ = false;

    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

}   // namespace app
