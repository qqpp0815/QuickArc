add_executable(ShellExtTests
    main.cpp
)

target_link_libraries(ShellExtTests PRIVATE
    ShellExtCore
    shell32
    ole32
)

add_test(NAME ShellExtTests COMMAND ShellExtTests)
