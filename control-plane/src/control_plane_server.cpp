#include "control_plane_server.hpp"

#include <iostream>

grpc::Status TrafficControlService::RegisterProxy(
    grpc::ServerContext* context,
    const traffic::RegisterProxyRequest* request,
    traffic::RegisterProxyResponse* response
){
    (void)context;

    std::cout
        << "Proxy registered: "
        << request->proxy_id()
        << '\n';

    response->set_accepted(true);
    response->set_current_config_version(1);

    return grpc::Status::OK;
}

grpc::Status TrafficControlService::GetConfig(
    grpc::ServerContext* context,
    const traffic::GetConfigRequest* request,
    traffic::ProxyConfig* response
){
    (void)context;

    std::cout
        << "Config requested by: "
        << request->proxy_id()
        << '\n';

    response->set_version(1);

    traffic::Backend* backend1 = response->add_backends();
    backend1->set_address("127.0.0.1");
    backend1->set_port(9001);
    backend1->set_weight(1);

    traffic::Backend* backend2 = response->add_backends();
    backend2->set_address("127.0.0.1");
    backend2->set_port(9002);
    backend2->set_weight(1);

    traffic::Backend* backend3 = response->add_backends();
    backend3->set_address("127.0.0.1");
    backend3->set_port(9003);
    backend3->set_weight(1);

    return grpc::Status::OK;
}