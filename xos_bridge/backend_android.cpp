#include "xos_backend.h"
#include "wonder_wire.h"
#include "engine.h"
#include <cerrno>
#include <chrono>
#include <dlfcn.h>
#include <fstream>
#include <cstdio>
#include <cstring>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <thread>
#include <sys/socket.h>
#include <unistd.h>

namespace miairdrop {
Result XiaomiBackend::load(const char *path)
{
    if (library_)
        return start_ && stop_ && status_ ? Result{0, "library already loaded"} :
                                           Result{ENOSYS, "required XOS exports were not resolved"};
    if (!std::strcmp(path, "builtin")) {
        // Open-source AWDL engine (native/xos_engine) linked into xos_bridge.
        library_ = reinterpret_cast<void *>(&xos_engine_start);
        start_ = xos_engine_start;
        stop_ = xos_engine_stop;
        status_ = xos_engine_status;
        return {0, "built-in AWDL engine"};
    }
    library_ = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!library_) {
        const char *error = dlerror();
        return {ENOENT, error ? error : "dlopen failed"};
    }
    start_ = reinterpret_cast<int (*)(int)>(dlsym(library_, "domestic_xos_start"));
    stop_ = reinterpret_cast<int (*)()>(dlsym(library_, "domestic_xoscomm_stop"));
    status_ = reinterpret_cast<const char *(*)()>(dlsym(library_, "domestic_xoscomm_get_status"));
    if (!start_ || !stop_ || !status_)
        return {ENOSYS, "Xiaomi XOS library is missing a required export"};
    return {0, "Xiaomi XOS exports resolved"};
}

bool XiaomiBackend::wonder_ready()
{
    std::ifstream input("/proc/sys/net/wonder/wonder_enable");
    std::string enabled;
    std::getline(input, enabled);
    return enabled == "1" && access("/sys/class/ieee80211/wonder", F_OK) == 0 &&
           access("/dev/net/tun", R_OK | W_OK) == 0;
}

bool XiaomiBackend::available()
{
    if (!start_ || !stop_ || !status_ || !wonder_ready() || status() != "STOPPED")
        return false;
    WonderCapabilities capabilities;
    return static_cast<bool>(query_wonder_capabilities(capabilities));
}

int XiaomiBackend::start(int channel)
{
    return start_ ? start_(channel) : -ENOSYS;
}

static bool xos_link_ready()
{
    ifaddrs *addresses = nullptr;
    if (getifaddrs(&addresses))
        return false;
    bool ready = false, raw_up = false, monitor_up = false;
    for (ifaddrs *entry = addresses; entry; entry = entry->ifa_next) {
        if (entry->ifa_flags & IFF_UP) {
            if (std::string(entry->ifa_name) == "wondertap0") raw_up = true;
            if (std::string(entry->ifa_name) == "wonder0") monitor_up = true;
        }
        if (!entry->ifa_addr || std::string(entry->ifa_name) != "xos0" ||
            !(entry->ifa_flags & IFF_UP) || entry->ifa_addr->sa_family != AF_INET6)
            continue;
        const auto *address = reinterpret_cast<const sockaddr_in6 *>(entry->ifa_addr);
        if (IN6_IS_ADDR_LINKLOCAL(&address->sin6_addr))
            ready = true;
    }
    freeifaddrs(addresses);
    return ready && raw_up && monitor_up;
}

bool XiaomiBackend::wait_ready(int timeout_ms)
{
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    do {
        std::string native = status();
        if (native.rfind("RUNNING ", 0) == 0 && native.find("evloop=up") != std::string::npos &&
            xos_link_ready())
            return true;
        if (std::chrono::steady_clock::now() >= deadline)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    } while (true);
    return false;
}

int XiaomiBackend::stop()
{
    return stop_ ? stop_() : -ENOSYS;
}

void XiaomiBackend::release_leftovers()
{
    // A stock XOS library (--serve PATH) deletes wonder0 only after a
    // successful start; the built-in engine cleans up on failure itself.
    if (status() == "STOPPED" && if_nametoindex("wonder0")) {
        Result removed = delete_wonder_interface("wonder0");
        std::fprintf(stderr, "removed leftover wonder0: %s\n", removed.message.c_str());
    }
}

std::string XiaomiBackend::status()
{
    if (!status_)
        return "UNAVAILABLE";
    const char *result = status_();
    return result ? result : "UNKNOWN";
}
}
