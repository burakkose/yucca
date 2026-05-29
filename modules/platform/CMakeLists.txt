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

# Compile-time gate for the focus_trace diagnostic logger. The macro is
# PUBLIC so every consumer of yucca_platform observes the same value
# (header expands the YUCCA_TRACE / YUCCA_TRACEF macros differently
# based on it). Default ON preserves the debug workflow; disable via
# `-DYUCCA_ENABLE_FOCUS_TRACE=OFF` to make trace sites a true zero-cost
# discarded-void expression and drop the sink code from the binary.
if(YUCCA_ENABLE_FOCUS_TRACE)
    target_compile_definitions(yucca_platform PUBLIC YUCCA_FOCUS_TRACE=1)
else()
    target_compile_definitions(yucca_platform PUBLIC YUCCA_FOCUS_TRACE=0)
endif()
