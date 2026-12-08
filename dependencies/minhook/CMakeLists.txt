message(STATUS "Fetching minhook...")

FetchContent_Declare(
    minhook
    GIT_REPOSITORY "https://github.com/TsudaKageyu/minhook.git"
    GIT_TAG        "v1.3.4"
    GIT_SHALLOW    TRUE
)

FetchContent_MakeAvailable(minhook)
