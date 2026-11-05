#pragma once

#include "config/proxy_config.hpp"

#include <memory>

class ConfigManager{
public:
    bool update(ProxyConfigSnapshot config);

    std::shared_ptr<const ProxyConfigSnapshot> current() const;

private:
    std::shared_ptr<const ProxyConfigSnapshot> current_;
};