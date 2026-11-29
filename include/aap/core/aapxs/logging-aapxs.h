#ifndef AAP_CORE_LOGGING_AAPXS_H
#define AAP_CORE_LOGGING_AAPXS_H

#include "aap/ext/logging.h"
#include "typed-aapxs.h"

// Host request: int32_t severity, followed by a NUL-terminated message. Reply: empty.
const int32_t OPCODE_LOG = -1;
const int32_t LOGGING_SHARED_MEMORY_SIZE = AAP_MAX_EXTENSION_DATA_SIZE;

namespace aap::xs {
    class LoggingServiceAAPXS : public TypedAAPXS {
        static void staticLog(aap_logging_host_extension_t* ext, AndroidAudioPluginHost*,
                              aap_log_severity severity, const char* message) {
            static_cast<LoggingServiceAAPXS*>(ext->aapxs_context)->log(severity, message);
        }
        aap_logging_host_extension_t as_host_extension{this, staticLog};

    public:
        LoggingServiceAAPXS(AAPXSInitiatorInstance* instance, AAPXSSerializationContext* serialization)
                : TypedAAPXS(AAP_LOGGING_EXTENSION_URI, instance, serialization) {}

        void log(aap_log_severity severity, const char* message);
        aap_logging_host_extension_t* asHostExtension() { return &as_host_extension; }
    };

    class AAPXSDefinition_Logging : public AAPXSDefinitionWrapper {
        static void processHostRequest(AAPXSDefinition*, AAPXSRecipientInstance* instance,
                                       AndroidAudioPluginHost* host, AAPXSRequestContext* request);
        static void processHostReply(AAPXSDefinition*, AAPXSInitiatorInstance*,
                                     AndroidAudioPluginHost* host, AAPXSRequestContext* request);
        static AAPXSExtensionServiceProxy getHostProxy(AAPXSDefinition*, AAPXSInitiatorInstance* instance,
                                                      AAPXSSerializationContext*);

        AAPXSDefinition aapxs_logging{
            this,
            AAP_LOGGING_EXTENSION_URI,
            LOGGING_SHARED_MEMORY_SIZE,
            nullptr,
            processHostRequest,
            nullptr,
            processHostReply,
            nullptr,
            getHostProxy,
            nullptr,
            nullptr,
            nullptr,
            nullptr,
            nullptr,
            nullptr,
            nullptr,
            initializeTypedAAPXSInitiator<void, LoggingServiceAAPXS>,
            nullptr,
            releaseTypedAAPXSInitiator,
            nullptr
        };

    public:
        AAPXSDefinition& asPublic() override { return aapxs_logging; }
    };
}

#endif // AAP_CORE_LOGGING_AAPXS_H
