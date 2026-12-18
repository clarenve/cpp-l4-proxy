cmake_minimum_required(VERSION 3.25)

project(
    cpp_l4_proxy
    VERSION 0.1.0
    LANGUAGES CXX
)

# ---------------------------------------------------------------------------
# Dependencies
# ---------------------------------------------------------------------------

option(protobuf_MODULE_COMPATIBLE TRUE)

if(APPLE)
    set(
        OPENSSL_ROOT_DIR
        "/opt/homebrew/opt/openssl@4"
        CACHE PATH
        "OpenSSL root directory"
    )
endif()

find_package(OpenSSL REQUIRED)
find_package(Threads REQUIRED)
find_package(Protobuf CONFIG QUIET)
if(NOT Protobuf_FOUND)
    find_package(Protobuf REQUIRED)
endif()
find_package(gRPC CONFIG REQUIRED)
option(ENABLE_KUBERNETES_DISCOVERY "Build Kubernetes EndpointSlice discovery" OFF)
if(ENABLE_KUBERNETES_DISCOVERY)
    find_package(CURL REQUIRED)
    find_package(nlohmann_json CONFIG REQUIRED)
endif()

# ---------------------------------------------------------------------------
# Protocol Buffers / gRPC
# ---------------------------------------------------------------------------

set(PROTO_FILE
    ${PROJECT_SOURCE_DIR}/proto/traffic_control.proto
)

set(PROTO_GENERATED_DIR
    ${CMAKE_CURRENT_BINARY_DIR}/generated
)

file(MAKE_DIRECTORY
    ${PROTO_GENERATED_DIR}
)

add_library(traffic_proto OBJECT
    ${PROTO_FILE}
)

target_link_libraries(
    traffic_proto
    PUBLIC
        protobuf::libprotobuf
        gRPC::grpc++
)

target_include_directories(
    traffic_proto
    PUBLIC
        ${PROTO_GENERATED_DIR}
)

protobuf_generate(
    TARGET traffic_proto
    APPEND_PATH
    IMPORT_DIRS
        ${PROJECT_SOURCE_DIR}/proto
    PROTOC_OUT_DIR
        ${PROTO_GENERATED_DIR}
)

protobuf_generate(
    TARGET traffic_proto
    APPEND_PATH
    LANGUAGE grpc
    GENERATE_EXTENSIONS
        .grpc.pb.h
        .grpc.pb.cc
    PLUGIN
        "protoc-gen-grpc=$<TARGET_FILE:gRPC::grpc_cpp_plugin>"
    IMPORT_DIRS
        ${PROJECT_SOURCE_DIR}/proto
    PROTOC_OUT_DIR
        ${PROTO_GENERATED_DIR}
)

# ---------------------------------------------------------------------------
# Control plane server
# ---------------------------------------------------------------------------

add_executable(traffic_control_server
    control-plane/src/main.cpp
    control-plane/src/control_plane_server.cpp
)
if(ENABLE_KUBERNETES_DISCOVERY)
    target_sources(traffic_control_server PRIVATE control-plane/src/kubernetes_discovery.cpp)
    target_compile_definitions(traffic_control_server PRIVATE ENABLE_KUBERNETES_DISCOVERY)
    target_link_libraries(traffic_control_server PRIVATE CURL::libcurl nlohmann_json::nlohmann_json)
endif()

target_include_directories(
    traffic_control_server
    PRIVATE
        ${PROJECT_SOURCE_DIR}/control-plane/include
)

target_link_libraries(
    traffic_control_server
    PRIVATE
        traffic_proto
        gRPC::grpc++
        protobuf::libprotobuf
)

# ---------------------------------------------------------------------------
# Control plane client
# ---------------------------------------------------------------------------

add_executable(traffic_control_client
    src/control_plane/client_main.cpp
    src/config/config_manager.cpp
    src/backend.cpp
    src/socket.cpp
    src/shutdown.cpp
    src/control_plane/control_plane_client.cpp
)

target_include_directories(
    traffic_control_client
    PRIVATE
        ${PROJECT_SOURCE_DIR}/include
)

target_link_libraries(
    traffic_control_client
    PRIVATE
        traffic_proto
        gRPC::grpc++
        protobuf::libprotobuf
)

# ---------------------------------------------------------------------------
# Data plane
# ---------------------------------------------------------------------------

add_executable(proxy
    src/main.cpp
    src/socket.cpp
    src/shutdown.cpp
    src/backend.cpp
    src/proxy.cpp
    src/server.cpp
)

if(APPLE)
    set(EVENT_PROXY proxy_kqueue)
    set(EVENT_PROXY_SOURCES src/kqueue_main.cpp src/kqueue_server.cpp)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(EVENT_PROXY proxy_epoll)
    set(EVENT_PROXY_SOURCES src/epoll_main.cpp src/epoll_server.cpp)
else()
    message(FATAL_ERROR "Supported platforms are macOS (kqueue) and Linux (epoll)")
endif()

