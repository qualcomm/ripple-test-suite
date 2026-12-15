cmake_minimum_required(VERSION 3.14.3)

project(ripple-test-suite CXX)

set(RIPPLE_TEST_SUITE_TEST_JOBS 16 CACHE STRING
    "Maximum number of test executables to run concurrently")
set(RIPPLE_TEST_SUITE_TEST_REPEAT 1 CACHE STRING
    "Number of kernel iterations per test when running CMake test targets")

foreach(test_option RIPPLE_TEST_SUITE_TEST_JOBS RIPPLE_TEST_SUITE_TEST_REPEAT)
  if(NOT "${${test_option}}" MATCHES "^[1-9][0-9]*$")
    message(FATAL_ERROR "${test_option} must be a positive integer")
  endif()
endforeach()

# The AArch64 SME tests use a fixed streaming vector length. CI can override
# this for the QEMU version it runs with.
set(RIPPLE_TEST_SUITE_SME_VECTOR_LENGTH_BYTES 64 CACHE STRING
    "Streaming SME vector length in bytes for AArch64 tests")

# Detect the target processor. We cannot rely on the compiler/toolchain because one compiler can
# generate output for multiple targets e.g. by setting `--target=` in clang options.
# We use the C++ compiler. While it is possible to configure different compilers for different
# targets, do not do that.
string(REPLACE " " ";" CMAKE_CXX_FLAGS_LIST "${CMAKE_CXX_FLAGS}")
execute_process(COMMAND ${CMAKE_CXX_COMPILER} ${CMAKE_CXX_FLAGS_LIST} -dumpmachine
  OUTPUT_VARIABLE target_triple OUTPUT_STRIP_TRAILING_WHITESPACE
  COMMAND_ERROR_IS_FATAL ANY)
string(REPLACE "-" ";" target_triple_list ${target_triple})
list(GET target_triple_list 0 BUILD_TARGET)

# Canonicalize target names according to LLVM target names.
string(TOLOWER "${BUILD_TARGET}" build_target_lower)
if(${build_target_lower} STREQUAL "hexagon")
  set(BUILD_TARGET "Hexagon")
elseif(${build_target_lower} STREQUAL "x86_64")
  set(BUILD_TARGET "X86")
elseif(${build_target_lower} STREQUAL "aarch64")
  set(BUILD_TARGET "AArch64")
else()
  MESSAGE(FATAL_ERROR "Compiler '-dumpmachine' returned \'${target_triple}\', "
          "which is not a supported target triple.")
endif()

MESSAGE(STATUS "Detected target: ${BUILD_TARGET}")

if(${BUILD_TARGET} STREQUAL "AArch64")
  add_compile_definitions(
    RIPPLE_TEST_SUITE_SME_VECTOR_LENGTH_BYTES=${RIPPLE_TEST_SUITE_SME_VECTOR_LENGTH_BYTES})
endif()

if(NOT ${BUILD_TARGET} STREQUAL "Hexagon" AND ${CMAKE_SYSTEM_NAME} STREQUAL "HexagonStandalone")
  MESSAGE(FATAL_ERROR "CMAKE_SYSTEM_NAME is 'HexagonStandalone' but BUILD_TARGET is not 'hexagon'"
          " (BUILD_TARGET = \'${BUILD_TARGET}\'), your build configuration is inconsistent!")
endif()
if(NOT "${BUILD_TARGET}" STREQUAL "Hexagon" AND "${CMAKE_SYSTEM_NAME}" STREQUAL "HexagonMultiThread")
  MESSAGE(FATAL_ERROR "CMAKE_SYSTEM_NAME is 'HexagonMultiThread' but BUILD_TARGET is not 'hexagon'"
          " (BUILD_TARGET = \'${BUILD_TARGET}\'), your build configuration is inconsistent!")
endif()


# __________________________ Hexagon environment _______________________________

