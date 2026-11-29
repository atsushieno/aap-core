#ifndef AAP_LOGGING_H_INCLUDED
#define AAP_LOGGING_H_INCLUDED

#ifdef __cplusplus
extern "C" {
#endif

#include "../android-audio-plugin.h"

#define AAP_LOGGING_EXTENSION_URI "urn://androidaudioplugin.org/extensions/logging/v1"

typedef enum aap_log_severity {
    AAP_LOG_VERBOSE = 2, // ANDROID_LOG_VERBOSE
    AAP_LOG_DEBUG = 3, // ANDROID_LOG_DEBUG,
    AAP_LOG_INFO = 4, // ANDROID_LOG_INFO,
    AAP_LOG_WARN = 5, // ANDROID_LOG_WARN,
    AAP_LOG_ERROR = 6, // ANDROID_LOG_ERROR,
    AAP_LOG_FATAL = 7 // ANDROID_LOG_FATAL
} aap_log_severity;

// Plugins use this host-only extension to report messages for the host to record or display.

typedef struct aap_logging_host_extension_t {
    void* aapxs_context; // Reserved for AAPXS.
    // The message is a NUL-terminated string borrowed for the duration of this call.
    // AAPXS forwarding may truncate the message to fit the transport buffer.
    RT_UNSAFE void (*log) (struct aap_logging_host_extension_t* ext, AndroidAudioPluginHost* host, aap_log_severity severity, const char* message);
} aap_logging_host_extension_t;

#ifdef __cplusplus
} // extern "C"
#endif

#endif // AAP_LOGGING_H_INCLUDED
