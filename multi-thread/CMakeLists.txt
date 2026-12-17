add_test_app(thd_unit
    ripple_thd_unit.cpp
    ripple_thd_bar2d.cpp
    ripple_thd_loops.cpp
    qurt_thd_rt.cpp
    ../main.sample.cpp
)

target_compile_options(thd_unit PRIVATE -fenable-ripple -Wno-vla-cxx-extension)
target_include_directories(thd_unit PRIVATE ${RIPPLE_TEST_SUITE_INCLUDE_DIR})
target_link_libraries(thd_unit PRIVATE ripple_thd_qurt)
