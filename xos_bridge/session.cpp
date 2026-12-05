#include "xos_session.h"
#include <cerrno>

namespace miairdrop {
// Like Xiaomi DomesticXOsComm: start/stop forward to the AWDL backend and report
// its result; a failure leaves the session idle so the next request can retry.
Result Session::start(uint64_t owner, int channel)
{
    std::lock_guard<std::mutex> guard(mutex_);
    if (!owner)
        return {EINVAL, "client token is required"};
    if (channel != 6 && channel != 149)
        return {EOPNOTSUPP, "only channels 6 and 149 have a verified WLAN configuration path"};
    if (phase_ == Phase::Running) {
        if (owner_ != owner || channel_ != channel)
            return {EBUSY, "stop the active session before changing its owner or channel"};
        if (backend_.wait_ready(0))
            return {0, "already running"};
        stop_locked();
    }
    if (!backend_.available())
        return {ENODEV, "Wonder provider, enable switch or XOS backend is unavailable"};
    backend_.release_leftovers();
    int native_result = backend_.start(channel);
    if (native_result) {
        backend_.stop();
        backend_.release_leftovers();
        return {EIO, "domestic_xos_start returned " + std::to_string(native_result)};
    }
    phase_ = Phase::Running;
    owner_ = owner;
    channel_ = channel;
    if (!backend_.wait_ready(2500)) {
        stop_locked();
        return {ETIMEDOUT, "xos0 did not become UP with IPv6 link-local and an active event loop"};
    }
    return {0, "running"};
}

Result Session::stop_locked()
{
    if (phase_ == Phase::Idle)
        return {0, "already stopped"};
    int native_result = backend_.stop();
    backend_.release_leftovers();
    phase_ = Phase::Idle;
    owner_ = 0;
    channel_ = 0;
    if (native_result)
        return {EIO, "domestic_xoscomm_stop returned " + std::to_string(native_result)};
    return {0, "stopped"};
}

Result Session::stop()
{
    std::lock_guard<std::mutex> guard(mutex_);
    return stop_locked();
}

Result Session::client_died(uint64_t owner)
{
    std::lock_guard<std::mutex> guard(mutex_);
    if (owner != owner_)
        return {0, "obsolete client death ignored"};
    return stop_locked();
}

std::string Session::status()
{
    std::lock_guard<std::mutex> guard(mutex_);
    return phase_ == Phase::Idle ? "STOPPED" : backend_.status();
}

bool Session::owns_resources()
{
    std::lock_guard<std::mutex> guard(mutex_);
    return phase_ != Phase::Idle;
}
}
