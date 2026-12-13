#ifndef AAP_CORE_PORTS_H
#define AAP_CORE_PORTS_H

#ifdef __cplusplus
extern "C" {
#endif

#include "../android-audio-plugin.h"
#include <stdint.h>
#include <stdbool.h>

#define AAP_PORTS_EXTENSION_URI "urn://androidaudioplugin.org/extensions/ports/v1"

// Implemented only by plugins that know their audio port layout (e.g. format wrappers).
// Plugins report audio ports only; the main event input and output always exist.
// Bus indices are per (kind, direction), and the main port is at index 0.

#define AAP_MAX_PORT_NAME_CHARS 64
#define AAP_MAX_PORT_LAYOUT_CHARS 32
#define AAP_MAX_PORTS 32

// The host may leave the port disabled.
#define AAP_PORT_FLAG_OPTIONAL 1
// An optional port that is enabled unless the host disables it.
#define AAP_PORT_FLAG_ENABLED_BY_DEFAULT 2
// An event port that consumes (input) or produces (output) note events.
#define AAP_PORT_FLAG_NOTES 4

// Reserved port IDs for the framework-managed main event ports.
#define AAP_PORT_ID_MAIN_EVENT_INPUT 0xFFFF0000
#define AAP_PORT_ID_MAIN_EVENT_OUTPUT 0xFFFF0001

typedef struct aap_port_info_t {
    // Stable across plugin versions; hosts persist it for routing. It is not the position.
    uint32_t id;
    enum aap_port_kind kind;
    enum aap_port_direction direction;
    enum aap_port_role role;
    char name[AAP_MAX_PORT_NAME_CHARS];
    // audio only
    int32_t channel_count;
    // audio only: one of "mono", "stereo", "lcr", "quad", "5.1", "7.1", "7.1.4", "ambisonic(order)", "discrete(n)".
    char layout[AAP_MAX_PORT_LAYOUT_CHARS];
    // AAP_PORT_FLAG_*
    uint32_t flags;
    bool enabled;
} aap_port_info_t;

typedef struct aap_port_layout_request_t {
    int32_t count;
    struct {
        uint32_t id;
        bool enabled;
        int32_t channel_count;
        char layout[AAP_MAX_PORT_LAYOUT_CHARS];
    } ports[AAP_MAX_PORTS];
} aap_port_layout_request_t;

typedef struct aap_ports_extension_t {
    void* aapxs_context;
    RT_UNSAFE int32_t (*get_port_count) (struct aap_ports_extension_t* ext, AndroidAudioPlugin* plugin,
                                        enum aap_port_kind kind, enum aap_port_direction direction);
    RT_UNSAFE aap_port_info_t (*get_port) (struct aap_ports_extension_t* ext, AndroidAudioPlugin* plugin,
                                         enum aap_port_kind kind, enum aap_port_direction direction, int32_t index);
    // Optional (may be NULL). Only when the plugin is not active. Returns false and leaves the layout
    // unchanged if the requested layout is not supported. (Not used by hosts yet.)
    RT_UNSAFE bool (*apply_layout) (struct aap_ports_extension_t* ext, AndroidAudioPlugin* plugin,
                                    const aap_port_layout_request_t* request);
} aap_ports_extension_t;

#define AAP_PORTS_CHANGED_NAMES 1
#define AAP_PORTS_CHANGED_LAYOUT 2

typedef struct aap_ports_host_extension_t {
    void* aapxs_context;
    // Notifies the host that the port names (AAP_PORTS_CHANGED_NAMES) or the layout
    // (AAP_PORTS_CHANGED_LAYOUT) changed. (Not delivered to hosts yet.)
    RT_SAFE void (*notify_ports_changed) (struct aap_ports_host_extension_t* ext, AndroidAudioPluginHost* host, uint32_t flags);
} aap_ports_host_extension_t;

#ifdef __cplusplus
} // extern "C"
#endif

#endif //AAP_CORE_PORTS_H
