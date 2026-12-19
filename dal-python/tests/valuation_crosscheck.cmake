execute_process(
    COMMAND "${LAB}" all
    COMMAND "${PYTHON}" "${CMAKE_CURRENT_LIST_DIR}/../examples/031.valuation_crosscheck.py"
    COMMAND_ERROR_IS_FATAL ANY)
