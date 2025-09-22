add_executable(
    yucca_core_tests
    classification_tests.cpp
    command_tests.cpp
    config_tests.cpp
    layout_internal_tests.cpp
    layout_tests.cpp
    random_sequence_tests.cpp
    runtime_tests.cpp
    test_main.cpp
    tree_snapshot_tests.cpp
)

target_link_libraries(
    yucca_core_tests
    PRIVATE
        yucca::core
        yucca::runtime
        yucca::test_support
)
yucca_apply_project_defaults(yucca_core_tests)

target_include_directories(yucca_core_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")

add_test(NAME yucca.core.tests COMMAND yucca_core_tests)
