#include "control_plane_server.hpp"

#include <chrono>
#include <iostream>
#include <utility>

namespace{

    traffic::ProxyConfig default_config(){
        traffic::ProxyConfig config;
        config.set_version(1);

        for(const auto port : {9001, 9002, 9003}){
            auto* backend = config.add_backends();
            backend->set_address("127.0.0.1");
            backend->set_port(port);
            backend->set_weight(1);
        }

        return config;
    }

}

TrafficControlService::TrafficControlService()
    : TrafficControlService(default_config()){}

TrafficControlService::TrafficControlService(traffic::ProxyConfig initial)
    : current_(std::make_shared<const traffic::ProxyConfig>(std::move(initial))){}

bool TrafficControlService::publish_config(traffic::ProxyConfig config){
    {
        std::lock_guard lock(mutex_);

        if(stopping_ || config.version() <= current_->version()){
            return false;
        }

        current_ = std::make_shared<const traffic::ProxyConfig>(std::move(config));
    }

    changed_.notify_all();
    return true;
}

void TrafficControlService::stop(){
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }

    changed_.notify_all();
}

grpc::Status TrafficControlService::RegisterProxy(
    grpc::ServerContext* context,
    const traffic::RegisterProxyRequest* request,
    traffic::RegisterProxyResponse* response
){
    (void)context;
    std::cout << "Proxy registered: " << request->proxy_id() << '\n';
    std::lock_guard lock(mutex_);
    response->set_accepted(!stopping_);
    response->set_current_config_version(current_->version());
    return grpc::Status::OK;
}

grpc::Status TrafficControlService::GetConfig(
    grpc::ServerContext* context,
    const traffic::GetConfigRequest* request,
    traffic::ProxyConfig* response
){
    (void)context;
    std::cout << "Config requested by: " << request->proxy_id() << '\n';
    std::lock_guard lock(mutex_);
    *response = *current_;
    return grpc::Status::OK;
}

grpc::Status TrafficControlService::WatchConfig(
    grpc::ServerContext* context,
    const traffic::WatchConfigRequest* request,
    grpc::ServerWriter<traffic::ProxyConfig>* writer
){
    auto sent_version = request->current_version();

    while(!context->IsCancelled()){
        std::shared_ptr<const traffic::ProxyConfig> snapshot;
        {
            std::unique_lock lock(mutex_);
            // Check immediately as well as after waking: GetConfig may have raced a publication.
            changed_.wait_for(lock, std::chrono::milliseconds(100), [&](){
                return stopping_ || current_->version() > sent_version;
            });

            if(stopping_){
                break;
            }

            if(current_->version() <= sent_version){
                continue;
            }

            snapshot = current_;
        }

        // Never hold the store mutex while a slow reader blocks a write.
        if(!writer->Write(*snapshot)){
            break;
        }

        sent_version = snapshot->version();
    }

    return grpc::Status::OK;
}
