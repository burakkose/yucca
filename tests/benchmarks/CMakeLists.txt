add_executable(yucca_interaction_benchmarks interaction_benchmarks.cpp)
add_executable(yucca::interaction_benchmarks ALIAS yucca_interaction_benchmarks)

target_link_libraries(
    yucca_interaction_benchmarks
    PRIVATE
        yucca::core
        yucca::runtime
)
if(WIN32)
    target_link_libraries(yucca_interaction_benchmarks PRIVATE psapi)
endif()
yucca_apply_project_defaults(yucca_interaction_benchmarks)
