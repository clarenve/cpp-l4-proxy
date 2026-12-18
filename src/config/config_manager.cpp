#include "config/config_manager.hpp"

#include <arpa/inet.h>
#include <stdexcept>
#include <utility>

bool ConfigManager::update(ProxyConfigSnapshot config){
    auto previous = std::atomic_load(&current_);

    if(previous && config.version <= previous->config->version){
        return false;
    }

    for(const auto& backend : config.backends){
        in_addr address{};

        if(backend.port == 0 || backend.address.find('\0') != std::string::npos ||
           ::inet_pton(AF_INET, backend.address.c_str(), &address) != 1){
            throw std::invalid_argument("Invalid backend IPv4 address or port");
        }

    }

    auto local = std::make_shared<const ProxyConfigSnapshot>(std::move(config));

    do{
        if(previous && local->version <= previous->config->version){
            return false;
        }
        auto runtime = std::make_shared<l4::RuntimeBackendSnapshot>();
        runtime->version = local->version;
        for(const auto& backend : local->backends){
            std::shared_ptr<l4::Backend> reused;
            if(previous){
                for(const auto& candidate : previous->runtime->backends){
                    if(candidate->address == backend.address && candidate->port == backend.port){
                        reused = candidate;
                        break;
                    }
                }
            }
            runtime->backends.push_back(reused ? reused : std::make_shared<l4::Backend>(backend.address, backend.port));
        }
        auto installed = std::make_shared<const InstalledConfig>(InstalledConfig{local, runtime});
        if(std::atomic_compare_exchange_weak(&current_, &previous, installed)){
            return true;
        }
    }while(true);

}

std::shared_ptr<const ProxyConfigSnapshot> ConfigManager::current() const{
    const auto installed = std::atomic_load(&current_);
    return installed ? installed->config : nullptr;
}

std::shared_ptr<const l4::RuntimeBackendSnapshot> ConfigManager::current_runtime() const{
    const auto installed = std::atomic_load(&current_);
    return installed ? installed->runtime : nullptr;
}
