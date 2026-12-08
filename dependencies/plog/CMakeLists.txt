message(STATUS "Fetching plog...")

FetchContent_Declare(
    plog
    GIT_REPOSITORY "https://github.com/SergiusTheBest/plog.git"
    GIT_TAG        "1.1.10"
    GIT_SHALLOW    TRUE
)

FetchContent_MakeAvailable(plog)
