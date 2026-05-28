yucca_add_module(
    NAME win32
    SOURCES
        src/backend.cpp
        src/command_pipe_server.cpp
        src/event_queue.cpp
        src/focus_overlay.cpp
        src/geometry.cpp
        src/hotkey.cpp
        src/keyboard_hook.cpp
        src/native_window.cpp
        src/string_utils.cpp
        src/tab_bar_overlay.cpp
        src/virtual_desktop.cpp
    PUBLIC_HEADERS
        include/yucca/win32/backend.hpp
    LINK_LIBRARIES
        yucca::ipc
        yucca::platform
)

target_compile_definitions(yucca_win32 PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_definitions(yucca_win32 PRIVATE WINVER=0x0A00 _WIN32_WINNT=0x0A00)

if(WIN32)
    target_link_libraries(yucca_win32 PRIVATE user32 dwmapi shell32 ole32 runtimeobject)
endif()
