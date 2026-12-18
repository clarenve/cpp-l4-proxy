#include "kubernetes_discovery.hpp"

#include <arpa/inet.h>
#include <curl/curl.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>

using json = nlohmann::json;
using namespace std::chrono_literals;

namespace{
    std::string env(const char* name){
        const char* value = std::getenv(name);
        if(!value || !*value){ throw std::runtime_error(std::string("Missing ") + name); }
        return value;
    }
    std::string read_file(const std::string& path){
        std::ifstream file(path);
        if(!file){ throw std::runtime_error("Cannot read " + path); }
        return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    }
    struct Response{ long status = 0; std::string body; };
    size_t collect(char* data, size_t size, size_t count, void* output){
        static_cast<std::string*>(output)->append(data, size * count);
        return size * count;
    }
}

struct KubernetesDiscovery::Impl{
    std::string base = "https://" + env("KUBERNETES_SERVICE_HOST") + ":" + env("KUBERNETES_SERVICE_PORT_HTTPS");
    std::string ns = env("POD_NAMESPACE");
    std::string service = env("BACKEND_SERVICE_NAME");
    const std::string credentials = "/var/run/secrets/kubernetes.io/serviceaccount/";
    std::map<std::string, json> slices;
    std::string resource_version;
    json last = json::array();
    std::uint64_t version = 0;

    std::string slices_path() const{
        return "/apis/discovery.k8s.io/v1/namespaces/" + ns + "/endpointslices?labelSelector=kubernetes.io%2Fservice-name%3D" + service;
    }
    std::string state_path() const{
        return "/api/v1/namespaces/" + ns + "/configmaps/control-plane-state";
    }
    Response request(const std::string& path, const std::string& method = "GET", const std::string& body = "", long timeout = 10){
        CURL* curl = curl_easy_init();
        if(!curl){ throw std::runtime_error("curl initialization failed"); }
        Response result;
        curl_slist* headers = nullptr;
        std::string authorization = "Authorization: Bearer " + read_file(credentials + "token");
        while(!authorization.empty() && (authorization.back() == '\n' || authorization.back() == '\r')){ authorization.pop_back(); }
        headers = curl_slist_append(headers, authorization.c_str());
        headers = curl_slist_append(headers, "Content-Type: application/json");
        const std::string url = base + path;
        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(curl, CURLOPT_CAINFO, (credentials + "ca.crt").c_str());
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout);
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, collect);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &result.body);
        if(method == "PUT"){
            curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "PUT");
            curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
            curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
        }
        const CURLcode code = curl_easy_perform(curl);
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &result.status);
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);
        if(code != CURLE_OK){ throw std::runtime_error(std::string("Kubernetes request failed: ") + curl_easy_strerror(code)); }
        return result;
    }
    json endpoints() const{
        std::set<std::pair<std::string, int>> found;
        for(const auto& [name, slice] : slices){
            (void)name;
            if(slice.value("addressType", "") != "IPv4"){ continue; }
            for(const auto& port : slice.value("ports", json::array())){
                if(port.value("name", "") != "tcp" || port.value("protocol", "TCP") != "TCP" || !port.contains("port") || port["port"].is_null()){ continue; }
                int p = port.at("port").get<int>();
                if(p < 1 || p > 65535){ continue; }
                for(const auto& endpoint : slice.value("endpoints", json::array())){
                    const auto conditions = endpoint.value("conditions", json::object());
                    if((conditions.contains("ready") && !conditions["ready"].is_null() && !conditions["ready"].get<bool>()) || (conditions.contains("terminating") && !conditions["terminating"].is_null() && conditions["terminating"].get<bool>())){ continue; }
                    for(const auto& address : endpoint.value("addresses", json::array())){
                        auto ip = address.get<std::string>();
                        in_addr parsed{};
                        if(inet_pton(AF_INET, ip.c_str(), &parsed) == 1){ found.emplace(ip, p); }
                    }
                }
            }
        }
        json result = json::array();
        for(const auto& [ip, port] : found){ result.push_back({{"address", ip}, {"port", port}}); }
        return result;
    }
    traffic::ProxyConfig commit(const json& members){
        for(int attempt = 0; attempt < 8; ++attempt){
            auto read = request(state_path());
            if(read.status != 200){ throw std::runtime_error("Cannot read control-plane-state: HTTP " + std::to_string(read.status)); }
            auto state = json::parse(read.body);
            auto data = state.at("data");
            auto stored_version = std::stoull(data.at("version").get<std::string>());
            auto stored = json::parse(data.at("endpoints").get<std::string>());
            if(stored_version == 0 || stored != members){
                if(stored_version == std::numeric_limits<std::uint64_t>::max()){ throw std::runtime_error("Config version exhausted"); }
                ++stored_version;
                state["data"]["version"] = std::to_string(stored_version);
                state["data"]["endpoints"] = members.dump();
                auto write = request(state_path(), "PUT", state.dump());
                if(write.status == 409){ continue; }
                if(write.status != 200){ throw std::runtime_error("Cannot update control-plane-state: HTTP " + std::to_string(write.status)); }
            }
            version = stored_version;
            last = members;
            traffic::ProxyConfig config;
            config.set_version(version);
            for(const auto& item : members){
                auto* backend = config.add_backends();
                backend->set_address(item.at("address").get<std::string>());
                backend->set_port(item.at("port").get<int>());
                backend->set_weight(1);
            }
            return config;
        }
        throw std::runtime_error("Repeated state update conflicts");
    }
    traffic::ProxyConfig list(){
        auto result = request(slices_path());
        if(result.status != 200){ throw std::runtime_error("EndpointSlice list HTTP " + std::to_string(result.status)); }
        auto response = json::parse(result.body);
        std::map<std::string, json> fresh;
        for(const auto& item : response.at("items")){ fresh[item.at("metadata").at("name").get<std::string>()] = item; }
        auto rv = response.at("metadata").at("resourceVersion").get<std::string>();
        slices = std::move(fresh);
        resource_version = rv;
        return commit(endpoints());
    }
};

