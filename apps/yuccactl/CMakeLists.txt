add_executable(yuccactl_app main.cpp)
add_executable(yucca::yuccactl ALIAS yuccactl_app)

target_link_libraries(yuccactl_app PRIVATE yucca::core yucca::ipc)
target_compile_definitions(
    yuccactl_app
    PRIVATE YUCCA_VERSION_STRING="${PROJECT_VERSION}"
)
yucca_apply_project_defaults(yuccactl_app)

set_target_properties(yuccactl_app PROPERTIES OUTPUT_NAME yuccactl)

install(
    TARGETS yuccactl_app
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
