# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Tommi Tauriainen

# Predictive-text dictionaries, built from word lists with counts: those
# in third_party/words unless others are given (tools/dictgen/dictgen.py
# describes the list format); an empty one leaves the language without.
set(DMM_WORDS_EN "${PROJECT_SOURCE_DIR}/third_party/words/en.txt" CACHE FILEPATH "English word list with counts, for predictive text")
set(DMM_WORDS_FI "${PROJECT_SOURCE_DIR}/third_party/words/fi.txt" CACHE FILEPATH "Finnish word list with counts, for predictive text")
set(DMM_DICTIONARY_WORDS_EN 20000 CACHE STRING "Words kept in the English dictionary")
set(DMM_DICTIONARY_WORDS_FI 30000 CACHE STRING "Words kept in the Finnish dictionary")
set(DMM_DICTIONARY_OPTIONS_EN "" CACHE STRING "Further dictgen options for English, for example --fold safe")
set(DMM_DICTIONARY_OPTIONS_FI "" CACHE STRING "Further dictgen options for Finnish, for example --fold safe")

# Adds the dictionary for @p lang (en, fi) to @p target when its word list
# is set: the source defines dmm::services::dictionaries::<function>().
function(dmm_dictionary target lang function)
    string(TOUPPER ${lang} upper)
    set(words "${DMM_WORDS_${upper}}")
    if(NOT words)
        message(STATUS "No DMM_WORDS_${upper}: no ${lang} dictionary for predictive text")
        return()
    endif()
    if(NOT EXISTS "${words}")
        message(FATAL_ERROR "DMM_WORDS_${upper}: ${words} does not exist")
    endif()
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(out ${CMAKE_CURRENT_BINARY_DIR}/dictionary_${lang}.cpp)
    set(tool ${PROJECT_SOURCE_DIR}/tools/dictgen/dictgen.py)
    separate_arguments(options UNIX_COMMAND "${DMM_DICTIONARY_OPTIONS_${upper}}")
    add_custom_command(OUTPUT ${out}
        COMMAND Python3::Interpreter -I ${tool} ${lang} ${words} ${out} ${function} --max-words ${DMM_DICTIONARY_WORDS_${upper}}
                ${options}
        DEPENDS ${tool} ${words}
        COMMENT "Building the ${lang} dictionary"
        VERBATIM)
    target_sources(${target} PRIVATE ${out})
    target_compile_definitions(${target} PRIVATE DMM_DICTIONARY_${upper})
endfunction()
