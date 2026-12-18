FROM debian:bookworm-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential cmake ninja-build pkg-config libssl-dev \
    libprotobuf-dev protobuf-compiler libgrpc++-dev protobuf-compiler-grpc \
    python3 ca-certificates libcurl4-openssl-dev nlohmann-json3-dev && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY . .
RUN cmake -S . -B /build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DENABLE_KUBERNETES_DISCOVERY=ON \
    && cmake --build /build --target traffic_control_server -j 2

FROM debian:bookworm-slim AS runtime
RUN apt-get update && apt-get install -y --no-install-recommends \
    libgrpc++1.51 libprotobuf32 libcurl4 ca-certificates && rm -rf /var/lib/apt/lists/*
COPY --from=build /build/traffic_control_server /usr/local/bin/traffic_control_server
USER 65532:65532
EXPOSE 50051
STOPSIGNAL SIGTERM
ENTRYPOINT ["/usr/local/bin/traffic_control_server"]
