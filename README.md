# C++ L4 Proxy

A layer-4 TCP proxy and load balancer written in C++23.

The project explores TCP socket programming, event-driven I/O,
backpressure, connection lifecycle management, performance, and
infrastructure tooling.

## Build and run locally

Build with CMake:

```bash
cmake -S . -B build
cmake --build build
```

Start the application control plane in one terminal:

```bash
./build/traffic_control_server
```

Start three backend servers in separate terminals:

```bash
./build/backend_server 9001
./build/backend_server 9002
./build/backend_server 9003
```

Start the event-driven proxy in another terminal:

```bash
# macOS
./build/proxy_kqueue

# Linux
./build/proxy_epoll
```

Connect to the proxy, type a message, and press Enter:

```bash
nc localhost 8080
```

## Run with Docker Compose

```bash
docker compose up --build -d
```

Connect using:

```bash
nc localhost 8080
```

Stop the deployment:

```bash
docker compose down
```

## Run on Kubernetes

The local deployment uses kind, Cloud Provider KIND, two proxy replicas,
and three backend replicas. The application control plane discovers
backend Pods using EndpointSlices.

See [k8s/README.md](k8s/README.md) for build and deployment commands.