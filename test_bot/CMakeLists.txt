add_executable(test_bot main.cpp)
target_link_libraries(test_bot PRIVATE fluxpp_shared)

add_custom_command(TARGET test_bot POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    "${CMAKE_SOURCE_DIR}/media"
    "$<TARGET_FILE_DIR:test_bot>/media"
)