#include "epoll_server.hpp"
#include "backend.hpp"

#include "errors.hpp"
#include "shutdown.hpp"
#include "socket.hpp"

#include <cerrno>
#include <iostream>
#include <memory>
#include <netinet/in.h>
#include <sys/epoll.h>
#include <sys/signalfd.h>
#include <pthread.h>
#include <limits>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>
#include <unordered_map>
#include <array>
#include <cstdint>
#include <arpa/inet.h>
#include <optional>
#include <stdexcept>
#include <cstring>
#include <algorithm>
#include <chrono>

namespace l4{

    namespace{

        using Clock = std::chrono::steady_clock;

        constexpr auto connect_timeout = std::chrono::seconds{1};
        constexpr auto drain_timeout = std::chrono::seconds{30};

        enum class ConnectionState{
            connecting,
            established
        };

        constexpr std::size_t buffer_size = 4096;
        constexpr std::size_t high_watermark = 64 * 1024;
        constexpr std::size_t low_watermark = 16 * 1024;
        static_assert(low_watermark < high_watermark);
        constexpr int max_events = 64;

        struct DirectionalBuffer{
            std::array<char, high_watermark> data{};
            std::size_t size = 0;
            std::size_t offset = 0;
            bool read_eof = false;
            bool read_paused = false;
            bool write_shutdown = false;
            int errorcode = 0;

            std::size_t pending() const noexcept{
                return size - offset;
            }

            bool finished() const noexcept{
                return errorcode == 0 &&
                    read_eof &&
                    pending() == 0 &&
                    write_shutdown;
            }
        };

        struct Connection{
            Socket client_socket;
            Socket backend_socket;

            std::shared_ptr<const RuntimeBackendSnapshot> snapshot;
            Backend* backend = nullptr;

            ConnectionState state = ConnectionState::connecting;

            std::vector<Backend*> candidates;
            std::size_t next_candidate = 0;
            Clock::time_point connect_deadline{};

            DirectionalBuffer client_to_backend{};
            DirectionalBuffer backend_to_client{};
        };

        struct BackendConnectResult{
            Socket socket;
            bool connected_immediately = false;
            int errorcode = 0;
        };

        BackendConnectResult start_backend_connect(Backend& backend){
            const int backend_fd = ::socket(AF_INET, SOCK_STREAM, 0);

            if(backend_fd == -1){
                throw_system_error("socket", errno);
            }

            Socket backend_socket{backend_fd};

            set_nonblocking(backend_socket.get());
            disable_sigpipe(backend_socket.get());

            sockaddr_in backend_address{};

            backend_address.sin_family = AF_INET;
            backend_address.sin_port = htons(backend.port);

            const int address_result = ::inet_pton(
                AF_INET,
                backend.address.c_str(),
                &backend_address.sin_addr
            );

            if(address_result == 0){
                throw std::runtime_error(
                    "Invalid backend IP address: " + backend.address
                );
            }

            if(address_result == -1){
                throw_system_error("inet_pton", errno);
            }

            const int connect_result = ::connect(
                backend_socket.get(),
                reinterpret_cast<sockaddr*>(&backend_address),
                sizeof(backend_address)
            );

            if(connect_result == 0){
                return BackendConnectResult{
                    std::move(backend_socket),
                    true
                };
            }

            const int errorcode = errno;

            if(errorcode == EINPROGRESS || errorcode == EINTR){
                return BackendConnectResult{
                    std::move(backend_socket),
                    false
                };
            }

            // Local resource or permission failures are not backend health failures.
            switch(errorcode){
                case EADDRNOTAVAIL:
                case ENOBUFS:
                case ENOMEM:
                case EACCES:
                case EPERM:
                    throw_system_error("connect", errorcode);
                default:
                    break;
            }

            return BackendConnectResult{Socket{}, false, errorcode};
        }

