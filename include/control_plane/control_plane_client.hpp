#pragma once

#include <grpcpp/grpcpp.h>
#include "traffic_control.grpc.pb.h"
#include "config/proxy_config.hpp"

#include <memory>
#include <string>
#include <optional>
#include <stop_token>

class ConfigManager;

class ControlPlaneClient{
public:
    explicit ControlPlaneClient(const std::string& server_address);

    bool register_proxy(const std::string& proxy_id);

    std::optional<ProxyConfigSnapshot> get_config(const std::string& proxy_id);

    void watch_config(
        const std::string& proxy_id,
        ConfigManager& config_manager,
        std::stop_token stop
    );

private:
    static ProxyConfigSnapshot convert_config(const traffic::ProxyConfig& response);

    std::unique_ptr<traffic::TrafficControl::Stub> stub_;
};