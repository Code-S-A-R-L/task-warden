// Writes the samples of the Counters page to a CSV file as they arrive: one column per counter, one
// line per sample. The file is written on a thread of its own, one line after the other, because a
// disk or a network folder can take as long as it likes; when a line cannot be written, logging
// stops and the page is told.
//
// A CSV file has one header. So when a counter is added or removed the log goes on in a new file
// beside the first: "counters.csv", "counters-2.csv", "counters-3.csv", ...
#pragma once

#include "core/counters_engine.h"
#include "views/executor.h"

namespace app {

class CounterLog {
public:
    struct Column {
        tw::CounterId id = 0;
        std::wstring path;
        bool operator==(const Column&) const = default;
    };
    // On the window's thread. begun: this file has been created and is being written to. failed: the
    // log has stopped, and why.
    struct Host {
        std::function<void(const std::wstring& file)> begun;
        std::function<void(const std::wstring& error)> failed;
    };
    CounterLog(std::shared_ptr<Executor> executor, Host host);
    // what is waiting is still written, if that takes no more than a moment
    ~CounterLog();

    void start(const std::wstring& file);   // replaces the file, if there is one
    void stop();
    bool on() const { return on_; }
    // The file being written; empty until it has been created.
    const std::wstring& file() const { return file_; }

    void add(const tw::CounterEngine::Sample& sample, std::vector<Column> columns);

private:
    struct Output;   // the open file; used by the lane's jobs only
    void post(std::function<std::wstring(Output&)> job);

    const std::shared_ptr<Executor> executor_;
    Host host_;
    std::vector<Column> columns_;   // of the header written last
    std::wstring file_;
    bool on_ = false;
    tw::u32 run_ = 0;   // counts starts and stops: news about an earlier run is ignored
    std::shared_ptr<Output> output_;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    const std::unique_ptr<WorkLane> lane_;
};

}   // namespace app