        int get_socket_error(int socket_fd){
            int socket_error = 0;
            socklen_t error_length = sizeof(socket_error);

            if(::getsockopt(
                socket_fd,
                SOL_SOCKET,
                SO_ERROR,
                &socket_error,
                &error_length
            ) == -1){
                throw_system_error("getsockopt(SO_ERROR)", errno);
            }

            return socket_error;
        }

        class Poller{
        private:
            Socket socket_;
            std::unordered_map<int, std::uint32_t> interests_;

        public:
            Poller() : socket_(::epoll_create1(EPOLL_CLOEXEC)){
                if(!socket_.valid()){
                    throw_system_error("epoll_create1", errno);
                }
            }

            int get() const{ return socket_.get(); }

            void update(int fd, std::uint32_t mask){
                const auto it = interests_.find(fd);

                if(mask == 0){
                    if(it != interests_.end()){
                        if(::epoll_ctl(get(), EPOLL_CTL_DEL, fd, nullptr) == -1){
                            throw_system_error("epoll_ctl(DEL)", errno);
                        }
                        interests_.erase(it);
                    }
                    return;
                }

                if(it != interests_.end() && it->second == mask){
                    return;
                }

                epoll_event event{};
                event.events = mask;
                event.data.fd = fd;
                const int operation = it == interests_.end() ? EPOLL_CTL_ADD : EPOLL_CTL_MOD;
                if(::epoll_ctl(get(), operation, fd, &event) == -1){
                    throw_system_error("epoll_ctl(ADD/MOD)", errno);
                }
                interests_[fd] = mask;
            }
        };

        std::uint32_t established_interest(const DirectionalBuffer& incoming, const DirectionalBuffer& outgoing){
            std::uint32_t mask = 0;
            if(!incoming.read_eof && !incoming.read_paused){
                mask |= EPOLLIN | EPOLLRDHUP;
            }
            if(outgoing.pending() != 0){
                mask |= EPOLLOUT;
            }
            return mask;
        }

        void refresh_interest(Poller& poller, const Connection& connection){
            poller.update(connection.client_socket.get(), established_interest(
                connection.client_to_backend, connection.backend_to_client
            ));
            poller.update(connection.backend_socket.get(), established_interest(
                connection.backend_to_client, connection.client_to_backend
            ));
        }

        bool fail_direction(
            DirectionalBuffer& buffer,
            int socket_fd,
            const char* operation,
            int errorcode
        ){
            buffer.errorcode = errorcode;

            std::cerr
                << operation
                << " failed for fd "
                << socket_fd
                << ": "
                << std::strerror(errorcode)
                << '\n';

            return false;
        }

        bool finish_direction(int destination_fd, DirectionalBuffer& buffer){
            if(buffer.errorcode != 0){
                return false;
            }

            if(!buffer.read_eof || buffer.pending() != 0 || buffer.write_shutdown){
                return true;
            }

            while(::shutdown(destination_fd, SHUT_WR) == -1){
                if(errno == EINTR){
                    continue;
                }

                return fail_direction(buffer, destination_fd, "shutdown", errno);
            }

            buffer.write_shutdown = true;
            return true;
        }

        bool read_direction(
            int source_fd,
            int destination_fd,
            DirectionalBuffer& buffer
        ){
            if(buffer.errorcode != 0){
                return false;
            }

            if(buffer.read_eof || buffer.read_paused){
                return true;
            }

            if(buffer.offset != 0){
                const std::size_t pending = buffer.pending();

                std::memmove(
                    buffer.data.data(),
                    buffer.data.data() + buffer.offset,
                    pending
                );

                buffer.size = pending;
                buffer.offset = 0;
            }

            while(true){
                if(buffer.pending() >= high_watermark){
                    buffer.read_paused = true;
                    return true;
                }

                const std::size_t available = std::min(
                    buffer_size,
                    high_watermark - buffer.size
                );

                const ssize_t received = ::recv(
                    source_fd,
                    buffer.data.data() + buffer.size,
                    available,
                    0
                );

                if(received > 0){

                    buffer.size += static_cast<std::size_t>(received);

                    continue;
                }

                if(received == 0){
                    buffer.read_eof = true;
                    return finish_direction(destination_fd, buffer);
                }

                if(errno == EINTR){
                    continue;
                }

                if(errno == EAGAIN || errno == EWOULDBLOCK){
                    return true;
                }

                return fail_direction(buffer, source_fd, "recv", errno);
            }
        }

