yucca_add_module(
    NAME config
    SOURCES
        src/config.cpp
    PUBLIC_HEADERS
        include/yucca/config/config.hpp
    LINK_LIBRARIES
        yucca::core
)
