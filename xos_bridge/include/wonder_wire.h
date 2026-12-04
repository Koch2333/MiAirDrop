#pragma once
#include "xos_session.h"
#include <array>
#include <cstdint>
#include <functional>

namespace miairdrop {
constexpr uint32_t XIAOMI_WONDER_VENDOR = 0x001a11;
enum class WonderCommand : uint32_t {
    SetFrequency = 1, SetFilter = 2, SetFixedTxRate = 3, SetReg = 4,
    GetInterfaceMac = 5, SetChannelSchedule = 6, GetMacTsf = 7,
    GetCapabilities = 8, GetChannelStatus = 9, SetStationInfo = 10,
    SetFeatures = 11, SetTxRateTest = 15
};
struct WonderCapabilities {
    uint32_t wiphy = 0;
    uint32_t attribute_1 = 0;
    std::array<uint8_t, 8> byte_attributes{};
};
Result query_wonder_capabilities(WonderCapabilities &capabilities);
Result delete_wonder_interface(const char *name);
Result parse_wonder_capabilities(const void *data, size_t length, WonderCapabilities &capabilities);
using AttributeVisitor = std::function<bool(uint16_t, const uint8_t *, size_t)>;
bool parse_netlink_attributes(const uint8_t *data, size_t length, const AttributeVisitor &visit);
}
