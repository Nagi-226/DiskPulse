cmake_minimum_required(VERSION 3.20)
project(diskpulse_qt_poc LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Qt6 REQUIRED COMPONENTS Widgets SerialPort Network)
find_package(Qt6WebSockets QUIET)

add_executable(diskpulse_qt_poc main.cpp)
target_link_libraries(diskpulse_qt_poc PRIVATE Qt6::Widgets Qt6::SerialPort Qt6::Network)
if(Qt6WebSockets_FOUND)
  target_link_libraries(diskpulse_qt_poc PRIVATE Qt6::WebSockets)
  target_compile_definitions(diskpulse_qt_poc PRIVATE DISKPULSE_POC_HAS_WEBSOCKETS)
else()
  message(WARNING "Qt6WebSockets not found; the WebSocket probe will report itself unavailable")
endif()
