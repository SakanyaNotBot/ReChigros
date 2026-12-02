# Hvigor drives this file once per ABI. The application itself, SDL and every dependency are
# built from the repository's top-level project; the binary directory is kept below the
# module so hvigor can collect the shared libraries it produces.
cmake_minimum_required(VERSION 3.20)

# SDL is loaded by the XComponent glue and by libmain.so; without this the loader maps the
# library twice and the static data ends up with two copies.
set(CMAKE_PLATFORM_NO_VERSIONED_SONAME 1 CACHE BOOL "" FORCE)

# platform/harmonyos/entry/src/main/cpp -> repository root is six levels up.
set(RECHIGROS_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../..")
add_subdirectory("${RECHIGROS_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/rechigros")
