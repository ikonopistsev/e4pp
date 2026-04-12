cmake_minimum_required(VERSION 3.20)

project(e4pp VERSION 0.3.0 LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

# ====================== Основная библиотека ======================

add_library(e4pp INTERFACE)
add_library(e4pp::event ALIAS e4pp)
add_library(E4PP::e4pp ALIAS e4pp)

set_target_properties(e4pp PROPERTIES
    EXPORT_NAME event
)

target_include_directories(e4pp INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

target_compile_features(e4pp INTERFACE cxx_std_20)

# ====================== Опции ======================

option(E4PP_BUILD_EXAMPLES "build examples" OFF)
option(E4PP_STATIC_LIBEVENT "build libevent as static" OFF)
option(E4PP_WITH_PRIVATE "build private examples" OFF)

# ====================== Примеры и зависимости ======================

if (E4PP_BUILD_EXAMPLES)
    add_subdirectory(ext/wslay)

    if (E4PP_STATIC_LIBEVENT)
        set(EVENT__LIBRARY_TYPE "STATIC" CACHE STRING "")
        set(EVENT__DISABLE_DEBUG_MODE ON CACHE BOOL "")
        set(EVENT__DISABLE_BENCHMARK ON CACHE BOOL "")
        set(EVENT__DISABLE_MBEDTLS ON CACHE BOOL "")
        set(EVENT__DISABLE_TESTS ON CACHE BOOL "")
        set(EVENT__DISABLE_SAMPLES ON CACHE BOOL "")
        set(EVENT__DISABLE_REGRESS ON CACHE BOOL "")
        set(EVENT__DOXYGEN OFF CACHE BOOL "")
        add_subdirectory(ext/libevent)
    endif()

    add_subdirectory(example)
endif()

# ====================== Установка и Package Config ======================

if (CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR OR PULSEMOU_WITH_BUNDLED_E4PP)

    install(TARGETS e4pp
        EXPORT e4ppTargets
        INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
        COMPONENT e4pp_Development
    )

    install(DIRECTORY include/e4pp/
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/e4pp
        COMPONENT e4pp_Development
    )

    configure_package_config_file(
        ${CMAKE_CURRENT_SOURCE_DIR}/e4pp-config.cmake.in
        ${CMAKE_CURRENT_BINARY_DIR}/e4pp-config.cmake
        INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/e4pp
    )

    write_basic_package_version_file(
        ${CMAKE_CURRENT_BINARY_DIR}/e4pp-config-version.cmake
        VERSION ${PROJECT_VERSION}
        COMPATIBILITY SameMajorVersion
    )

    install(FILES
        ${CMAKE_CURRENT_BINARY_DIR}/e4pp-config.cmake
        ${CMAKE_CURRENT_BINARY_DIR}/e4pp-config-version.cmake
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/e4pp
        COMPONENT e4pp_Development
    )

    install(EXPORT e4ppTargets
        FILE e4pp-targets.cmake
        NAMESPACE e4pp::
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/e4pp
        COMPONENT e4pp_Development
    )
endif()
