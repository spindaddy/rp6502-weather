cmake_minimum_required(VERSION 3.20)

project(RP6502-CHAT C ASM)

add_subdirectory(tools)

add_executable(chat)
rp6502_executable(chat
    DATA 0x200
    RESET 0x200
)
target_sources(chat PRIVATE
    src/main.c
)
