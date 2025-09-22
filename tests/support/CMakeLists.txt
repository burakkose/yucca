add_library(yucca_test_support STATIC src/layout_snapshot.cpp)
add_library(yucca::test_support ALIAS yucca_test_support)

target_include_directories(
    yucca_test_support
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_link_libraries(
    yucca_test_support
    PUBLIC
        yucca::core
        yucca::platform
        yucca::runtime
)

yucca_apply_project_defaults(yucca_test_support)
