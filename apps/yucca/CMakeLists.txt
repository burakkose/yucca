add_executable(yucca_app main.cpp)
add_executable(yucca::app ALIAS yucca_app)

target_link_libraries(yucca_app PRIVATE yucca::runtime)
if(WIN32)
    target_link_libraries(yucca_app PRIVATE yucca::win32)
endif()
target_compile_definitions(
    yucca_app
    PRIVATE YUCCA_VERSION_STRING="${PROJECT_VERSION}"
)
yucca_apply_project_defaults(yucca_app)

set_target_properties(yucca_app PROPERTIES OUTPUT_NAME yucca)

install(
    TARGETS yucca_app
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
