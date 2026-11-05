#include "control_plane/control_plane_client.hpp"

#include <chrono>
#include <iostream>

ControlPlaneClient::ControlPlaneClient(
    const std::string& server_address
){
    std::shared_ptr<grpc::Channel> channel =
        grpc::CreateChannel(
            server_address,
            grpc::InsecureChannelCredentials()
        );

    stub_ = traffic::TrafficControl::NewStub(channel);
}

bool ControlPlaneClient::register_proxy(
    const std::string& proxy_id
){
    traffic::RegisterProxyRequest request;
    request.set_proxy_id(proxy_id);

    traffic::RegisterProxyResponse response;

    grpc::ClientContext context;

    context.set_deadline(
        std::chrono::system_clock::now()
        + std::chrono::seconds(2)
    );

    grpc::Status status =
        stub_->RegisterProxy(
            &context,
            request,
            &response
        );

    if(!status.ok()){
        std::cerr
            << "RegisterProxy failed: "
            << status.error_message()
            << '\n';

        return false;
    }

    if(!response.accepted()){
        std::cerr
            << "Control plane rejected proxy registration\n";

        return false;
    }

    std::cout
        << "Registered with control plane"
        << " | config version = "
        << response.current_config_version()
        << '\n';

    return true;
}

std::optional<ProxyConfigSnapshot> ControlPlaneClient::get_config(
    const std::string& proxy_id
){
    traffic::GetConfigRequest request;
    request.set_proxy_id(proxy_id);

    traffic::ProxyConfig response;

    grpc::ClientContext context;

    context.set_deadline(
        std::chrono::system_clock::now()
        + std::chrono::seconds(2)
    );

    grpc::Status status =
        stub_->GetConfig(
            &context,
            request,
            &response
        );

    if(!status.ok()){
        std::cerr
            << "GetConfig failed: "
            << status.error_message()
            << '\n';

        return std::nullopt;
    }

    ProxyConfigSnapshot config;
    config.version = response.version();

    for(const auto& backend : response.backends()){
        BackendConfig backend_config{
            .address = backend.address(),
            .port = static_cast<std::uint16_t>(backend.port()),
            .weight = backend.weight()
        };

        config.backends.push_back(
            std::move(backend_config)
        );
    }

    return config;
}