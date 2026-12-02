cmake_minimum_required(VERSION 3.29)
project(D2RLStreamChat VERSION 1.3.1 LANGUAGES CXX RC)

include(FetchContent)

# Disable SDK examples and tests to keep build lean and fast
set(D2RLPLUGIN_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)

# Check for a sibling PluginSDK checkout, otherwise fetch it via Git
set(_sdk_dir "")
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../PluginSDK-master/CMakeLists.txt")
    set(_sdk_dir "${CMAKE_CURRENT_SOURCE_DIR}/../PluginSDK-master")
elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../PluginSDK/CMakeLists.txt")
    set(_sdk_dir "${CMAKE_CURRENT_SOURCE_DIR}/../PluginSDK")
endif()

if(_sdk_dir)
    message(STATUS "D2RLStreamChat: using local Plugin SDK at ${_sdk_dir}")
    add_subdirectory("${_sdk_dir}" "${CMAKE_CURRENT_BINARY_DIR}/pluginsdk-local" EXCLUDE_FROM_ALL)
else()
    # Pinned on purpose: SDK 0.4.0 (plugin ABI 5 headers), commit 27491ca. Following
    # master rebuilt this plugin against newer headers with no source change, and
    # because the .rc takes its manifest ABI from the headers that silently moved
    # the minimum loader version. Bump this by hand when the SDK is taken up.
    FetchContent_Declare(
        PluginSDK
        GIT_REPOSITORY https://github.com/D2RLoader/PluginSDK.git
        GIT_TAG 27491caea045acb3b1715ac13a95508c665163be
    )
    FetchContent_MakeAvailable(PluginSDK)
endif()

