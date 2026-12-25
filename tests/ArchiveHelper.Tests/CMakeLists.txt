add_executable(ArchiveHelperTests
    main.cpp
)

target_link_libraries(ArchiveHelperTests PRIVATE
    ArchiveHelperCore
)

add_test(NAME ArchiveHelperTests COMMAND ArchiveHelperTests)

set(SEVENZIP_DLL "${CMAKE_SOURCE_DIR}/third_party/7zip-zstd/x64/7z.dll")
if(EXISTS "${SEVENZIP_DLL}")
    add_custom_command(TARGET ArchiveHelperTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${SEVENZIP_DLL}"
            "$<TARGET_FILE_DIR:ArchiveHelperTests>/7z.dll"
    )
endif()
