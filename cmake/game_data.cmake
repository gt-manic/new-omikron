# Files derived from the original game, generated at build time by tools/generate.py rather than committed: the C++ tables read
# from Runtime.exe (OMIKRON_GAME_TABLES, compiled into omikron_core) and the test references (target omikron_goldens).

set(OMIKRON_GAME_DIR "$ENV{OMIKRON_GAME_DIR}" CACHE PATH "Original game folder (with Runtime.exe), source of the generated tables")
if(NOT EXISTS "${OMIKRON_GAME_DIR}/Runtime.exe")
  message(FATAL_ERROR "Runtime.exe not found in OMIKRON_GAME_DIR (\"${OMIKRON_GAME_DIR}\"). The build generates tables from the "
                      "original game: set the OMIKRON_GAME_DIR environment variable (or -DOMIKRON_GAME_DIR=...) to the game folder.")
endif()

find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
execute_process(COMMAND "${Python3_EXECUTABLE}" -c "import capstone" RESULT_VARIABLE omikron_capstone_missing OUTPUT_QUIET ERROR_QUIET)
if(omikron_capstone_missing)
  message(FATAL_ERROR "The Python module capstone is missing for ${Python3_EXECUTABLE}: run \"${Python3_EXECUTABLE} -m pip install capstone\".")
endif()

set(OMIKRON_GENERATED_DATA_DIR "${CMAKE_BINARY_DIR}/game_data")
set(omikron_generate "${CMAKE_SOURCE_DIR}/tools/generate.py")
file(GLOB omikron_generator_scripts CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/tools/*.py" "${CMAKE_SOURCE_DIR}/tools/ref/*.py")
# Rewritten only when the game folder changes, so that a different folder regenerates everything.
file(CONFIGURE OUTPUT "${OMIKRON_GENERATED_DATA_DIR}/game_dir.txt" CONTENT "${OMIKRON_GAME_DIR}\n")

foreach(group tables goldens)
  execute_process(COMMAND "${Python3_EXECUTABLE}" "${omikron_generate}" ${group} --list
                  OUTPUT_VARIABLE omikron_list OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
  string(REPLACE "\n" ";" omikron_list "${omikron_list}")
  list(TRANSFORM omikron_list PREPEND "${OMIKRON_GENERATED_DATA_DIR}/")
  set(omikron_${group} ${omikron_list})
endforeach()

# Tables: only their own scripts as dependencies, so that editing a test generator does not rebuild the engine.
add_custom_command(
  OUTPUT ${omikron_tables}
  COMMAND "${Python3_EXECUTABLE}" "${omikron_generate}" tables --game-dir "${OMIKRON_GAME_DIR}" --out-dir "${OMIKRON_GENERATED_DATA_DIR}"
  DEPENDS "${omikron_generate}" "${CMAKE_SOURCE_DIR}/tools/pe.py" "${CMAKE_SOURCE_DIR}/tools/table_names.tsv"
          "${CMAKE_SOURCE_DIR}/tools/gen_ui_tables.py" "${CMAKE_SOURCE_DIR}/tools/gen_option_table.py"
          "${CMAKE_SOURCE_DIR}/tools/gen_key_name_table.py" "${CMAKE_SOURCE_DIR}/tools/gen_area_map_tables.py"
          "${OMIKRON_GAME_DIR}/Runtime.exe" "${OMIKRON_GENERATED_DATA_DIR}/game_dir.txt"
  COMMENT "Generating the tables read from Runtime.exe"
  VERBATIM)
set(OMIKRON_GAME_TABLES ${omikron_tables})

add_custom_command(
  OUTPUT ${omikron_goldens}
  COMMAND "${Python3_EXECUTABLE}" "${omikron_generate}" goldens --game-dir "${OMIKRON_GAME_DIR}" --out-dir "${OMIKRON_GENERATED_DATA_DIR}"
  DEPENDS ${omikron_tables} ${omikron_generator_scripts} "${OMIKRON_GAME_DIR}/Runtime.exe" "${OMIKRON_GENERATED_DATA_DIR}/game_dir.txt"
  COMMENT "Generating the test references from the original game (a few minutes)"
  USES_TERMINAL
  VERBATIM)
add_custom_target(omikron_goldens DEPENDS ${omikron_goldens})
