#pragma once

#include <grpcpp/grpcpp.h>
#include <condition_variable>
#include <memory>
#include <mutex>

#include "traffic_control.grpc.pb.h"

class TrafficControlService final
    : public traffic::TrafficControl::Service{
public:
    TrafficControlService();
    explicit TrafficControlService(traffic::ProxyConfig initial);

    bool publish_config(traffic::ProxyConfig config);
    void stop();

    grpc::Status WatchConfig(
        grpc::ServerContext* context,
        const traffic::WatchConfigRequest* request,
        grpc::ServerWriter<traffic::ProxyConfig>* writer
    ) override;

    grpc::Status RegisterProxy(
        grpc::ServerContext* context,
        const traffic::RegisterProxyRequest* request,
        traffic::RegisterProxyResponse* response
    ) override;

    grpc::Status GetConfig(
        grpc::ServerContext* context,
        const traffic::GetConfigRequest* request,
        traffic::ProxyConfig* response
    ) override;
private:
    std::mutex mutex_;
    std::condition_variable changed_;
    std::shared_ptr<const traffic::ProxyConfig> current_;
    bool stopping_ = false;
};
