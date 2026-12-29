add_executable(vortex-codegen
    main.cpp
    parser.cpp
    cpp_generator.cpp
)

target_include_directories(vortex-codegen PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(vortex-codegen PRIVATE cxx_std_23)
vortex_apply_warnings(vortex-codegen)

if(VORTEX_BUILD_TESTS)
    add_test(
        NAME vortex_codegen_order
        COMMAND vortex-codegen --lang=cpp --out=${CMAKE_CURRENT_BINARY_DIR}
                ${CMAKE_CURRENT_SOURCE_DIR}/test_order.proto
    )
endif()
