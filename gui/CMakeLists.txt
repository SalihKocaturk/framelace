
set(CMAKE_INCLUDE_CURRENT_DIR ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

if(APPLE)
	enable_language(OBJCXX)
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui Concurrent Svg Qml Quick Widgets Network)
if(Qt6_VERSION VERSION_GREATER_EQUAL "6.10.0")
	find_package(Qt6 REQUIRED COMPONENTS GuiPrivate)
endif()

find_package(Qt6 COMPONENTS WebEngineQuick)
find_package(Qt6 COMPONENTS DBus)

if(WIN32)
	add_definitions(-DWIN32_LEAN_AND_MEAN)
endif()

set(SOURCE_FILES
	include/exception.h
	src/main.cpp
	include/discoverymanager.h
	src/discoverymanager.cpp
	include/streamsession.h
	src/streamsession.cpp
	include/sessionlog.h
	src/sessionlog.cpp
	include/settings.h
	include/jsontranslator.h
	src/settings.cpp
	include/host.h
	src/host.cpp
	res/resources.qrc
	include/controllermanager.h
	src/controllermanager.cpp
	include/psnaccountid.h
	src/psnaccountid.cpp
	include/psntoken.h
	src/psntoken.cpp
	include/jsonrequester.h
	src/jsonrequester.cpp
	src/qml/qml.qrc
	include/qmlmainwindow.h
	src/qmlmainwindow.cpp
	src/qmlmainwindow_framegen.cpp
	include/frameinterpolator.h
	src/frameinterpolator.cpp
	include/framegenlaunch.h
	src/framegenlaunch.cpp
	include/qmlbackend.h
	src/qmlbackend.cpp
	include/qmlcontroller.h
	src/qmlcontroller.cpp
	include/qmlsettings.h
	src/qmlsettings.cpp
	include/updater.h
	src/updater.cpp
	include/qmlsvgprovider.h
	src/qmlsvgprovider.cpp
	include/systemdinhibit.h
	src/systemdinhibit.cpp
	)
# Framelace release version: the in-app updater compares it with the latest GitHub release.
set(FRAMELACE_VERSION "1.7.0")
string(REPLACE "." ";" FRAMELACE_VERSION_PARTS "${FRAMELACE_VERSION}")
list(GET FRAMELACE_VERSION_PARTS 0 FRAMELACE_VERSION_MAJOR)
list(GET FRAMELACE_VERSION_PARTS 1 FRAMELACE_VERSION_MINOR)
list(GET FRAMELACE_VERSION_PARTS 2 FRAMELACE_VERSION_PATCH)

set(RESOURCE_FILES "")

if(APPLE)
	list(APPEND RESOURCE_FILES "framelace.icns")
elseif(WIN32)
	configure_file(
		${CMAKE_CURRENT_SOURCE_DIR}/framelace.rc.in
		${CMAKE_CURRENT_SOURCE_DIR}/framelace.rc
		@ONLY)
	list(APPEND RESOURCE_FILES "framelace.rc")
endif()

if(CHIAKI_ENABLE_STEAMDECK_NATIVE AND LINUX)
	list(APPEND SOURCE_FILES
		include/sdinputcontext.h
		src/sdinputcontext.cpp
	)
endif()

if(APPLE)
	list(APPEND SOURCE_FILES
		include/macMicPermission.h
		src/macMicPermission.m
		include/capturesource.h
		src/capturesource_mac.mm
		include/macWakeSleep.h
		src/macWakeSleep.cpp
		include/macDisplayRate.h
		src/macDisplayRate.cpp
		include/macVsync.h
		src/macVsync.cpp
	)
elseif(WIN32)
	list(APPEND SOURCE_FILES
		include/windowsWakeSleep.h
		src/windowsWakeSleep.cpp
		include/winVsync.h
		src/winVsync.cpp
		include/winDisplayRate.h
		src/winDisplayRate.cpp
	)
endif()
# Capture card input: AVFoundation on macOS (above), FFmpeg's DirectShow input
# on Windows, none elsewhere yet
set(FRAMELACE_CAPTURE_FFMPEG OFF)
if(WIN32)
	# The top-level find_package(FFMPEG) already looked for every component
	if(TARGET FFMPEG::avdevice AND TARGET FFMPEG::swscale AND TARGET FFMPEG::swresample)
		set(FRAMELACE_CAPTURE_FFMPEG ON)
	else()
		message(WARNING "FFmpeg avdevice/swscale/swresample not found: capture card input disabled")
	endif()
endif()
if(FRAMELACE_CAPTURE_FFMPEG)
	list(APPEND SOURCE_FILES
		include/capturesource.h
		src/capturesource_ffmpeg.cpp
	)
elseif(NOT APPLE)
	list(APPEND SOURCE_FILES
		include/capturesource.h
		src/capturesource_stub.cpp
	)
