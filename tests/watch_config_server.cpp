#include "control_plane_server.hpp"

#include <chrono>
#include <iostream>
#include <string>

traffic::ProxyConfig config_for(std::uint64_t version){
    traffic::ProxyConfig config;
    config.set_version(version);

    for(const auto port : {9001, version == 1 ? 9002 : 9003, 9004}){
        if(port == 9004 && version < 3){
            continue;
        }

        auto* backend = config.add_backends();
        backend->set_address("127.0.0.1");
        backend->set_port(port);
        backend->set_weight(1);
    }

    return config;
}

int main(int argc, char** argv){
    TrafficControlService service(config_for(argc > 1 ? std::stoull(argv[1]) : 1));
    grpc::ServerBuilder builder;
    builder.AddListeningPort("127.0.0.1:50051", grpc::InsecureServerCredentials());
    builder.RegisterService(&service);
    auto server = builder.BuildAndStart();

    if(!server){
        return 1;
    }

    std::cout << "ready" << std::endl;
    std::string command;

    while(std::getline(std::cin, command) && command != "quit"){
        if(command == "v2" || command == "v3" || command == "stale"){
            const auto version = command == "v2" ? 2 : command == "v3" ? 3 : 1;
            std::cout << (service.publish_config(config_for(version)) ? "published" : "ignored")
                      << std::endl;
        }
    }

    service.stop();
    server->Shutdown(std::chrono::system_clock::now() + std::chrono::seconds(1));
    server->Wait();
}
