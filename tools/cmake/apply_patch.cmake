# Keep the source that CMake downloads identical to the Bazel source. FetchContent may run a patch
# step again after reconfiguration, so accept only a clean apply or an exact already-applied patch.
# For each patch, a file in the source contains the hash of the version that it got. Without it, a new
# version that lacks a part of the old one, or that changes other places, would leave the old change in
# the source.
if(NOT DEFINED SOURCE_DIR OR NOT EXISTS "${SOURCE_DIR}" OR NOT DEFINED PATCH_FILE
   OR NOT EXISTS "${PATCH_FILE}" OR NOT DEFINED PATCH_SHA256)
  message(FATAL_ERROR "Patch source, patch file and its hash are required")
endif()
set(how_to_repair "Delete that directory and its \"-subbuild\" directory, and configure again")
get_filename_component(patch_name "${PATCH_FILE}" NAME)
set(applied_file "${SOURCE_DIR}/.donner_${patch_name}.sha256")
if(EXISTS "${applied_file}")
  file(READ "${applied_file}" applied_sha256)
  if(NOT applied_sha256 STREQUAL PATCH_SHA256)
    message(FATAL_ERROR "${SOURCE_DIR} has an older version of ${PATCH_FILE}. ${how_to_repair}")
  endif()
endif()
find_package(Git REQUIRED)
# WORKAROUND: in a source directory without its own repository, git would find the repository
# around the build directory, skip every file of the patch and still succeed.
get_filename_component(source_parent "${SOURCE_DIR}" DIRECTORY)
get_filename_component(source_parent_real "${source_parent}" REALPATH)
set(ENV{GIT_CEILING_DIRECTORIES} "${source_parent_real}")
execute_process(
  COMMAND "${GIT_EXECUTABLE}" apply --check "${PATCH_FILE}"
  WORKING_DIRECTORY "${SOURCE_DIR}"
  RESULT_VARIABLE check_result
  OUTPUT_QUIET ERROR_QUIET
)
if(check_result EQUAL 0)
  execute_process(
    COMMAND "${GIT_EXECUTABLE}" apply "${PATCH_FILE}"
    WORKING_DIRECTORY "${SOURCE_DIR}"
    RESULT_VARIABLE apply_result
    ERROR_VARIABLE apply_error
  )
  if(NOT apply_result EQUAL 0)
    message(FATAL_ERROR "Could not apply ${PATCH_FILE}: ${apply_error}")
  endif()
endif()
execute_process(
  COMMAND "${GIT_EXECUTABLE}" apply --reverse --check "${PATCH_FILE}"
  WORKING_DIRECTORY "${SOURCE_DIR}"
  RESULT_VARIABLE reverse_result
  OUTPUT_QUIET ERROR_QUIET
)
if(NOT reverse_result EQUAL 0)
  message(FATAL_ERROR
    "${SOURCE_DIR} matches neither the pinned original nor the source patched by ${PATCH_FILE}. "
    "${how_to_repair}")
endif()
file(WRITE "${applied_file}" "${PATCH_SHA256}")
