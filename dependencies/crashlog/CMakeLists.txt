message(STATUS "Fetching crashlog...")

FetchContent_Declare(
    crashlog
    GIT_REPOSITORY "https://github.com/huzun1/crashlog.git"
    GIT_TAG        "main"
    GIT_SHALLOW    TRUE
)

FetchContent_MakeAvailable(crashlog)
