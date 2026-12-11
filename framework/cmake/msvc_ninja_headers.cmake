# Ninja matches the compiler's output byte for byte. CMake's automatic encoding
# can recode a UTF-8 localized /showIncludes prefix through the system code page.
if(MSVC AND CMAKE_GENERATOR MATCHES "^Ninja" AND PROJECT_IS_TOP_LEVEL)
  set(_probe "${CMAKE_BINARY_DIR}/CMakeFiles/fightlab-includes")
  file(MAKE_DIRECTORY "${_probe}")
  file(WRITE "${_probe}/header_probe.hpp" "")
  file(WRITE "${_probe}/header_probe.cpp" "#include \"${_probe}/header_probe.hpp\"\n")
  execute_process(COMMAND "${CMAKE_CXX_COMPILER}" /nologo /showIncludes /Zs "${_probe}/header_probe.cpp"
    WORKING_DIRECTORY "${_probe}" ENCODING NONE
    OUTPUT_VARIABLE _trace ERROR_VARIABLE _diagnostics RESULT_VARIABLE _rc)
  if(NOT _rc EQUAL 0 OR NOT "${_trace}\n${_diagnostics}" MATCHES "([^\r\n]*)[a-zA-Z]:[/\\\\][^\r\n]*header_probe[.]hpp")
    message(FATAL_ERROR "MSVC did not report the header dependency for the Ninja build")
  endif()
  set(CMAKE_CL_SHOWINCLUDES_PREFIX "${CMAKE_MATCH_1}")
  set(CMAKE_CXX_CL_SHOWINCLUDES_PREFIX "${CMAKE_MATCH_1}")
endif()
