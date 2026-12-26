cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(thunderboard_gemini_ble)

target_sources(app PRIVATE
    src/main.c
    src/adpcm.c
    src/imu_gestures.c
    src/ble_voice_service.c
)
