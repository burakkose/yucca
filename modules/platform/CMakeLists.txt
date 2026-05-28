yucca_add_module(
    NAME platform
    SOURCES
        src/backend.cpp
        src/focus_trace.cpp
    PUBLIC_HEADERS
        include/yucca/platform/backend.hpp
        include/yucca/platform/focus_trace.hpp
    LINK_LIBRARIES
        yucca::core
)
