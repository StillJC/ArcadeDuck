add_library(libmpeg2
  include/attributes.h
  include/mpeg2.h
  src/alloc.c
  src/config.h
  src/cpu_accel.c
  src/cpu_state.c
  src/decode.c
  src/header.c
  src/idct.c
  src/motion_comp.c
  src/mpeg2_internal.h
  src/slice.c
  src/vlc.h
)

target_include_directories(libmpeg2 PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_include_directories(libmpeg2 INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")
