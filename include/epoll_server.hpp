#pragma once

#include "config/config_manager.hpp"
#include <cstdint>

namespace l4{

    // Call in main before constructing gRPC or starting any other threads.
    void block_epoll_shutdown_signals();
    void run_epoll_server(std::uint16_t port, const ConfigManager& config_manager);

}
