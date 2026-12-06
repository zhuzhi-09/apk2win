# Builds dynarmic (A64 frontend only) plus a small C API over it (shim.cpp), as static libraries
# that build.rs links into a2w_native.dll. Paths come from build.rs (A2W_DYNARMIC_SRC, BOOST_ROOT).
cmake_minimum_required(VERSION 3.16)
project(a2w_dynarmic LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")  # match Rust's /MD

set(DYNARMIC_FRONTENDS "A64" CACHE STRING "" FORCE)
set(DYNARMIC_TESTS OFF CACHE BOOL "" FORCE)
set(DYNARMIC_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
set(DYNARMIC_USE_BUNDLED_EXTERNALS ON CACHE BOOL "" FORCE)
# PCHs need a large contiguous heap in cl.exe and fail on low-memory machines.
set(DYNARMIC_USE_PRECOMPILED_HEADERS OFF CACHE BOOL "" FORCE)
set(Boost_INCLUDE_DIR "${BOOST_ROOT}" CACHE PATH "" FORCE)
add_subdirectory("${A2W_DYNARMIC_SRC}" dynarmic EXCLUDE_FROM_ALL)

add_library(a2w_dynarmic STATIC shim.cpp)
target_link_libraries(a2w_dynarmic PRIVATE dynarmic)
if (MSVC)
    target_compile_options(a2w_dynarmic PRIVATE /EHsc /W3)
endif()

# Everything the final link needs, in one directory.
install(TARGETS a2w_dynarmic ARCHIVE DESTINATION lib)
foreach(dep dynarmic fmt mcl Zydis Zycore)
    install(FILES $<TARGET_LINKER_FILE:${dep}> DESTINATION lib)
endforeach()
