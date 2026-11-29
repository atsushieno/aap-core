#ifndef AAP_LOGGING_H_INCLUDED
#define AAP_LOGGING_H_INCLUDED

#ifdef __cplusplus
extern "C" {
#endif

#include "../android-audio-plugin.h"
#include "stdint.h"

#define AAP_LATENCY_EXTENSION_URI "urn://androidaudioplugin.org/extensions/logging/v1"

enum aap_log_severity {
    AAP_LOG_VERBOSE = 2, // ANDROID_LOG_VERBOSE
    AAP_LOG_DEBUG = 3, // ANDROID_LOG_DEBUG,
    AAP_LOG_INFO = 4, // ANDROID_LOG_INFO,
    AAP_LOG_WARN = 5, // ANDROID_LOG_WARN,
    AAP_LOG_ERROR = 6, // ANDROID_LOG_ERROR,
    AAP_LOG_FATAL = 7 // ANDROID_LOG_FATAL
};

// The logging (host-only) extension is used when (and only when) the plugin needs to notify
// the host of any error or whatever down to verbose log messages the host should record.
// Those log messages should be appropriately displayed at host's manner.
//
// The plugin itself can directly leave logs either on adb log or displayed on its own UI.
// That won't go through the host's log viewer (or which may also just be adb log).

typedef struct aap_logging_host_extension_t {
    void* aapxs_context;
    // Plugins call it whenever the latency changes, e.g. after prepare() or a parameter change.
    RT_UNSAFE void (*log) (struct aap_logging_host_extension_t* ext, AndroidAudioPluginHost* host, aap_log_severity severity, const char* message);
} aap_latency_host_extension_t;

#ifdef __cplusplus
} // extern "C"
#endif

#endif // AAP_LOGGING_H_INCLUDED
