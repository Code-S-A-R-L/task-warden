#include "views/counters_log.h"

#include <cmath>

#include "core/hardening.h"
#include "core/history.h"

namespace app {

using namespace tw;

namespace {

constexpr int kMostFiles = 9999;   // names tried for the next file of a log

// "C:\x\counters.csv", 3 -> "C:\x\counters-3.csv"
std::wstring numbered(const std::wstring& file, int number) {
    const size_t dot = file.rfind(L'.'), slash = file.find_last_of(L"\\/");
    const size_t at = dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash) ? file.size() : dot;
    return file.substr(0, at) + format(L"-%d", number) + file.substr(at);
}

// Every digit that was measured: whole numbers as such, others so that they read back the same.
std::wstring valueText(double v) {
    constexpr double kWhole = 9007199254740992.0;   // 2^53: up to there a double holds every whole number
    return v == std::floor(v) && std::abs(v) < kWhole ? format(L"%.0f", v) : format(L"%.17g", v);
}

}   // namespace

struct CounterLog::Output {
    std::wstring first;   // the file the user chose
    int number = 1;       // of the one being written
    Handle file;
    bool failed = false;   // nothing more is written

    std::wstring open(const std::wstring& path, DWORD disposition) {
        // The name may be that of an existing file: it is looked at before anything in it is given up.
        file.reset();
        const HANDLE h = openOwnFileForWrite(path, GENERIC_WRITE, FILE_SHARE_READ, disposition);
        const DWORD code = h != INVALID_HANDLE_VALUE && SetEndOfFile(h) ? ERROR_SUCCESS : GetLastError();
        file.reset(h);
        return code == ERROR_SUCCESS ? std::wstring()
                                     : L"Could not create the log file " + path + L": " + errorMessage(code);
    }
    std::wstring write(const std::wstring& text) {
        const std::string bytes = narrow(text);
        DWORD written = 0;
        const bool ok = WriteFile(file.get(), bytes.data(), (DWORD)bytes.size(), &written, nullptr) != 0;
        if (ok && written == bytes.size()) return {};
        return L"Logging stopped, the file cannot be written: " + errorMessage(ok ? ERROR_DISK_FULL : GetLastError());
    }
};

CounterLog::CounterLog(std::shared_ptr<Executor> executor, Host host)
    : executor_(std::move(executor)), host_(std::move(host)),
      lane_(executor_->lane(L"" TW_PRODUCT_NAME L" counter log")) {}

CounterLog::~CounterLog() {
    *alive_ = false;
    lane_->shutdown(1000);
}

// Runs a step of the log on its thread. An error it returns stops the log.
void CounterLog::post(std::function<std::wstring(Output&)> job) {
    auto report = [this, run = run_, token = std::weak_ptr<bool>(alive_)](const std::wstring& error) {
        auto live = token.lock();
        if (!live || !*live || run != run_ || !on_) return;
        stop();
        host_.failed(error);
    };
    const bool taken = lane_->post([out = output_, job = std::move(job), report, executor = executor_] {
        if (out->failed) return;
        std::wstring error;
        try {
            error = job(*out);
            if (error.empty()) return;
        } catch (const std::bad_alloc&) {}
        out->failed = true;
        out->file.reset();
        if (error.empty()) error = L"Logging stopped: Windows is out of memory";
        executor->onWindowThread([report, error] { report(error); });
    });
    if (!taken)
        executor_->onWindowThread(
            [report] { report(L"Logging stopped: Windows has no thread to write the file with"); });
}

void CounterLog::start(const std::wstring& file) {
    stop();
    ++run_;
    on_ = true;
    output_ = std::make_shared<Output>();
    output_->first = file;
    columns_.clear();
    post([this, run = run_, token = std::weak_ptr<bool>(alive_), executor = executor_](Output& out) {
        if (std::wstring error = out.open(out.first, OPEN_ALWAYS); !error.empty()) return error;
        executor->onWindowThread([this, run, token, file = out.first] {
            auto live = token.lock();
            if (!live || !*live || run != run_ || !on_) return;
            file_ = file;
            host_.begun(file);
        });
        return std::wstring();
    });
}

void CounterLog::stop() {
    if (!on_) return;
    on_ = false;
    ++run_;
    file_.clear();
    lane_->post([out = std::move(output_)] { out->file.reset(); });
    output_ = nullptr;
}

void CounterLog::add(const CounterEngine::Sample& sample, std::vector<Column> columns) {
    if (!on_ || columns.empty()) return;
    std::wstring text;
    const bool newHeader = columns != columns_, newFile = newHeader && !columns_.empty();
    if (newHeader) {
        text = L"\uFEFFTime";   // (the byte-order mark spreadsheet programs look for)
        for (const Column& c : columns)
            text += L"," + csvField(c.path);
        text += L"\r\n";
        columns_ = std::move(columns);
    }
    std::unordered_map<CounterId, double> values;
    for (auto& [id, value] : sample.values)
        values[id] = value;
    text += historyIsoTime(sample.time);
    for (const Column& c : columns_) {
        text += L",";   // (a counter that had no value leaves its field empty)
        if (auto it = values.find(c.id); it != values.end() && !std::isnan(it->second)) text += valueText(it->second);
    }
    text += L"\r\n";
    post([this, newFile, text = std::move(text), run = run_, token = std::weak_ptr<bool>(alive_),
          executor = executor_](Output& out) {
        if (newFile) {
            std::wstring name, error;
            do {
                name = numbered(out.first, ++out.number);
                error = out.open(name, CREATE_NEW);
            } while (!error.empty() && GetFileAttributesW(name.c_str()) != INVALID_FILE_ATTRIBUTES &&
                     out.number < kMostFiles);
            if (!error.empty()) return error;
            executor->onWindowThread([this, run, token, name] {
                auto live = token.lock();
                if (!live || !*live || run != run_ || !on_) return;
                file_ = name;
                host_.begun(name);
            });
        }
        return out.write(text);
    });
}

}   // namespace app
