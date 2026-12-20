cmake_minimum_required(VERSION 3.25)
project(lenovo_legion_toolkit VERSION 2.4.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(LLT_BUILD_TESTS "Build C++26 CTest suite" ON)
option(LLT_BUILD_GUI "Build Qt 6 desktop GUI" ON)

find_package(Threads REQUIRED)
if(LLT_BUILD_GUI)
  find_package(Qt6 6.8 REQUIRED COMPONENTS Widgets Concurrent DBus)
  find_package(KF6GlobalAccel REQUIRED)
endif()

add_library(llt_compile_options INTERFACE)
target_compile_options(llt_compile_options INTERFACE
  $<$<COMPILE_LANGUAGE:CXX>:-std=c++26>
  $<$<COMPILE_LANGUAGE:C>:-std=c23>
  -m64
  -O2
  -Wall
  -Wextra
  -Wpedantic
)
target_compile_definitions(llt_compile_options INTERFACE
  LLT_VERSION="${PROJECT_VERSION}"
)

add_library(llt_core STATIC
  src/core/types.cpp
  src/core/sysfs.cpp
  src/core/config.cpp
  src/core/ipc.cpp
  src/core/controller.cpp
)
target_include_directories(llt_core PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(llt_core PUBLIC
  llt_compile_options
  Threads::Threads
)

add_executable(legion-toolkitd
  src/daemon/main.cpp
)
target_link_libraries(legion-toolkitd PRIVATE
  llt_core
  llt_compile_options
)

add_executable(legion-toolkit-cli
  src/cli/main.cpp
)
target_link_libraries(legion-toolkit-cli PRIVATE
  llt_core
  llt_compile_options
)

if(LLT_BUILD_GUI)
  add_executable(legion-toolkit
    src/gui/main.cpp
    src/gui/settings.cpp
    src/gui/backup.cpp
    src/gui/smart_fn.cpp
    src/gui/hwinfo.cpp
    src/gui/logo.cpp
    src/gui/desktop_tools.cpp
    src/gui/lamp_editor.cpp
    src/gui/extras.hpp
    src/gui/machine.c
  )
  set_target_properties(legion-toolkit PROPERTIES AUTOMOC ON)
  target_link_libraries(legion-toolkit PRIVATE
    llt_core
    llt_compile_options
    Qt6::Widgets Qt6::DBus Qt6::Concurrent KF6::GlobalAccel
  )
endif()

include(GNUInstallDirs)
install(TARGETS legion-toolkitd RUNTIME DESTINATION sbin)
install(TARGETS legion-toolkit-cli RUNTIME DESTINATION bin)
if(LLT_BUILD_GUI)
  install(TARGETS legion-toolkit RUNTIME DESTINATION bin)
  install(PROGRAMS src/gui/boot_logo.py DESTINATION lib/lenovo-legion-toolkit RENAME boot-logo)
endif()

if(LLT_BUILD_TESTS)
  enable_testing()
  if(LLT_BUILD_GUI)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_test(NAME test_boot_logo COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_boot_logo.py)
  endif()

  add_executable(test_lamp tests/test_lamp.cpp)
  target_link_libraries(test_lamp PRIVATE llt_compile_options Threads::Threads)
  add_test(NAME test_lamp COMMAND test_lamp)

  add_executable(test_llt_core tests/test_llt_core.cpp)
  target_link_libraries(test_llt_core PRIVATE llt_core llt_compile_options)
  add_test(NAME test_llt_core COMMAND test_llt_core)

  add_executable(test_llt_daemon_ipc tests/test_llt_daemon_ipc.cpp)
  target_link_libraries(test_llt_daemon_ipc PRIVATE llt_core llt_compile_options)
  target_compile_definitions(test_llt_daemon_ipc PRIVATE
    LLT_DAEMON_BIN="$<TARGET_FILE:legion-toolkitd>"
  )
  add_test(NAME test_llt_daemon_ipc COMMAND test_llt_daemon_ipc)

  add_executable(test_llt_cli tests/test_llt_cli.cpp)
  target_link_libraries(test_llt_cli PRIVATE llt_core llt_compile_options)
  target_compile_definitions(test_llt_cli PRIVATE
    LLT_CLI_BIN="$<TARGET_FILE:legion-toolkit-cli>"
    LLT_DAEMON_BIN="$<TARGET_FILE:legion-toolkitd>"
  )
  if(LLT_BUILD_GUI)
    target_compile_definitions(test_llt_cli PRIVATE
      LLT_GUI_BIN="$<TARGET_FILE:legion-toolkit>"
    )
  endif()
  add_test(NAME test_llt_cli COMMAND test_llt_cli)

  if(LLT_BUILD_GUI)
    add_test(NAME test_llt_gui_selftest COMMAND legion-toolkit --self-test)
  endif()
endif()
