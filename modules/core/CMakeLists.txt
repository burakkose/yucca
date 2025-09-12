yucca_add_module(
    NAME core
    SOURCES
        src/classification.cpp
        src/command.cpp
        src/layout.cpp
        src/layout_commands.cpp
        src/layout_invariants.cpp
        src/layout_movement.cpp
        src/layout_placement.cpp
        src/layout_resize.cpp
        src/layout_tree.cpp
        src/layout_window_state.cpp
        src/layout_workspace.cpp
    PUBLIC_HEADERS
        include/yucca/core/classification.hpp
        include/yucca/core/command.hpp
        include/yucca/core/effect.hpp
        include/yucca/core/error.hpp
        include/yucca/core/event.hpp
        include/yucca/core/layout.hpp
        include/yucca/core/types.hpp
)