# Generate the default d2rl-streamchat.toml dynamically in the build directory
set(GENERATED_DEFAULT_TOML "${CMAKE_CURRENT_BINARY_DIR}/d2rl-streamchat.toml")
file(WRITE "${GENERATED_DEFAULT_TOML}"
"# ==============================================================================
# D2R Stream Chat Configuration
# Injects Twitch and YouTube live chat directly into D2R native in-game chat.
# ==============================================================================

[general]
# Chat layout style:
# \"single\"  = Prefix, name, and message on 1 line (uses prefix_color).
# \"twoline\" = Prefix + name on line 1 (prefix_color), message indented on line 2 (message_color).
#     This allows distinct colors for name and message with the tradeoff of taking more chat space.
layout = \"twoline\"

# Filter out automated bot commands starting with '!' (true = hide, false = show)
filter_bot_commands = true

# Platform tag style: \"ttv\", \"twitch\", or \"none\"
prefix_mode = \"twitch\"

# YouTube platform tag style: \"yt\", \"youtube\", or \"none\"
youtube_prefix_mode = \"youtube\"

# Enable developer diagnostic and testing commands (/testcolor, /testchat, etc.)
# Anyone can set this to true to help with troubleshooting and testing without recompiling!
enable_dev_commands = false

[twitch]
enabled = true
# Your Twitch channel name (e.g. \"mrllamasc\")
channel = \"\"
username = \"\"
# Optional OAuth token to send replies back to Twitch using /tr.
# If left blank, you will still receive live chat in read-only mode anonymously.
# (\"https://twitchtokengenerator.com/\")
# With a token, /tr also shows your message in chat the way a sent Twitch line looks.
oauth = \"\"
# Color for the [Twitch] tag and username
# Working options: white, red, green, blue, gold, gray, tan, orange, yellow, dark_green, purple, light_green
# Note: \"black\" is supported but hard to see against the dark background.
prefix_color = \"purple\"
# Twitch message text color ( This is ignored if you are in layout single mode. )
message_color = \"white\"

[youtube]
enabled = true
# Your YouTube handle or channel name (e.g. \"@MrLlamaSC\")
# Automatically detects when you go live without needing a video ID!
channel = \"\"
# Color for the [YT] tag and username
# Working options: red, gold, white, green, blue, gray, tan, orange, yellow, dark_green, purple, light_green
# Note: \"black\" is supported but hard to see against the dark background.
prefix_color = \"red\"
# YouTube message text color ( This is ignored if you are in layout single mode. )
message_color = \"white\"
")

# Plugin DLL Target
add_library(D2RLStreamChat SHARED
    d2rl-streamchat.cpp
    d2rl-streamchat.rc
)

# The .rc manifest ABI must match the one PluginInfo declares.
target_include_directories(D2RLStreamChat PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(D2RLStreamChat PRIVATE D2RLPlugin::D2RLPlugin)
target_compile_features(D2RLStreamChat PRIVATE cxx_std_20)

# PluginInfo::version and the log banners come from this, so they cannot drift
# away from the release package name.
target_compile_definitions(D2RLStreamChat PRIVATE D2RL_STREAMCHAT_VERSION="${PROJECT_VERSION}")

set_target_properties(D2RLStreamChat PROPERTIES
    OUTPUT_NAME "d2rl-streamchat"
)

# Embed the dynamically generated default configuration
d2rlplugin_embed_config(
    TARGET D2RLStreamChat
    FILE "${GENERATED_DEFAULT_TOML}"
)

# Optional self-signed Authenticode signature, for local release builds.
# A self-signed certificate is not trusted on anyone else's Windows, so this
# proves the file is ours, not that a publisher is trusted. CI signs with the
# same certificate after the build (see .github/workflows/release.yml), so CI
# configures with this OFF to avoid signing the DLL twice.
option(D2RL_SIGN_SELF "Self-sign the built DLL with a local CN=GhostDragon14712 certificate" OFF)
if(D2RL_SIGN_SELF)
    if(NOT WIN32)
        message(FATAL_ERROR "D2RL_SIGN_SELF is only supported on Windows")
    endif()
    find_program(D2RL_POWERSHELL NAMES pwsh powershell)
    if(NOT D2RL_POWERSHELL)
        message(FATAL_ERROR "D2RL_SIGN_SELF needs PowerShell (pwsh or powershell)")
    endif()
    # Declared before the packaging command below so the DLL copied into the
    # release folder (and zip) is the signed one.
    add_custom_command(TARGET D2RLStreamChat POST_BUILD
        COMMAND "${D2RL_POWERSHELL}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_CURRENT_SOURCE_DIR}/scripts/self-sign.ps1"
            -Path "$<TARGET_FILE:D2RLStreamChat>"
            -CertificateOut "${CMAKE_BINARY_DIR}/self-sign/d2rl-streamchat-selfsigned.cer"
        COMMENT "Self-signing $<TARGET_FILE_NAME:D2RLStreamChat> (local testing only)"
        VERBATIM
    )
endif()

# Set up release directory: build/release/D2RL-StreamChat <version>/
set(RELEASE_ROOT_DIR "${CMAKE_BINARY_DIR}/release")
set(RELEASE_PKG_NAME "D2RL-StreamChat ${PROJECT_VERSION}")
set(RELEASE_PKG_DIR "${RELEASE_ROOT_DIR}/${RELEASE_PKG_NAME}")
# Dotted asset name (no spaces), matching the published release asset.
set(RELEASE_ZIP_FILE "${RELEASE_ROOT_DIR}/D2RL-StreamChat.${PROJECT_VERSION}.zip")

# Post-build packaging into release directory and .zip archive
add_custom_command(TARGET D2RLStreamChat POST_BUILD
    # 1. Package into release folder structure
    COMMAND ${CMAKE_COMMAND} -E make_directory "${RELEASE_PKG_DIR}/plugins"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${RELEASE_PKG_DIR}/config"
    COMMAND ${CMAKE_COMMAND} -E copy
        $<TARGET_FILE:D2RLStreamChat>
        "${RELEASE_PKG_DIR}/plugins/d2rl-streamchat.dll"
    COMMAND ${CMAKE_COMMAND} -E copy
        "${GENERATED_DEFAULT_TOML}"
        "${RELEASE_PKG_DIR}/config/d2rl-streamchat.toml"
    COMMAND ${CMAKE_COMMAND} -E copy
        "${CMAKE_CURRENT_SOURCE_DIR}/README.md"
        "${RELEASE_PKG_DIR}/README.md"
    COMMAND ${CMAKE_COMMAND} -E copy
        "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
        "${RELEASE_PKG_DIR}/LICENSE"
    # 2. Package release folder into .zip archive
    COMMAND ${CMAKE_COMMAND} -E chdir "${RELEASE_ROOT_DIR}" ${CMAKE_COMMAND} -E tar "cf" "${RELEASE_ZIP_FILE}" --format=zip "${RELEASE_PKG_NAME}"
    COMMENT "Packaging release to ${RELEASE_PKG_DIR} and creating ${RELEASE_ZIP_FILE}..."
)

# ------------------------------------------------------------------------------
# Optional Local Dev Overrides (Ignored by Git via CMakeLists.local.cmake)
# ------------------------------------------------------------------------------
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.local.cmake")
    include("${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.local.cmake")
endif()
