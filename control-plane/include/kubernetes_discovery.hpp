#pragma once

#include "traffic_control.pb.h"
#include <functional>
#include <memory>
#include <stop_token>

class KubernetesDiscovery{
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
public:
    KubernetesDiscovery();
    ~KubernetesDiscovery();
    traffic::ProxyConfig initial();
    void watch(std::stop_token stop, const std::function<void(traffic::ProxyConfig)>& publish);
};
