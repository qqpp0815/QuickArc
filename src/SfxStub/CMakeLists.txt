add_library(SfxCore STATIC
    SfxExtractor.cpp
    ${CMAKE_SOURCE_DIR}/src/ArchiveHelper/PathSanitizer.cpp
)

target_include_directories(SfxCore PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/src/ArchiveHelper
    ${CMAKE_SOURCE_DIR}/third_party
)

target_link_libraries(SfxCore PUBLIC
    advapi32
)

add_executable(QuickArcSfx WIN32
    main.cpp
)

target_link_libraries(QuickArcSfx PRIVATE
    SfxCore
    comctl32
    shell32
    ole32
    shlwapi
    user32
    gdi32
    advapi32
)
