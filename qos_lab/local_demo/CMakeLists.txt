cmake_minimum_required(VERSION 3.10)
project(local_ipc_demo C)

set(CMAKE_C_STANDARD 99)
set(KVS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")

include_directories(
  "${KVS_ROOT}/src/include"
  "${KVS_ROOT}/open-source/include"
)

link_directories("${KVS_ROOT}/build")

add_executable(local_ipc_loopback local_ipc_loopback.c)
target_link_libraries(local_ipc_loopback kvsWebrtcClient pthread)
set_target_properties(local_ipc_loopback PROPERTIES BUILD_RPATH "${KVS_ROOT}/build")
