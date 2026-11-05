#pragma once

#include <grpcpp/grpcpp.h>
#include "traffic_control.grpc.pb.h"
#include "config/proxy_config.hpp"

#include <memory>
#include <string>
#include <optional>

class ControlPlaneClient{
public:
    explicit ControlPlaneClient(const std::string& server_address);

    bool register_proxy(const std::string& proxy_id);

    std::optional<ProxyConfigSnapshot> get_config(const std::string& proxy_id);

private:
    std::unique_ptr<traffic::TrafficControl::Stub> stub_;
};