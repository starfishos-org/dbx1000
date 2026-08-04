cmake_minimum_required(VERSION 3.10)
project(Dbx1000)

set(CMAKE_BUILD_TYPE DEBUG)

SET (CMAKE_CXX_FLAGS "-std=c++11 -Wno-deprecated-declarations" CACHE INTERNAL "compiler options" FORCE)
SET (CMAKE_CXX_FLAGS_DEBUG "-O0 -g" CACHE INTERNAL "compiler options" FORCE)
SET (CMAKE_CXX_FLAGS_RELEASE "-O3" CACHE INTERNAL "compiler options" FORCE)

add_definitions(-DNOGRAPHITE=1)

set(OS LINUX)

if(CMAKE_C_COMPILER MATCHES "musl-gcc")
    set(OS CHCORE)
endif()

# include header files

# lib files
#LINK_DIRECTORIES(${PROJECT_SOURCE_DIR}/libs)
file(GLOB_RECURSE 
  SRC_FILES 
  ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/*.cpp 
  ${CMAKE_CURRENT_SOURCE_DIR}/concurrency_control/*.cpp 
  ${CMAKE_CURRENT_SOURCE_DIR}/storage/*.cpp 
  ${CMAKE_CURRENT_SOURCE_DIR}/system/*.cpp 
  ${CMAKE_CURRENT_SOURCE_DIR}/config.cpp
)

add_executable(rundb ${SRC_FILES})

target_include_directories(rundb PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/ 
  ${CMAKE_CURRENT_SOURCE_DIR}/concurrency_control/ 
  ${CMAKE_CURRENT_SOURCE_DIR}/storage/ 
  ${CMAKE_CURRENT_SOURCE_DIR}/system/
)

if (${OS} STREQUAL "CHCORE")
  include(${CHCORE_PROJECT_DIR}/kernel/dsm_config.cmake)
  if (CHCORE_USER_STATIC_APPS)
    target_link_options(rundb PRIVATE -static)
    target_link_libraries(rundb PRIVATE rpmalloc-static libc-static libstdc++-static)
  else()
    target_link_libraries(rundb PRIVATE rpmalloc-shared)
    target_compile_options(rundb PRIVATE -fPIE -fPIC)
    target_link_options(rundb PRIVATE -pie)
  endif()
  target_compile_definitions(rundb PRIVATE DSM_ENABLED ${OS})
  if (DSM_USER_MALLOC_MODE STREQUAL "DEFAULT_DRAM")
    target_compile_definitions(rundb PRIVATE DBX_LOCAL_ITEM_REPLICA)
  endif()
  add_custom_target(
    rundb-copy-data
    COMMAND rsync -a ${CMAKE_CURRENT_BINARY_DIR}/rundb ${build_ramdisk_dir}/rundb.bin
    COMMAND rsync -a ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/*.txt ${build_ramdisk_dir}/
    DEPENDS rundb
  )
  add_dependencies(ramdisk rundb-copy-data)
else()
  add_library(jemalloc STATIC IMPORTED)
  set_property(TARGET jemalloc PROPERTY IMPORTED_LOCATION ${CMAKE_CURRENT_SOURCE_DIR}/libs/libjemalloc.a)
  target_link_libraries(rundb PRIVATE jemalloc)
  target_link_options(rundb PRIVATE -static)
  add_custom_command(
    TARGET rundb POST_BUILD
    COMMAND rsync -a ${CMAKE_CURRENT_BINARY_DIR}/rundb ${CMAKE_CURRENT_SOURCE_DIR}
  )
endif()
