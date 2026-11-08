# Post-build script: writes the two files of a release into PACKAGE_DIR, a .zip
# of the mod that installs as it is and the readme beside it.
# The zip holds only what the game uses: F4SE/Plugins/SCISSORS.dll,
# SCISSORS.esp with its wound texture sets, their DDS textures, and the
# blood pool's template mesh and material. No PDB,
# license, readme or other development file goes in it: mod authors take
# include/SCISSORS from the repository at the release tag, and SCISSORS creates
# its runtime INI from compiled defaults.

string(TOLOWER "${CONFIG}" CONFIG_LOWER)
if(NOT CONFIG_LOWER STREQUAL "release")
  message("Skipping packaging: not a Release build: '${CONFIG}'")
  return()
endif()

foreach(REQUIRED IN ITEMS PROJECT_FRIENDLY_NAME PROJECT_VERSION ROOT_DIR PACKAGE_DIR TARGET_FILE)
  if(NOT DEFINED ${REQUIRED} OR "${${REQUIRED}}" STREQUAL "")
    message(FATAL_ERROR "package.cmake: ${REQUIRED} is not set")
  endif()
endforeach()

set(STAGE_DIR "${PACKAGE_DIR}/staging")
string(TIMESTAMP PACKAGE_DATE "%Y%m%d")
set(TARGET_ARCHIVE "${PACKAGE_DIR}/${PROJECT_FRIENDLY_NAME} - v${PROJECT_VERSION} - ${PACKAGE_DATE}.zip")

message("Packaging release build into '${TARGET_ARCHIVE}'")
file(REMOVE_RECURSE "${STAGE_DIR}")
file(MAKE_DIRECTORY "${STAGE_DIR}/F4SE/Plugins" "${STAGE_DIR}/Textures")
file(COPY "${TARGET_FILE}" DESTINATION "${STAGE_DIR}/F4SE/Plugins")
file(COPY "${ROOT_DIR}/data/SCISSORS.esp" DESTINATION "${STAGE_DIR}")
file(COPY "${ROOT_DIR}/data/Textures/SCISSORS" DESTINATION "${STAGE_DIR}/Textures")
file(COPY "${ROOT_DIR}/data/Meshes/SCISSORS" DESTINATION "${STAGE_DIR}/Meshes")
file(COPY "${ROOT_DIR}/data/Materials/SCISSORS" DESTINATION "${STAGE_DIR}/Materials")

file(GLOB_RECURSE STAGED_FILES LIST_DIRECTORIES false RELATIVE "${STAGE_DIR}" "${STAGE_DIR}/*")
foreach(STAGED IN LISTS STAGED_FILES)
  if(NOT STAGED MATCHES "^(F4SE/Plugins/SCISSORS\\.dll|SCISSORS\\.esp|Textures/SCISSORS/.+\\.dds|Meshes/SCISSORS/.+\\.nif|Materials/SCISSORS/.+\\.bgsm)$")
    message(FATAL_ERROR "package.cmake: the zip must hold only the DLL, the plugin, its DDS textures and the blood pool mesh and material; staged: ${STAGED}")
  endif()
endforeach()

file(REMOVE "${TARGET_ARCHIVE}")
execute_process(COMMAND "${CMAKE_COMMAND}" -E tar cf "${TARGET_ARCHIVE}" --format=zip -- .
  WORKING_DIRECTORY "${STAGE_DIR}"
  COMMAND_ERROR_IS_FATAL ANY)
file(COPY_FILE "${ROOT_DIR}/README.md" "${PACKAGE_DIR}/README.md")
message("Packaged '${TARGET_ARCHIVE}' with README.md beside it")
