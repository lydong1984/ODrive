cmake_minimum_required(VERSION 3.24)
include(cmake/environment.cmake)
project(ODriveFirmware LANGUAGES C CXX ASM)

if(NOT CMAKE_CROSSCOMPILING)
    message(FATAL_ERROR "Use cmake --preset Debug, Release or F407VE-Debug")
endif()
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(build_options -Og -g3)
elseif(CMAKE_BUILD_TYPE STREQUAL "Release")
    set(build_options -O2 -ggdb -fomit-frame-pointer -falign-functions=16)
else()
    message(FATAL_ERROR "Only Debug and Release builds are supported")
endif()
string(TOUPPER "${CMAKE_BUILD_TYPE}" config)
foreach(lang IN ITEMS C CXX ASM)
    set(CMAKE_${lang}_FLAGS_${config} "")
endforeach()

set(bin_dir "${CMAKE_CURRENT_BINARY_DIR}/bin")
set(output "${bin_dir}/${PROJECT_NAME}")
set(ESW_DEBUG_ELF "${output}.elf" CACHE INTERNAL "Cortex-Debug executable")
add_executable(firmware)
set_target_properties(firmware PROPERTIES OUTPUT_NAME "${PROJECT_NAME}" SUFFIX ".elf"
    RUNTIME_OUTPUT_DIRECTORY "${bin_dir}" C_STANDARD 99 C_EXTENSIONS OFF
    CXX_STANDARD 17 CXX_EXTENSIONS OFF CXX_STANDARD_REQUIRED ON)
set(ODRIVE_PLATFORM "ODRIVE_V3" CACHE STRING "Firmware platform")
set_property(CACHE ODRIVE_PLATFORM PROPERTY STRINGS ODRIVE_V3 F407VE_CORE)
if(ODRIVE_PLATFORM STREQUAL "F407VE_CORE")
    if(NOT ESW_DEBUG_DEVICE STREQUAL "STM32F407VE")
        message(FATAL_ERROR "Select F407VE-Debug for the STM32F407VE target")
    endif()
    message(STATUS "STM32F407VE core board / D2 + D3 / ${CMAKE_BUILD_TYPE}")
    target_compile_definitions(firmware PRIVATE STM32F407xx HSE_VALUE=8000000U)
    target_link_options(firmware PRIVATE -nostartfiles)
    set(ld_script "${CMAKE_CURRENT_SOURCE_DIR}/Firmware/Board/f407ve/STM32F407VETx_FLASH.ld")
elseif(ODRIVE_PLATFORM STREQUAL "ODRIVE_V3")
    set(ODRIVE_BOARD "v3.6-56V" CACHE STRING "ODrive hardware version and voltage")
    set(boards v3.1 v3.2 v3.3 v3.4-24V v3.4-48V v3.5-24V v3.5-48V v3.6-24V v3.6-56V)
    set_property(CACHE ODRIVE_BOARD PROPERTY STRINGS ${boards})
    if(NOT ODRIVE_BOARD IN_LIST boards)
        message(FATAL_ERROR "Unknown ODRIVE_BOARD=${ODRIVE_BOARD}. Choose one of: ${boards}")
    endif()
    string(SUBSTRING "${ODRIVE_BOARD}" 3 1 board_minor)
    if(ODRIVE_BOARD MATCHES "-([0-9]+)V$")
        set(board_voltage "${CMAKE_MATCH_1}")
    else()
        set(board_voltage 24)
    endif()
    message(STATUS "ODrive ${ODRIVE_BOARD} / STM32F405RG / ${CMAKE_BUILD_TYPE}")
    target_compile_definitions(firmware PRIVATE STM32F405xx
        HW_VERSION_MAJOR=3 HW_VERSION_MINOR=${board_minor} HW_VERSION_VOLTAGE=${board_voltage}
        FIBRE_ENABLE_SERVER=1 FIBRE_ENABLE_CLIENT=0 FIBRE_ALLOW_HEAP=0 FIBRE_ENABLE_EVENT_LOOP=0
        FIBRE_MAX_LOG_VERBOSITY=0 FIBRE_DEFAULT_LOG_VERBOSITY=2 FIBRE_ENABLE_LIBUSB_BACKEND=0
        FIBRE_ENABLE_TCP_CLIENT_BACKEND=0 FIBRE_ENABLE_TCP_SERVER_BACKEND=0)
    set(ld_script "${CMAKE_CURRENT_SOURCE_DIR}/Firmware/Board/v3/STM32F405RGTx_FLASH.ld")
    target_link_options(firmware PRIVATE -Wl,-u,_printf_float,-u,_scanf_float)
else()
    message(FATAL_ERROR "Unknown ODRIVE_PLATFORM=${ODRIVE_PLATFORM}")
endif()
add_subdirectory(Firmware)

set(cpu_flags -mcpu=cortex-m4 -mthumb -mfloat-abi=hard -mfpu=fpv4-sp-d16)
target_compile_definitions(firmware PRIVATE USE_HAL_DRIVER ARM_MATH_CM4 FPU_FPV4
    "__weak=__attribute__((weak))" "__packed=__attribute__((__packed__))")
target_compile_options(firmware PRIVATE ${cpu_flags} ${build_options}
    -ffunction-sections -fdata-sections -Wall -Wdouble-promotion -Wfloat-conversion
    -Wno-psabi -Wno-nonnull $<$<COMPILE_LANGUAGE:CXX>:-Wno-register>
    "$<$<COMPILE_LANGUAGE:ASM>:-x;assembler-with-cpp>")

set_property(TARGET firmware APPEND PROPERTY LINK_DEPENDS "${ld_script}")
target_link_options(firmware PRIVATE ${cpu_flags} -T${ld_script} --specs=nosys.specs
    "-Wl,-Map=${output}.map,--cref,--gc-sections,-u,uxTopUsedPriority")
target_link_libraries(firmware PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/Firmware/ThirdParty/CMSIS/Lib/GCC/libarm_cortexM4lf_math.a" c m nosys)
add_custom_command(TARGET firmware POST_BUILD
    BYPRODUCTS "${output}.bin" "${output}.hex" "${output}.map"
    COMMAND "${CMAKE_OBJCOPY}" -O ihex "$<TARGET_FILE:firmware>" "${output}.hex"
    COMMAND "${CMAKE_OBJCOPY}" -O binary "$<TARGET_FILE:firmware>" "${output}.bin"
    COMMAND "${ARM_BIN}/arm-none-eabi-size${host_suffix}" "$<TARGET_FILE:firmware>"
    VERBATIM)

add_custom_target(flash
    COMMAND "${JLINK_DIR}/${jlink_commander}" -NoGui 1 -ExitOnError 1 -AutoConnect 1
            -Device "${ESW_DEBUG_DEVICE}" -If "${ESW_DEBUG_INTERFACE}" -Speed "${ESW_DEBUG_SPEED}"
            -CommandFile "${CMAKE_CURRENT_SOURCE_DIR}/cmake/flash.jlink"
    WORKING_DIRECTORY "${bin_dir}" DEPENDS firmware USES_TERMINAL VERBATIM)
