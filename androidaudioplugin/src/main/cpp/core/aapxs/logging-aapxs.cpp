#include "aap/core/aapxs/logging-aapxs.h"

#include <cstring>

namespace aap::xs {
    namespace {
        bool isLogSeverity(int32_t severity) {
            return severity >= AAP_LOG_VERBOSE && severity <= AAP_LOG_FATAL;
        }

        void deliverLog(AndroidAudioPluginHost* host, const AAPXSSerializationContext* data) {
            int32_t severity;
            if (!data || !data->data || data->data_size <= sizeof(severity) ||
                    data->data_size > data->data_capacity || data->data_size > LOGGING_SHARED_MEMORY_SIZE)
                return;

            std::memcpy(&severity, data->data, sizeof(severity));
            if (!isLogSeverity(severity))
                return;

            char message[LOGGING_SHARED_MEMORY_SIZE - sizeof(severity)];
            auto length = data->data_size - sizeof(severity);
            std::memcpy(message, static_cast<const char*>(data->data) + sizeof(severity), length);
            if (!std::memchr(message, '\0', length))
                return;

            auto* extension = static_cast<aap_logging_host_extension_t*>(host->get_extension(host, AAP_LOGGING_EXTENSION_URI));
            if (extension && extension->log)
                extension->log(extension, host, static_cast<aap_log_severity>(severity), message);
        }
    }

    void LoggingServiceAAPXS::log(aap_log_severity severity, const char* message) {
        if (RealtimeScope::isActive() || !message || !isLogSeverity(severity) ||
                serialization->data_capacity < LOGGING_SHARED_MEMORY_SIZE)
            return;

        char payload[LOGGING_SHARED_MEMORY_SIZE];
        int32_t wireSeverity = severity;
        auto length = strnlen(message, sizeof(payload) - sizeof(wireSeverity) - 1);
        std::memcpy(payload, &wireSeverity, sizeof(wireSeverity));
        std::memcpy(payload + sizeof(wireSeverity), message, length);
        payload[sizeof(wireSeverity) + length] = '\0';
        callFunctionAsync(OPCODE_LOG, payload, sizeof(wireSeverity) + length + 1, {}, 0);
    }

    void AAPXSDefinition_Logging::processHostRequest(AAPXSDefinition*, AAPXSRecipientInstance* instance,
                                                     AndroidAudioPluginHost* host, AAPXSRequestContext* request) {
        if (request->opcode == OPCODE_LOG && !RealtimeScope::isActive() && host && host->get_extension)
            deliverLog(host, request->serialization);
        if (request->serialization)
            request->serialization->data_size = 0;
        instance->send_aapxs_reply(instance, request);
    }

    void AAPXSDefinition_Logging::processHostReply(AAPXSDefinition*, AAPXSInitiatorInstance*,
                                                   AndroidAudioPluginHost* host, AAPXSRequestContext* request) {
        if (request->callback)
            request->callback(request->callback_user_data, host);
    }

    AAPXSExtensionServiceProxy AAPXSDefinition_Logging::getHostProxy(AAPXSDefinition*, AAPXSInitiatorInstance* instance,
                                                                    AAPXSSerializationContext* serialization) {
        if (serialization->data_capacity < LOGGING_SHARED_MEMORY_SIZE)
            return {};
        return {instance->aapxs_context, [](AAPXSExtensionServiceProxy* proxy) -> void* {
            auto* service = static_cast<LoggingServiceAAPXS*>(proxy->aapxs_context);
            return service ? service->asHostExtension() : nullptr;
        }};
    }
}
