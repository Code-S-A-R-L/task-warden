#include "app/file_loader.h"

#include <condition_variable>
#include <deque>

#include "app/file_plate.h"
#include "core/resilience.h"

namespace app {

using namespace tw;

namespace {
// The logo of the very application in question: a package can hold several (mail and calendar, the
// programs of an office suite).
bool packageLogo(const FileLoader::Job& job, IconPixels& out) {
    if (job.package.empty()) return false;
    PackageLogo logo;
    if (!loadPackageLogo(job.package, job.path, job.iconPx, logo)) return false;
    out = logo.wantsPlate ? onPlate(logo) : std::move(logo.image);
    return true;
}

// Signatures take their time (whole files are read) and must not keep icons waiting.
constexpr size_t kDetailsLane = 0, kSignatureLane = 1, kLanes = 2;
constexpr int kThreads[kLanes] = {2, 1};
constexpr int kTries = 5;   // for a job that runs out of memory
constexpr auto kBreather = std::chrono::seconds(1);

size_t laneOf(FileLoader::Kind kind) {
    return kind == FileLoader::Kind::Signature ? kSignatureLane : kDetailsLane;
}
}   // namespace

struct FileLoader::State {
    std::mutex mu;
    std::condition_variable work, idle;
    std::deque<Job> jobs[kLanes];
    int threads[kLanes] = {};   // running
    std::atomic<bool> stop{false};
    Deliver deliver;

    std::shared_ptr<Result> lookUp(const Job& job) {
        auto r = std::make_shared<Result>();
        r->job = job;
        switch (job.kind) {
            case Kind::Details:
                readVersionInfo(job.path, r->version);
                r->hasIcon = packageLogo(job, r->icon) || loadFileIcon(job.path, job.iconPx, r->icon);
                break;
            case Kind::DefaultIcon: r->hasIcon = loadDefaultAppIcon(job.iconPx, r->icon); break;
            case Kind::Signature: {
                VerifyOptions options;
                options.cancelled = [this] {
                    heartbeat();   // (asked between the steps of a long piece of work)
                    return stop.load();
                };
                r->signature = verifySignature(job.path, options);
                break;
            }
        }
        r->done = true;
        return r;
    }

    // False: the loader was stopped meanwhile.
    bool pause() {
        std::unique_lock lk(mu);
        return !work.wait_for(lk, kBreather, [&] { return stop.load(); });
    }
};

FileLoader::FileLoader(Deliver deliver) : st_(std::make_shared<State>()) {
    st_->deliver = std::move(deliver);
}

FileLoader::~FileLoader() {
    stop(0);
}

void FileLoader::serve(std::shared_ptr<State> st, size_t lane) {
    setThreadRole(ThreadRole::Background);
    std::deque<Job>& jobs = st->jobs[lane];
    for (;;) {
        heartbeat();
        Job job;
        {
            std::unique_lock lk(st->mu);
            // Icons and descriptions are a nicety: when the machine is short of memory they wait.
            while (!st->stop && (jobs.empty() || budget() <= Budget::Lean)) {
                if (jobs.empty())
                    st->work.wait(lk);
                else
                    st->work.wait_for(lk, kBreather);
            }
            if (st->stop) break;
            job = std::move(jobs.front());
            jobs.pop_front();
        }
        // Out of memory: the job stays in hand and is tried again after a pause. When it is given up,
        // whoever asked is told, so that the file can be asked for again some other time.
        std::shared_ptr<Result> r;
        for (int i = 1; !r; ++i) {
            try {
                if (i <= kTries) {
                    r = st->lookUp(job);
                } else {
                    r = std::make_shared<Result>();
                    r->job = job;
                }
            } catch (const std::exception&) {
                if (!st->pause()) break;
            }
        }
        for (bool delivered = !r; !delivered;) {
            try {
                st->deliver(r);
                delivered = true;
            } catch (const std::exception&) {
                if (!st->pause()) break;
            }
        }
    }
    {
        std::lock_guard lk(st->mu);
        --st->threads[lane];
    }
    st->idle.notify_all();
}

bool FileLoader::request(Job job) {
    const size_t lane = laneOf(job.kind);
    std::lock_guard lk(st_->mu);
    if (st_->stop) return false;
    while (st_->threads[lane] < kThreads[lane]) {
        try {
            std::thread([st = st_, lane] { serve(st, lane); }).detach();
            ++st_->threads[lane];
        } catch (const std::exception&) {
            break;   // fewer than wanted, or none
        }
    }
    if (!st_->threads[lane]) return false;
    st_->jobs[lane].push_back(std::move(job));
    st_->work.notify_all();
    return true;
}

void FileLoader::stop(u32 waitMs) {
    std::unique_lock lk(st_->mu);
    st_->stop = true;
    st_->work.notify_all();
    st_->idle.wait_for(lk, std::chrono::milliseconds(waitMs),
                       [&] { return st_->threads[kDetailsLane] == 0 && st_->threads[kSignatureLane] == 0; });
}

}   // namespace app
