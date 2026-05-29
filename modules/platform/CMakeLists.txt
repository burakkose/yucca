yucca_add_module(
    NAME platform
    SOURCES
        src/backend.cpp
        src/logging.cpp
    PUBLIC_HEADERS
        include/yucca/platform/backend.hpp
        include/yucca/platform/logging.hpp
    LINK_LIBRARIES
        yucca::core
)

# Compile-time gate for the yucca::logging diagnostic logger. The macro
# is PUBLIC so every consumer of yucca_platform observes the same value
# (the header expands log() differently based on it). Default ON
# preserves the debug workflow; disable via `-DYUCCA_ENABLE_LOGGING=OFF`
# to collapse every log() call to an empty constexpr the optimiser
# deletes entirely and drop the sink code from the binary.
if(YUCCA_ENABLE_LOGGING)
    target_compile_definitions(yucca_platform PUBLIC YUCCA_LOGGING=1)
else()
    target_compile_definitions(yucca_platform PUBLIC YUCCA_LOGGING=0)
endif()
