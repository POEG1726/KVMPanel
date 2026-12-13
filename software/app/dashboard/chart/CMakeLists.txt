cmake_minimum_required(VERSION 3.16)
project(kchart C)

# Line and area charts drawn straight into an ARGB8888 frame (see kc.h). Each front end links this
# static library into its own binary; nothing is shared at run time.
add_library(kchart STATIC kc.c)
target_include_directories(kchart PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(kchart PRIVATE c_std_11)
# -O3: the per-row column classification only vectorises there
target_compile_options(kchart PRIVATE -Wall -Wextra -O3)
target_link_libraries(kchart PUBLIC m)

# only when built on its own, not as a subdirectory of a front end
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  enable_testing()
  add_executable(kc_test test/kc_test.c)
  target_link_libraries(kc_test kchart)
  target_compile_options(kc_test PRIVATE -Wall -Wextra -O2)
  if(NOT CMAKE_CROSSCOMPILING)
    add_test(NAME kc_test COMMAND kc_test)
  endif()
endif()
