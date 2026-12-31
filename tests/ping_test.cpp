// Tests for core/ping: the measurement by itself, on a network that is made up (PingNetwork). Nothing
// is sent, no name is looked up, and a second of waiting lasts a hundredth of one.
#include "harness.h"

#include "core/ping.h"

using namespace tests;
using Outcome = PingNetwork::Outcome;
using State = Pinger::State;

namespace {

constexpr double kSecond = 0.01;   // how long a second lasts here

// What the made-up networks do, and what was asked of them. Shared with the threads that measure, which
// may still be there when a case is over.
struct World {
    std::function<Outcome(const std::wstring& host, int number, std::wstring& address)> lookUp =
        [](const std::wstring& host, int, std::wstring& address) {
            address = L"address of " + host;
            return Outcome::Ok;
        };
    std::function<Outcome(u32& ms)> echo = [](u32& ms) {
        ms = 12;
        return Outcome::Ok;
    };
    double second = kSecond;

    std::mutex mu;
    std::vector<double> lookUpsAt;   // guarded by mu
    std::atomic<int> lookUps{0}, echoes{0}, made{0}, alive{0};
};

class FakeNetwork final : public PingNetwork {
public:
    explicit FakeNetwork(std::shared_ptr<World> world) : world_(std::move(world)) {
        ++world_->made;
        ++world_->alive;
    }
    ~FakeNetwork() override { --world_->alive; }
    FakeNetwork(const FakeNetwork&) = delete;
    FakeNetwork& operator=(const FakeNetwork&) = delete;
    Outcome lookUp(const std::wstring& host, std::wstring& address) override {
        {
            std::lock_guard lk(world_->mu);
            world_->lookUpsAt.push_back(monotonicSeconds());
        }
        return world_->lookUp(host, world_->lookUps++, address);
    }
    Outcome echo(u32& ms) override {
        const Outcome o = world_->echo(ms);
        ++world_->echoes;
        return o;
    }
    double secondLength() const override { return world_->second; }

private:
    const std::shared_ptr<World> world_;
};
std::function<std::unique_ptr<PingNetwork>()> networksOf(const std::shared_ptr<World>& world) {
    return [world] {
        return std::make_unique<FakeNetwork>(world);
    };
}
bool allGone(const World& world) {
    return eventually([&] { return world.alive == 0; });
}

void testAnswers() {
    const auto world = std::make_shared<World>();
    std::atomic<int> answer{static_cast<int>(Outcome::Ok)};
    world->echo = [&answer](u32& ms) {
        ms = 34;
        return static_cast<Outcome>(answer.load());
    };
    {
        Pinger ping(networksOf(world));
        CHECK(ping.state() == State::Off && ping.host().empty() && ping.milliseconds() == 0 && ping.address().empty());
        CHECK(ping.start(L"host", 1) && ping.host() == L"host");
        CHECK(eventually([&] { return ping.state() == State::Ok; }) && ping.milliseconds() == 34 &&
              ping.address() == L"address of host");
        answer = static_cast<int>(Outcome::Failed);
        CHECK(eventually([&] { return ping.state() == State::NoAnswer; }) && ping.milliseconds() == 0 &&
              ping.address() == L"address of host");
        answer = static_cast<int>(Outcome::Unavailable);
        CHECK(eventually([&] { return ping.state() == State::Unavailable; }) && ping.milliseconds() == 0);
        answer = static_cast<int>(Outcome::Ok);
        CHECK(eventually([&] { return ping.state() == State::Ok; }));   // it goes on asking
        // The same host again is the same measurement.
        CHECK(ping.start(L"host", 1) && world->made == 1);
        ping.stop();
        CHECK(ping.state() == State::Off && ping.host().empty() && ping.milliseconds() == 0 &&
              ping.history().count == 0);
        CHECK(allGone(*world));
        // After an end it can begin again, and an empty name is an end.
        CHECK(ping.start(L"host", 1) && eventually([&] { return ping.state() == State::Ok; }) && world->made == 2);
        CHECK(ping.start(L"") && ping.state() == State::Off);
    }
    CHECK(allGone(*world));
}

// What became of the latest echoes is kept, the oldest first.
void testHistory() {
    const auto world = std::make_shared<World>();
    const auto calls = std::make_shared<std::atomic<int>>(0);
    const auto held = std::make_shared<std::atomic<bool>>(true);
    // In turn: answered after 10, 20 and 30 ms, not answered, this computer could not ask, answered after 40.
    // The seventh waits until the test has looked (and not for ever); it and all after it take 50.
    world->echo = [calls, held](u32& ms) {
        const int call = (*calls)++;
        if (call < 3) {
            ms = 10u * static_cast<u32>(call + 1);
            return Outcome::Ok;
        }
        if (call == 3) return Outcome::Failed;
        if (call == 4) return Outcome::Unavailable;
        for (int waited = 0; call == 6 && held->load() && waited < 5000; ++waited)
            Sleep(1);
        ms = call == 5 ? 40 : 50;
        return Outcome::Ok;
    };
    {
        Pinger ping(networksOf(world));
        CHECK(ping.history().count == 0);
        CHECK(ping.start(L"host", 1));
        CHECK(eventually([&] { return calls->load() >= 7; }));
        const Pinger::History past = ping.history();
        // (The round in which this computer could not ask leaves no entry.)
        const std::pair<bool, u32> wanted[] = {{true, 10}, {true, 20}, {true, 30}, {false, 0}, {true, 40}};
        bool same = past.count == _countof(wanted);
        for (size_t i = 0; same && i < past.count; ++i)
            same = past.echoes[i].answered == wanted[i].first && past.echoes[i].ms == wanted[i].second;
        expect(same, L"three answers, one that was lost and one more answer, in that order",
               format(L"%zu entries", past.count));
        // More than it keeps: the oldest go, and the newest is the last.
        *held = false;
        CHECK(eventually([&] { return calls->load() >= 7 + 2 * static_cast<int>(Pinger::kHistory); }));
        const Pinger::History full = ping.history();
        CHECK(full.count == Pinger::kHistory && full.echoes[0].answered && full.echoes[0].ms == 50 &&
              full.echoes[Pinger::kHistory - 1].ms == 50);
        // Another host begins with none.
        CHECK(ping.start(L"other", 1) && ping.history().count < Pinger::kHistory);
        ping.stop();
        CHECK(ping.history().count == 0);
    }
    *held = false;
    CHECK(allGone(*world));
}

void testRetries() {   // A name that is not known: asked for again after 5 seconds, after 30, and then every 5 minutes.
    const auto world = std::make_shared<World>();
    world->lookUp = [](const std::wstring&, int, std::wstring&) {
        return Outcome::Failed;
    };
    {
        Pinger ping(networksOf(world));
        ping.start(L"nobody", 1);
        CHECK(eventually([&] { return ping.state() == State::NoAddress; }) && ping.address().empty());
        CHECK(eventually([&] { return world->lookUps >= 4; }, 60000));
    }
    std::vector<double> at;
    {
        std::lock_guard lk(world->mu);
        at = world->lookUpsAt;
    }
    if (CHECK(at.size() >= 4)) {
        const double first = at[1] - at[0], second = at[2] - at[1], third = at[3] - at[2];
        expect(first >= 5 * kSecond && second >= 30 * kSecond && third >= 300 * kSecond, L"less and less often",
               format(L"after %.2f, %.2f and %.2f s", first, second, third));
    }
    CHECK(world->echoes == 0);   // nothing is sent to nobody

    // One that is known is looked up again all the same, after five minutes: addresses change.
    const auto changing = std::make_shared<World>();
    changing->lookUp = [](const std::wstring&, int number, std::wstring& address) {
        address = number ? L"new" : L"old";
        return Outcome::Ok;
    };
    Pinger ping(networksOf(changing));
    ping.start(L"host", 1);
    CHECK(eventually([&] { return ping.address() == L"old"; }));
    CHECK(eventually([&] { return ping.address() == L"new"; }, 60000));
    std::lock_guard lk(changing->mu);
    CHECK(changing->lookUpsAt.size() >= 2 && changing->lookUpsAt[1] - changing->lookUpsAt[0] >= 300 * kSecond &&
          changing->echoes > 10);
}

void testHostChange() {
    // The look-up of the first host does not come back. The second does not wait for it.
    const auto world = std::make_shared<World>();
    const auto release = std::make_shared<Handle>(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const auto isBlocked = std::make_shared<std::atomic<bool>>(false);
    world->lookUp = [release, isBlocked](const std::wstring& host, int, std::wstring& address) {
        if (host == L"slow") {
            *isBlocked = true;
            WaitForSingleObject(release->get(), 60000);
        }
        address = host;
        return Outcome::Ok;
    };
    {
        Pinger ping(networksOf(world));
        ping.start(L"slow", 1);
        CHECK(eventually([&] { return isBlocked->load(); }) && ping.state() == State::Waiting);
        const double t0 = monotonicSeconds();
        CHECK(ping.start(L"fast", 1));
        const double took = monotonicSeconds() - t0;
        expect(took < 5, L"another host is taken without waiting for the first", format(L"%.2f s", took));
        CHECK(eventually([&] { return ping.state() == State::Ok; }) && ping.host() == L"fast" &&
              ping.address() == L"fast");
        SetEvent(release->get());
        CHECK(eventually([&] { return world->alive == 1; }));   // the first measurement ends once its look-up has
        CHECK(ping.host() == L"fast" && ping.address() == L"fast" && ping.state() == State::Ok);
        // One after the other, quickly: the last one counts.
        for (int i = 0; i < 40; ++i)
            ping.start(L"host " + std::to_wstring(i), 1);
        CHECK(eventually([&] { return ping.state() == State::Ok; }) && ping.address() == L"host 39");
        CHECK(eventually([&] { return world->alive == 1; }));
    }
    CHECK(allGone(*world));
}

void testFailures() {
    // Memory runs out in the middle of a look-up: nothing can be measured for a moment, then it can.
    const auto world = std::make_shared<World>();
    world->lookUp = [](const std::wstring&, int number, std::wstring& address) {
        if (!number) throw std::bad_alloc();
        address = L"there";
        return Outcome::Ok;
    };
    Pinger ping(networksOf(world));
    ping.start(L"host", 1);
    CHECK(eventually([&] { return ping.state() == State::Unavailable; }));
    CHECK(eventually([&] { return ping.state() == State::Ok; }, 60000) && ping.address() == L"there");
    // Not even a network can be made.
    Pinger none([]() -> std::unique_ptr<PingNetwork> { throw std::bad_alloc(); });
    none.start(L"host", 1);
    CHECK(eventually([&] { return none.state() == State::Unavailable; }));
}

void testEnd() {
    // Told to stop while it waits for the next echo, which here is a quarter of an hour away.
    const auto world = std::make_shared<World>();
    world->second = 1;
    const double t0 = monotonicSeconds();
    {
        Pinger ping(networksOf(world));
        ping.start(L"host", 1000);
        CHECK(eventually([&] { return ping.state() == State::Ok; }));
    }
    CHECK(allGone(*world));
    expect(monotonicSeconds() - t0 < 30, L"it ends at once, not after the wait",
           format(L"%.2f s", monotonicSeconds() - t0));
    // One whose look-up never comes back is left behind, not waited for.
    const auto stuck = std::make_shared<World>();
    const auto release = std::make_shared<Handle>(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    stuck->lookUp = [release](const std::wstring&, int, std::wstring&) {
        WaitForSingleObject(release->get(), 60000);
        return Outcome::Failed;
    };
    const double t1 = monotonicSeconds();
    {
        Pinger ping(networksOf(stuck));
        ping.start(L"host", 1);
        CHECK(eventually([&] { return stuck->lookUps == 1; }));
    }
    expect(monotonicSeconds() - t1 < 20, L"nor does the end wait for a look-up",
           format(L"%.2f s", monotonicSeconds() - t1));
    SetEvent(release->get());
    CHECK(allGone(*stuck));
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    return runCases(argc, argv, L"ping_test",
                    {{L"answers", L"what the state says of each kind of answer", testAnswers},
                     {L"history", L"what became of the latest echoes", testHistory},
                     {L"retries", L"when a name is looked up again", testRetries},
                     {L"host-change", L"another host while a look-up hangs", testHostChange},
                     {L"failures", L"running out of memory", testFailures},
                     {L"end", L"the end of a measurement", testEnd}});
}