set(HEXAGON_EMULATED_THREAD_MODE OFF)
set(SUPPORTS_HEXAGON_THREAD OFF)
if ("${BUILD_TARGET}" STREQUAL "Hexagon")
  if("${CMAKE_SYSTEM_NAME}" STREQUAL "HexagonMultiThread")
    if ("${RIPPLE_MT_RUNTIME}" STREQUAL "")
      message(FATAL_ERROR "No multi-threading runtime selected. Use -DRIPPLE_MT_RUNTIME")
    endif()
    set(HEXAGON_EMULATED_THREAD_MODE ON)
    set(SUPPORTS_HEXAGON_THREAD ON)
  elseif(NOT "${CMAKE_SYSTEM_NAME}" STREQUAL "HexagonStandalone")
    set(SUPPORTS_HEXAGON_THREAD ON)
  endif()
endif()
if (HEXAGON_EMULATED_THREAD_MODE)
  message(STATUS "Hexagon simulated multi-thread mode")
endif()
if (SUPPORTS_HEXAGON_THREAD)
  message(STATUS "Target supports Hexagon multi-threading")
endif()


function(set_hexagon_version_info HEXAGON_FLAGS_OUT QURT_COMPUTE_PATH_OUT)
  # HEXAGON ARCH VERSION FORMAT:
  # v##HEXAGON_MAJOR_VERSION##_##HEXAGON_MINOR_VERSION##
  string(REGEX MATCH "^v([0-9]+)t?(_([0-9]+))?" HEXAGON_VERSION_MATCHED
         "${HEXAGON_ARCH_VERSION}")

  set(HEXAGON_MAJOR_VERSION "${CMAKE_MATCH_1}")

  set(_HEXAGON_FLAGS
      -DHEXAGON_MAJOR_VERSION=${HEXAGON_MAJOR_VERSION})

  if(CMAKE_MATCH_3)
    set(HEXAGON_MINOR_VERSION "${CMAKE_MATCH_3}")
    list(APPEND _HEXAGON_FLAGS
         -DHEXAGON_MINOR_VERSION=${HEXAGON_MINOR_VERSION})
  else()
    set(HEXAGON_MINOR_VERSION 0)
    list(APPEND _HEXAGON_FLAGS
         -DHEXAGON_MINOR_VERSION=0)
  endif()

  if(HEXAGON_MAJOR_VERSION STREQUAL "71")
    set(QURT_COMPUTE_PATH computev69)
  elseif(HEXAGON_MAJOR_VERSION STREQUAL "77")
    set(QURT_COMPUTE_PATH computev75)
  elseif(HEXAGON_MAJOR_VERSION STREQUAL "83"
         OR HEXAGON_MAJOR_VERSION STREQUAL "85")
    set(QURT_COMPUTE_PATH computev81)
  else()
    set(QURT_COMPUTE_PATH computev${HEXAGON_MAJOR_VERSION})
  endif()

  set(${HEXAGON_FLAGS_OUT}
      ${_HEXAGON_FLAGS}
      PARENT_SCOPE)

  set(${QURT_COMPUTE_PATH_OUT}
      ${QURT_COMPUTE_PATH}
      PARENT_SCOPE)
endfunction()