        bool write_direction(
            int destination_fd,
            DirectionalBuffer& buffer
        ){
            if(buffer.errorcode != 0){
                return false;
            }

            // A notification may remain in the current batch after its filter is removed.
            if(buffer.pending() == 0){
                return finish_direction(destination_fd, buffer);
            }

            while(buffer.offset < buffer.size){
                const ssize_t sent = ::send(
                    destination_fd,
                    buffer.data.data() + buffer.offset,
                    buffer.size - buffer.offset,
                    0
                );

                if(sent > 0){
                    buffer.offset += static_cast<std::size_t>(sent);

                    if(buffer.read_paused &&
                        !buffer.read_eof &&
                        buffer.pending() <= low_watermark
                    ){
                        buffer.read_paused = false;
                    }

                    continue;
                }

                if(sent == -1){
                    if(errno == EINTR){
                        continue;
                    }

                    if(errno == EAGAIN || errno == EWOULDBLOCK){
                        // Keep the offset and write registration for the next event.
                        return true;
                    }

                    return fail_direction(buffer, destination_fd, "send", errno);
                }

                return fail_direction(buffer, destination_fd, "send (no progress)", EIO);
            }

            buffer.size = 0;
            buffer.offset = 0;


            return finish_direction(destination_fd, buffer);
        }

    }

    void block_epoll_shutdown_signals(){
        sigset_t signals;
        sigemptyset(&signals);
        sigaddset(&signals, SIGINT);
        sigaddset(&signals, SIGTERM);
        const int error = ::pthread_sigmask(SIG_BLOCK, &signals, nullptr);
        if(error != 0){
            throw_system_error("pthread_sigmask", error);
        }
    }

