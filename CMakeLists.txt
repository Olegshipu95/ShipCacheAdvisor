cmake_minimum_required(VERSION 3.20)
project(ShipCacheAdvisor LANGUAGES CXX)

find_package(LLVM REQUIRED CONFIG)
message(STATUS "Using LLVM ${LLVM_PACKAGE_VERSION} from ${LLVM_DIR}")
add_executable(ship-cache-advisor src/main.cpp src/dwarf_reader.cpp src/layout.cpp src/report.cpp)
target_compile_features(ship-cache-advisor PRIVATE cxx_std_20)
target_include_directories(ship-cache-advisor SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
llvm_map_components_to_libnames(llvm_libs DebugInfoDWARF Object Support)
target_link_libraries(ship-cache-advisor PRIVATE ${llvm_libs})
if(NOT LLVM_ENABLE_RTTI)
    target_compile_options(ship-cache-advisor PRIVATE -fno-rtti)
endif()

include(CTest)
if(BUILD_TESTING)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_executable(check-bits tests/check_bits.cpp src/layout.cpp)
    target_compile_features(check-bits PRIVATE cxx_std_20)
    target_include_directories(check-bits PRIVATE src)
    add_test(NAME bit-ranges COMMAND check-bits)
    add_test(NAME layout COMMAND Python3::Interpreter
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_layout.py
        --advisor $<TARGET_FILE:ship-cache-advisor> --compiler ${CMAKE_CXX_COMPILER})

    if(NOT CMAKE_CROSSCOMPILING AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
        add_test(NAME permutations COMMAND Python3::Interpreter
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_permutations.py
            --advisor $<TARGET_FILE:ship-cache-advisor> --compiler ${CMAKE_CXX_COMPILER})
    endif()

    set(CPPTRADER_EXPERIMENT "${CMAKE_CURRENT_SOURCE_DIR}/../ShipMEM/CppTrader/temp/order-layout-01"
        CACHE PATH "Directory with baseline and reorder CppTrader builds")
    set(benchmark cpptrader-performance-market_manager)
    find_program(GDB_EXECUTABLE gdb)
    if(GDB_EXECUTABLE AND EXISTS "${CPPTRADER_EXPERIMENT}/baseline/${benchmark}"
                      AND EXISTS "${CPPTRADER_EXPERIMENT}/reorder/${benchmark}")
        add_test(NAME cpptrader COMMAND Python3::Interpreter
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_cpptrader.py
            --advisor $<TARGET_FILE:ship-cache-advisor>
            --gdb ${GDB_EXECUTABLE}
            --baseline ${CPPTRADER_EXPERIMENT}/baseline/${benchmark}
            --reorder ${CPPTRADER_EXPERIMENT}/reorder/${benchmark})
    endif()
endif()