endif()

add_executable(chiaki WIN32
		${RESOURCE_FILES}
		${SOURCE_FILES}
)
target_include_directories(chiaki PRIVATE include)

add_library(placebo-libav-impl src/libav_impl.c)
target_link_libraries(placebo-libav-impl PkgConfig::LIBPLACEBO FFMPEG::avcodec FFMPEG::avutil FFMPEG::avformat)
target_link_libraries(chiaki PkgConfig::LIBPLACEBO placebo-libav-impl)
if(WIN32)
	target_link_libraries(chiaki dwmapi)
endif()

target_link_libraries(chiaki chiaki-lib)
if(CHIAKI_ENABLE_CLI)
	add_definitions(-DCHIAKI_ENABLE_CLI)
	target_link_libraries(chiaki chiaki-cli-lib)
endif()

target_link_libraries(chiaki Qt::Core Qt::Gui Qt::GuiPrivate Qt::Concurrent Qt::Svg Qt::Qml Qt::Quick Qt::Widgets Qt::Network)
target_compile_definitions(chiaki PRIVATE FRAMELACE_VERSION="${FRAMELACE_VERSION}")
if (${Qt6DBus_FOUND} AND NOT WIN32)
	target_link_libraries(chiaki Qt::DBus)
if (NOT APPLE)
	target_compile_definitions(chiaki PRIVATE CHIAKI_HAVE_DBUS)
endif()
endif()
if (${Qt6WebEngineQuick_FOUND})
	target_link_libraries(chiaki Qt::WebEngineQuick)
	target_compile_definitions(chiaki PRIVATE CHIAKI_HAVE_WEBENGINE)
endif()
target_link_libraries(chiaki SDL2::SDL2)
if(CHIAKI_ENABLE_SPEEX)
  target_link_libraries(chiaki PkgConfig::SpeexDSP)
  target_compile_definitions(chiaki PRIVATE CHIAKI_GUI_ENABLE_SPEEX)
endif()
if(CHIAKI_GUI_ENABLE_SDL_GAMECONTROLLER)
	target_compile_definitions(chiaki PRIVATE CHIAKI_GUI_ENABLE_SDL_GAMECONTROLLER)
endif()
if(CHIAKI_ENABLE_SETSU)
	target_link_libraries(chiaki setsu)
	target_compile_definitions(chiaki PRIVATE CHIAKI_GUI_ENABLE_SETSU)
endif()
if(CHIAKI_ENABLE_STEAMDECK_NATIVE)
	target_link_libraries(chiaki sdeck)
	target_compile_definitions(chiaki PRIVATE QT_STATICPLUGIN CHIAKI_GUI_ENABLE_STEAMDECK_NATIVE)
endif()
if(CHIAKI_ENABLE_STEAM_SHORTCUT)
	target_link_libraries(chiaki cpp-steam-tools)
	target_compile_definitions(chiaki PRIVATE CHIAKI_GUI_ENABLE_STEAM_SHORTCUT)
endif()
if(NOT CHIAKI_ENABLE_FFMPEG_DECODER)
	message(FATAL_ERROR "Chiaki GUI requires CHIAKI_ENABLE_FFMPEG_DECODER=ON")
endif()
if(FRAMELACE_CAPTURE_FFMPEG)
	target_link_libraries(chiaki FFMPEG::avdevice FFMPEG::swscale FFMPEG::swresample)
endif()
if(APPLE)
	target_link_libraries(chiaki "-framework AVFoundation" "-framework IOKit" "-framework CoreGraphics" "-framework CoreVideo" "-framework CoreMedia")
	set_source_files_properties(src/capturesource_mac.mm PROPERTIES COMPILE_FLAGS "-fobjc-arc")
endif()

# set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fanalyzer")
set_target_properties(chiaki PROPERTIES
		OUTPUT_NAME framelace
		MACOSX_BUNDLE TRUE
		MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/MacOSXBundleInfo.plist.in"
		MACOSX_BUNDLE_BUNDLE_NAME Framelace
		MACOSX_BUNDLE_BUNDLE_VERSION ${FRAMELACE_VERSION}
		MACOSX_BUNDLE_COPYRIGHT "Framelace, a fork of chiaki-ng (AGPLv3)"
		MACOSX_BUNDLE_GUI_IDENTIFIER "io.github.salihkocaturk.framelace"
		MACOSX_BUNDLE_ICON_FILE framelace.icns
		RESOURCE "${RESOURCE_FILES}")

install(TARGETS chiaki
		RUNTIME DESTINATION bin
		BUNDLE DESTINATION bin)
install(FILES chiaking.desktop DESTINATION share/applications)
install(FILES chiaking.png DESTINATION share/icons/hicolor/512x512/apps)
install(FILES io.github.streetpea.Chiaki4deck.appdata.xml DESTINATION share/metainfo)
