#pragma once
#include <cstdint>
#include <mutex>
#include <string>

namespace miairdrop {
struct Result {
    int error;
    std::string message;
    explicit operator bool() const { return error == 0; }
};

class Backend {
public:
    virtual ~Backend() = default;
    virtual bool available() = 0;
    virtual int start(int channel) = 0;
    virtual bool wait_ready(int timeout_ms) = 0;
    virtual int stop() = 0;
    // Remove what a failed native start leaves behind (a stock XOS library
    // cleans up only after a successful start).
    virtual void release_leftovers() {}
    virtual std::string status() = 0;
};

class Session {
public:
    explicit Session(Backend &backend) : backend_(backend) {}
    Result start(uint64_t owner, int channel);
    Result stop();
    Result client_died(uint64_t owner);
    std::string status();
    bool owns_resources();
private:
    enum class Phase { Idle, Running };
    Result stop_locked();
    Backend &backend_;
    std::mutex mutex_;
    Phase phase_ = Phase::Idle;
    uint64_t owner_ = 0;
    int channel_ = 0;
};
}
