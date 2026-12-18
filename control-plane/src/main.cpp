#include "control_plane_server.hpp"
#ifdef ENABLE_KUBERNETES_DISCOVERY
#include "kubernetes_discovery.hpp"
#include <chrono>
#include <thread>
#endif

#include <arpa/inet.h>
#include <charconv>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

namespace{

    std::uint64_t number(std::string_view value){
        std::uint64_t result = 0;
        const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
        if(parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || result == 0){
            throw std::invalid_argument("Expected a positive integer");
        }
        return result;
    }

    std::unique_ptr<TrafficControlService> make_service(){
        const char* endpoints = std::getenv("BACKEND_ENDPOINTS");
        const char* version = std::getenv("CONFIG_VERSION");
        if(!endpoints && !version){
            return std::make_unique<TrafficControlService>();
        }

        traffic::ProxyConfig config;
        config.set_version(version ? number(version) : 1);
        std::string_view remaining = endpoints ? endpoints : "127.0.0.1:9001,127.0.0.1:9002,127.0.0.1:9003";
        while(true){
            const auto comma = remaining.find(',');
            const auto endpoint = remaining.substr(0, comma);
            const auto colon = endpoint.find(':');
            if(colon == std::string_view::npos){
                throw std::invalid_argument("BACKEND_ENDPOINTS must contain comma-separated IPv4:port entries");
            }
            const std::string address(endpoint.substr(0, colon));
            const auto port = number(endpoint.substr(colon + 1));
            in_addr parsed{};
            if(::inet_pton(AF_INET, address.c_str(), &parsed) != 1 || port > 65535){
                throw std::invalid_argument("Invalid IPv4 backend or port in BACKEND_ENDPOINTS");
            }
            auto* backend = config.add_backends();
            backend->set_address(address);
            backend->set_port(static_cast<std::uint32_t>(port));
            backend->set_weight(1);
            if(comma == std::string_view::npos){
                break;
            }
            remaining.remove_prefix(comma + 1);
        }
        return std::make_unique<TrafficControlService>(std::move(config));
    }

}

int main(){
    try{
        std::cout << std::unitbuf;
        const std::string server_address = "0.0.0.0:50051";
        std::unique_ptr<TrafficControlService> service;
#ifdef ENABLE_KUBERNETES_DISCOVERY
        std::unique_ptr<KubernetesDiscovery> discovery;
        std::jthread watcher;
        const char* mode = std::getenv("BACKEND_DISCOVERY");
        if(mode && std::string_view{mode} == "kubernetes"){
            discovery = std::make_unique<KubernetesDiscovery>();
            while(!service){
                try{ service = std::make_unique<TrafficControlService>(discovery->initial()); }
                catch(const std::exception& error){
                    std::cerr << "Initial discovery failed: " << error.what() << '\n';
                    std::this_thread::sleep_for(std::chrono::seconds(2));
                }
            }
            watcher = std::jthread([&](std::stop_token stop){
                discovery->watch(stop, [&](traffic::ProxyConfig config){ service->publish_config(std::move(config)); });
            });
        }else
#endif
        { service = make_service(); }
        grpc::ServerBuilder builder;
        builder.AddListeningPort(server_address, grpc::InsecureServerCredentials());
        builder.RegisterService(service.get());
        auto server = builder.BuildAndStart();
        if(!server){
            std::cerr << "Failed to start control plane server\n";
            return 1;
        }
        std::cout << "Control plane listening on " << server_address << '\n';
        server->Wait();
    }catch(const std::exception& error){
        std::cerr << "Control plane startup failed: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
