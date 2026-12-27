cmake_minimum_required(VERSION 3.21)
project(orpheus VERSION 1.4.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
# build/compile_commands.json : permet à clangd (éditeur) de trouver les en-têtes Qt.
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Qml Quick QuickControls2 Sql Network)
# MPRIS (contrôle depuis le bureau) passe par D-Bus : Linux uniquement.
if(UNIX AND NOT APPLE AND NOT ANDROID)
    set(ORPHEUS_MPRIS ON)
    find_package(Qt6 REQUIRED COMPONENTS DBus)
endif()
if(ANDROID)
    # Pas de libmpv sous Android : lecture par Qt Multimedia. Svg : icônes de l'interface.
    find_package(Qt6 REQUIRED COMPONENTS Multimedia Svg)
elseif(WIN32)
    # MSYS2 : pkg-config y renvoie des chemins « /ucrt64/… » illisibles pour CMake ;
    # libmpv est donc cherchée directement (préfixe du compilateur MinGW).
    find_path(MPV_INCLUDE_DIR mpv/client.h REQUIRED)
    find_library(MPV_LIBRARY NAMES mpv libmpv REQUIRED)
    add_library(PkgConfig::MPV UNKNOWN IMPORTED)
    set_target_properties(PkgConfig::MPV PROPERTIES
        IMPORTED_LOCATION ${MPV_LIBRARY}
        INTERFACE_INCLUDE_DIRECTORIES ${MPV_INCLUDE_DIR})
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(MPV REQUIRED IMPORTED_TARGET mpv)
    # Homebrew (macOS) : mpv.pc dépend de libarchive (keg-only) ; sans PKG_CONFIG_PATH,
    # pkg-config trouve la version mais renvoie des flags vides. Repli direct sur les fichiers.
    if(APPLE AND NOT MPV_INCLUDE_DIRS)
        find_path(MPV_INCLUDE_DIR mpv/client.h HINTS /opt/homebrew/include /usr/local/include REQUIRED)
        find_library(MPV_LIBRARY NAMES mpv HINTS /opt/homebrew/lib /usr/local/lib REQUIRED)
        target_include_directories(PkgConfig::MPV INTERFACE "${MPV_INCLUDE_DIR}")
        target_link_libraries(PkgConfig::MPV INTERFACE "${MPV_LIBRARY}")
    endif()
endif()

qt_standard_project_setup(REQUIRES 6.5)

# Cœur réutilisable (testé séparément de l'interface).
add_library(orpheus_core STATIC
    src/Paths.cpp
    src/Track.cpp
    src/Database.cpp
    src/Matcher.cpp
    src/YtDlp.cpp
    src/Downloader.cpp
    src/Spotify.cpp
    src/SpotifyWeb.cpp
    src/Lyrics.cpp
    src/LyricsService.cpp
    src/GenreService.cpp
    src/Resolver.cpp
    src/Importer.cpp
    src/Jam.cpp
    src/UpdateChecker.cpp
)
if(ANDROID)
    target_sources(orpheus_core PRIVATE src/AndroidBridge.cpp)
endif()
target_include_directories(orpheus_core PUBLIC src)
# Mises à jour : version locale (celle du projet) comparée à la dernière release GitHub.
set(ORPHEUS_REPO "killex8569/Orpheus" CACHE STRING "Dépôt GitHub dont les releases sont suivies")
target_compile_definitions(orpheus_core PRIVATE ORPHEUS_VERSION="${PROJECT_VERSION}" ORPHEUS_REPO="${ORPHEUS_REPO}")
# Version empaquetée (ex. « rpm ») : la mise à jour passe par le nouveau paquet de la release.
set(ORPHEUS_PACKAGE "" CACHE STRING "Format de paquet (rpm…) ; vide pour une compilation depuis les sources")
if(ORPHEUS_PACKAGE)
    target_compile_definitions(orpheus_core PRIVATE ORPHEUS_PACKAGE="${ORPHEUS_PACKAGE}")
