set(version "$ENV{CABINET_WORKTREE_VERSION}")
if(version STREQUAL "" AND GIT_EXECUTABLE)
  execute_process(COMMAND "${PYTHON_EXECUTABLE}" "${SOURCE_DIR}/tools/build_version.py"
    "${SOURCE_DIR}" "${GIT_EXECUTABLE}"
    OUTPUT_VARIABLE version OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
endif()

set(tag "")
if(version MATCHES "^v[0-9]+\\.[0-9]+\\.[0-9]+$")
  set(tag "${version}")
elseif(NOT version MATCHES "^[0-9a-f]+(-dirty)?$")
  set(version "unknown build")
endif()

configure_file("${SOURCE_DIR}/src/common/build_version.cpp.in" "${OUTPUT}" @ONLY)
