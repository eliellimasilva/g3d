cmake_minimum_required(VERSION 3.20)
project(G3D VERSION 0.1.0 LANGUAGES CXX)

option(G3D_BUILD_TOOLS "Build G3D command-line tools" ON)
option(G3D_BUILD_TESTS "Build G3D tests" ON)

add_library(g3d STATIC src/model.cpp src/validate.cpp src/pool.cpp src/writer.cpp src/archive.cpp)
add_library(G3D::g3d ALIAS g3d)
target_include_directories(g3d PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_compile_features(g3d PUBLIC cxx_std_20)
set_target_properties(g3d PROPERTIES CXX_EXTENSIONS OFF)

if(G3D_BUILD_TOOLS)
    add_executable(g3d-tool tools/g3d_tool.cpp)
    target_link_libraries(g3d-tool PRIVATE G3D::g3d)
    add_executable(gltf2g3d tools/gltf2g3d.cpp)
    target_link_libraries(gltf2g3d PRIVATE G3D::g3d)
endif()

if(G3D_BUILD_TESTS)
    enable_testing()
    add_executable(g3d-tests tests/test_model.cpp)
    target_link_libraries(g3d-tests PRIVATE G3D::g3d)
    target_compile_definitions(g3d-tests PRIVATE
        G3D_SAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/samples"
        G3D_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    add_test(NAME g3d-smoke COMMAND g3d-tests)
    if(G3D_BUILD_TOOLS)
        add_test(NAME g3d-cli-valid
            COMMAND g3d-tool validate ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/valid_pool.g3d)
        add_test(NAME g3d-cli-invalid
            COMMAND g3d-tool validate ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/invalid_missing_scene.g3d)
        set_tests_properties(g3d-cli-invalid PROPERTIES WILL_FAIL TRUE)
        set(G3D_CLI_ARCHIVE "${CMAKE_CURRENT_BINARY_DIR}/cli_valid_pool.g3da")
        add_test(NAME g3d-cli-pack
            COMMAND g3d-tool pack ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/valid_pool.g3d
                    ${G3D_CLI_ARCHIVE} --digest)
        add_test(NAME g3d-cli-archive-validate
            COMMAND g3d-tool validate ${G3D_CLI_ARCHIVE})
        add_test(NAME g3d-cli-archive-inspect
            COMMAND g3d-tool inspect ${G3D_CLI_ARCHIVE})
        add_test(NAME g3d-cli-archive-cleanup
            COMMAND ${CMAKE_COMMAND} -E rm -f ${G3D_CLI_ARCHIVE})
        set_tests_properties(g3d-cli-pack PROPERTIES FIXTURES_SETUP g3d_cli_archive)
        set_tests_properties(g3d-cli-archive-validate g3d-cli-archive-inspect
            PROPERTIES FIXTURES_REQUIRED g3d_cli_archive)
        set_tests_properties(g3d-cli-archive-cleanup PROPERTIES FIXTURES_CLEANUP g3d_cli_archive)
    endif()
endif()

include(GNUInstallDirs)
install(TARGETS g3d EXPORT G3DTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
if(G3D_BUILD_TOOLS)
    install(TARGETS g3d-tool RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
