# Post-build script: writes the two files of a release into PACKAGE_DIR, a .zip
# of the mod that installs as it is and the readme beside it.
# The zip holds only what the game uses: F4SE/Plugins/SCISSORS.dll,
# SCISSORS.esp with its wound texture sets and NPC spawners, the spawners'
# marker script, the texture sets' DDS textures, the blood pool's template
# mesh and material, and the Mods Config FO4 VR page
# (ModsConfigFO4/Config/SCISSORS/spec.json). No PDB,
# license, readme, example settings or other development file goes in it:
# SCISSORS creates its settings files from compiled defaults.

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
file(COPY "${ROOT_DIR}/data/Scripts/SCISSORS" DESTINATION "${STAGE_DIR}/Scripts")
file(COPY "${ROOT_DIR}/data/Meshes/SCISSORS" DESTINATION "${STAGE_DIR}/Meshes")
file(COPY "${ROOT_DIR}/data/Materials/SCISSORS" DESTINATION "${STAGE_DIR}/Materials")
file(COPY "${ROOT_DIR}/data/mod/" DESTINATION "${STAGE_DIR}")

file(GLOB_RECURSE STAGED_FILES LIST_DIRECTORIES false RELATIVE "${STAGE_DIR}" "${STAGE_DIR}/*")
foreach(STAGED IN LISTS STAGED_FILES)
  if(NOT STAGED MATCHES "^(F4SE/Plugins/SCISSORS\\.dll|SCISSORS\\.esp|Scripts/SCISSORS/.+\\.pex|Textures/SCISSORS/.+\\.dds|Meshes/SCISSORS/.+\\.nif|Materials/SCISSORS/.+\\.bgsm|ModsConfigFO4/Config/SCISSORS/spec\\.json)$")
    message(FATAL_ERROR "package.cmake: the zip must hold only the DLL, the plugin, its script, its DDS textures, the blood pool mesh and material and the Mods Config page; staged: ${STAGED}")
  endif()
endforeach()

file(REMOVE "${TARGET_ARCHIVE}")
execute_process(COMMAND "${CMAKE_COMMAND}" -E tar cf "${TARGET_ARCHIVE}" --format=zip -- .
  WORKING_DIRECTORY "${STAGE_DIR}"
  COMMAND_ERROR_IS_FATAL ANY)
file(COPY_FILE "${ROOT_DIR}/README.md" "${PACKAGE_DIR}/README.md")
message("Packaged '${TARGET_ARCHIVE}' with README.md beside it")