endif()
# Dossier des sources : sert à proposer la bonne commande de mise à jour (git pull).
set_source_files_properties(src/UpdateChecker.cpp PROPERTIES COMPILE_DEFINITIONS ORPHEUS_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_link_libraries(orpheus_core PUBLIC Qt6::Core Qt6::Gui Qt6::Sql Qt6::Network)
target_compile_options(orpheus_core PRIVATE -Wall -Wextra)

qt_add_executable(orpheus
    src/main.cpp
    src/Player.cpp
    src/TrackModel.cpp
    src/Backend.cpp
    src/JamController.cpp
    src/AudioEngine.h
)
target_link_libraries(orpheus PRIVATE orpheus_core Qt6::Gui Qt6::Qml Qt6::Quick Qt6::QuickControls2)
if(ANDROID)
    target_sources(orpheus PRIVATE src/AudioEngineQt.cpp src/AndroidMedia.cpp)
    target_link_libraries(orpheus PRIVATE Qt6::Multimedia Qt6::Svg)
    # Manifeste, build.gradle (youtubedl-android), code Java et icônes : dossier android/.
    math(EXPR ORPHEUS_VERSION_CODE "${PROJECT_VERSION_MAJOR} * 10000 + ${PROJECT_VERSION_MINOR} * 100 + ${PROJECT_VERSION_PATCH}")
    set_target_properties(orpheus PROPERTIES
        QT_ANDROID_PACKAGE_SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/android
        QT_ANDROID_VERSION_NAME ${PROJECT_VERSION}
        QT_ANDROID_VERSION_CODE ${ORPHEUS_VERSION_CODE}
        QT_ANDROID_TARGET_SDK_VERSION 35)
    # HTTPS (Spotify, paroles, mises à jour) : Qt n'embarque pas OpenSSL sous Android.
    include(FetchContent)
    FetchContent_Declare(android_openssl
        DOWNLOAD_EXTRACT_TIMESTAMP true
        URL https://github.com/KDAB/android_openssl/archive/refs/heads/master.zip)
    FetchContent_MakeAvailable(android_openssl)
    include(${android_openssl_SOURCE_DIR}/android_openssl.cmake)
    add_android_openssl_libraries(orpheus)
else()
    target_sources(orpheus PRIVATE src/AudioEngineMpv.cpp)
    target_link_libraries(orpheus PRIVATE PkgConfig::MPV)
endif()
target_compile_options(orpheus PRIVATE -Wall -Wextra)
if(ORPHEUS_MPRIS)
    target_sources(orpheus PRIVATE src/Mpris.cpp)
    target_link_libraries(orpheus PRIVATE Qt6::DBus)
    target_compile_definitions(orpheus PRIVATE ORPHEUS_MPRIS)
endif()

if(WIN32)
    # Application graphique (pas de console) ; icône de l'exécutable.
    set_target_properties(orpheus PROPERTIES WIN32_EXECUTABLE ON)
    target_sources(orpheus PRIVATE packaging/windows/orpheus.rc)
elseif(APPLE)
    # Orpheus.app ; l'icône .icns est produite depuis le SVG (rsvg-convert + iconutil).
    find_program(RSVG_CONVERT rsvg-convert REQUIRED)
    find_program(ICONUTIL iconutil REQUIRED)
    set(ICNS ${CMAKE_CURRENT_BINARY_DIR}/orpheus.icns)
    set(ICONSET ${CMAKE_CURRENT_BINARY_DIR}/orpheus.iconset)
    set(ICON_COMMANDS COMMAND ${CMAKE_COMMAND} -E make_directory ${ICONSET})
    foreach(s 16 32 128 256 512)
        math(EXPR s2 "${s} * 2")
        list(APPEND ICON_COMMANDS
            COMMAND ${RSVG_CONVERT} -w ${s} -h ${s} ${CMAKE_CURRENT_SOURCE_DIR}/icons/orpheus.svg -o ${ICONSET}/icon_${s}x${s}.png
            COMMAND ${RSVG_CONVERT} -w ${s2} -h ${s2} ${CMAKE_CURRENT_SOURCE_DIR}/icons/orpheus.svg -o ${ICONSET}/icon_${s}x${s}@2x.png)
    endforeach()
    add_custom_command(OUTPUT ${ICNS} ${ICON_COMMANDS}
        COMMAND ${ICONUTIL} -c icns ${ICONSET} -o ${ICNS}
        DEPENDS icons/orpheus.svg VERBATIM)
    set_source_files_properties(${ICNS} PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    target_sources(orpheus PRIVATE ${ICNS})
    set_target_properties(orpheus PROPERTIES
        MACOSX_BUNDLE ON
        OUTPUT_NAME Orpheus
        MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/packaging/macos/Info.plist.in
        MACOSX_BUNDLE_GUI_IDENTIFIER io.github.killex8569.orpheus
        MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
        MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION})
endif()

# Doit précéder qt_add_qml_module. Les fichiers QML sont placés à la racine du module
# (sinon l'import implicite du dossier qml/ masquerait le singleton OTheme).
set_source_files_properties(qml/OTheme.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
file(GLOB QML_SOURCES RELATIVE ${CMAKE_CURRENT_SOURCE_DIR} qml/*.qml)
foreach(f ${QML_SOURCES})
    get_filename_component(name ${f} NAME)
    set_source_files_properties(${f} PROPERTIES QT_RESOURCE_ALIAS ${name})
endforeach()
file(GLOB ICONS RELATIVE ${CMAKE_CURRENT_SOURCE_DIR} icons/*.svg)
# Paquets de distribution : QML précompilé en bytecode seulement. La compilation en C++
# (par défaut) utilise l'API privée de Qt, ce qui lierait le paquet à une version exacte
# de Qt et bloquerait les mises à jour de Qt de la distribution.
if(ORPHEUS_PACKAGE)
    set_target_properties(orpheus PROPERTIES QT_QMLCACHEGEN_ARGUMENTS "--only-bytecode")
endif()
qt_add_qml_module(orpheus
    URI Orpheus
    VERSION 1.0
    QML_FILES
        qml/Main.qml
        qml/OTheme.qml
        qml/Icon.qml
        qml/IconButton.qml
        qml/PillButton.qml
        qml/FilterField.qml
        qml/OCheckBox.qml
        qml/Sidebar.qml
        qml/PlayerBar.qml
        qml/TrackList.qml
        qml/SearchView.qml
        qml/PlaylistView.qml
        qml/QueueView.qml
        qml/ImportView.qml
        qml/SettingsView.qml
        qml/Card.qml
        qml/Toasts.qml
        qml/Spinner.qml
        qml/WheelScroll.qml
        qml/LyricsView.qml
        qml/StatsView.qml
        qml/JamView.qml
        qml/UpdatesView.qml
    RESOURCES ${ICONS}
)

if(NOT ANDROID)
    install(TARGETS orpheus RUNTIME DESTINATION bin BUNDLE DESTINATION .)
endif()
if(UNIX AND NOT APPLE AND NOT ANDROID)
    # Entrée du menu des applications et icône (paquets Linux : RPM…).
    include(GNUInstallDirs)
    install(FILES packaging/linux/orpheus.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
    install(FILES icons/orpheus.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
endif()

# Tests unitaires du cœur (sur ordinateur ; l'APK Android n'en a pas besoin).
if(NOT ANDROID)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    enable_testing()
    qt_add_executable(orpheus_tests tests/tst_core.cpp)
    target_link_libraries(orpheus_tests PRIVATE orpheus_core Qt6::Test)
    add_test(NAME core COMMAND orpheus_tests)
endif()
