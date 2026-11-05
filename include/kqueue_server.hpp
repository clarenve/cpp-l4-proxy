#pragma once

#include "config/config_manager.hpp"

#include <cstdint>

namespace l4{
    
    void run_kqueue_server(
    std::uint16_t port,
    const ConfigManager& config_manager
);
    
}