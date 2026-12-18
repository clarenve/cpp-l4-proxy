FROM debian:bookworm-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential cmake ninja-build pkg-config libssl-dev \
    libprotobuf-dev protobuf-compiler libgrpc++-dev protobuf-compiler-grpc \
    python3 ca-certificates && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY . .
RUN cmake -S . -B /build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON \
    && cmake --build /build -j 2

FROM build AS test
CMD ["ctest", "--test-dir", "/build", "--output-on-failure"]

FROM debian:bookworm-slim AS runtime
RUN apt-get update && apt-get install -y --no-install-recommends \
    libgrpc++1.51 libprotobuf32 ca-certificates && rm -rf /var/lib/apt/lists/*
COPY --from=build /build/proxy_epoll /usr/local/bin/proxy_epoll
USER 65532:65532
EXPOSE 8080
STOPSIGNAL SIGTERM
ENTRYPOINT ["/usr/local/bin/proxy_epoll"]
