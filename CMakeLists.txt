cmake_minimum_required(VERSION 3.20)
project(QuickArcNative LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    add_compile_options(/utf-8 /W4 /EHsc /permissive-)
    add_compile_options("$<$<CONFIG:Release>:/O2>" "$<$<CONFIG:Release>:/Oi>" "$<$<CONFIG:Release>:/Ot>" "$<$<CONFIG:Release>:/Gw>")
    add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "Embedded")
endif()

include(CTest)

add_subdirectory(src/SfxStub)
add_subdirectory(src/ArchiveHelper)
add_subdirectory(src/ShellExt)

if(BUILD_TESTING)
    add_subdirectory(tests/ArchiveHelper.Tests)
    add_subdirectory(tests/ShellExt.Tests)
endif()
