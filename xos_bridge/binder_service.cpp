#include "xos_backend.h"
#include "wonder_wire.h"
#include <android/binder_ibinder.h>
#include <android/binder_parcel.h>
#include <android/binder_status.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <net/if.h>
#include <unistd.h>

using namespace miairdrop;
static constexpr const char *DESCRIPTOR = "com.domestic.xoscomm.IDomesticXOsComm";
static constexpr const char *INSTANCE = "com.domestic.xoscomm.IDomesticXOsComm/default";

static std::string json_string(const std::string &value)
{
    std::string result = "\"";
    for (unsigned char character : value) {
        if (character == '\\' || character == '"') {
            result += '\\';
            result += static_cast<char>(character);
        } else if (character < 0x20) {
            char escaped[7];
            std::snprintf(escaped, sizeof(escaped), "\\u%04x", character);
            result += escaped;
        } else {
            result += static_cast<char>(character);
        }
    }
    return result + '"';
}

class BinderService {
public:
    explicit BinderService(Session &session) : session_(session)
    {
        recipient_ = AIBinder_DeathRecipient_new(on_death);
        if (recipient_)
            AIBinder_DeathRecipient_setOnUnlinked(recipient_, on_unlinked);
    }
    ~BinderService()
    {
        if (recipient_)
            AIBinder_DeathRecipient_delete(recipient_);
    }
    AIBinder *create()
    {
        if (!recipient_)
            return nullptr;
        static AIBinder_Class *clazz = AIBinder_Class_define(DESCRIPTOR, on_create, on_destroy, transact);
        return clazz ? AIBinder_new(clazz, this) : nullptr;
    }
private:
    struct Cookie {
        BinderService *service;
        uint64_t generation;
    };
    static void *on_create(void *arguments) { return arguments; }
    static void on_destroy(void *) {}
    static void on_unlinked(void *cookie) { delete static_cast<Cookie *>(cookie); }
    static void on_death(void *cookie)
    {
        auto *state = static_cast<Cookie *>(cookie);
        BinderService *service = state->service;
        std::lock_guard<std::mutex> guard(service->mutex_);
        if (service->current_generation_ != state->generation)
            return;
        try {
            Result result = service->session_.client_died(state->generation);
            if (!result)
                std::fprintf(stderr, "XOS client death cleanup failed: %s\n", result.message.c_str());
        } catch (...) {
            std::fprintf(stderr, "XOS client death cleanup threw an exception; native ownership must be checked\n");
        }
        service->clear_client(false);
    }
    void clear_client(bool unlink)
    {
        AIBinder *token = token_;
        Cookie *cookie = cookie_;
        token_ = nullptr;
        cookie_ = nullptr;
        current_generation_ = 0;
        if (token) {
            if (unlink)
                AIBinder_unlinkToDeath(token, recipient_, cookie);
            AIBinder_decStrong(token);
        }
    }
    Result start(AIBinder *token, int channel)
    {
        if (!token)
            return {EINVAL, "client token must not be null"};
        if (channel != 6 && channel != 149)
            return {EOPNOTSUPP, "channel configuration is not verified"};
        if (token_)
            return token == token_ ? session_.start(current_generation_, channel) :
                                    Result{EBUSY, "another client owns the active session"};
        if (session_.owns_resources())
            return {EBUSY, "previous native cleanup is unresolved"};
        uint64_t generation = ++next_generation_;
        Cookie *cookie = new Cookie{this, generation};
        AIBinder_incStrong(token);
        token_ = token;
        cookie_ = cookie;
        current_generation_ = generation;
        binder_status_t linked = AIBinder_linkToDeath(token, recipient_, cookie);
        if (linked != STATUS_OK) {
            token_ = nullptr;
            cookie_ = nullptr;
            current_generation_ = 0;
            AIBinder_decStrong(token);
            return {EPIPE, "client death notification could not be established"};
        }
        Result result = session_.start(generation, channel);
        if (!session_.owns_resources())
            clear_client(true);
        return result;
    }
    static binder_status_t write_result(AParcel *output, const Result &result)
    {
        AStatus *status = result ? AStatus_newOk() :
            AStatus_fromServiceSpecificErrorWithMessage(result.error, result.message.c_str());
        binder_status_t written = AParcel_writeStatusHeader(output, status);
        AStatus_delete(status);
        return written;
    }
    static binder_status_t transact(AIBinder *binder, transaction_code_t code,
                                    const AParcel *input, AParcel *output)
    {
        try {
            return transact_checked(binder, code, input, output);
        } catch (const std::bad_alloc &) {
            return STATUS_NO_MEMORY;
        } catch (...) {
            return STATUS_FAILED_TRANSACTION;
        }
    }
    static binder_status_t transact_checked(AIBinder *binder, transaction_code_t code,
                                            const AParcel *input, AParcel *output)
    {
        auto *service = static_cast<BinderService *>(AIBinder_getUserData(binder));
        if (code < 1 || code > 3)
            return STATUS_UNKNOWN_TRANSACTION;
        AIBinder *token = nullptr;
        int32_t channel = 0;
        if (code == 1) {
            binder_status_t result = AParcel_readStrongBinder(input, &token);
            if (result != STATUS_OK)
                return result;
            result = AParcel_readInt32(input, &channel);
            if (result != STATUS_OK) {
                if (token)
                    AIBinder_decStrong(token);
                return result;
            }
        }
        std::unique_ptr<AIBinder, decltype(&AIBinder_decStrong)> received(token, AIBinder_decStrong);
        if (AParcel_getDataPosition(input) != AParcel_getDataSize(input))
            return STATUS_BAD_VALUE;
        std::lock_guard<std::mutex> guard(service->mutex_);
        if (code == 1)
            return write_result(output, service->start(token, channel));
        if (code == 2) {
            Result result = service->session_.stop();
            if (result)
                service->clear_client(true);
            return write_result(output, result);
        }
        std::string status = service->session_.status();
        binder_status_t result = write_result(output, {0, "status"});
        return result == STATUS_OK ? AParcel_writeString(output, status.c_str(), status.size()) : result;
    }
    Session &session_;
    std::mutex mutex_;
    AIBinder_DeathRecipient *recipient_ = nullptr;
    AIBinder *token_ = nullptr;
    Cookie *cookie_ = nullptr;
    uint64_t next_generation_ = 0;
    uint64_t current_generation_ = 0;
};

