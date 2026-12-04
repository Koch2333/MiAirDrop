#include "wonder_wire.h"
#include <cassert>
#include <cstring>
#include <iostream>
#include <random>
#include <vector>

using namespace miairdrop;

static void add(std::vector<uint8_t> &payload, uint16_t type, const void *data, uint16_t bytes)
{
    uint16_t length = bytes + 4;
    size_t offset = payload.size();
    payload.resize(offset + ((length + 3U) & ~3U), 0);
    std::memcpy(payload.data() + offset, &length, 2);
    std::memcpy(payload.data() + offset + 2, &type, 2);
    std::memcpy(payload.data() + offset + 4, data, bytes);
}

int main()
{
    std::vector<uint8_t> payload;
    uint32_t limit = 8000;
    add(payload, 1, &limit, 4);
    for (uint16_t type = 2; type <= 7; type++) {
        uint8_t value = type == 6 ? 2 : 1;
        add(payload, type, &value, 1);
    }
    WonderCapabilities capabilities;
    capabilities.wiphy = 23;
    assert(parse_wonder_capabilities(payload.data(), payload.size(), capabilities));
    assert(capabilities.wiphy == 23 && capabilities.attribute_1 == 8000 && capabilities.byte_attributes[6] == 2);
    for (size_t length = 0; length < payload.size(); length++) {
        WonderCapabilities original = capabilities;
        assert(!parse_wonder_capabilities(payload.data(), length, capabilities));
        assert(capabilities.attribute_1 == original.attribute_1 && capabilities.byte_attributes == original.byte_attributes);
    }
    auto duplicate = payload;
    add(duplicate, 1, &limit, 4);
    assert(!parse_wonder_capabilities(duplicate.data(), duplicate.size(), capabilities));
    auto invalid_boolean = payload;
    invalid_boolean[12] = 2;
    assert(!parse_wonder_capabilities(invalid_boolean.data(), invalid_boolean.size(), capabilities));
    for (uint8_t value : {0, 16}) {
        auto invalid_nss = payload;
        invalid_nss[44] = value;
        auto original = capabilities;
        assert(!parse_wonder_capabilities(invalid_nss.data(), invalid_nss.size(), capabilities));
        assert(capabilities.attribute_1 == original.attribute_1 && capabilities.byte_attributes == original.byte_attributes);
    }
    for (uint8_t value : {1, 15}) {
        auto valid_nss = payload;
        valid_nss[44] = value;
        assert(parse_wonder_capabilities(valid_nss.data(), valid_nss.size(), capabilities));
        assert(capabilities.byte_attributes[6] == value);
    }
    auto network_order = payload;
    network_order[3] |= 0x40;
    assert(!parse_wonder_capabilities(network_order.data(), network_order.size(), capabilities));
    auto extension = payload;
    add(extension, 50, &limit, 4);
    assert(parse_wonder_capabilities(extension.data(), extension.size(), capabilities));
    assert(!parse_wonder_capabilities(nullptr, 4, capabilities));
    std::mt19937 generator(20261028);
    for (size_t count = 0; count < 10000; count++) {
        std::vector<uint8_t> random(generator() % 96);
        for (auto &byte : random)
            byte = generator();
        parse_wonder_capabilities(random.data(), random.size(), capabilities);
    }
    std::cout << "PASS: Xiaomi capability attributes, NSS boundaries, truncation, duplicate fields, byte order and 10000 deterministic malformed inputs\n";
}
