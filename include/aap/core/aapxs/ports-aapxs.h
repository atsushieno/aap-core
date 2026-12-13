#ifndef AAP_CORE_PORTS_AAPXS_H
#define AAP_CORE_PORTS_AAPXS_H

#include "aap/aapxs.h"
#include "../../ext/ports.h"
#include "typed-aapxs.h"
#include <algorithm>

// The ports AAPXS has framework-level opcodes that are answered by the hosting framework
// (LocalPluginInstance), not by the plugin. The plugin's `aap_ports_extension_t` is consulted
// by the framework to build the layout.

// Hosts send these requests only to plugins that declare this extension in their metadata
// (`<extension uri="urn://androidaudioplugin.org/extensions/ports/v1" />`).

// plugin extension opcodes

// Request: none. Reply: aap_ports_layout_snapshot_t.
const int32_t OPCODE_PORTS_GET_LAYOUT = 1;
// Request: aap_buffer_layout_t. Reply: int32_t, 1 if accepted.
// Sent before beginPrepare(); then prepareMemory() passes the single pool FD (index 0).
const int32_t OPCODE_PORTS_COMMIT_BUFFER_LAYOUT = 2;
// Request: aap_port_layout_request_t. Reply: int32_t, 1 if the plugin accepted it.
// The port layout generation changes; the host re-reads the layout and prepares again.
const int32_t OPCODE_PORTS_APPLY_LAYOUT = 3;

// host extension opcodes: payload-free notifications, coalesced (see notify_ports_changed()).
const int32_t OPCODE_NOTIFY_PORT_NAMES_CHANGED = -1;
const int32_t OPCODE_NOTIFY_PORT_LAYOUT_CHANGED = -2;

// The layout is reported by the plugin's ports extension. Otherwise the client derives ports
// from the legacy port configuration, exactly like the service does.
#define AAP_PORTS_LAYOUT_PLUGIN_PROVIDED 1

typedef struct aap_ports_layout_snapshot_t {
    uint32_t generation;
    uint32_t flags;
    int32_t count;
    aap_port_info_t ports[AAP_MAX_PORTS];
} aap_ports_layout_snapshot_t;

#define AAP_MAX_BUFFER_LAYOUT_ENTRIES 256

// Where each port buffer lives in the shared memory pool of an instance.
// Entries are indexed by port index (the flattened port channels, then the event ports).
typedef struct aap_buffer_layout_entry_t {
    uint32_t offset;
    uint32_t size;
} aap_buffer_layout_entry_t;

typedef struct aap_buffer_layout_t {
    // The port layout generation that this buffer layout is based on.
    uint32_t generation;
    uint32_t pool_size;
    uint32_t frame_capacity;
    int32_t entry_count;
    aap_buffer_layout_entry_t entries[AAP_MAX_BUFFER_LAYOUT_ENTRIES];
} aap_buffer_layout_t;

constexpr int32_t PORTS_SHARED_MEMORY_SIZE = std::max({sizeof(aap_ports_layout_snapshot_t),
                                                       sizeof(aap_buffer_layout_t),
                                                       sizeof(aap_port_layout_request_t)});

namespace aap::xs {
    // Implemented by the service-side hosting framework, which answers the framework-level
    // opcodes (see LocalPluginInstance::getPortsServiceHandler()).
    class PortsServiceHandler {
    public:
        virtual ~PortsServiceHandler() = default;
        virtual void getPortLayoutSnapshot(aap_ports_layout_snapshot_t& snapshot) = 0;
        // Returns false if it is rejected (e.g. a stale generation, or the instance is active).
        virtual bool commitBufferLayout(const aap_buffer_layout_t& layout) = 0;
        // Returns false if the plugin rejects it (or cannot change its layout at all).
        virtual bool applyLayout(const aap_port_layout_request_t& request) = 0;
    };

    class PortsClientAAPXS : public TypedAAPXS {
    public:
        PortsClientAAPXS(AAPXSInitiatorInstance* initiatorInstance, AAPXSSerializationContext* serialization)
                : TypedAAPXS(AAP_PORTS_EXTENSION_URI, initiatorInstance, serialization) {
        }

