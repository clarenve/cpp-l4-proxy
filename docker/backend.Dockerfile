FROM debian:bookworm-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential cmake ninja-build pkg-config libssl-dev \
    libprotobuf-dev protobuf-compiler libgrpc++-dev protobuf-compiler-grpc \
    python3 ca-certificates && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY . .
RUN cmake -S . -B /build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF \
    && cmake --build /build --target backend_server -j 2

FROM debian:bookworm-slim AS runtime
RUN apt-get update && apt-get install -y --no-install-recommends \
    libgrpc++1.51 libprotobuf32 ca-certificates && rm -rf /var/lib/apt/lists/*
COPY --from=build /build/backend_server /usr/local/bin/backend_server
USER 65532:65532
EXPOSE 9001
STOPSIGNAL SIGTERM
ENTRYPOINT ["/usr/local/bin/backend_server"]
CMD ["9001"]
