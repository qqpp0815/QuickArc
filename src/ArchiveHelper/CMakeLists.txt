add_library(ArchiveHelperCore STATIC
    PathSanitizer.cpp
    MotwUtil.cpp
    UnRarFallback.cpp
    ZipTools.cpp
    SevenZipEngine.cpp
    NamedPipeServer.cpp
)

target_include_directories(ArchiveHelperCore PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/third_party
)

target_link_libraries(ArchiveHelperCore PUBLIC
    ole32
    oleaut32
    advapi32
)

add_executable(ArchiveHelper
    main.cpp
)

add_dependencies(ArchiveHelper QuickArcSfx)

target_link_libraries(ArchiveHelper PRIVATE
    ArchiveHelperCore
)

# Copy 7z.dll and QuickArcSfx.exe beside ArchiveHelper.exe
set(SEVENZIP_DLL "${CMAKE_SOURCE_DIR}/third_party/7zip-zstd/x64/7z.dll")
if(EXISTS "${SEVENZIP_DLL}")
    add_custom_command(TARGET ArchiveHelper POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${SEVENZIP_DLL}"
            "$<TARGET_FILE_DIR:ArchiveHelper>/7z.dll"
    )
endif()
add_custom_command(TARGET ArchiveHelper POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:QuickArcSfx>"
        "$<TARGET_FILE_DIR:ArchiveHelper>/QuickArcSfx.exe"
)
