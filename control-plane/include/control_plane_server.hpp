#pragma once

#include <grpcpp/grpcpp.h>

#include "traffic_control.grpc.pb.h"

class TrafficControlService final
    : public traffic::TrafficControl::Service{
public:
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
};