# Finds Hexagon SDK's and QuRT's root paths:
# Defines HEXAGON_SDK_ROOT_OUT, QURT_ROOT_OUT and HEXAGON_TOOLS_DIR
# at the parent level
function(detect_hexagon_sdk HEXAGON_SDK_ROOT_OUT QURT_ROOT_OUT)
  if (NOT "${HEXAGON_SDK_ROOT}" STREQUAL "")
    set (_hexagon_sdk_root "${HEXAGON_SDK_ROOT}")
  else()
    set (_hexagon_sdk_root "$ENV{HEXAGON_SDK_ROOT}")
  endif()
  if(NOT "${_hexagon_sdk_root}" STREQUAL "")
    message (STATUS "Using HEXAGON_SDK_ROOT: ${_hexagon_sdk_root}")
    set(${HEXAGON_SDK_ROOT_OUT} "${_hexagon_sdk_root}" PARENT_SCOPE)
    if(NOT "${HEXAGON_ARCH_VERSION}" STREQUAL "")
      set(_hexagon_arch_version "${HEXAGON_ARCH_VERSION}")
      message (STATUS "Targeting HEXAGON_ARCH_VERSION: ${_hexagon_arch_version}")
    else()
      set(_hexagon_arch_version "$ENV{HEXAGON_ARCH_VERSION}")
    endif()
    if (NOT "${_hexagon_arch_version}" STREQUAL "")

      set(HEXAGON_ARCH_VERSION "${_hexagon_arch_version}")
      set(HEXAGON_ARCH_VERSION "${_hexagon_arch_version}" PARENT_SCOPE)
      set_hexagon_version_info(
        HEXAGON_VERSION_FLAGS
        QURT_COMPUTE_PATH
        )

      # Define QURT_ROOT
      set (_qurt_candidate_root "${_hexagon_sdk_root}/rtos/qurt/${QURT_COMPUTE_PATH}")
      if(EXISTS "${_qurt_candidate_root}" AND IS_DIRECTORY "${_qurt_candidate_root}")
        message (STATUS "Found QuRT root folder: ${_qurt_candidate_root}")
        set(${QURT_ROOT_OUT}
            "${_qurt_candidate_root}"
            PARENT_SCOPE
        )
      else()
        message (WARNING "No QuRT folder found in the Hexagon SDK (${_qurt_candidate_root})")
      endif()
      # Define HEXAGON_TOOLS_ROOT
      if ("${HEXAGON_TOOLS_ROOT}" STREQUAL "")
        # Env vars exported by the SDK point to the _parent_ of Tools/,
        # which is the true tools root folder.
        set (_hexagon_tools_root_parent "$ENV{HEXAGON_TOOLS_ROOT}")
        if ("${_hexagon_tools_root_parent}" STREQUAL "")
          set (_hexagon_tools_root_parent "$ENV{DEFAULT_HEXAGON_TOOLS_ROOT}")
            # Use the SDK's default tools dir -> highest tools version
            file (GLOB HEXAGON_TOOLS_ROOT_GLOB
              "${_hexagon_sdk_root}/tools/HEXAGON_Tools/*"
            )
            if (HEXAGON_TOOLS_ROOT_GLOB)
              list (GET HEXAGON_TOOLS_ROOT_GLOB -1 _hexagon_tools_root_parent)
            endif()
            if (NOT "${_hexagon_tools_root_parent}" STREQUAL "")
              message("HEX TOOLS ROOT PARENT: ${_hexagon_tools_root_parent}")
            endif()
        endif()
      else()
        message(STATUS "Hexagon tools root [-DHEXAGON_TOOLS_ROOT]: ${HEXAGON_TOOLS_ROOT}")
        set (HEXAGON_TOOLS_DIR "${HEXAGON_TOOLS_ROOT}/Tools" PARENT_SCOPE)
      endif()
      if (NOT "${_hexagon_tools_root_parent}" STREQUAL "")
        set (HEXAGON_TOOLS_ROOT  "${_hexagon_tools_root_parent}")
        set (HEXAGON_TOOLS_DIR "${_hexagon_tools_root_parent}/Tools" PARENT_SCOPE)
        message(STATUS "Hexagon tools: ${_hexagon_tools_root_parent}/Tools")
      endif()

      if ("${HEXAGON_TOOLS_ROOT}" STREQUAL "")
        message (FATAL_ERROR "Hexagon tools root not found")
      endif()
    else()
      message(WARNING "Hexagon SDK root found, but HEXAGON_ARCH_VERSION undefined")
    endif()
  else()
    message(FATAL_ERROR "Hexagon SDK not found. Please define $HEXAGON_SDK_ROOT")
  endif()
endfunction()


