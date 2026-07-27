cmake_minimum_required(VERSION 3.20)

project(RP6502-WEATHER C ASM)

add_subdirectory(tools)

add_executable(weather)
rp6502_executable(weather
    DATA 0x200
    RESET 0x200
)
target_sources(weather PRIVATE
    src/main.c
)
