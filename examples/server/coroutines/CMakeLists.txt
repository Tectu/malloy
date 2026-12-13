# Set a target name
set(TARGET malloy-example-server-coroutines)

# Create the executable
add_executable(${TARGET})

# Setup example
include(../example.cmake)
malloy_example_setup(${TARGET})

# Add source files
target_sources(
    ${TARGET}
    PRIVATE
        main.cpp
)

# The upstream request example needs the client
if (MALLOY_FEATURE_CLIENT)
    target_link_libraries(
        ${TARGET}
        PRIVATE
            malloy-client
    )

    target_compile_definitions(
        ${TARGET}
        PRIVATE
            MALLOY_EXAMPLE_WITH_CLIENT
    )
endif()
