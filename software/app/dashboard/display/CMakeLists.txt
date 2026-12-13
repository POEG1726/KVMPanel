cmake_minimum_required(VERSION 3.16)
project(kdisp C)

# The board backend needs the disp2 uAPI header from kernel patch 0016 (video/sunxi_display2.h after
# headers_install). Without it only the soft backend is built.
set(KD_DISP2_INCLUDE "" CACHE PATH "Directory holding video/sunxi_display2.h")

add_library(kdisp STATIC kd.c bg.c fg.c soft.c disp2.c)
target_include_directories(kdisp PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(kdisp PRIVATE c_std_11)
target_compile_options(kdisp PRIVATE -Wall -Wextra -O2)
target_link_libraries(kdisp PUBLIC m)
if(KD_DISP2_INCLUDE)
  target_include_directories(kdisp PRIVATE ${KD_DISP2_INCLUDE})
  target_compile_definitions(kdisp PRIVATE KD_WITH_DISP2)
else()
  include(CheckIncludeFile)
  check_include_file(video/sunxi_display2.h KD_HAVE_SUNXI_DISPLAY2)
  if(KD_HAVE_SUNXI_DISPLAY2)
    target_compile_definitions(kdisp PRIVATE KD_WITH_DISP2)
  endif()
endif()

add_executable(kd_demo demo/kd_demo.c)
target_link_libraries(kd_demo kdisp)
target_compile_options(kd_demo PRIVATE -Wall -Wextra)

if(NOT CMAKE_CROSSCOMPILING)
  enable_testing()
  add_executable(kd_test test/kd_test.c)
  target_link_libraries(kd_test kdisp)
  target_compile_options(kd_test PRIVATE -Wall -Wextra)
  add_test(NAME kd_test COMMAND kd_test)
endif()
