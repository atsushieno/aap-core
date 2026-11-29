cmake_minimum_required(VERSION 3.5.1)

project(androidaudioplugin LANGUAGES CXX)

# List of sources. Android build has some additional sources.
set (androidaudioplugin_SOURCES
	"core/hosting/AAPXSMidi2InitiatorSession.cpp"
	"core/hosting/AAPXSMidi2RecipientSession.cpp"
	"core/hosting/PluginInformation.cpp"
	"core/hosting/PluginInstance.cpp"
	"core/hosting/PluginInstance.Local.cpp"
	"core/hosting/PluginInstance.Remote.cpp"
	"core/hosting/realtime.cpp"
	"core/hosting/gui-helper.cpp"
	"core/hosting/aap_midi2_helper.cpp"
	"core/hosting/audio-plugin-host.cpp"
	"core/hosting/PluginHost.cpp"
	"core/hosting/aapxs-transport.cpp"
	"core/hosting/recipient-aapxs.cpp"
	"core/hosting/PluginHost.Client.cpp"
	"core/hosting/PluginHost.Service.cpp"
	"core/hosting/buffer-layout.cpp"
	"core/hosting/plugin-client-system.cpp"
	"core/hosting/plugin-connections.cpp"
	"core/hosting/plugin-information-registry.cpp"
	"core/aapxs/aapxs-runtime.cpp"
	"core/aapxs/buses-aapxs.cpp"
	"core/aapxs/gui-aapxs.cpp"
	"core/aapxs/midi-aapxs.cpp"
	"core/aapxs/offline-rendering-aapxs.cpp"
	"core/aapxs/parameters-aapxs.cpp"
	"core/aapxs/presets-aapxs.cpp"
	"core/aapxs/state-aapxs.cpp"
	"core/aapxs/tail-aapxs.cpp"
	"core/aapxs/latency-aapxs.cpp"
	"core/aapxs/logging-aapxs.cpp"
	"core/aapxs/standard-extensions.cpp"
	"core/aapxs/typed-aapxs.cpp"
	"core/aapxs/urid-aapxs.cpp"
)

if (ANDROID)
set (androidaudioplugin_SOURCES
	${androidaudioplugin_SOURCES}
	"android/binder-client-as-plugin.cpp"
	"android/gen/org/androidaudioplugin/AudioPluginInterface.cpp"
	"android/gen/org/androidaudioplugin/AudioPluginExtensionCallback.cpp"
	"android/gen/org/androidaudioplugin/AudioPluginInterfaceCallback.cpp"
	"android/android-application-context.cpp"
	"android/AudioPluginNatives_jni.cpp"
	"android/audio-plugin-host-android-internal.cpp"
	"android/AAPJniFacade.cpp"
	"android/ALooperMessage.cpp"
	)
else (ANDROID)
set (androidaudioplugin_SOURCES
	${androidaudioplugin_SOURCES}
	desktop/audio-plugin-host-desktop-internal.cpp
)
endif (ANDROID)

add_library (androidaudioplugin
  SHARED
  ${androidaudioplugin_SOURCES}
  )

target_compile_options (androidaudioplugin
		PRIVATE
		-std=c++17 -Wall -Wshadow
		# see https://issuetracker.google.com/issues/219987524#comment37
		-Werror=unguarded-availability
		)

target_compile_definitions (androidaudioplugin
		PUBLIC
		__ANDROID_UNAVAILABLE_SYMBOLS_ARE_WEAK__=1
		)

target_include_directories (androidaudioplugin
		PRIVATE
		"../../../../include/"
		"../../../../external/cmidi2/"
		)

set(NDK_CPP_INCLUDE_DIR "${ANDROID_HOME}/platforms/android-35/optional/libbinder_ndk_cpp")
message("libinder_ndk_cpp include directory: ${NDK_CPP_INCLUDE_DIR}")

if (ANDROID)
target_include_directories (androidaudioplugin
		PRIVATE
		# https://issuetracker.google.com/issues/400764489#comment5
		${NDK_CPP_INCLUDE_DIR}
		"android/gen/include"
		)

target_link_libraries (androidaudioplugin
		android
		log
		binder_ndk
		)
endif (ANDROID)
