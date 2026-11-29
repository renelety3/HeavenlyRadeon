cmake_minimum_required(VERSION 3.24)
project(heavenlyradeon
    VERSION 0.1.0
    DESCRIPTION "HeavenlyRadeon: Radeon 610M Linux->macOS26 Vulkan driver"
    LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(heavenlyradeon_info tools/r610m_info.cpp)
target_compile_definitions(heavenlyradeon_info PRIVATE
    HEAVENLY_PCI_VENDOR=0x1002
    HEAVENLY_PCI_DEVICE=0x1681
)
