#include "control_plane/control_plane_client.hpp"

#include "config/config_manager.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <stdexcept>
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

    try{
        return convert_config(response);
    }catch(const std::exception& error){
        std::cerr << "GetConfig rejected: " << error.what() << '\n';
        return std::nullopt;
    }
}

ProxyConfigSnapshot ControlPlaneClient::convert_config(const traffic::ProxyConfig& response){
    ProxyConfigSnapshot config;
    config.version = response.version();

    for(const auto& backend : response.backends()){
        if(backend.port() > std::numeric_limits<std::uint16_t>::max()){
            throw std::invalid_argument("Backend port exceeds uint16_t range");
        }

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

void ControlPlaneClient::watch_config(
    const std::string& proxy_id,
    ConfigManager& config_manager,
    std::stop_token stop
){
    int backoff_seconds = 1;
    std::mutex wait_mutex;
    std::condition_variable_any wait_condition;

    while(!stop.stop_requested()){
        try{
            traffic::WatchConfigRequest request;
            request.set_proxy_id(proxy_id);
            const auto current = config_manager.current();
            request.set_current_version(current ? current->version : 0);

            grpc::ClientContext context;
            std::stop_callback cancel{stop, [&context](){ context.TryCancel(); }};
            auto reader = stub_->WatchConfig(&context, request);
            traffic::ProxyConfig response;

            std::cerr << "WatchConfig opened at version " << request.current_version() << '\n';

            while(reader->Read(&response)){
                if(stop.stop_requested()){
                    break;
                }

                try{
                    if(config_manager.update(convert_config(response))){
                        backoff_seconds = 1;
                        std::cerr << "Installed config version " << response.version() << '\n';
                    }else{
                        std::cerr << "Ignored stale config version " << response.version() << '\n';
                    }
                }catch(const std::exception& error){
                    std::cerr << "WatchConfig rejected: " << error.what() << '\n';
                }
            }

            const auto status = reader->Finish();

            if(!stop.stop_requested()){
                std::cerr << "WatchConfig ended: " << status.error_message() << '\n';
            }
        }catch(const std::exception& error){
            std::cerr << "WatchConfig failed: " << error.what() << '\n';
        }

        if(stop.stop_requested()){
            break;
        }

        std::cerr << "WatchConfig retry in " << backoff_seconds << "s\n";
        std::unique_lock lock(wait_mutex);
        wait_condition.wait_for(lock, stop, std::chrono::seconds(backoff_seconds), [](){ return false; });
        backoff_seconds = std::min(backoff_seconds * 2, 10);
    }
}
