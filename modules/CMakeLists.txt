add_subdirectory(core)
add_subdirectory(config)
add_subdirectory(ipc)
add_subdirectory(platform)
add_subdirectory(runtime)

if(WIN32)
    add_subdirectory(win32)
endif()
