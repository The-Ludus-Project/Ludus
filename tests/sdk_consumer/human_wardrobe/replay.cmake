foreach(phase cook reopen)
    execute_process(COMMAND "${REPLAY}" "${phase}" "${FAMILY}" "${SAVE_DIRECTORY}"
        COMMAND_ERROR_IS_FATAL ANY)
endforeach()
