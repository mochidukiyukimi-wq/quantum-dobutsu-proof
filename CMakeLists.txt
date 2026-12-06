cmake_minimum_required(VERSION 3.20)
project(quantum_dobutsu_proof LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(QUANTUM_ENABLE_NATIVE_ARCH "Enable -march=native on GCC/Clang" ON)

add_library(quantum_core STATIC src/board.cpp)
target_include_directories(quantum_core PUBLIC include)

if(MSVC)
    target_compile_options(quantum_core PRIVATE /W4 /permissive- /EHsc)
else()
    target_compile_options(quantum_core PRIVATE -Wall -Wextra -Wpedantic)
    if(QUANTUM_ENABLE_NATIVE_ARCH)
        target_compile_options(quantum_core PUBLIC -march=native)
    endif()
endif()

foreach(verifier IN ITEMS verify_capture_proof verify_try_proof verify_lower_proof)
    add_executable(${verifier} apps/${verifier}.cpp)
    target_link_libraries(${verifier} PRIVATE quantum_core)
    if(NOT MSVC)
        target_compile_options(${verifier} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endforeach()

if(UNIX)
    find_package(Threads REQUIRED)

    foreach(target IN ITEMS
        pair_table
        prove_opening
        verify_opening
        export_capture_proof
        pair_table_try
        prove_try_opening
        export_try_proof
        resolved_exact_dtm
        pair_table_dtm
        prove_exact_bounds
        export_optimal_proof)
        add_executable(${target} apps/${target}.cpp)
        target_link_libraries(${target} PRIVATE quantum_core Threads::Threads ${CMAKE_DL_LIBS})
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endforeach()
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(core_tests tests/core_tests.cpp)
    target_link_libraries(core_tests PRIVATE quantum_core)
    if(NOT MSVC)
        target_compile_options(core_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME core_tests COMMAND core_tests)
endif()
