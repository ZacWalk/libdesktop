# SDL3, which the platform's SDL backend (Linux and macOS) is written over, fetched at the pin in
# cmake/dd-dependencies.json. Its acquisition is here, beside the platform, the one layer that calls the window system.
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dependencies.cmake")
if(NOT TARGET SDL3::SDL3-static)
    dd_dependency_arguments("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dd-dependencies.json" sdl3
        libdesktop_sdl3_acquisition)
    foreach(option IN ITEMS SDL_SHARED SDL_TEST_LIBRARY SDL_TESTS SDL_EXAMPLES SDL_INSTALL SDL_CAMERA SDL_HAPTIC
                            SDL_HIDAPI SDL_JOYSTICK SDL_SENSOR SDL_POWER)
        set(${option} OFF CACHE BOOL "" FORCE)
    endforeach()
    set(SDL_STATIC ON CACHE BOOL "" FORCE)
    set(SDL_GPU ON CACHE BOOL "" FORCE)
    FetchContent_Declare(sdl3 ${libdesktop_sdl3_acquisition})
    FetchContent_MakeAvailable(sdl3)
endif()
