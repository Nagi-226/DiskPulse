cmake_minimum_required(VERSION 3.20)
project(diskpulse_qt_app LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

find_package(Qt6 REQUIRED COMPONENTS Widgets Network Svg)

add_executable(diskpulse_qt_app
  main.cpp
  core/desk_api_client.cpp
  core/event_poller.cpp
  core/sidecar_manager.cpp
  ui/theme.cpp
  ui/main_window.cpp
  ui/drive_ring_widget.cpp
  ui/treemap_widget.cpp
  ui/directory_table_page.cpp
  ui/cleanup_page.cpp
  ui/task_page.cpp
  ui/board_page.cpp
  ui/rule_page.cpp
  ui/errortext.h
  resources/theme.qrc
)
target_include_directories(diskpulse_qt_app PRIVATE core ui)
target_link_libraries(diskpulse_qt_app PRIVATE Qt6::Widgets Qt6::Network Qt6::Svg)

# Windows GUI 子系统：双击启动时不再弹黑色控制台窗口。
# MinGW 下等价于 -mwindows，MSVC 下等价于 /SUBSYSTEM:WINDOWS。
set_target_properties(diskpulse_qt_app PROPERTIES WIN32_EXECUTABLE TRUE)
