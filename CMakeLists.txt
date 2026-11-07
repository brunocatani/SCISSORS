cmake_minimum_required(VERSION 3.26)
project(SCISSORS_Redux VERSION 0.1.0 LANGUAGES CXX)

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
option(BUILD_REDUX_TESTS "Build targeted native-interaction tests" OFF)
option(POST_BUILD_COPY_PLUGIN "Deploy development DLL, symbols, plugin and textures" OFF)
set(COPY_PLUGIN_BASE_PATH "" CACHE PATH "Mod folder the development build deploys into")

add_subdirectory("${COMMON_LIB_F4VR_PATH}" "CommonLibF4")
find_package(RPSFramework CONFIG REQUIRED)
find_package(spdlog CONFIG REQUIRED)
file(GLOB_RECURSE REDUX_SOURCES CONFIGURE_DEPENDS "src/*.cpp" "src/*.h")
add_library(SCISSORS_Redux SHARED ${REDUX_SOURCES})
target_include_directories(SCISSORS_Redux PRIVATE src include "${ROCK_INCLUDE_DIR}" "${RPSUI_INCLUDE_DIR}")
target_link_libraries(SCISSORS_Redux PRIVATE CommonLibF4::CommonLibF4 RPS::Runtime spdlog::spdlog shell32 ole32)
target_compile_options(SCISSORS_Redux PRIVATE /W4 /EHsc /MP /Zi /Zc:preprocessor /wd4324 /wd4715)
target_link_options(SCISSORS_Redux PRIVATE /DEBUG:FULL /OPT:REF /OPT:ICF)
target_compile_definitions(SCISSORS_Redux PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_precompile_headers(SCISSORS_Redux PRIVATE src/PCH.h)
if(POST_BUILD_COPY_PLUGIN)
  if(COPY_PLUGIN_BASE_PATH STREQUAL "")
    message(FATAL_ERROR "COPY_PLUGIN_BASE_PATH is required when POST_BUILD_COPY_PLUGIN is enabled")
  endif()
  add_custom_command(TARGET SCISSORS_Redux POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${COPY_PLUGIN_BASE_PATH}/F4SE/Plugins"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:SCISSORS_Redux>" "${COPY_PLUGIN_BASE_PATH}/F4SE/Plugins/"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_PDB_FILE:SCISSORS_Redux>" "${COPY_PLUGIN_BASE_PATH}/F4SE/Plugins/"
    # Wound decal texture sets (built from data/plugin with Spriggit) and their textures.
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/data/SCISSORS_Redux.esp" "${COPY_PLUGIN_BASE_PATH}/"
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${CMAKE_CURRENT_SOURCE_DIR}/data/Textures" "${COPY_PLUGIN_BASE_PATH}/Textures"
    # The blood pool template mesh and its material.
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${CMAKE_CURRENT_SOURCE_DIR}/data/Meshes" "${COPY_PLUGIN_BASE_PATH}/Meshes"
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${CMAKE_CURRENT_SOURCE_DIR}/data/Materials" "${COPY_PLUGIN_BASE_PATH}/Materials"
    VERBATIM)
endif()
# Release packages are an explicit path (the release preset); the fast preset never
# builds an archive. cmake/package.cmake decides what the zip may hold.
option(REDUX_PACKAGE_RELEASE "Package Release builds into a .zip archive after the plugin is built" OFF)
if(REDUX_PACKAGE_RELEASE)
  add_custom_command(TARGET SCISSORS_Redux POST_BUILD
    COMMAND ${CMAKE_COMMAND}
      "-DPROJECT_FRIENDLY_NAME=SCISSORS Redux"
      "-DPROJECT_VERSION=${PROJECT_VERSION}"
      "-DROOT_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
      "-DPACKAGE_DIR=${CMAKE_CURRENT_BINARY_DIR}/package"
      "-DTARGET_FILE=$<TARGET_FILE:SCISSORS_Redux>"
      "-DCONFIG=$<CONFIG>"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/package.cmake"
    COMMENT "Packaging SCISSORS_Redux release archive"
    VERBATIM)
endif()
if(BUILD_REDUX_TESTS)
  enable_testing()
  add_executable(ReduxLegIkTests tests/LegIkTests.cpp)
  target_include_directories(ReduxLegIkTests PRIVATE src)
  target_compile_options(ReduxLegIkTests PRIVATE /UNDEBUG)
  add_test(NAME ReduxLegIkTests COMMAND ReduxLegIkTests)
  add_executable(ReduxPhysicalMeleePolicyTests tests/PhysicalMeleePolicyTests.cpp)
  target_include_directories(ReduxPhysicalMeleePolicyTests PRIVATE src)
  target_compile_options(ReduxPhysicalMeleePolicyTests PRIVATE /UNDEBUG)
  add_test(NAME ReduxPhysicalMeleePolicyTests COMMAND ReduxPhysicalMeleePolicyTests)
  add_executable(ReduxConfigurationTests tests/ConfigurationTests.cpp src/Configuration.cpp)
  target_include_directories(ReduxConfigurationTests PRIVATE src include)
  target_link_libraries(ReduxConfigurationTests PRIVATE spdlog::spdlog shell32 ole32)
  target_compile_options(ReduxConfigurationTests PRIVATE /UNDEBUG)
  target_compile_definitions(ReduxConfigurationTests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  add_test(NAME ReduxConfigurationTests COMMAND ReduxConfigurationTests "${CMAKE_CURRENT_SOURCE_DIR}/data/config")
  set_tests_properties(ReduxConfigurationTests PROPERTIES TIMEOUT 30)
  find_package(mmio CONFIG REQUIRED)
  find_package(xbyak CONFIG REQUIRED)
  # Use the real engine arithmetic without linking CommonLib's loader globals
  # into a standalone executable, where no Fallout4VR module is available.
  add_library(ReduxTestMath STATIC
    tests/StandaloneRuntime.cpp
    "${COMMON_LIB_F4VR_PATH}/CommonLibF4/src/RE/NetImmerse/NiPoint.cpp"
    "${COMMON_LIB_F4VR_PATH}/CommonLibF4/src/RE/NetImmerse/NiMatrix3.cpp")
  target_include_directories(ReduxTestMath PUBLIC $<TARGET_PROPERTY:CommonLibF4,INTERFACE_INCLUDE_DIRECTORIES>)
  target_compile_definitions(ReduxTestMath PUBLIC ENABLE_FALLOUT_VR=1 F4SE_SUPPORT_XBYAK=1 NOMINMAX WIN32_LEAN_AND_MEAN)
  target_link_libraries(ReduxTestMath PUBLIC $<TARGET_PROPERTY:CommonLibF4,INTERFACE_LINK_LIBRARIES>)
  target_link_libraries(ReduxTestMath PUBLIC xbyak::xbyak)
  target_precompile_headers(ReduxTestMath PRIVATE <F4SE/Impl/PCH.h>)
  add_executable(ReduxNpcCollisionSourceTests tests/NpcCollisionSourceTests.cpp)
  target_include_directories(ReduxNpcCollisionSourceTests PRIVATE src include "${ROCK_INCLUDE_DIR}")
  target_compile_options(ReduxNpcCollisionSourceTests PRIVATE /UNDEBUG)
  add_test(NAME ReduxNpcCollisionSourceTests COMMAND ReduxNpcCollisionSourceTests)
  foreach(test BladePenetrationPolicy NativeTransform)
    add_executable(Redux${test}Tests tests/${test}Tests.cpp)
    target_include_directories(Redux${test}Tests PRIVATE src include "${ROCK_INCLUDE_DIR}" "${RPSUI_INCLUDE_DIR}")
    target_link_libraries(Redux${test}Tests PRIVATE RPS::Runtime)
    target_link_libraries(Redux${test}Tests PRIVATE ReduxTestMath)
    target_compile_options(Redux${test}Tests PRIVATE /UNDEBUG)
    target_compile_definitions(Redux${test}Tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    add_test(NAME Redux${test}Tests COMMAND Redux${test}Tests)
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