    void run_epoll_server(
        std::uint16_t port,
        const ConfigManager& config_manager
    ){
        const auto config = config_manager.current();

        if(!config){
            throw std::runtime_error("Cannot start proxy: no current configuration");
        }

        std::size_t next_candidate_index = 0;

        Socket listening_socket = create_listening_socket(port);

        set_nonblocking(listening_socket.get());

        Poller poller;
        sigset_t signals;
        sigemptyset(&signals);
        sigaddset(&signals, SIGINT);
        sigaddset(&signals, SIGTERM);
        Socket signal_socket{::signalfd(-1, &signals, SFD_NONBLOCK | SFD_CLOEXEC)};
        if(!signal_socket.valid()){
            throw_system_error("signalfd", errno);
        }
        poller.update(listening_socket.get(), EPOLLIN);
        poller.update(signal_socket.get(), EPOLLIN);

        std::unordered_map<int, std::unique_ptr<Connection>> connections;
        std::unordered_map<int, Connection*> fd_to_connection;

        std::vector<std::unique_ptr<Connection>> retired_connections;
        retired_connections.reserve(max_events);

        std::vector<Socket> retired_backend_sockets;

        bool draining = false;
        Clock::time_point drain_deadline{};

        const auto begin_draining = [&](){
            if(draining){
                return;
            }

            draining = true;
            drain_deadline = Clock::now() + drain_timeout;
            poller.update(listening_socket.get(), 0);

            std::cout
                << "Server draining "
                << connections.size()
                << " existing connections\n";
        };

        const auto observe_shutdown = [&](){
            signalfd_siginfo signal{};
            while(true){
                const auto result = ::read(signal_socket.get(), &signal, sizeof(signal));
                if(result == static_cast<ssize_t>(sizeof(signal))){
                    begin_draining();
                    continue;
                }
                if(result == -1 && errno == EINTR){
                    continue;
                }
                if(result == -1 && (errno == EAGAIN || errno == EWOULDBLOCK)){
                    break;
                }
                throw_system_error("read(signalfd)", result == -1 ? errno : EIO);
            }
        };

        const auto drain_expired = [&](){
            return draining && Clock::now() >= drain_deadline;
        };

        const auto retire_connection = [&](Connection& connection){
            const int client_fd = connection.client_socket.get();
            const int backend_fd = connection.backend_socket.get();

            poller.update(client_fd, 0);
            poller.update(backend_fd, 0);
            fd_to_connection.erase(client_fd);
            fd_to_connection.erase(backend_fd);

            auto connection_it = connections.find(client_fd);

            if(connection_it != connections.end()){
                retired_connections.push_back(std::move(connection_it->second));
                connections.erase(connection_it);
            }
        };

        const auto establish_connection = [&](Connection& connection){
            refresh_interest(poller, connection);

            connection.state = ConnectionState::established;
            set_backend_health(*connection.backend, true);

            std::cout
                << "Backend connected to "
                << connection.backend->address
                << ':'
                << connection.backend->port
                << " for client fd "
                << connection.client_socket.get()
                << '\n';
        };

        const auto report_connect_failure = [&](Connection& connection, int errorcode){
            std::cerr
                << "Backend connection failed for "
                << connection.backend->address
                << ':'
                << connection.backend->port
                << " (client fd "
                << connection.client_socket.get()
                << "): "
                << std::strerror(errorcode)
                << '\n';

            set_backend_health(*connection.backend, false);
        };

        const auto report_setup_error = [&](Connection& connection, const std::exception& error){
            std::cerr
                << "Backend setup error for client fd "
                << connection.client_socket.get()
                << ": "
                << error.what()
                << '\n';
        };

        const auto try_next_backend = [&](Connection& connection){
            if(connection.state != ConnectionState::connecting){
                return false;
            }

            try{
                while(connection.next_candidate < connection.candidates.size()){
                    observe_shutdown();

                    if(drain_expired()){
                        return false;
                    }

                    connection.backend = connection.candidates[connection.next_candidate++];
                    connection.connect_deadline = Clock::now() + connect_timeout;

                    BackendConnectResult result = start_backend_connect(*connection.backend);

                    if(result.errorcode != 0){
                        report_connect_failure(connection, result.errorcode);
                        continue;
                    }

                    connection.backend_socket = std::move(result.socket);
                    const int backend_fd = connection.backend_socket.get();
                    fd_to_connection.emplace(backend_fd, &connection);

                    if(result.connected_immediately){
                        establish_connection(connection);
                    }else{
                        poller.update(backend_fd, EPOLLOUT);

                        std::cout
                            << "Backend connection in progress to "
                            << connection.backend->address
                            << ':'
                            << connection.backend->port
                            << " for client fd "
                            << connection.client_socket.get()
                            << '\n';
                    }

                    return true;
                }

                std::cerr
                    << "All backend candidates exhausted for client fd "
                    << connection.client_socket.get()
                    << '\n';
            }catch(const std::exception& error){
                report_setup_error(connection, error);
            }

            return false;
        };

        const auto retry_backend = [&](Connection& connection, int errorcode){
            observe_shutdown();

            if(drain_expired()){
                return false;
            }

            if(connection.state != ConnectionState::connecting){
                return false;
            }

            try{
                const int backend_fd = connection.backend_socket.get();

                poller.update(backend_fd, 0);
                fd_to_connection.erase(backend_fd);
                retired_backend_sockets.push_back(std::move(connection.backend_socket));

                report_connect_failure(connection, errorcode);
            }catch(const std::exception& error){
                report_setup_error(connection, error);
                return false;
            }

            return try_next_backend(connection);
        };

        std::vector<epoll_event> events(max_events);

        std::cout
            << "epoll server listening on port: "
            << port
            << '\n';

        while(true){
            observe_shutdown();

            // No events from a previous batch will be inspected after this point.
            if(draining && listening_socket.valid()){
                listening_socket.reset();
            }

            if(draining && connections.empty()){
                std::cout << "All connections drained\n";
                break;
            }

            if(drain_expired()){
                std::cerr
                    << "Drain deadline reached; closing "
                    << connections.size()
                    << " remaining connections\n";
                break;
            }

            std::optional<Clock::time_point> earliest_deadline;

            if(draining){
                earliest_deadline = drain_deadline;
            }

            for(const auto& entry : connections){
                const Connection& connection = *entry.second;

                if(connection.state == ConnectionState::connecting &&
                    (!earliest_deadline || connection.connect_deadline < *earliest_deadline)
                ){
                    earliest_deadline = connection.connect_deadline;
                }
            }

            int timeout_ms = -1;
            if(earliest_deadline){
                const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(
                    std::max(*earliest_deadline - Clock::now(), Clock::duration::zero())
                ).count();
                timeout_ms = static_cast<int>(std::min<std::int64_t>(remaining, std::numeric_limits<int>::max()));
            }

            const int event_count = ::epoll_wait(poller.get(), events.data(), max_events, timeout_ms);

            if(event_count == -1){
                if(errno == EINTR){
                    continue;
                }

                throw_system_error("epoll_wait", errno);
            }

            for(int i = 0; i < event_count; i++){
                observe_shutdown();

                if(drain_expired()){
                    break;
                }

                const epoll_event& event = events[i];
                const int event_fd = event.data.fd;

                if(event_fd == signal_socket.get()){
                    observe_shutdown();
                    continue;
                }

                if(event_fd == listening_socket.get()){
                    if(draining){
                        continue;
                    }
                    if(event.events & (EPOLLERR | EPOLLHUP)){
                        const int error = get_socket_error(event_fd);
                        throw_system_error("epoll listener", error != 0 ? error : EIO);
                    }
                    if(!(event.events & EPOLLIN)){
                        continue;
                    }

                    for(int accepted = 0; accepted < max_events; accepted++){
                        observe_shutdown();

                        if(draining){
                            break;
                        }

                        sockaddr_in client_address{};

                        socklen_t client_address_length = sizeof(client_address);

                        const int client_fd =
                            ::accept(
                                listening_socket.get(),
                                reinterpret_cast<sockaddr*>(&client_address),
                                &client_address_length
                            );

                        if(client_fd == -1){
                            // Linux accept can report a pending network error for a queued client.
                            if(errno == ECONNABORTED || errno == EPROTO || errno == ENETDOWN ||
                               errno == ENOPROTOOPT || errno == EHOSTDOWN || errno == ENONET ||
                               errno == EHOSTUNREACH || errno == EOPNOTSUPP || errno == ENETUNREACH){
                                continue;
                            }
                            if(errno == EAGAIN || errno == EWOULDBLOCK){
                                break;
                            }

                            if(errno == EINTR){
                                continue;
                            }

                            throw_system_error("accept", errno);
                        }

                        Socket client_socket{client_fd};
                        observe_shutdown();

                        if(draining){
                            break;
                        }

                        std::unique_ptr<Connection> connection;

                        try{
                            set_nonblocking(client_socket.get());
                            disable_sigpipe(client_socket.get());
                            print_client_address(client_address);

                            connection = std::make_unique<Connection>();
                            connection->client_socket = std::move(client_socket);
                            connection->snapshot = config_manager.current_runtime();
                            connection->candidates = backend_candidates(
                                connection->snapshot->backends,
                                next_candidate_index
                            );
                        }catch(const std::exception& error){
                            std::cerr
                                << "Client setup error: "
                                << error.what()
                                << '\n';
                            continue;
                        }

                        observe_shutdown();

                        if(draining){
                            break;
                        }

                        Connection* connection_ptr = connection.get();
                        connections.emplace(client_fd, std::move(connection));
                        fd_to_connection.emplace(client_fd, connection_ptr);

                        if(!try_next_backend(*connection_ptr)){
                            retire_connection(*connection_ptr);
                        }
                    }

                }

                // Client or backend socket event.

                auto connection_it = fd_to_connection.find(event_fd);

                if(connection_it == fd_to_connection.end()){
                    continue;
                }

                Connection& connection = *connection_it->second;
                if(connection.state == ConnectionState::connecting){
                    if(event_fd != connection.backend_socket.get() || !(event.events & (EPOLLOUT | EPOLLERR | EPOLLHUP))){
                        continue;
                    }

                    try{
                        if(Clock::now() >= connection.connect_deadline){
                            if(!retry_backend(connection, ETIMEDOUT)){
                                retire_connection(connection);
                            }

                            continue;
                        }

                        const int connect_error = get_socket_error(connection.backend_socket.get());
                        const int effective_error = connect_error != 0 ? connect_error
                            : ((event.events & EPOLLHUP) ? ECONNRESET : 0);

                        if(effective_error != 0){
                            if(!retry_backend(connection, effective_error)){
                                retire_connection(connection);
                            }
                        }else{
                            establish_connection(connection);
                        }
                    }catch(const std::exception& error){
                        report_setup_error(connection, error);
                        retire_connection(connection);
                    }

                    continue;
                }

                const int client_fd = connection.client_socket.get();
                const int backend_fd = connection.backend_socket.get();
                const bool from_client = event_fd == client_fd;

                bool success = true;
                try{
                    // Socket errors are handled after connecting-state failover above.
                    if(event.events & EPOLLERR){
                        const int error = get_socket_error(event_fd);
                        if(error != 0){
                            std::cerr << "Socket error for fd " << event_fd << ": " << std::strerror(error) << '\n';
                            retire_connection(connection);
                            continue;
                        }
                    }

                    auto& incoming = from_client ? connection.client_to_backend : connection.backend_to_client;
                    auto& outgoing = from_client ? connection.backend_to_client : connection.client_to_backend;
                    const int peer_fd = from_client ? backend_fd : client_fd;

                    // Flags can coexist. Flush first so a paused opposite source can resume.
                    if(event.events & (EPOLLOUT | EPOLLHUP)){
                        success = write_direction(event_fd, outgoing);
                    }
                    if(success && (event.events & (EPOLLIN | EPOLLRDHUP | EPOLLHUP))){
                        // HUP/RDHUP may accompany unread bytes; only recv()==0 is EOF.
                        success = read_direction(event_fd, peer_fd, incoming);
                    }
                    if(success){
                        refresh_interest(poller, connection);
                    }
                }catch(const std::exception& error){
                    std::cerr << "Connection event error: " << error.what() << '\n';
                    success = false;
                }

                const bool finished =
                    connection.client_to_backend.finished() &&
                    connection.backend_to_client.finished();

                if(!success || finished){
                    retire_connection(connection);
                    continue;
                }

            }

            observe_shutdown();

            // Skip stale listener events throughout the batch before releasing its fd.
            if(draining && listening_socket.valid()){
                listening_socket.reset();
            }

            const auto now = Clock::now();
            std::vector<Connection*> expired_connections;

            for(const auto& entry : connections){
                Connection& connection = *entry.second;

                if(connection.state == ConnectionState::connecting && connection.connect_deadline <= now){
                    expired_connections.push_back(&connection);
                }
            }

            for(Connection* connection : expired_connections){
                observe_shutdown();

                if(drain_expired()){
                    break;
                }

                if(!retry_backend(*connection, ETIMEDOUT)){
                    retire_connection(*connection);
                }
            }

            // Keep retired fds open until no stale events from this batch remain.
            // Interests were removed before retirement; fds cannot be reused within this batch.
            retired_connections.clear();
            retired_backend_sockets.clear();
        }

        std::cout << "epoll server shutting down\n";

    }


}
