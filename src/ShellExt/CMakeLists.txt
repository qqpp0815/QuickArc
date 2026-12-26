add_library(ShellExtCore STATIC
    ShellExtCore.cpp
)

target_include_directories(ShellExtCore PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

add_library(QuickArcShellExt SHARED
    ClassicContextMenu.cpp
    ExplorerCommand.cpp
    dllmain.cpp
    QuickArcShellExt.def
    QuickArcIcons.rc
)

target_link_libraries(QuickArcShellExt PRIVATE
    ShellExtCore
    shell32
    ole32
    oleaut32
    shlwapi
    advapi32
    uuid
)
