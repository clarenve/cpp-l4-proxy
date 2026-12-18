#include "epoll_server.hpp"
#include "control_plane/control_plane_client.hpp"
#include "config/config_manager.hpp"

#include <cstdint>
#include <exception>
#include <iostream>
#include <thread>
#include <cstdlib>

namespace{

    constexpr std::uint16_t server_port = 8080;

}

int main(){
    try{
        l4::block_epoll_shutdown_signals();
        std::cout << std::unitbuf;
        const char* address = std::getenv("CONTROL_PLANE_ADDRESS");
        ControlPlaneClient control_plane{address ? address : "localhost:50051"};
        const char* configured_id = std::getenv("PROXY_ID");
        const std::string proxy_id = configured_id ? configured_id : "proxy-1";

        if(!control_plane.register_proxy(proxy_id)){
            return 1;
        }

        auto config = control_plane.get_config(proxy_id);

        if(!config){
            return 1;
        }

        ConfigManager config_manager;

        if(!config_manager.update(std::move(*config))){
            return 1;
        }

        auto current_config = config_manager.current();

        for(const auto& backend : current_config->backends){
            std::cout
                << backend.address
                << ":"
                << backend.port
                << '\n';
        }

        std::jthread watcher([&](std::stop_token stop){
            control_plane.watch_config(proxy_id, config_manager, stop);
        });

        l4::run_epoll_server(server_port, config_manager);

    }catch(const std::exception& error){
        std::cerr
            << "Fatal error: "
            << error.what()
            << '\n';

        return 1;
    }

    return 0;
}
