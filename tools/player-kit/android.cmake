# The Android kit's CMake side (arm64-v8a, the NDK's toolchain file), as Mario
# Kart: Double Dash!!'s: included from CMakeLists.txt when ANDROID is set, and
# called from its player kit section, which sets kit_libraries. Android's
# runtime has no lifted code: the player's PC links the code it lifts from
# their own disc with it (android/build-apk.py, with the NDK through Gradle).
#   punchout_android_kit        android-kit/lib/libpunchout_android_kit.a, the
#                               kit's libraries merged into one archive
#   punchout_android_link_check the archive linked with stand-ins for the lifted
#                               code, as the app's libmain.so is
# package-android.py lays the kit out from these.
function(qilin_player_kit_android)
    set(archive "${CMAKE_BINARY_DIR}/android-kit/lib/libpunchout_android_kit.a")
    set(mri "CREATE \"${archive}\"\n")
    foreach(library IN LISTS kit_libraries)
        string(APPEND mri "ADDLIB \"$<TARGET_FILE:${library}>\"\n")
    endforeach()
    string(APPEND mri "SAVE\nEND\n")
    file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/android-kit/merge.mri" CONTENT "${mri}")
    add_custom_command(OUTPUT "${archive}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}/android-kit/lib"
        COMMAND "${CMAKE_COMMAND}" "-DAR=${CMAKE_AR}" "-DMRI=${CMAKE_BINARY_DIR}/android-kit/merge.mri"
                "-DOUT=${archive}" -P "${CMAKE_SOURCE_DIR}/tools/player-kit/merge.cmake"
        DEPENDS ${kit_libraries} "${CMAKE_BINARY_DIR}/android-kit/merge.mri"
        COMMENT "Merging the Android kit's libraries" VERBATIM)
    add_custom_target(punchout_android_kit DEPENDS "${archive}")
    # Whole archives keep SDL's JNI entry points and SDL_main: the Java
    # activity loads this one library (libmain.so), no separate SDL library.
    add_library(punchout_android_link_check SHARED tools/player-kit/link_check.cpp)
    target_include_directories(punchout_android_link_check PRIVATE runtime/include)
    target_link_libraries(punchout_android_link_check PRIVATE "-Wl,--whole-archive" "${archive}" "-Wl,--no-whole-archive"
                          SDL3::SDL3-static)
    target_link_options(punchout_android_link_check PRIVATE -Wl,--no-undefined -Wl,-z,max-page-size=16384)
    add_dependencies(punchout_android_link_check punchout_android_kit)
endfunction()
