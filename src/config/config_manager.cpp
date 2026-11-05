#include "config/config_manager.hpp"

#include <utility>

bool ConfigManager::update(
    ProxyConfigSnapshot config
){
    if(current_ &&
       config.version <= current_->version){
        return false;
    }

    current_ =
        std::make_shared<const ProxyConfigSnapshot>(
            std::move(config)
        );

    return true;
}

std::shared_ptr<const ProxyConfigSnapshot> ConfigManager::current() const{
    return current_;
}