KubernetesDiscovery::KubernetesDiscovery() : impl_(std::make_unique<Impl>()){}
KubernetesDiscovery::~KubernetesDiscovery() = default;
traffic::ProxyConfig KubernetesDiscovery::initial(){ return impl_->list(); }
void KubernetesDiscovery::watch(std::stop_token stop, const std::function<void(traffic::ProxyConfig)>& publish){
    int backoff = 1;
    bool relist = false;
    while(!stop.stop_requested()){
        try{
            if(relist){ publish(impl_->list()); relist = false; }
            // A bounded watch is collected then processed in order; a list closes any gap on errors.
            auto response = impl_->request(impl_->slices_path() + "&watch=1&timeoutSeconds=5&resourceVersion=" + impl_->resource_version, "GET", "", 10);
            if(response.status == 410){ publish(impl_->list()); continue; }
            if(response.status != 200){ throw std::runtime_error("EndpointSlice watch HTTP " + std::to_string(response.status)); }
            std::size_t start = 0;
            while(start < response.body.size()){
                auto end = response.body.find('\n', start);
                if(end == std::string::npos){ throw std::runtime_error("Incomplete watch event"); }
                if(end > start){
                    auto event = json::parse(response.body.substr(start, end - start));
                    auto type = event.at("type").get<std::string>();
                    auto object = event.at("object");
                    if(type == "ERROR"){ throw std::runtime_error("Watch error event"); }
                    if(type == "ADDED" || type == "MODIFIED" || type == "DELETED"){
                        auto name = object.at("metadata").at("name").get<std::string>();
                        if(type == "DELETED"){ impl_->slices.erase(name); }else{ impl_->slices[name] = object; }
                        auto members = impl_->endpoints();
                        if(members != impl_->last){ publish(impl_->commit(members)); }
                    }
                    impl_->resource_version = object.at("metadata").at("resourceVersion").get<std::string>();
                }
                start = end + 1;
            }
            backoff = 1;
        }catch(const std::exception& error){
            relist = true;
            std::cerr << "Kubernetes discovery: " << error.what() << '\n';
            for(int i = 0; i < backoff * 10 && !stop.stop_requested(); ++i){ std::this_thread::sleep_for(100ms); }
            backoff = std::min(backoff * 2, 10);
        }
    }
}
