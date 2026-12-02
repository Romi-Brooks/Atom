add_executable(Example_Homeless
    Source/Homeless.cpp
    Source/Content/ContentMount.cpp
    Source/Content/LocalPlaylist.cpp
    Source/Debug/PromenadeDebugger.cpp
    Source/Scene/PromenadeScreen.cpp
    Source/Scene/PromenadeAssets.cpp
    Source/Scene/PromenadeAreas.cpp
    Source/Scene/PromenadeWalker.cpp
    Source/Scene/PromenadeWeather.cpp
    Source/Scene/Pedestrians.cpp
    Source/Scene/SceneAudio.cpp
    Source/Scene/Traffic.cpp
    Source/Scene/WaterReflection.cpp
    Source/UI/GameOverlay.cpp
    Source/UI/GameOverlayMenu.cpp
    Source/UI/GameOverlayPlayer.cpp
    Source/UI/InterfaceFonts.cpp
    Source/UI/MainMenuScreen.cpp
)
target_compile_features(Example_Homeless PRIVATE cxx_std_23)
target_include_directories(Example_Homeless PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/Source")
atom_link_libraries(Example_Homeless PRIVATE
    Atom_Runtime Atom_World2D Atom_Render_Resources Atom_Media Atom_Debugger Atom_Concurrency Atom_Random Atom_Image
    Atom_ApplicationPaths Atom_FS Atom_Log)
set(game_directory "${CMAKE_BINARY_DIR}/AtomExample/Homeless")
set_target_properties(Example_Homeless PROPERTIES
    OUTPUT_NAME Homeless
    RUNTIME_OUTPUT_DIRECTORY "${game_directory}")
get_property(multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(multi_config)
    string(APPEND game_directory "/$<CONFIG>")
endif()

atom_application(Example_Homeless WINDOWED ICON Assets/Homeless.ico)

get_property(shader_directory TARGET Atom_Shaders PROPERTY ATOM_SHADER_DIRECTORY)
get_property(shader_files TARGET Atom_Shaders PROPERTY ATOM_SHADER_FILES)

set(staged_stamp "${CMAKE_CURRENT_BINARY_DIR}/Example_Homeless_assets-$<CONFIG>.stamp")
set(stage_commands
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${shader_directory}" "${game_directory}/Shaders"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${game_directory}/Music")
set(stage_depends Atom_Shaders ${shader_files})
if(MINGW AND TARGET Atom_Mingw_Runtime_DLL)
    # MinGW links libstdc++/libgcc statically, but the threading runtime stays a
    # DLL; ship it next to the executable.
    list(APPEND stage_commands COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_BINARY_DIR}/libwinpthread-1.dll" "${game_directory}")
    list(APPEND stage_depends Atom_Mingw_Runtime_DLL "${ATOM_MINGW_RUNTIME_DLL}")
endif()
add_custom_command(OUTPUT "${staged_stamp}"
    ${stage_commands}
    COMMAND ${CMAKE_COMMAND} -E touch "${staged_stamp}"
    DEPENDS ${stage_depends}
    VERBATIM)

function(homeless_pack_content package source_directory)
    set(source_directory "${CMAKE_CURRENT_SOURCE_DIR}/${source_directory}")
    file(GLOB_RECURSE content_files CONFIGURE_DEPENDS LIST_DIRECTORIES false "${source_directory}/*")
    set(content_manifest "${CMAKE_CURRENT_BINARY_DIR}/${package}_content.txt")
    # A removed input also invalidates an existing archive.
    file(GENERATE OUTPUT "${content_manifest}" CONTENT "${content_files}\n")

    set(output "${game_directory}/Packages/${package}.apkg")
    add_custom_command(OUTPUT "${output}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${game_directory}/Packages"
        COMMAND $<TARGET_FILE:Atom_Tool_Packager> pack "${source_directory}" "${output}"
        DEPENDS Atom_Tool_Packager "${content_manifest}" ${content_files}
        VERBATIM)
endfunction()

homeless_pack_content(Homeless Content)
# HomelessMenu.apkg is intentionally not built here: it carries the
# application-supplied CJK font, and the repository does not ship font files.
# Build it with the Packager tool (MenuContent + Fonts/MicrosoftYaHei.ttc) and
# place it next to Homeless.apkg.
add_custom_target(Example_Homeless_Content DEPENDS "${staged_stamp}"
    "${game_directory}/Packages/Homeless.apkg")
add_dependencies(Example_Homeless Example_Homeless_Content)
add_custom_target(Example_Homeless_Package DEPENDS Example_Homeless)
