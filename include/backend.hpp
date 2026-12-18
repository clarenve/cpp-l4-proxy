#pragma once

#include "socket.hpp"

#include <atomic>
#include <memory>
#include <cstdint>
#include <string>
#include <vector>

namespace l4{

    struct Backend{
        std::string address;
        std::uint16_t port;
        std::atomic<bool> healthy{true};

        Backend(
            std::string address,
            std::uint16_t port
        );
    };


    struct BackendConnection{
        Backend* backend;
        Socket socket;
    };


    void set_backend_health(
        Backend& backend,
        bool is_healthy
    );

    // Legacy blocking proxy: selects from its local backend pool.
    Backend& choose_backend();

    // Selects exclusively from the caller-owned runtime pool.
    std::vector<Backend*> backend_candidates(
        const std::vector<std::shared_ptr<Backend>>& runtime_backends,
        std::size_t& next_index
    );

    void set_backend_health(Backend& backend, bool is_healthy);

    // Legacy blocking proxy: connects using its local backend pool.
    BackendConnection connect_to_healthy_backend();

    // Legacy blocking proxy: probes its local backend pool.
    void health_check_loop();

}
