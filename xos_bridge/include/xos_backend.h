#pragma once
#include "xos_session.h"

namespace miairdrop {
class XiaomiBackend final : public Backend {
public:
    Result load(const char *path);
    bool available() override;
    int start(int channel) override;
    bool wait_ready(int timeout_ms) override;
    int stop() override;
    void release_leftovers() override;
    std::string status() override;
    static bool wonder_ready();
private:
    void *library_ = nullptr;
    int (*start_)(int) = nullptr;
    int (*stop_)() = nullptr;
    const char *(*status_)() = nullptr;
};
}
