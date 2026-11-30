cmake_minimum_required(VERSION 3.26)
project(SCISSORS VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(F4SE_SUPPORT_XBYAK ON CACHE BOOL "" FORCE)
set(ENABLE_FALLOUT_NG OFF CACHE BOOL "" FORCE)
set(ENABLE_FALLOUT_F4 OFF CACHE BOOL "" FORCE)
set(ENABLE_FALLOUT_VR ON CACHE BOOL "" FORCE)
set(COMMON_LIB_F4VR_PATH "${CMAKE_CURRENT_SOURCE_DIR}/../../libraries_and_tools/CommonLibF4VR" CACHE PATH "FO4VR CommonLib")
set(ROCK_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../ROCK/include" CACHE PATH "ROCK public headers (major 2)")
# The framework's custom-fast build stages its package; rebuild it there after framework changes.
set(RPSFramework_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../my_frameworks_and_sdks/RPS_Framework/build-fast/stage/lib/cmake/RPSFramework" CACHE PATH "RPS Framework staged package")
set(RPSUI_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../ui_mods/RPS_UI_Framework/include" CACHE PATH "RPS UI Framework public include directory")
option(BUILD_SCISSORS_TESTS "Build targeted native-interaction tests" OFF)
option(POST_BUILD_COPY_PLUGIN "Deploy development DLL, symbols, plugin and textures" OFF)
set(COPY_PLUGIN_BASE_PATH "" CACHE PATH "Mod folder the development build deploys into")

add_subdirectory("${COMMON_LIB_F4VR_PATH}" "CommonLibF4")
find_package(RPSFramework CONFIG REQUIRED)
find_package(spdlog CONFIG REQUIRED)
file(GLOB_RECURSE SCISSORS_SOURCES CONFIGURE_DEPENDS "src/*.cpp" "src/*.h")
add_library(SCISSORS SHARED ${SCISSORS_SOURCES})
# include/SCISSORS holds the public interfaces (Events, Actors, Hits): the only copy, standard library only.
target_include_directories(SCISSORS PRIVATE src include "${ROCK_INCLUDE_DIR}" "${RPSUI_INCLUDE_DIR}")
target_link_libraries(SCISSORS PRIVATE CommonLibF4::CommonLibF4 RPS::Runtime RPS::Settings spdlog::spdlog shell32 ole32 d3dcompiler)
target_compile_options(SCISSORS PRIVATE /W4 /EHsc /MP /Zi /Zc:preprocessor /wd4324 /wd4715)
target_link_options(SCISSORS PRIVATE /DEBUG:FULL /OPT:REF /OPT:ICF)
target_compile_definitions(SCISSORS PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN SCISSORS_VERSION="${PROJECT_VERSION}")
target_precompile_headers(SCISSORS PRIVATE src/PCH.h)
if(POST_BUILD_COPY_PLUGIN)
  if(COPY_PLUGIN_BASE_PATH STREQUAL "")
    message(FATAL_ERROR "COPY_PLUGIN_BASE_PATH is required when POST_BUILD_COPY_PLUGIN is enabled")
  endif()
  add_custom_command(TARGET SCISSORS POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${COPY_PLUGIN_BASE_PATH}/F4SE/Plugins"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:SCISSORS>" "${COPY_PLUGIN_BASE_PATH}/F4SE/Plugins/"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_PDB_FILE:SCISSORS>" "${COPY_PLUGIN_BASE_PATH}/F4SE/Plugins/"
    # Wound decal texture sets (built from data/plugin with Spriggit) and their textures.
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/data/SCISSORS.esp" "${COPY_PLUGIN_BASE_PATH}/"
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${CMAKE_CURRENT_SOURCE_DIR}/data/Textures" "${COPY_PLUGIN_BASE_PATH}/Textures"
    # The spawn grenades' and NPC Spawner pistol's marker script (tools/spawners).
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${CMAKE_CURRENT_SOURCE_DIR}/data/Scripts" "${COPY_PLUGIN_BASE_PATH}/Scripts"
    # The blood pool template mesh and its material.
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${CMAKE_CURRENT_SOURCE_DIR}/data/Meshes" "${COPY_PLUGIN_BASE_PATH}/Meshes"
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${CMAKE_CURRENT_SOURCE_DIR}/data/Materials" "${COPY_PLUGIN_BASE_PATH}/Materials"
    # The Mods Config FO4 VR page (ModsConfigFO4/Config/SCISSORS/spec.json).
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${CMAKE_CURRENT_SOURCE_DIR}/data/mod" "${COPY_PLUGIN_BASE_PATH}"
    VERBATIM)
endif()
# Release packages are an explicit path (the release preset); the fast preset never
# builds an archive. cmake/package.cmake decides what the zip may hold.
option(SCISSORS_PACKAGE_RELEASE "Package Release builds into a .zip archive after the plugin is built" OFF)
if(SCISSORS_PACKAGE_RELEASE)
  add_custom_command(TARGET SCISSORS POST_BUILD
    COMMAND ${CMAKE_COMMAND}
      "-DPROJECT_FRIENDLY_NAME=SCISSORS"
      "-DPROJECT_VERSION=${PROJECT_VERSION}"
      "-DROOT_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
      "-DPACKAGE_DIR=${CMAKE_CURRENT_BINARY_DIR}/package"
      "-DTARGET_FILE=$<TARGET_FILE:SCISSORS>"
      "-DCONFIG=$<CONFIG>"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/package.cmake"
    COMMENT "Packaging SCISSORS release archive"
    VERBATIM)
endif()
if(BUILD_SCISSORS_TESTS)
  enable_testing()
  # Each public header compiles alone, and the published records keep their layout.
  add_executable(ScissorsPublicHeaderTests tests/PublicHeaderTests.cpp tests/public_headers/Abi.cpp tests/public_headers/Discovery.cpp
    tests/public_headers/Events.cpp tests/public_headers/Actors.cpp tests/public_headers/Hits.cpp)
  target_include_directories(ScissorsPublicHeaderTests PRIVATE include)
  add_test(NAME ScissorsPublicHeaderTests COMMAND ScissorsPublicHeaderTests)
  add_executable(ScissorsLegIkTests tests/LegIkTests.cpp)
  target_include_directories(ScissorsLegIkTests PRIVATE src)
  target_compile_options(ScissorsLegIkTests PRIVATE /UNDEBUG)
  add_test(NAME ScissorsLegIkTests COMMAND ScissorsLegIkTests)
  add_executable(ScissorsPhysicalMeleePolicyTests tests/PhysicalMeleePolicyTests.cpp)
  target_include_directories(ScissorsPhysicalMeleePolicyTests PRIVATE src)
  target_compile_options(ScissorsPhysicalMeleePolicyTests PRIVATE /UNDEBUG)
  add_test(NAME ScissorsPhysicalMeleePolicyTests COMMAND ScissorsPhysicalMeleePolicyTests)
  add_executable(ScissorsSkinSearchTests tests/SkinSearchTests.cpp)
  target_include_directories(ScissorsSkinSearchTests PRIVATE src)
  target_compile_options(ScissorsSkinSearchTests PRIVATE /UNDEBUG)
  add_test(NAME ScissorsSkinSearchTests COMMAND ScissorsSkinSearchTests)
  add_executable(ScissorsConfigurationTests tests/ConfigurationTests.cpp src/Configuration.cpp)
  target_include_directories(ScissorsConfigurationTests PRIVATE src)
  target_link_libraries(ScissorsConfigurationTests PRIVATE RPS::Settings spdlog::spdlog shell32 ole32)
  target_compile_options(ScissorsConfigurationTests PRIVATE /UNDEBUG)
  target_compile_definitions(ScissorsConfigurationTests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  add_test(NAME ScissorsConfigurationTests COMMAND ScissorsConfigurationTests "${CMAKE_CURRENT_SOURCE_DIR}/data/config")
  set_tests_properties(ScissorsConfigurationTests PROPERTIES TIMEOUT 30)
  find_package(nlohmann_json CONFIG REQUIRED)
  add_executable(ScissorsModsConfigSpecTests tests/ModsConfigSpecTests.cpp src/Configuration.cpp)
  target_include_directories(ScissorsModsConfigSpecTests PRIVATE src)
  target_link_libraries(ScissorsModsConfigSpecTests PRIVATE RPS::Settings spdlog::spdlog nlohmann_json::nlohmann_json shell32 ole32)
  target_compile_definitions(ScissorsModsConfigSpecTests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    SCISSORS_MODS_CONFIG_SPEC="${CMAKE_CURRENT_SOURCE_DIR}/data/mod/ModsConfigFO4/Config/SCISSORS/spec.json")
  add_test(NAME ScissorsModsConfigSpecTests COMMAND ScissorsModsConfigSpecTests)
  find_package(mmio CONFIG REQUIRED)
  find_package(xbyak CONFIG REQUIRED)
  # Use the real engine arithmetic without linking CommonLib's loader globals
  # into a standalone executable, where no Fallout4VR module is available.
  add_library(ScissorsTestMath STATIC
    tests/StandaloneRuntime.cpp
    "${COMMON_LIB_F4VR_PATH}/CommonLibF4/src/RE/NetImmerse/NiPoint.cpp"
    "${COMMON_LIB_F4VR_PATH}/CommonLibF4/src/RE/NetImmerse/NiMatrix3.cpp")
  target_include_directories(ScissorsTestMath PUBLIC $<TARGET_PROPERTY:CommonLibF4,INTERFACE_INCLUDE_DIRECTORIES>)
  target_compile_definitions(ScissorsTestMath PUBLIC ENABLE_FALLOUT_VR=1 F4SE_SUPPORT_XBYAK=1 NOMINMAX WIN32_LEAN_AND_MEAN)
  target_link_libraries(ScissorsTestMath PUBLIC $<TARGET_PROPERTY:CommonLibF4,INTERFACE_LINK_LIBRARIES>)
  target_link_libraries(ScissorsTestMath PUBLIC xbyak::xbyak)
  target_precompile_headers(ScissorsTestMath PRIVATE <F4SE/Impl/PCH.h>)
  add_executable(ScissorsNpcCollisionSourceTests tests/NpcCollisionSourceTests.cpp)
  target_include_directories(ScissorsNpcCollisionSourceTests PRIVATE src "${ROCK_INCLUDE_DIR}")
  target_compile_options(ScissorsNpcCollisionSourceTests PRIVATE /UNDEBUG)
  add_test(NAME ScissorsNpcCollisionSourceTests COMMAND ScissorsNpcCollisionSourceTests)
  foreach(test BladePenetrationPolicy NativeTransform)
    add_executable(Scissors${test}Tests tests/${test}Tests.cpp)
    target_include_directories(Scissors${test}Tests PRIVATE src "${ROCK_INCLUDE_DIR}" "${RPSUI_INCLUDE_DIR}")
    target_link_libraries(Scissors${test}Tests PRIVATE RPS::Runtime)
    target_link_libraries(Scissors${test}Tests PRIVATE ScissorsTestMath)
    target_compile_options(Scissors${test}Tests PRIVATE /UNDEBUG)
    target_compile_definitions(Scissors${test}Tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    add_test(NAME Scissors${test}Tests COMMAND Scissors${test}Tests)
  endforeach()
endif()

# Tests share build-fast but stay out of the default build, so building and deploying the
# plugin never compiles them. Build them with `--target build_tests`, then run ctest.
function(fo4dev_collect_targets directory result)
  get_property(targets DIRECTORY "${directory}" PROPERTY BUILDSYSTEM_TARGETS)
  get_property(children DIRECTORY "${directory}" PROPERTY SUBDIRECTORIES)
  foreach(child IN LISTS children)
    cmake_path(IS_PREFIX CMAKE_SOURCE_DIR "${child}" NORMALIZE child_is_ours)
    if(child_is_ours)
      fo4dev_collect_targets("${child}" child_targets)
      list(APPEND targets ${child_targets})
    endif()
  endforeach()
  set(${result} ${targets} PARENT_SCOPE)
endfunction()
fo4dev_collect_targets("${CMAKE_SOURCE_DIR}" fo4dev_targets)
add_custom_target(build_tests)
foreach(fo4dev_target IN LISTS fo4dev_targets)
  get_target_property(fo4dev_target_type ${fo4dev_target} TYPE)
  string(TOLOWER "${fo4dev_target}" fo4dev_target_name)
  if(fo4dev_target_name MATCHES "test" AND fo4dev_target_type MATCHES "^(EXECUTABLE|STATIC_LIBRARY|OBJECT_LIBRARY)$")
    set_target_properties(${fo4dev_target} PROPERTIES EXCLUDE_FROM_ALL TRUE)
    if(fo4dev_target_type STREQUAL "EXECUTABLE")
      add_dependencies(build_tests ${fo4dev_target})
    endif()
  endif()
endforeach()
