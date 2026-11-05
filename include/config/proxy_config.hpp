#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct BackendConfig{
    std::string address;
    std::uint16_t port;
    std::uint32_t weight;
};

struct ProxyConfigSnapshot{
    std::uint64_t version;
    std::vector<BackendConfig> backends;
};