static bool read_string(void *storage, int32_t length, char **buffer)
{
    if (length <= 0)
        return false;
    auto *value = static_cast<std::string *>(storage);
    value->resize(length - 1);
    *buffer = value->data();
    return true;
}

static int wire_selftest(Session &session)
{
    BinderService service(session);
    std::unique_ptr<AIBinder, decltype(&AIBinder_decStrong)> binder(service.create(), AIBinder_decStrong);
    if (!binder)
        return 1;
    for (transaction_code_t code : {1U, 2U, 3U}) {
        AParcel *request = nullptr;
        AParcel *reply = nullptr;
        if (AIBinder_prepareTransaction(binder.get(), &request) != STATUS_OK)
            return 2;
        if (code == 1 && (AParcel_writeStrongBinder(request, nullptr) != STATUS_OK ||
                         AParcel_writeInt32(request, 6) != STATUS_OK)) {
            AParcel_delete(request);
            return 3;
        }
        binder_status_t result = AIBinder_transact(binder.get(), code, &request, &reply, 0);
        if (result != STATUS_OK || !reply)
            return 4;
        AStatus *status = nullptr;
        if (AParcel_readStatusHeader(reply, &status) != STATUS_OK)
            return 5;
        bool correct = code == 1 ? AStatus_getServiceSpecificError(status) == EINVAL : AStatus_isOk(status);
        AStatus_delete(status);
        if (code == 3) {
            std::string value;
            correct = correct && AParcel_readString(reply, &value, read_string) == STATUS_OK && value == "STOPPED";
        }
        AParcel_delete(reply);
        if (!correct)
            return 6;
    }
    std::cout << "{\"wire_selftest\":true,\"transactions\":[1,2,3],\"start_rejected_null_token\":true,\"native_start_called\":false}\n";
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        std::cerr << "usage: xos_bridge --probe LIBRARY | --wire-selftest | --serve builtin|LIBRARY | --runtime-test LIBRARY CHANNEL\n";
        return 2;
    }
    XiaomiBackend backend;
    Session session(backend);
    if (argc == 2 && !std::strcmp(argv[1], "--wire-selftest"))
        return wire_selftest(session);
    bool probe = !std::strcmp(argv[1], "--probe") && argc == 3;
    bool repeat_test = !std::strcmp(argv[1], "--runtime-repeat-test") && (argc == 4 || argc == 5);
    bool serve = !std::strcmp(argv[1], "--serve") && argc == 3;
    bool runtime_test = (!std::strcmp(argv[1], "--runtime-test") && (argc == 4 || argc == 5)) || repeat_test;
    if (!probe && !serve && !runtime_test)
        return 2;
    if ((serve || runtime_test) && !XiaomiBackend::wonder_ready()) {
        std::cerr << "Wonder consumer is not ready; service was not published\n";
        return 3;
    }
    Result loaded = backend.load(argv[2]);
    if (probe) {
        WonderCapabilities capabilities;
        Result provider = query_wonder_capabilities(capabilities);
        std::cout << "{\"library_loaded\":" << (loaded ? "true" : "false")
                  << ",\"detail\":" << json_string(loaded.message)
                  << ",\"native_status\":" << json_string(backend.status())
                  << ",\"wonder_ready\":" << (XiaomiBackend::wonder_ready() ? "true" : "false")
                  << ",\"provider_query_errno\":" << provider.error
                  << ",\"provider_query_detail\":" << json_string(provider.message)
                  << ",\"cap_attribute_1\":" << capabilities.attribute_1
                  << ",\"cap_bytes\":[" << int(capabilities.byte_attributes[0]) << ','
                  << int(capabilities.byte_attributes[1]) << ',' << int(capabilities.byte_attributes[2]) << ','
                  << int(capabilities.byte_attributes[3]) << ',' << int(capabilities.byte_attributes[4]) << ','
                  << int(capabilities.byte_attributes[5]) << ',' << int(capabilities.byte_attributes[6]) << ','
                  << int(capabilities.byte_attributes[7]) << ']'
                  << ",\"native_start_called\":false}\n";
        return loaded ? 0 : 1;
    }
    if (!loaded || !backend.available()) {
        std::cerr << "XOS backend is unavailable: " << loaded.message << '\n';
        return 4;
    }
    if (runtime_test) {
        int channel = !std::strcmp(argv[3], "6") ? 6 : !std::strcmp(argv[3], "149") ? 149 : 0;
        if (!channel) return 2;
        unsigned hold_seconds = 5;
        if (argc == 5) {
            char *end = nullptr;
            errno = 0;
            unsigned long parsed = std::strtoul(argv[4], &end, 10);
            if (errno || !argv[4][0] || *end || parsed < 1 || parsed > 60)
                return 2;
            hold_seconds = static_cast<unsigned>(parsed);
        }
        for (unsigned cycle = 0; cycle < (repeat_test ? 3U : 1U); cycle++) {
            Result started = session.start(cycle + 1, channel);
            std::cout << "{\"stage\":\"start\",\"errno\":" << started.error
                      << ",\"detail\":" << json_string(started.message)
                      << ",\"native_status\":" << json_string(backend.status())
                      << ",\"xos_ifindex\":" << if_nametoindex("xos0")
                      << ",\"monitor_ifindex\":" << if_nametoindex("wonder0")
                      << ",\"raw_ifindex\":" << if_nametoindex("wondertap0") << "}" << std::endl;
            unsigned observed_seconds = 0;
            if (started) {
                for (unsigned elapsed = 0; elapsed < hold_seconds; ++elapsed) {
                    sleep(1);
                    observed_seconds = elapsed + 1;
                    if (!if_nametoindex("wonder0") || !if_nametoindex("wondertap0") ||
                        !if_nametoindex("xos0")) {
                        std::cout << "{\"stage\":\"resource_lost\",\"seconds\":" << elapsed + 1
                                  << ",\"native_status\":" << json_string(backend.status())
                                  << "}" << std::endl;
                        started = {EIO, "native session lost a required interface"};
                        break;
                    }
                    std::cout << "{\"stage\":\"sample\",\"seconds\":" << observed_seconds
                              << ",\"native_status\":" << json_string(backend.status())
                              << "}" << std::endl;
                }
            }
            std::cout << "{\"stage\":\"held\",\"seconds\":" << observed_seconds
                      << ",\"native_status\":" << json_string(backend.status()) << "}" << std::endl;
            Result stopped = session.stop();
            std::cout << "{\"stage\":\"stop\",\"errno\":" << stopped.error
                      << ",\"detail\":" << json_string(stopped.message)
                      << ",\"native_status\":" << json_string(backend.status())
                      << ",\"resource_gate_clear\":" << (!session.owns_resources() ? "true" : "false")
                      << "}" << std::endl;
            if (!started || !stopped) return 1;
            std::cout << "{\"stage\":\"cycle_complete\",\"cycle\":" << cycle + 1 << "}" << std::endl;
        }
        return 0;
    }
    // Supervised by init (injected xos.rc). Not a lazy service: servicemanager
    // only lazily starts VINTF-declared instances, and this one cannot be
    // declared from a module. Access is limited by SELinux, like Xiaomi's.
    BinderService service(session);
    AIBinder *binder = service.create();
    using AddService = binder_exception_t (*)(AIBinder *, const char *);
    using SetThreads = bool (*)(uint32_t);
    using PoolOperation = void (*)();
    auto add_service = reinterpret_cast<AddService>(dlsym(RTLD_DEFAULT, "AServiceManager_addService"));
    auto set_threads = reinterpret_cast<SetThreads>(dlsym(RTLD_DEFAULT, "ABinderProcess_setThreadPoolMaxThreadCount"));
    auto start_pool = reinterpret_cast<PoolOperation>(dlsym(RTLD_DEFAULT, "ABinderProcess_startThreadPool"));
    auto join_pool = reinterpret_cast<PoolOperation>(dlsym(RTLD_DEFAULT, "ABinderProcess_joinThreadPool"));
    if (!binder || !add_service || !set_threads || !start_pool || !join_pool)
        return 5;
    if (!set_threads(4)) {
        AIBinder_decStrong(binder);
        return 5;
    }
    if (add_service(binder, INSTANCE) != EX_NONE) {
        std::cerr << "XOS service registration failed\n";
        AIBinder_decStrong(binder);
        return 6;
    }
    start_pool();
    join_pool();
    std::_Exit(7);
}
