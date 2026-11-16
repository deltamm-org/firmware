# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Tommi Tauriainen

# Predictive-text dictionaries. DMM_DICTIONARIES chooses the languages
# that get one; the others are written without prediction. Each is built
# from a word list with counts: the one in third_party/words unless
# another is given (tools/dictgen/dictgen.py describes the list format).
set(DMM_DICTIONARY_LANGUAGES en fi)
set(DMM_DICTIONARIES "en" CACHE STRING
    "Languages with a predictive-text dictionary: any of en, fi, separated by ; or , (empty for none)")
set(DMM_WORDS_EN "${PROJECT_SOURCE_DIR}/third_party/words/en.txt" CACHE FILEPATH "English word list with counts, for predictive text")
set(DMM_WORDS_FI "${PROJECT_SOURCE_DIR}/third_party/words/fi.txt" CACHE FILEPATH "Finnish word list with counts, for predictive text")
set(DMM_DICTIONARY_WORDS_EN 20000 CACHE STRING "Words kept in the English dictionary")
set(DMM_DICTIONARY_WORDS_FI 30000 CACHE STRING "Words kept in the Finnish dictionary")
set(DMM_DICTIONARY_OPTIONS_EN "" CACHE STRING "Further dictgen options for English, for example --fold safe")
set(DMM_DICTIONARY_OPTIONS_FI "" CACHE STRING "Further dictgen options for Finnish, for example --fold safe")

# The function each language's dictionary source defines in
# dmm::services::dictionaries.
set(DMM_DICTIONARY_FUNCTION_EN english)
set(DMM_DICTIONARY_FUNCTION_FI finnish)

# The chosen languages, checked, for every directory that includes this.
get_property(dmm_dictionaries_checked GLOBAL PROPERTY DMM_DICTIONARIES_CHOSEN SET)
if(NOT dmm_dictionaries_checked)
    string(REPLACE "," ";" chosen "${DMM_DICTIONARIES}")
    list(TRANSFORM chosen STRIP)
    list(REMOVE_ITEM chosen "")
    list(REMOVE_DUPLICATES chosen)
    list(JOIN DMM_DICTIONARY_LANGUAGES ", " known)
    foreach(lang IN LISTS chosen)
        if(NOT lang IN_LIST DMM_DICTIONARY_LANGUAGES)
            message(FATAL_ERROR "DMM_DICTIONARIES: no language '${lang}'; choose from ${known}")
        endif()
    endforeach()
    if(chosen)
        list(JOIN chosen ", " text)
        message(STATUS "Predictive-text dictionaries: ${text}")
    else()
        message(STATUS "Predictive-text dictionaries: none")
    endif()
    set_property(GLOBAL PROPERTY DMM_DICTIONARIES_CHOSEN "${chosen}")
endif()

# Defines DMM_DICTIONARY_<LANG> on @p target for each chosen language.
function(dmm_dictionary_definitions target)
    get_property(chosen GLOBAL PROPERTY DMM_DICTIONARIES_CHOSEN)
    foreach(lang IN LISTS chosen)
        string(TOUPPER ${lang} upper)
        target_compile_definitions(${target} PRIVATE DMM_DICTIONARY_${upper})
    endforeach()
endfunction()

# Adds the chosen languages' dictionaries to @p target.
function(dmm_dictionaries target)
    get_property(chosen GLOBAL PROPERTY DMM_DICTIONARIES_CHOSEN)
    if(NOT chosen)
        return()
    endif()
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(tool ${PROJECT_SOURCE_DIR}/tools/dictgen/dictgen.py)
    foreach(lang IN LISTS chosen)
        string(TOUPPER ${lang} upper)
        set(words "${DMM_WORDS_${upper}}")
        if(NOT EXISTS "${words}")
            message(FATAL_ERROR "DMM_WORDS_${upper}: '${words}' does not exist")
        endif()
        set(out ${CMAKE_CURRENT_BINARY_DIR}/dictionary_${lang}.cpp)
        separate_arguments(options UNIX_COMMAND "${DMM_DICTIONARY_OPTIONS_${upper}}")
        add_custom_command(OUTPUT ${out}
            COMMAND Python3::Interpreter -I ${tool} ${lang} ${words} ${out} ${DMM_DICTIONARY_FUNCTION_${upper}}
                    --max-words ${DMM_DICTIONARY_WORDS_${upper}} ${options}
            DEPENDS ${tool} ${words}
            COMMENT "Building the ${lang} dictionary"
            VERBATIM)
        target_sources(${target} PRIVATE ${out})
    endforeach()
    dmm_dictionary_definitions(${target})
endfunction()