        Result<aap_ports_layout_snapshot_t> getLayout();
        Result<bool> commitBufferLayout(const aap_buffer_layout_t& layout);
        Result<bool> applyLayout(const aap_port_layout_request_t& request);
    };

    class PortsServiceAAPXS : public TypedAAPXS {
        static void staticNotifyPortsChanged(aap_ports_host_extension_t* ext, AndroidAudioPluginHost*, uint32_t flags) {
            ((PortsServiceAAPXS*) ext->aapxs_context)->notifyPortsChanged(flags);
        }
        aap_ports_host_extension_t host_extension{this, staticNotifyPortsChanged};

    public:
        PortsServiceAAPXS(AAPXSInitiatorInstance* initiatorInstance, AAPXSSerializationContext* serialization)
                : TypedAAPXS(AAP_PORTS_EXTENSION_URI, initiatorInstance, serialization) {
        }

        void notifyPortsChanged(uint32_t flags);

        aap_ports_host_extension_t* asHostExtension() { return &host_extension; }
    };

    class AAPXSDefinition_Ports : public AAPXSDefinitionWrapper {

        static void aapxs_ports_process_incoming_plugin_aapxs_request(
                struct AAPXSDefinition* feature,
                AAPXSRecipientInstance* aapxsInstance,
                AndroidAudioPlugin* plugin,
                AAPXSRequestContext* request);
        static void aapxs_ports_process_incoming_host_aapxs_request(
                struct AAPXSDefinition* feature,
                AAPXSRecipientInstance* aapxsInstance,
                AndroidAudioPluginHost* host,
                AAPXSRequestContext* request);
        static void aapxs_ports_process_incoming_plugin_aapxs_reply(
                struct AAPXSDefinition* feature,
                AAPXSInitiatorInstance* aapxsInstance,
                AndroidAudioPlugin* plugin,
                AAPXSRequestContext* request);
        static void aapxs_ports_process_incoming_host_aapxs_reply(
                struct AAPXSDefinition* feature,
                AAPXSInitiatorInstance* aapxsInstance,
                AndroidAudioPluginHost* host,
                AAPXSRequestContext* request);

        static AAPXSExtensionServiceProxy aapxs_ports_get_host_proxy(
                struct AAPXSDefinition* feature,
                AAPXSInitiatorInstance* aapxsInstance,
                AAPXSSerializationContext* serialization);
        static void* aapxs_ports_as_host_extension(AAPXSExtensionServiceProxy* proxy) {
            return ((PortsServiceAAPXS*) proxy->aapxs_context)->asHostExtension();
        }
        static uint32_t aapxs_ports_request_flags(AAPXSDefinition*, bool host, int32_t opcode) {
            return host && (opcode == OPCODE_NOTIFY_PORT_NAMES_CHANGED || opcode == OPCODE_NOTIFY_PORT_LAYOUT_CHANGED) ?
                   AAPXS_REQUEST_COALESCE : 0u;
        }

        AAPXSDefinition aapxs_ports{
            this,
            AAP_PORTS_EXTENSION_URI,
            PORTS_SHARED_MEMORY_SIZE,
            aapxs_ports_process_incoming_plugin_aapxs_request,
            aapxs_ports_process_incoming_host_aapxs_request,
            aapxs_ports_process_incoming_plugin_aapxs_reply,
            aapxs_ports_process_incoming_host_aapxs_reply,
            nullptr, // no C plugin extension proxy; the framework uses PortsClientAAPXS directly.
            aapxs_ports_get_host_proxy,
            nullptr,
            nullptr,
            nullptr,
            aapxs_ports_request_flags,
            nullptr,
            nullptr,
            nullptr,
            initializeTypedAAPXSInitiator<PortsClientAAPXS, PortsServiceAAPXS>,
            nullptr,
            releaseTypedAAPXSInitiator,
            nullptr
        };

    public:
        AAPXSDefinition& asPublic() override {
            return aapxs_ports;
        }
    };
}

#endif //AAP_CORE_PORTS_AAPXS_H
