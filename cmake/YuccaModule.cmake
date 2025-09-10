include_guard(GLOBAL)

include(CMakeParseArguments)

function(yucca_add_module)
    set(options)
    set(oneValueArgs NAME)
    set(multiValueArgs SOURCES PUBLIC_HEADERS LINK_LIBRARIES)

    cmake_parse_arguments(
        YUCCA_MODULE
        "${options}"
        "${oneValueArgs}"
        "${multiValueArgs}"
        ${ARGN}
    )

    if(NOT YUCCA_MODULE_NAME)
        message(FATAL_ERROR "yucca_add_module requires NAME")
    endif()

    if(NOT YUCCA_MODULE_PUBLIC_HEADERS)
        message(FATAL_ERROR "yucca_add_module requires PUBLIC_HEADERS")
    endif()

    set(yucca_module_target "yucca_${YUCCA_MODULE_NAME}")

    # Header-only modules (no SOURCES) compile to an INTERFACE library;
    # everything else gets a STATIC library that the project's
    # `yucca_apply_project_defaults` macro can decorate with warnings,
    # sanitizers, etc.
    if(YUCCA_MODULE_SOURCES)
        add_library(${yucca_module_target} STATIC)
        add_library(yucca::${YUCCA_MODULE_NAME} ALIAS ${yucca_module_target})

        target_sources(
            ${yucca_module_target}
            PRIVATE
                ${YUCCA_MODULE_SOURCES}
            PUBLIC
                FILE_SET HEADERS
                BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/include"
                FILES ${YUCCA_MODULE_PUBLIC_HEADERS}
        )

        target_include_directories(
            ${yucca_module_target}
            PUBLIC
                "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
                "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
        )

        if(YUCCA_MODULE_LINK_LIBRARIES)
            target_link_libraries(
                ${yucca_module_target}
                PUBLIC
                    ${YUCCA_MODULE_LINK_LIBRARIES}
            )
        endif()

        yucca_apply_project_defaults(${yucca_module_target})
    else()
        add_library(${yucca_module_target} INTERFACE)
        add_library(yucca::${YUCCA_MODULE_NAME} ALIAS ${yucca_module_target})

        target_sources(
            ${yucca_module_target}
            INTERFACE
                FILE_SET HEADERS
                BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/include"
                FILES ${YUCCA_MODULE_PUBLIC_HEADERS}
        )

        target_include_directories(
            ${yucca_module_target}
            INTERFACE
                "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
                "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
        )

        if(YUCCA_MODULE_LINK_LIBRARIES)
            target_link_libraries(
                ${yucca_module_target}
                INTERFACE
                    ${YUCCA_MODULE_LINK_LIBRARIES}
            )
        endif()
    endif()

    install(
        TARGETS ${yucca_module_target}
        EXPORT yuccaTargets
        FILE_SET HEADERS DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    )
endfunction()

