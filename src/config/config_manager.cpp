#include "config/config_manager.hpp"

#include <arpa/inet.h>
#include <stdexcept>
#include <utility>

bool ConfigManager::update(ProxyConfigSnapshot config){
    auto previous = std::atomic_load(&current_);

    if(previous && config.version <= previous->config->version){
        return false;
    }

    if(config.backends.empty()){
        throw std::invalid_argument("Configuration has no backends");
    }

    auto runtime = std::make_shared<l4::RuntimeBackendSnapshot>();
    runtime->version = config.version;
    runtime->backends.reserve(config.backends.size());

    for(const auto& backend : config.backends){
        in_addr address{};

        if(backend.port == 0 || backend.address.find('\0') != std::string::npos ||
           ::inet_pton(AF_INET, backend.address.c_str(), &address) != 1){
            throw std::invalid_argument("Invalid backend IPv4 address or port");
        }

        runtime->backends.push_back(std::make_unique<l4::Backend>(backend.address, backend.port));
    }

    auto local = std::make_shared<const ProxyConfigSnapshot>(std::move(config));
    auto installed = std::make_shared<const InstalledConfig>(InstalledConfig{local, runtime});

    // Publish both representations together, without letting a racing older update win.
    do{
        if(previous && local->version <= previous->config->version){
            return false;
        }
    }while(!std::atomic_compare_exchange_weak(&current_, &previous, installed));

    return true;
}

std::shared_ptr<const ProxyConfigSnapshot> ConfigManager::current() const{
    const auto installed = std::atomic_load(&current_);
    return installed ? installed->config : nullptr;
}

std::shared_ptr<const l4::RuntimeBackendSnapshot> ConfigManager::current_runtime() const{
    const auto installed = std::atomic_load(&current_);
    return installed ? installed->runtime : nullptr;
}
