yucca_add_module(
    NAME platform
    SOURCES
        src/backend.cpp
    PUBLIC_HEADERS
        include/yucca/platform/backend.hpp
    LINK_LIBRARIES
        yucca::core
)
