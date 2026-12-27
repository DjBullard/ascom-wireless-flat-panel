cmake_minimum_required(VERSION 3.16)
project(indi_darkskygeek_flatpanel LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

include(GNUInstallDirs)

find_package(PkgConfig REQUIRED)
pkg_check_modules(INDI REQUIRED IMPORTED_TARGET libindi)
pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-2.0)
find_library(INDIDRIVER_LIBRARY NAMES indidriver REQUIRED)

add_executable(indi_darkskygeek_flatpanel
    darkskygeek_flatpanel.cpp
    bluez_gatt.cpp
    flatpanel_state.cpp
)

target_include_directories(indi_darkskygeek_flatpanel PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

target_link_libraries(indi_darkskygeek_flatpanel
    PRIVATE
        PkgConfig::INDI
        PkgConfig::GIO
        ${INDIDRIVER_LIBRARY}
)

target_compile_options(indi_darkskygeek_flatpanel PRIVATE -Wall -Wextra)

install(TARGETS indi_darkskygeek_flatpanel
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

include(CTest)
if(BUILD_TESTING)
    add_executable(test_flatpanel_state
        tests/test_flatpanel_state.cpp
        flatpanel_state.cpp
    )
    target_include_directories(test_flatpanel_state PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(test_flatpanel_state PRIVATE -Wall -Wextra)
    add_test(NAME flatpanel_state COMMAND test_flatpanel_state)
endif()
