cmake_minimum_required(VERSION 3.16)
project(EdgeFdcWarRoom LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include_directories(${CMAKE_SOURCE_DIR}/backend/include)

add_executable(edge_server
    backend/src/edge_server.cpp
    backend/src/fdc_engine.cpp
    backend/src/ws_http_server.cpp
)

add_executable(simulator
    backend/src/simulator.cpp
)

if (WIN32)
    target_link_libraries(edge_server PRIVATE ws2_32)
    target_link_libraries(simulator PRIVATE ws2_32)
endif()
