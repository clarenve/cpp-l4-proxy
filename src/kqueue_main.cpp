#include "kqueue_server.hpp"
#include "shutdown.hpp"
#include "control_plane/control_plane_client.hpp"
#include "config/config_manager.hpp"

#include <cstdint>
#include <exception>
#include <iostream>
#include <thread>

namespace{

    constexpr std::uint16_t server_port = 8080;

}

int main(){
    try{
        ControlPlaneClient control_plane{
            "localhost:50051"
        };

        if(!control_plane.register_proxy("proxy-1")){
            return 1;
        }

        auto config = control_plane.get_config("proxy-1");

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

        l4::install_signal_handlers();

        std::jthread watcher([&](std::stop_token stop){
            control_plane.watch_config("proxy-1", config_manager, stop);
        });

        l4::run_kqueue_server(server_port, config_manager);

    }catch(const std::exception& error){
        std::cerr
            << "Fatal error: "
            << error.what()
            << '\n';

        return 1;
    }

    return 0;
}
