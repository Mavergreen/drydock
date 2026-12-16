# Local tools follow the developer's host. Only family builds target release floors.
if(DRYDOCK_BUILD_UPDATER)
  message(FATAL_ERROR "DRYDOCK_BUILD_UPDATER requires the family build")
endif()
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Darwin" OR CMAKE_CROSSCOMPILING OR
   NOT CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "^(x86_64|arm64)$" OR
   (CMAKE_OSX_ARCHITECTURES AND NOT CMAKE_OSX_ARCHITECTURES STREQUAL CMAKE_HOST_SYSTEM_PROCESSOR))
  message(FATAL_ERROR "DRYDOCK_STANDALONE=rewrite requires native x86_64 or arm64 macOS")
endif()

include("${CMAKE_CURRENT_LIST_DIR}/Rewrite.cmake")
enable_testing()
find_program(DRYDOCK_OTOOL NAMES otool)
if(NOT DRYDOCK_OTOOL)
  message(FATAL_ERROR "Standalone tests require otool from the Apple command line tools")
endif()
add_test(NAME standalone_rewrite COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/standalone_rewrite_test.sh"
  "${CMAKE_COMMAND}" "${CMAKE_BINARY_DIR}" "$<CONFIG>" "${CMAKE_C_COMPILER}" "${DRYDOCK_OTOOL}")
set_tests_properties(standalone_rewrite PROPERTIES LABELS standalone)