# Detects the targeted OS environment and returns the Qurt folder name for it,
# as well as the corresponding dll/so file extension name
function(detect_os
  QURT_OS_STRING_OUT
  DLL_OR_SO_OUT
  )
  if ("${CMAKE_SYSTEM_NAME}" STREQUAL "Windows")
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(ARM64|aarch64)$")
      message(STATUS "Targeting Windows on ARM64")
      set (${QURT_OS_STRING_OUT} "Win_arm64" PARENT_SCOPE)
    else()
      message(STATUS "Targeting Windows")
      set (${QURT_OS_STRING_OUT} "Win")
    endif()
    set (${DLL_OR_SO_OUT} "dll" PARENT_SCOPE)
  elseif("${CMAKE_SYSTEM_NAME}" STREQUAL "Darwin")
    set (${DLL_OR_SO_OUT} "dylib" PARENT_SCOPE)
    message(FATAL_ERROR "Darwin target not supported yet")
  else() # Default to Linux
    message(STATUS "Targeting Linux")
    set (${QURT_OS_STRING_OUT} "lnx64" PARENT_SCOPE)
    set (${DLL_OR_SO_OUT} "so" PARENT_SCOPE)
  endif()
endfunction()

function(create_sim_files
  OSAM_PATH_OUT
  Q6SS_PATH_OUT
  )
  detect_os(QURT_OS_STRING DLL_OR_SO)
  set(_qurt_model_path "${QURT_ROOT}/debugger/${QURT_OS_STRING}/qurt_model.${DLL_OR_SO}")
  if (EXISTS "${_qurt_model_path}")
    message(STATUS "QuRT model: ${_qurt_model_path}")
  else()
    message(WARNING "qurt_model.so not found at ${_qurt_model_path} - simulation may fail")
  endif()

  set (_qurt_iss_path "${HEXAGON_TOOLS_DIR}/lib/iss")
  if (EXISTS "${_qurt_iss_path}" AND IS_DIRECTORY "${_qurt_iss_path}")
    message (STATUS "iss path: ${_qurt_iss_path}")
  else()
    message (WARNING "tools iss path not found simulation may fail.")
  endif()
  set (_qtimer_cmd "${_qurt_iss_path}/qtimer.so --csr_base=0xFC900000 --irq_p=1 --freq=19200000 --cnttid=1")
  set (_l2vic_cmd "${_qurt_iss_path}/l2vic.so 32 0xFC910000")
  set (_osam_path "${CMAKE_CURRENT_BINARY_DIR}/osam.cfg")
  set (_q6ss_path "${CMAKE_CURRENT_BINARY_DIR}/q6ss.cfg")
  set (${OSAM_PATH_OUT} "${_osam_path}" PARENT_SCOPE)
  set (${Q6SS_PATH_OUT} "${_q6ss_path}" PARENT_SCOPE)
  file(WRITE "${_osam_path}" "${_qurt_model_path}")
  file(WRITE "${_q6ss_path}" "${_qtimer_cmd}\n${_l2vic_cmd}")
endfunction()

if ("${BUILD_TARGET}" STREQUAL "Hexagon")
  detect_hexagon_sdk(HEXAGON_SDK_ROOT QURT_ROOT)
  set(QURT_INCLUDE "${QURT_ROOT}/include/qurt")
  set(QURT_LIB "${QURT_ROOT}/lib/pic")
  create_sim_files(OSAM_PATH Q6SS_PATH)
  message(STATUS "Sim config files created: ${OSAM_PATH}; ${Q6SS_PATH}")
endif()

### Finds the appropriate location of run_main_on_hexagon_sim
function(find_rmh_sim RMH_OUT)
  set(_base_dir "${HEXAGON_SDK_ROOT}/libs/run_main_on_hexagon/ship")
  set(_clang_vers "25" "23" "21" "19")
  # Find the parent directory
  # TODO: also do this for non-simulated targets, android and ArmLinux
  foreach(_clang_ver ${_clang_vers})
    set(_rmh_dir_candidate "${_base_dir}/hexagon_toolv${_clang_ver}_${HEXAGON_ARCH_VERSION}")
    if (EXISTS "${_rmh_dir_candidate}")
      set(${RMH_OUT} "${_rmh_dir_candidate}/run_main_on_hexagon_sim" PARENT_SCOPE)
      break()
    endif()
  endforeach()
endfunction()    


