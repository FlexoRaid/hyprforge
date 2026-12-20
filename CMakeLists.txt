cmake_minimum_required(VERSION 3.21)

project(HyprForge VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Qt6 REQUIRED COMPONENTS Widgets WebEngineWidgets WebChannel)

qt_add_executable(hyprforge
    src/main.cpp
    resources.qrc
)

target_link_libraries(hyprforge PRIVATE
    Qt6::Widgets
    Qt6::WebEngineWidgets
    Qt6::WebChannel
)

include(GNUInstallDirs)
install(TARGETS hyprforge RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
