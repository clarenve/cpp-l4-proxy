#include "config/config_manager.hpp"
#include "control_plane/control_plane_client.hpp"
#include "control_plane_server.hpp"

#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace std::chrono_literals;

void check(bool condition, const char* message){
    if(!condition){
        throw std::runtime_error(message);
    }
}

ProxyConfigSnapshot local(std::uint64_t version){
    return {version, {{"127.0.0.1", 9001, 1}}};
}

traffic::ProxyConfig wire(std::uint64_t version, std::uint32_t port = 9001){
    traffic::ProxyConfig result;
    result.set_version(version);
    auto* backend = result.add_backends();
    backend->set_address("127.0.0.1");
    backend->set_port(port);
    return result;
}

void wait_version(const ConfigManager& manager, std::uint64_t version){
    const auto deadline = std::chrono::steady_clock::now() + 3s;

    while(manager.current()->version != version && std::chrono::steady_clock::now() < deadline){
        std::this_thread::sleep_for(10ms);
    }

    check(manager.current()->version == version, "watch did not install expected version");
}

int main(){
    try{
        ConfigManager manager;
        check(!manager.current() && !manager.current_runtime(), "initial snapshot should be empty");
        check(manager.update(local(1)), "install v1");
        auto old = manager.current_runtime();
        std::weak_ptr<const l4::RuntimeBackendSnapshot> lifetime = old;
        auto* backend = old->backends.front().get();
        backend->healthy.store(false);
        check(manager.update(local(2)), "install v2");
        check(manager.current_runtime()->backends.front().get() == backend, "backend health identity preserved");
        check(!manager.current_runtime()->backends.front()->healthy.load(), "backend health preserved");
        backend->healthy.store(true);
        check(manager.current_runtime()->backends.front()->healthy.load(), "old connection health update visible");
        check(backend->port == 9001 && old->version == 1, "old backend lifetime");
        old.reset();
        check(lifetime.expired(), "old snapshot should be reclaimed");
        check(!manager.update(local(1)) && !manager.update(local(2)), "stale/duplicate rejection");

        for(int kind = 1; kind < 4; ++kind){
            auto invalid = local(3);
            if(kind == 0){ invalid.backends.clear(); }
            if(kind == 1){ invalid.backends[0].address = "bad-address"; }
            if(kind == 2){ invalid.backends[0].port = 0; }
            if(kind == 3){ invalid.backends[0].address += std::string("\0suffix", 7); }
            bool rejected = false;
            try{ manager.update(invalid); }catch(const std::invalid_argument&){ rejected = true; }
            check(rejected && manager.current()->version == 2, "invalid update changed current config");
        }
        {
            ConfigManager empty;
            check(empty.update({1, {}}), "empty snapshot accepted");
            check(empty.current_runtime()->backends.empty(), "empty runtime snapshot");
            check(empty.update(local(2)), "endpoint added");
            auto removed = empty.current_runtime()->backends.front();
            removed->healthy.store(false);
            check(empty.update({3, {}}), "endpoint removed");
            check(empty.update(local(4)), "endpoint re-added");
            check(empty.current_runtime()->backends.front() != removed, "removed endpoint uses fresh state");
            check(empty.current_runtime()->backends.front()->healthy.load(), "re-added endpoint starts healthy");
        }

        {
            std::jthread first([&](){ for(int i = 3; i <= 100; ++i){ manager.update(local(i)); } });
            std::jthread second([&](){ for(int i = 101; i <= 200; ++i){ manager.update(local(i)); } });
            std::uint64_t observed = 2;
            while(observed < 200){
                auto snapshot = manager.current_runtime();
                check(snapshot->version >= observed && snapshot->backends.size() == 1, "atomic publication");
                observed = snapshot->version;
            }
        }

        TrafficControlService service(wire(1));
        grpc::ServerBuilder builder;
        int port = 0;
        builder.AddListeningPort("127.0.0.1:0", grpc::InsecureServerCredentials(), &port);
        builder.RegisterService(&service);
        auto server = builder.BuildAndStart();
        check(server != nullptr && port != 0, "test server startup");
        ControlPlaneClient client("127.0.0.1:" + std::to_string(port));
        check(client.register_proxy("test"), "register");
        ConfigManager watched;
        auto initial = client.get_config("test");
        check(initial.has_value(), "get config");
        watched.update(*initial);
        ControlPlaneClient second_client("127.0.0.1:" + std::to_string(port));
        check(second_client.register_proxy("second-test"), "second register");
        ConfigManager second_watched;
        second_watched.update(*initial);
        // Publish between GetConfig and WatchConfig: no future publication should be needed.
        check(service.publish_config(wire(2)), "publish v2");
        {
            std::jthread watcher([&](std::stop_token stop){ client.watch_config("test", watched, stop); });
            std::jthread second_watcher([&](std::stop_token stop){ second_client.watch_config("second-test", second_watched, stop); });
            wait_version(watched, 2);
            wait_version(second_watched, 2);
            check(!service.publish_config(wire(1)), "server rejects stale publication");
            service.publish_config(wire(3, 65536));
            std::this_thread::sleep_for(150ms);
            check(watched.current()->version == 2, "overflow must preserve last known good");
            check(!client.get_config("test"), "GetConfig must reject overflow before narrowing");
            service.publish_config(wire(4, 0));
            std::this_thread::sleep_for(150ms);
            check(watched.current()->version == 2, "application validation preserves last known good");
            service.publish_config(wire(5));
            wait_version(watched, 5);
            wait_version(second_watched, 5);
        } // Cancellation must unblock Read and join while server remains alive.
        service.stop();
        server->Shutdown(std::chrono::system_clock::now() + 1s);
        server->Wait();
        std::cout << "Snapshot, validation, race and cancellation tests passed\n";
    }catch(const std::exception& error){
        std::cerr << error.what() << '\n';
        return 1;
    }
}