# ______________________________________________________________________________

### Create a test executable, a CTest entry, and an individual test-<target>
### target. `check` builds the executables and runs them through CTest,
### which schedules them with the configured job limit.
### When cross-compiling, tests run under the corresponding emulator
### (see CROSSCOMPILING_EMULATOR).
### The function takes the name of the executable target as the positional
### parameter. The following optional named parameters are:
###   - DEPENDS: list of additional cmake targets to be built before this test
###   - ARGS: list of arguments to pass to the test executable in the command
###           line.
function(add_test_app target)
  cmake_parse_arguments(ARG "" "" "DEPENDS;ARGS" ${ARGN})
  set(TEST_ARGS "${ARG_ARGS}")
  set(FILES ${ARG_UNPARSED_ARGUMENTS})
  separate_arguments(TEST_ARGS)

  # Normally, build each app as an executable, except on QuRT it is shared library.
  if("${BUILD_TARGET}" STREQUAL "Hexagon")
    if("${CMAKE_SYSTEM_NAME}" STREQUAL "HexagonMultiThread")
      add_library("${target}_${RIPPLE_MT_RUNTIME}" SHARED ${FILES})
    elseif("${CMAKE_SYSTEM_NAME}" STREQUAL "HexagonStandalone")
      add_executable(${target} ${FILES})
    else()
      add_library(${target} SHARED ${FILES})
    endif()
  else()
      add_executable(${target} ${FILES})
  endif()

  if (NOT "${RIPPLE_MT_RUNTIME}" STREQUAL "")
    set_target_properties(${target} PROPERTIES OUTPUT_NAME "${target}_${RIPPLE_MT_RUNTIME}")
  endif()

  get_filename_component(_cxx_compiler_bin_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
  get_filename_component(CMAKE_CXX_TOOLS_DIR "${_cxx_compiler_bin_dir}" DIRECTORY)

  target_compile_options(${target} PRIVATE -fenable-ripple -fno-exceptions)
  target_include_directories(${target} PRIVATE ${RIPPLE_TEST_SUITE_INCLUDE_DIR})

  # Set some target-specific options automatically.
  if("${BUILD_TARGET}" STREQUAL "Hexagon")
      detect_hexagon_sdk(HEXAGON_SDK_ROOT QURT_ROOT)

    if("${CMAKE_SYSTEM_NAME}" STREQUAL "HexagonStandalone")
      MESSAGE(STATUS "Configure \'${target}\' for Hexagon standalone environment")
      target_compile_definitions(${target} PRIVATE "HEXAGON_STANDALONE")

    elseif("${CMAKE_SYSTEM_NAME}" STREQUAL "HexagonMultiThread")
      MESSAGE(STATUS "Configure \'${target}\' for Hexagon multi-threaded environment")
      if ("${HEXAGON_ARCH_VERSION}" STREQUAL "")
        MESSAGE(FATAL_ERROR "HEXAGON_ARCH_VERSION not defined for Hexagon multi-thread, please define")
      endif()
      target_compile_definitions(${target}
        PRIVATE
        "HEXAGON_MULTITHREAD"
        "RIPPLE_THD_USE_QURT"
      )
      target_include_directories(${target}
        PRIVATE
        "${CMAKE_CXX_TOOLS_DIR}/target/hexagon/lib/${HEXAGON_ARCH_VERSION}/include"
        "${QURT_INCLUDE}"
        "${QURT_ROOT}/include/posix"
        "${QURT_ROOT}/include/qube"
        "${HEXAGON_SDK_ROOT}/incs/"
      )
      target_compile_options(${target}
        PRIVATE
        "-fPIC"
        "-std=c++11"
        "-stdlib=libstdc++"
        )
      target_link_options(${target} PRIVATE LINKER:-Bsymbolic
                          LINKER:--wrap=malloc
                          LINKER:--wrap=calloc
                          LINKER:--wrap=free
                          LINKER:--wrap=realloc
                          LINKER:--wrap=memalign)
    else()
      MESSAGE(STATUS "Configure \'${target}\' for Hexagon QuRT/FastRPC environment")
      target_compile_options(${target} PRIVATE "-fPIC")
      target_link_libraries(${target} PRIVATE posix)
      target_link_options(${target} PRIVATE LINKER:-Bsymbolic
                          LINKER:--wrap=malloc
                          LINKER:--wrap=calloc
                          LINKER:--wrap=free
                          LINKER:--wrap=realloc
                          LINKER:--wrap=memalign)
    endif()
  endif()

  # _ _ _ _ _ _ _ _ _ _ _ _ _ _ Test target _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _

  set(TEST_TARGET "test-${target}")
  # The target name is replaced with executable, unless cross-compiling.
  if ("${BUILD_TARGET}" STREQUAL "Hexagon" AND "${CMAKE_SYSTEM_NAME}" STREQUAL "HexagonMultiThread")
    if ("${CMAKE_CROSSCOMPILING_EMULATOR}" STREQUAL "")
        set(_hex_lib_dir "${CMAKE_CXX_TOOLS_DIR}/target/hexagon/lib/${HEXAGON_ARCH_VERSION}")
        set(_runelf "${QURT_ROOT}/sdksim_bin/runelf.pbn")
        find_rmh_sim(_rmh)
        if ("${_rmh}" STREQUAL "")
          message(FATAL_ERROR "Could not locate run_main_on_hexagon_sim for ${HEXAGON_ARCH_VERSION} in ${HEXAGON_SDK_ROOT}")
        else()
          message(STATUS "Found run_main_on_hexagon_sim: ${_rmh}")
        endif()
        set(_sim_flags "--hvx_length=128;--nullptr=2;--memfill=0x0;--simulated_returnval;--m${HEXAGON_ARCH_VERSION};--usefs=${_hex_lib_dir}/G0/pic;--cosim_file=${Q6SS_PATH};--l2tcm_base=0xd800;--rtos=${OSAM_PATH};${_runelf};--;${_rmh};stack_size=262144;--")
        set(CMAKE_CROSSCOMPILING_EMULATOR "${CMAKE_CXX_TOOLS_DIR}/bin/hexagon-sim")
        set(TEST_COMMAND "${CMAKE_CROSSCOMPILING_EMULATOR};${_sim_flags}")
        MESSAGE(NOTICE "Defaulted simulator command to ${TEST_COMMAND}")
    else()
      SET(TEST_COMMAND "${CMAKE_CROSSCOMPILING_EMULATOR}")
    endif()
    list(APPEND TEST_COMMAND ${TEST_ARGS})
    list(APPEND TEST_COMMAND "lib${target}_${RIPPLE_MT_RUNTIME}.so")
    list(APPEND TEST_COMMAND "--repeat")
    list(APPEND TEST_COMMAND "${RIPPLE_TEST_SUITE_TEST_REPEAT}")
    add_custom_target(${TEST_TARGET}
      COMMAND ${TEST_COMMAND}
      DEPENDS ${target}
      USES_TERMINAL
      VERBATIM
    )
    if ("${RIPPLE_MT_RUNTIME}" STREQUAL "qurt")
      # Create a link to the ripple_thd_qurt lib that sits next to the main .so
      # This ensures that the simulator finds it.
      file(CREATE_LINK
        "${CMAKE_CXX_TOOLS_DIR}/target/hexagon/lib/${HEXAGON_ARCH_VERSION}/lib/libripple_thd_qurt.so"
        "${CMAKE_CURRENT_BINARY_DIR}/libripple_thd_qurt.so"
        SYMBOLIC
      )
    endif()
  else()
    set(TEST_COMMAND "${target}" --repeat "${RIPPLE_TEST_SUITE_TEST_REPEAT}")
    list(APPEND TEST_COMMAND ${TEST_ARGS})
    add_custom_target(${TEST_TARGET}
      COMMAND ${TEST_COMMAND} ${ARG_UNPARSED_ARGUMENTS}
      USES_TERMINAL
    )
  endif()

  add_test(NAME ${target} COMMAND ${TEST_COMMAND} ${FILES})

  add_dependencies(check ${target})

  if (ARG_DEPENDS)
    add_dependencies(check ${ARG_DEPENDS})
    add_dependencies(${TEST_TARGET} ${ARG_DEPENDS})
  endif()
endfunction()


# __________________________________ ISPC ______________________________________

function(link_ispc_shared target ispc_src)
  if (NOT TARGET ${target})
    message(FATAL_ERROR "Executable target '${target}' does not exist.")
  endif()

  # Locate the ISPC compiler
  find_program(ISPC_EXECUTABLE NAMES ispc REQUIRED)
  if (NOT ISPC_EXECUTABLE)
    message(FATAL_ERROR "ISPC compiler not found. Please install ISPC and ensure it is in PATH.")
  endif()

  # Derive names/paths
  get_filename_component(ISPC_SRC_ABS "${ispc_src}" ABSOLUTE)
  get_filename_component(ISPC_BASENAME "${ispc_src}" NAME_WE)
  set(ISPC_OBJ "${CMAKE_CURRENT_BINARY_DIR}/${ISPC_BASENAME}.ispc.o")

  # Compile ISPC to an object for the native host target
  #
  # Notes:
  #   --target=host        : compile for the native target of the build machine
  #   --pic                : generate position-independent code
  #   -O3                  : optimization level
  #
  add_custom_command(
    OUTPUT "${ISPC_OBJ}"
    COMMAND "${ISPC_EXECUTABLE}"
            "${ISPC_SRC_ABS}"
            --target=host
            --pic
            -O3
            -o "${ISPC_OBJ}"
    DEPENDS "${ispc_src}"
    COMMENT "Compiling ISPC source '${ispc_src}' -> '${ISPC_OBJ}'"
    VERBATIM
  )

  # Build a shared library from the ISPC object
  set(ISPC_SHARED_TARGET "${ISPC_BASENAME}_ispc")
  add_library("${ISPC_SHARED_TARGET}" SHARED "${ISPC_OBJ}")
  # Ensure PIC for platforms that honor it
  set_target_properties("${ISPC_SHARED_TARGET}" PROPERTIES POSITION_INDEPENDENT_CODE ON LINKER_LANGUAGE CXX)
  # Link the shared ISPC library to the requested executable
  target_link_libraries("${target}" PRIVATE "${ISPC_SHARED_TARGET}")
endfunction()


# ______________________________________________________________________________

# Enable HVX tests for Hexagon.
if("${BUILD_TARGET}" STREQUAL "Hexagon")
  add_compile_options("--target=hexagon")
  add_compile_options("-mhvx")
  add_compile_options("-mhvx-length=128B")
  add_compile_options("-Wno-vla-cxx-extension")
  if (NOT "${HEXAGON_ARCH_VERSION}" STREQUAL "")
    add_compile_options("-m${HEXAGON_ARCH_VERSION}")
  endif()
  set(RIPPLE_TEST_INCLUDE_HVX_RT_LIB ON)
endif()

enable_testing()
add_custom_target(check
  COMMAND ${CMAKE_CTEST_COMMAND} --build-config "$<CONFIG>"
          --parallel "${RIPPLE_TEST_SUITE_TEST_JOBS}" --verbose
          --output-on-failure
  VERBATIM
  USES_TERMINAL)

set(RIPPLE_TEST_SUITE_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/include)

# Custom selection of test suites
if (NOT "${TEST_SUITES}" STREQUAL "")

foreach(test_suite ${TEST_SUITES})
  add_subdirectory(${test_suite})
endforeach()

# Default selection of test suites
else()
if (NOT HEXAGON_EMULATED_THREAD_MODE)
  # We turn off single-threaded tests on the sim in the multi-thread config
  add_subdirectory(mini_apps)
  # regressions
  add_subdirectory(regression)

else()
  add_subdirectory(epcc-mt-microbenchmarks)
endif()

if (SUPPORTS_HEXAGON_THREAD)
  add_subdirectory(multi-thread)
endif()
endif() # default selection

