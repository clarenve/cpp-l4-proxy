#pragma once

#include "config/proxy_config.hpp"
#include "config/runtime_backend_snapshot.hpp"

#include <atomic>
#include <memory>

class ConfigManager{
public:
    bool update(ProxyConfigSnapshot config);
    std::shared_ptr<const ProxyConfigSnapshot> current() const;
    std::shared_ptr<const l4::RuntimeBackendSnapshot> current_runtime() const;

private:
    struct InstalledConfig{
        std::shared_ptr<const ProxyConfigSnapshot> config;
        std::shared_ptr<const l4::RuntimeBackendSnapshot> runtime;
    };

    // Access only through the shared_ptr atomic free functions (C++23).
    std::shared_ptr<const InstalledConfig> current_;
};
