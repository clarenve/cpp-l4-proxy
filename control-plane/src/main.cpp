#include "control_plane_server.hpp"

#include <grpcpp/grpcpp.h>

#include <iostream>
#include <memory>
#include <string>

int main(){
    const std::string server_address = "0.0.0.0:50051";

    TrafficControlService service;

    grpc::ServerBuilder builder;

    builder.AddListeningPort(
        server_address,
        grpc::InsecureServerCredentials()
    );

    builder.RegisterService(&service);

    std::unique_ptr<grpc::Server> server = builder.BuildAndStart();

    if(!server){
        std::cerr << "Failed to start control plane server\n";
        return 1;
    }

    std::cout
        << "Control plane listening on "
        << server_address
        << '\n';

    server->Wait();

    return 0;
}