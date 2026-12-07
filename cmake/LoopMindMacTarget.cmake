# The oldest macOS LoopMind and its plugins run on: 14.0 (Sonoma), for Apple silicon and Intel.
# Included before project() by the app and by each plugin built standalone, so every build sets it
# (an empty cached value from an older configure is replaced). Pass -DCMAKE_OSX_DEPLOYMENT_TARGET=x
# to override.
include_guard(GLOBAL)
if(NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "14.0" CACHE STRING "Minimum macOS version" FORCE)
endif()
