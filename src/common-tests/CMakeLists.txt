add_executable(common-tests
  arcade_output_tests.cpp
  bitutils_tests.cpp
  mame_cheat_outputs_tests.cpp
  mame_cheats_tests.cpp
  file_system_tests.cpp
  gsvector_yuvtorgb_test.cpp
  path_tests.cpp
  rectangle_tests.cpp
  string_tests.cpp
)

target_link_libraries(common-tests PRIVATE core common gtest gtest_main)
