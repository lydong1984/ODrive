set(hal ThirdParty/STM32F4xx_HAL_Driver)
set(rtos ThirdParty/FreeRTOS/Source)
set(usb ThirdParty/STM32_USB_Device_Library)
target_include_directories(firmware PRIVATE
    Board/v3/Inc ${hal}/Inc ThirdParty/CMSIS/Include ThirdParty/CMSIS/Device/ST/STM32F4xx/Include
    ${rtos}/include ${rtos}/CMSIS_RTOS ${rtos}/portable/GCC/ARM_CM4F
    ${usb}/Core/Inc ${usb}/Class/CDC/Inc)
target_sources(firmware PRIVATE
    FreeRTOS-openocd.c Board/v3/startup_stm32f405xx.s
    Board/v3/Src/main.c Board/v3/Src/system_stm32f4xx.c
    Board/v3/Src/stm32f4xx_hal_timebase_TIM.c Board/v3/Src/stm32f4xx_hal_msp.c
    ${rtos}/list.c ${rtos}/queue.c ${rtos}/tasks.c ${rtos}/CMSIS_RTOS/cmsis_os.c
    ${rtos}/portable/MemMang/heap_4.c ${rtos}/portable/GCC/ARM_CM4F/port.c
    ${hal}/Src/stm32f4xx_hal.c)
foreach(module IN ITEMS cortex gpio rcc tim tim_ex)
    target_sources(firmware PRIVATE "${hal}/Src/stm32f4xx_hal_${module}.c")
endforeach()

if(ODRIVE_PLATFORM STREQUAL "F407VE_CORE")
    target_include_directories(firmware BEFORE PRIVATE Board/f407ve MotorControl)
    target_compile_options(firmware PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>)
    target_sources(firmware PRIVATE Board/f407ve/main.c Board/f407ve/svpwm.cpp
        MotorControl/utils.cpp MotorControl/arm_sin_f32.c MotorControl/arm_cos_f32.c)
    return()
endif()

find_program(ODRIVE_PYTHON NAMES python3 python NAMES_PER_DIR
    HINTS "${PROJECT_SOURCE_DIR}/out/venv/Scripts" "${PROJECT_SOURCE_DIR}/out/venv/bin" REQUIRED)
execute_process(COMMAND "${ODRIVE_PYTHON}" -B -c "import yaml, jinja2, jsonschema"
    RESULT_VARIABLE missing_modules)
if(missing_modules)
    message(FATAL_ERROR "Run ${ODRIVE_PYTHON} -m pip install PyYAML Jinja2 jsonschema or set ODRIVE_PYTHON")
endif()

set(autogen "${CMAKE_CURRENT_BINARY_DIR}/autogen")
set(generator "${PROJECT_SOURCE_DIR}/tools/fibre-tools/interface_generator.py")
set(definitions "${CMAKE_CURRENT_SOURCE_DIR}/odrive-interface.yaml")
foreach(name IN ITEMS interfaces function_stubs endpoints type_info)
    set(template "${CMAKE_CURRENT_SOURCE_DIR}/fibre-cpp/${name}_template.j2")
    set(header "${autogen}/${name}.hpp")
    set(extra_args)
    if(name STREQUAL "endpoints")
        set(extra_args --generate-endpoints ODrive3)
    endif()
    add_custom_command(OUTPUT "${header}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${autogen}"
        COMMAND "${ODRIVE_PYTHON}" -B "${generator}" --definitions "${definitions}"
                --template "${template}" ${extra_args} --output "${header}"
        DEPENDS "${generator}" "${definitions}" "${template}" VERBATIM)
    list(APPEND headers "${header}")
endforeach()
add_custom_target(odrive_codegen
    BYPRODUCTS "${autogen}/version.c" "${autogen}/version.tmp"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${autogen}"
    COMMAND "${ODRIVE_PYTHON}" -B "${PROJECT_SOURCE_DIR}/tools/odrive/version.py" --output "${autogen}/version.tmp"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${autogen}/version.tmp" "${autogen}/version.c"
    DEPENDS ${headers} VERBATIM)
add_dependencies(firmware odrive_codegen)

target_include_directories(firmware PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}" . MotorControl fibre-cpp/include)

target_sources(firmware PRIVATE
    "${autogen}/version.c" syscalls.c Board/v3/board.cpp
    Board/v3/Src/tim.c Board/v3/Src/dma.c
    Board/v3/Src/freertos.c Board/v3/Src/usbd_conf.c
    Board/v3/Src/spi.c Board/v3/Src/usart.c Board/v3/Src/usbd_cdc_if.c
    Board/v3/Src/adc.c Board/v3/Src/usbd_desc.c
    Board/v3/Src/stm32f4xx_it.c Board/v3/Src/usb_device.c Board/v3/Src/can.c
    Board/v3/Src/gpio.c Board/v3/Src/i2c.c
    Drivers/DRV8301/drv8301.cpp Drivers/STM32/stm32_system.cpp Drivers/STM32/stm32_gpio.cpp
    Drivers/STM32/stm32_nvm.c Drivers/STM32/stm32_spi_arbiter.cpp
    MotorControl/utils.cpp MotorControl/arm_sin_f32.c MotorControl/arm_cos_f32.c
    MotorControl/low_level.cpp MotorControl/axis.cpp MotorControl/motor.cpp
    MotorControl/thermistor.cpp MotorControl/encoder.cpp MotorControl/endstop.cpp
    MotorControl/acim_estimator.cpp MotorControl/mechanical_brake.cpp MotorControl/controller.cpp
    MotorControl/foc.cpp MotorControl/open_loop_controller.cpp MotorControl/oscilloscope.cpp
    MotorControl/sensorless_estimator.cpp MotorControl/trapTraj.cpp MotorControl/pwm_input.cpp
    MotorControl/main.cpp
    communication/can/can_simple.cpp communication/can/odrive_can.cpp
    communication/communication.cpp communication/ascii_protocol.cpp
    communication/interface_uart.cpp communication/interface_usb.cpp communication/interface_i2c.cpp
    fibre-cpp/fibre.cpp fibre-cpp/channel_discoverer.cpp fibre-cpp/legacy_protocol.cpp
    ${rtos}/croutine.c ${rtos}/event_groups.c ${rtos}/stream_buffer.c ${rtos}/timers.c
    ${usb}/Core/Src/usbd_core.c ${usb}/Core/Src/usbd_ctlreq.c ${usb}/Core/Src/usbd_ioreq.c
    ${usb}/Class/CDC/Src/usbd_cdc.c ${hal}/Src/stm32f4xx_ll_usb.c)
foreach(module IN ITEMS adc adc_ex can dma dma_ex flash flash_ex flash_ramfunc
        i2c i2c_ex pcd pcd_ex pwr pwr_ex rcc_ex spi uart)
    target_sources(firmware PRIVATE "${hal}/Src/stm32f4xx_hal_${module}.c")
endforeach()
