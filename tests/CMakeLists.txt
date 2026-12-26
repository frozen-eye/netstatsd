foreach(name counters metrics collector config jsonl storage)
  add_executable(test_${name} test_${name}.c)
  target_link_libraries(test_${name} PRIVATE netstatsd_core m)
  add_test(NAME ${name} COMMAND test_${name})
endforeach()

# The scripts start the daemon through the emulator themselves.
find_package(Python3 COMPONENTS Interpreter)
string(REPLACE ";" " " emulator "${CMAKE_CROSSCOMPILING_EMULATOR}")
if(Python3_FOUND)
  foreach(name host netns)
    add_test(NAME integration_${name}
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/integration.py
              $<TARGET_FILE:netstatsd> $<$<STREQUAL:${name},netns>:--netns>
      COMMAND_EXPAND_LISTS)
    set_tests_properties(integration_${name} PROPERTIES
      SKIP_RETURN_CODE 77
      ENVIRONMENT "NETSTATSD_EMULATOR=${emulator}")
  endforeach()
endif()
