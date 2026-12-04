#include "xos_session.h"
#include <cassert>
#include <cerrno>
#include <iostream>
#include <thread>
#include <vector>

using namespace miairdrop;

struct FakeBackend final : Backend {
    bool enabled = true;
    bool ready = true;
    int start_result = 0;
    int stop_result = 0;
    int starts = 0;
    int stops = 0;
    int releases = 0;
    bool available() override { return enabled; }
    int start(int) override { starts++; return start_result; }
    bool wait_ready(int) override { return ready; }
    int stop() override { stops++; return stop_result; }
    void release_leftovers() override { releases++; }
    std::string status() override { return "RUNNING channel=6 peers=0 evloop=up"; }
};

int main()
{
    {   // Validation and an unavailable backend never reach native start.
        FakeBackend backend;
        backend.enabled = false;
        Session session(backend);
        assert(session.start(1, 6).error == ENODEV);
        assert(!backend.starts && !session.owns_resources());
        assert(session.start(0, 6).error == EINVAL);
        assert(session.start(1, 44).error == EOPNOTSUPP);
        assert(!backend.starts);
    }
    {   // Repeated start/stop cycles release leftovers each time.
        FakeBackend backend;
        Session session(backend);
        for (unsigned cycle = 0; cycle < 20; cycle++) {
            assert(session.start(cycle + 1, 149));
            assert(session.stop() && !session.owns_resources());
        }
        assert(backend.starts == 20 && backend.stops == 20 && backend.releases == 40);
    }
    {   // Concurrent same-owner starts, ownership and client death.
        FakeBackend backend;
        Session session(backend);
        assert(session.start(1, 6));
        std::vector<std::thread> clients;
        for (int index = 0; index < 12; index++)
            clients.emplace_back([&] { assert(session.start(1, 6)); });
        for (auto &client : clients)
            client.join();
        assert(backend.starts == 1);
        assert(session.start(2, 6).error == EBUSY);
        assert(session.start(1, 149).error == EBUSY);
        assert(session.client_died(2));
        assert(!backend.stops && session.owns_resources());
        assert(session.client_died(1));
        assert(backend.stops == 1 && !session.owns_resources());
        assert(session.start(2, 149));
        assert(session.stop());
        assert(session.stop());
        assert(backend.stops == 2 && session.status() == "STOPPED");
    }
    {   // A failed native start (e.g. provider rejected MCC) is retryable.
        FakeBackend backend;
        backend.start_result = 1;
        Session session(backend);
        assert(session.start(1, 6).error == EIO);
        assert(!session.owns_resources() && backend.stops == 1 && backend.releases == 2);
        backend.start_result = 0;
        assert(session.start(2, 6));
        assert(backend.starts == 2);
    }
    {   // Readiness timeout stops and returns to idle.
        FakeBackend backend;
        backend.ready = false;
        Session session(backend);
        assert(session.start(1, 6).error == ETIMEDOUT);
        assert(backend.stops == 1 && !session.owns_resources());
        backend.ready = true;
        assert(session.start(1, 6));
    }
    {   // A native stop error is reported but does not wedge the session.
        FakeBackend backend;
        Session session(backend);
        assert(session.start(1, 6));
        backend.stop_result = -1;
        assert(session.stop().error == EIO && !session.owns_resources());
        backend.stop_result = 0;
        assert(session.start(2, 6));
    }
    {   // A running session that lost readiness is restarted for its owner.
        FakeBackend backend;
        Session session(backend);
        assert(session.start(1, 6));
        backend.ready = false;
        assert(session.start(1, 6).error == ETIMEDOUT);
        backend.ready = true;
        assert(session.start(1, 6));
        assert(backend.starts == 3 && session.owns_resources());
    }
    std::cout << "PASS: retryable native failure, timeout cleanup, stop errors, ownership and concurrent starts\n";
}
