#include "wonder_wire.h"
#include <cerrno>
#include <cstring>

namespace miairdrop {
bool parse_netlink_attributes(const uint8_t *data, size_t length, const AttributeVisitor &visit)
{
    if (length && !data)
        return false;
    while (length) {
        struct Header { uint16_t length; uint16_t type; } header;
        static_assert(sizeof(header) == 4);
        if (length < sizeof(header))
            return false;
        std::memcpy(&header, data, sizeof(header));
        if (header.length < sizeof(header) || header.length > length)
            return false;
        size_t aligned = (header.length + 3U) & ~3U;
        if (aligned > length || !visit(header.type, data + sizeof(header), header.length - sizeof(header)))
            return false;
        data += aligned;
        length -= aligned;
    }
    return true;
}

Result parse_wonder_capabilities(const void *data, size_t length, WonderCapabilities &capabilities)
{
    WonderCapabilities candidate;
    candidate.wiphy = capabilities.wiphy;
    unsigned seen = 0;
    bool valid = parse_netlink_attributes(static_cast<const uint8_t *>(data), length,
        [&](uint16_t raw_type, const uint8_t *value, size_t bytes) {
            uint16_t type = raw_type & 0x3fff;
            if (type < 1 || type > 7)
                return true;
            if ((raw_type & 0xc000) || (seen & (1U << type)))
                return false;
            seen |= 1U << type;
            if (type == 1) {
                if (bytes != sizeof(uint32_t))
                    return false;
                std::memcpy(&candidate.attribute_1, value, bytes);
            } else {
                if (bytes != 1 || *value > (type == 6 ? 15 : 1) || (type == 6 && !*value))
                    return false;
                candidate.byte_attributes[type] = *value;
            }
            return true;
        });
    if (!valid || seen != 0xfe)
        return {EPROTO, "Wonder capability response has missing, duplicate or malformed attributes"};
    capabilities = candidate;
    return {0, "Wonder provider returned the Xiaomi capability contract"};
}
}