add_executable(${EVENT_PROXY}
    src/backend.cpp
    ${EVENT_PROXY_SOURCES}
    src/socket.cpp
    src/shutdown.cpp
    src/control_plane/control_plane_client.cpp
    src/config/config_manager.cpp
)

target_link_libraries(
    ${EVENT_PROXY}
    PRIVATE
        traffic_proto
        gRPC::grpc++
        protobuf::libprotobuf
)

# ---------------------------------------------------------------------------
# Tools
# ---------------------------------------------------------------------------

add_executable(backend_server
    src/backend_main.cpp
    src/socket.cpp
)

add_executable(load_generator
    src/load_generator.cpp
    src/socket.cpp
)

# ---------------------------------------------------------------------------
# Include directories
# ---------------------------------------------------------------------------

target_include_directories(
    proxy
    PRIVATE
        ${PROJECT_SOURCE_DIR}/include
)

target_include_directories(
    ${EVENT_PROXY}
    PRIVATE
        ${PROJECT_SOURCE_DIR}/include
)

# ---------------------------------------------------------------------------
# C++ standard
# ---------------------------------------------------------------------------

target_compile_features(
    traffic_proto
    PUBLIC
        cxx_std_23
)

target_compile_features(
    traffic_control_server
    PRIVATE
        cxx_std_23
)

target_compile_features(
    traffic_control_client
    PRIVATE
        cxx_std_23
)

target_compile_features(
    proxy
    PRIVATE
        cxx_std_23
)

target_compile_features(
    ${EVENT_PROXY}
    PRIVATE
        cxx_std_23
)

target_compile_features(
    backend_server
    PRIVATE
        cxx_std_23
)

target_compile_features(
    load_generator
    PRIVATE
        cxx_std_23
)

# ---------------------------------------------------------------------------
# Disable compiler-specific C++ extensions
# ---------------------------------------------------------------------------

set_target_properties(
    traffic_control_server
    traffic_control_client
    proxy
    ${EVENT_PROXY}
    backend_server
    load_generator
    PROPERTIES
        CXX_EXTENSIONS OFF
)

# ---------------------------------------------------------------------------
# Compiler warnings
# ---------------------------------------------------------------------------

if(CMAKE_CXX_COMPILER_ID MATCHES "AppleClang|Clang|GNU")
    target_compile_options(
        traffic_control_server
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )

    target_compile_options(
        traffic_control_client
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )

    target_compile_options(
        proxy
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )

    target_compile_options(
        ${EVENT_PROXY}
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )

    target_compile_options(
        backend_server
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )

    target_compile_options(
        load_generator
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )
endif()
# ---------------------------------------------------------------------------
# Live configuration tests
# ---------------------------------------------------------------------------

include(CTest)

if(BUILD_TESTING)
    add_executable(config_manager_test
        tests/config_manager_test.cpp
        src/config/config_manager.cpp
        src/control_plane/control_plane_client.cpp
        src/backend.cpp
        src/socket.cpp
        src/shutdown.cpp
        control-plane/src/control_plane_server.cpp
    )

    add_executable(watch_config_test_server
        tests/watch_config_server.cpp
        control-plane/src/control_plane_server.cpp
    )

    foreach(test_target config_manager_test watch_config_test_server)
        target_include_directories(${test_target} PRIVATE include control-plane/include)
        target_link_libraries(${test_target} PRIVATE traffic_proto)
        target_compile_features(${test_target} PRIVATE cxx_std_23)
        set_target_properties(${test_target} PROPERTIES CXX_EXTENSIONS OFF)
        if(CMAKE_CXX_COMPILER_ID MATCHES "AppleClang|Clang|GNU")
            target_compile_options(${test_target} PRIVATE -Wall -Wextra -Wpedantic)
        endif()
    endforeach()

    add_test(NAME config_manager COMMAND config_manager_test)
    set_tests_properties(config_manager PROPERTIES TIMEOUT 20)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    add_test(NAME watch_config_integration
        COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/watch_config_integration.py
            $<TARGET_FILE:${EVENT_PROXY}> $<TARGET_FILE:watch_config_test_server>
    )
    set_tests_properties(watch_config_integration PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
endif()

foreach(thread_target traffic_control_server traffic_control_client proxy ${EVENT_PROXY} backend_server load_generator)
    target_link_libraries(${thread_target} PRIVATE Threads::Threads)
    target_include_directories(${thread_target} PRIVATE ${PROJECT_SOURCE_DIR}/include)
endforeach()

if(BUILD_TESTING)
    target_link_libraries(config_manager_test PRIVATE Threads::Threads)
    target_link_libraries(watch_config_test_server PRIVATE Threads::Threads)
endif()

if(BUILD_TESTING AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_test(NAME epoll_lifecycle
        COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/epoll_lifecycle_test.py
            $<TARGET_FILE:proxy_epoll> $<TARGET_FILE:traffic_control_server>
    )
    set_tests_properties(epoll_lifecycle PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)
endif()
