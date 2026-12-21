#include <optional>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <future>
#include <new>
#include <pthread.h>
#include <stdexcept>
#include <sys/mman.h>
#include <thread>
#include <sys/resource.h>
#include <sys/wait.h>
#include <signal.h>
#include "aap/core/host/plugin-instance.h"
#include "aap/core/host/shared-memory-store.h"
#include "instance-realtime-state.h"
#include "aapxs-shared-transport.h"
#include "plugin-parameter-state.h"
#include "parameter-value-cache.h"
#include "buffer-layout.h"

using namespace aap;
using namespace aap::internal;
void check(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
void refuseRealtime(const char* operation) {
    if (RealtimeScope::isActive()) {
        write(STDERR_FILENO, operation, strlen(operation));
        __builtin_trap();
    }
}
void* operator new(size_t size) {
    refuseRealtime("C++ allocation");
    if (auto* data = malloc(size ? size : 1)) return data;
    throw std::bad_alloc();
}
void* operator new[](size_t size) { return ::operator new(size); }
void operator delete(void* data) noexcept { refuseRealtime("C++ reclamation"); free(data); }
void operator delete[](void* data) noexcept { ::operator delete(data); }
// Keep the dyld hook independent of framework/runtime initialization. Test-only
// scope hooks publish thread IDs into this fixed array for the lock interposer.
std::array<std::atomic<pthread_t>, 16> guardedProcessingThreads{};
extern "C" void aap_test_enter_processing() {
    for (auto& slot : guardedProcessingThreads) {
        pthread_t empty{};
        if (slot.compare_exchange_strong(empty, pthread_self())) return;
    }
    std::abort();
}
extern "C" void aap_test_leave_processing() {
    for (auto& slot : guardedProcessingThreads)
        if (slot.load() == pthread_self()) { slot.store(pthread_t{}); return; }
    std::abort();
}
extern "C" bool aap_test_is_processing() {
    for (auto& slot : guardedProcessingThreads)
        if (slot.load() == pthread_self()) return true;
    return false;
}
#ifndef __APPLE__
extern "C" int pthread_mutex_lock(pthread_mutex_t* mutex) {
    refuseRealtime("pthread mutex lock");
    static auto actual = reinterpret_cast<int(*)(pthread_mutex_t*)>(dlsym(RTLD_NEXT, "pthread_mutex_lock"));
    return actual(mutex);
}
extern "C" int pthread_mutex_trylock(pthread_mutex_t* mutex) {
    refuseRealtime("pthread mutex try-lock");
    static auto actual = reinterpret_cast<int(*)(pthread_mutex_t*)>(dlsym(RTLD_NEXT, "pthread_mutex_trylock"));
    return actual(mutex);
}
extern "C" int pthread_rwlock_rdlock(pthread_rwlock_t* lock) {
    refuseRealtime("pthread read lock");
    static auto actual = reinterpret_cast<int(*)(pthread_rwlock_t*)>(dlsym(RTLD_NEXT, "pthread_rwlock_rdlock"));
    return actual(lock);
}
extern "C" int pthread_rwlock_wrlock(pthread_rwlock_t* lock) {
    refuseRealtime("pthread write lock");
    static auto actual = reinterpret_cast<int(*)(pthread_rwlock_t*)>(dlsym(RTLD_NEXT, "pthread_rwlock_wrlock"));
    return actual(lock);
}

#endif

// Platform setup substitutes; processing reads the real SharedMemoryPluginBuffer facade.
bool aap::AbstractPluginBuffer::initialize(int32_t ports, int32_t frames) {
    num_ports = ports; num_frames = frames;
    buffers = static_cast<void**>(calloc(ports, sizeof(void*)));
    buffer_sizes = static_cast<int32_t*>(calloc(ports, sizeof(int32_t)));
    return buffers && buffer_sizes;
}
int32_t aap::ClientPluginSharedMemoryStore::allocateClientBuffer(size_t, size_t, PluginInstance&, size_t) {
    throw std::runtime_error("unexpected Android buffer setup");
}
int32_t aap::ServicePluginSharedMemoryStore::allocateServiceBuffer(std::vector<int32_t>&, size_t, PluginInstance&, size_t) {
    throw std::runtime_error("unexpected Android buffer setup");
}
int32_t aap::ClientPluginSharedMemoryStore::allocateClientBufferPool(const aap_buffer_layout_t&, PluginInstance&) {
    throw std::runtime_error("unexpected Android buffer setup");
}
std::string aap::ServicePluginSharedMemoryStore::completeServicePoolInitialization(const aap_buffer_layout_t&, int32_t, PluginInstance&) {
    throw std::runtime_error("unexpected Android buffer setup");
}
struct TestMemory : PluginSharedMemoryStore {
    std::unique_ptr<PluginSharedMemoryStore> extensionOwner;
    explicit TestMemory(PluginInstance& instance, PluginSharedMemoryStore* previous = nullptr)
        : extensionOwner(previous) {
        port_buffer = std::make_unique<SharedMemoryPluginBuffer>(&instance);
        port_buffer->initialize(instance.getNumPorts(), 64);
        for (int i = 0; i < instance.getNumPorts(); ++i) {
            auto size = instance.getPort(i)->getContentType() == AAP_CONTENT_TYPE_AUDIO ? 256 : 8192;
            auto data = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
            check(data != MAP_FAILED, "fixture buffer allocation");
            port_buffer->setBuffer(i, data); port_buffer->setBufferSize(i, size);
        }
        port_buffer->rebuildBusViews();
    }
};
struct TestLocal : LocalPluginInstance {
    using LocalPluginInstance::LocalPluginInstance;
    void forceState(PluginInstantiationState state) { instantiation_state = state; }
    std::function<void()> beforeWorkerWait;
    std::chrono::steady_clock::time_point nextExtensionDeadline() override {
        if (beforeWorkerWait) beforeWorkerWait();
        return std::chrono::steady_clock::time_point::max();
    }
    void setupTestBuffer() {
        shared_memory_store = new TestMemory(*this, shared_memory_store);
        prepare(64, 48000);
        instantiation_state = PLUGIN_INSTANTIATION_STATE_ACTIVE;
    }
};
struct TestRemote : RemotePluginInstance {
    using RemotePluginInstance::RemotePluginInstance;
    std::function<void()> beforeWorkerWait;
    std::chrono::steady_clock::time_point nextExtensionDeadline() override {
        if (beforeWorkerWait) beforeWorkerWait();
        return RemotePluginInstance::nextExtensionDeadline();
    }
    void setupTestBuffer() {
        shared_memory_store = new TestMemory(*this, shared_memory_store);
        instantiation_state = PLUGIN_INSTANTIATION_STATE_ACTIVE;
    }
    void applyLayoutSnapshot(const aap_buses_layout_snapshot_t& layout) { setupPortsFromBusLayout(layout); }
};
struct Callback : AudioPluginServiceCallback {
    std::atomic<int> process_requests{0};
    void hostExtension(int32_t, const std::string&, int32_t, int32_t, void*) override {}
    void requestProcess(int32_t) override {
        check(!RealtimeScope::isActive(), "request_process delivered on worker"); ++process_requests;
    }
};
struct FakePlugin {
    AndroidAudioPluginHost* host{nullptr};
    std::atomic<int> blocks{0};
    bool notifications{false};
    bool echo{false};
    bool metadataReplies{false};
    bool negotiatedMetadata{false};
    bool captureMidi{false};
    std::array<uint32_t, 4096> receivedMidi{};
    size_t receivedWords{0};
    std::array<uint32_t, 4096> otherMidi{};
    size_t otherWords{0};
    std::atomic<int> metadataRequests{0};
    std::function<bool(int32_t, int32_t, int32_t, aapxs_completion_callback, void*, aapxs_error_callback)> metadataHandler;
    AAPXSSerializationContext* metadataShared{nullptr};
    bool shortMetadataReply{false};
    std::atomic<bool> shortReplyArmed{false};
    std::atomic<bool> shortReplyReturned{false};
    RealtimeByteQueue<64> legacyReplies{2048};
    xs::TypedAAPXS* typed{nullptr};
    std::atomic<bool>* released{nullptr};
    bool notifyOnRelease{false};
    bool notifyOnInstantiate{false};
    bool exposeParameters{false};
    bool exposePresets{false};
    bool exposeOfflineRendering{false};
    bool realtimeRequired{false};
    int offlineModeCalls{0};
    aap_offline_rendering_mode_t offlineMode{AAP_OFFLINE_RENDERING_MODE_REALTIME};
    aap_offline_rendering_result_t offlineResult{AAP_OFFLINE_RENDERING_RESULT_OK};
    aap_offline_rendering_extension_t offlineRendering{this,
        [](aap_offline_rendering_extension_t* ext, AndroidAudioPlugin*, aap_offline_rendering_mode_t mode) {
            auto& self = *static_cast<FakePlugin*>(ext->aapxs_context);
            ++self.offlineModeCalls;
            if (self.offlineResult == AAP_OFFLINE_RENDERING_RESULT_OK) self.offlineMode = mode;
            return self.offlineResult;
        },
        [](aap_offline_rendering_extension_t* ext, AndroidAudioPlugin*) {
            return static_cast<FakePlugin*>(ext->aapxs_context)->realtimeRequired;
        }};
    bool exposeLatency{false};
    std::atomic<int32_t> latency{256};
    std::atomic<int> latencyReads{0};
    aap_latency_extension_t latencyExtension{this, [](aap_latency_extension_t* ext, AndroidAudioPlugin*) {
            auto& self = *static_cast<FakePlugin*>(ext->aapxs_context);
            ++self.latencyReads;
            return self.latency.load();
        }};
    bool exposeTail{false};
    std::atomic<double> tailLength{1.5};
    std::atomic<int> tailReads{0};
    aap_tail_extension_t tail{this, [](aap_tail_extension_t* ext, AndroidAudioPlugin*) {
            auto& self = *static_cast<FakePlugin*>(ext->aapxs_context);
            ++self.tailReads;
            return self.tailLength.load();
        }};
    bool exposeBuses{false};
    // mono main input; stereo main output and mono aux output
    aap_buses_extension_t buses{this,
        [](auto*, auto*, aap_bus_kind kind, aap_port_direction direction) -> int32_t {
            check(kind == AAP_BUS_KIND_AUDIO, "framework asks plugins for audio buses only");
            return direction == AAP_PORT_DIRECTION_INPUT ? 1 : 2;
        },
        [](auto* ext, auto*, aap_bus_kind, aap_port_direction direction, int32_t index) {
            auto& self = *static_cast<FakePlugin*>(ext->aapxs_context);
            aap_bus_info_t bus{};
            bus.id = direction == AAP_PORT_DIRECTION_INPUT ? 10 : 20 + index;
            bus.channel_count = direction == AAP_PORT_DIRECTION_INPUT ? self.inputChannels : index == 1 ? 1 : 2;
            strcpy(bus.name, direction == AAP_PORT_DIRECTION_INPUT ? "Main In" : index == 0 ? "Main Out" : "Side Out");
            if (bus.channel_count == 2) strcpy(bus.layout, AAP_BUS_LAYOUT_STEREO);
            bus.role = AAP_BUS_ROLE_AUX; // the framework normalizes it by index
            bus.enabled = bus.id != 21 || self.sideOutEnabled;
            if (bus.id == 21) bus.flags = AAP_BUS_FLAG_OPTIONAL;
            return bus;
        },
        [](auto* ext, auto*, uint32_t busId, bool enabled) {
            auto& self = *static_cast<FakePlugin*>(ext->aapxs_context);
            ++self.busEnabledCalls;
            check(busId == 21, "only the optional bus reaches the plugin");
            if (self.refuseBusEnabled) return false;
            self.sideOutEnabled = enabled;
            return true;
        },
        [](auto* ext, auto*, const aap_bus_layout_request_t* request) {
            // only the main input (id 10) can be mono or stereo.
            auto& self = *static_cast<FakePlugin*>(ext->aapxs_context);
            if (request->count != 1 || request->buses[0].id != 10 ||
                request->buses[0].channel_count < 1 || request->buses[0].channel_count > 2)
                return false;
            self.inputChannels = request->buses[0].channel_count;
            return true;
        },
        [](auto* ext, auto*, const aap_bus_layout_request_t* request) {
            ++static_cast<FakePlugin*>(ext->aapxs_context)->layoutQueries;
            return request->count == 1 && request->buses[0].id == 10 &&
                   request->buses[0].channel_count >= 1 && request->buses[0].channel_count <= 2;
        }};
    int32_t layoutQueries{0};
    int32_t inputChannels{1};
    bool sideOutEnabled{true}, refuseBusEnabled{false};
    int32_t busEnabledCalls{0};
    std::atomic<int32_t> parameterCount{1}, presetCount{40};
    std::atomic<int> countReads{0};
    aap_parameters_extension_t parameters{this,
        [](auto* ext, auto*) {
            auto& self = *static_cast<FakePlugin*>(ext->aapxs_context);
            check(!RealtimeScope::isActive(), "count refresh stays off DSP");
            ++self.countReads; return self.parameterCount.load();
        },
        [](auto*, auto*, int32_t index) { return aap_parameter_info_t{static_cast<int16_t>(17 + index), "deferred-layout", "", 0, 100, 30, false}; },
        [](auto*, auto*, int32_t, int32_t) { return 0.0; },
        [](auto*, auto*, int32_t) { return 0; },
        [](auto*, auto*, int32_t, int32_t) { return aap_parameter_enum_t{}; }};
    aap_presets_extension_t presets{this,
        [](auto* ext, auto*) {
            auto& self = *static_cast<FakePlugin*>(ext->aapxs_context);
            check(!RealtimeScope::isActive(), "preset count refresh stays off DSP");
            ++self.countReads; return self.presetCount.load();
        },
        [](auto*, auto*, int32_t, auto*, auto, void*) {},
        [](auto* ext, auto*, int32_t) {
            auto& self = *static_cast<FakePlugin*>(ext->aapxs_context);
            ++self.parameterCount; ++self.presetCount;
        }};
    AndroidAudioPlugin api{this, [](auto*, auto, auto*) {}, [](auto*) {},
        [](auto* plugin, aap_buffer_t* buffer, int32_t, int64_t) {
            auto& self = *static_cast<FakePlugin*>(plugin->plugin_specific);
            check(RealtimeScope::isActive(), "DSP runs inside realtime guard");
            ++self.blocks;
            if (self.captureMidi) {
                auto input = static_cast<AAPMidiBufferHeader*>(buffer->get_buffer(buffer, 1));
                check(self.receivedWords + input->length / 4 <= self.receivedMidi.size(), "fixture MIDI capture capacity");
                memcpy(self.receivedMidi.data() + self.receivedWords, input + 1, input->length);
                self.receivedWords += input->length / 4;
                if (buffer->num_ports(buffer) > 3) {
                    auto other = static_cast<AAPMidiBufferHeader*>(buffer->get_buffer(buffer, 3));
                    check(self.otherWords + other->length / 4 <= self.otherMidi.size(), "fixture second-port capture capacity");
                    memcpy(self.otherMidi.data() + self.otherWords, other + 1, other->length);
                    self.otherWords += other->length / 4;
                }
            }
            auto output = static_cast<AAPMidiBufferHeader*>(buffer->get_buffer(buffer, 2));
            if (self.metadataReplies) {
                output->length = 0;
                while (self.legacyReplies.tryConsume([&](void* data, size_t size) {
                    check(output->length + size <= 8192 - sizeof(*output), "legacy reply buffer never overflows");
                    memcpy(reinterpret_cast<uint8_t*>(output + 1) + output->length, data, size);
                    output->length += size;
                    return true;
                })) {}
                auto input = static_cast<AAPMidiBufferHeader*>(buffer->get_buffer(buffer, 1));
                check(self.negotiatedMetadata || input->length == 0, "unacknowledged legacy parser receives no SysEx8 requests");
                if (input->length) {
                    uint8_t payload[1024]{}, conversion[2048]{};
                    aap_midi2_aapxs_parse_context request{};
                    aap_midi2_aapxs_parse_context_prepare(&request, payload, conversion, sizeof(conversion));
                    check(aap_midi2_parse_aapxs_sysex8(&request, reinterpret_cast<uint8_t*>(input + 1), input->length), "legacy metadata request parses");
                    ++self.metadataRequests;
                    int32_t value{}, size = sizeof(value);
                    aap_parameter_info_t parameter{};
                    aap_parameter_enum_t enumeration{};
                    const void* reply = &value;
                    switch (request.opcode) {
                        case OPCODE_PARAMETERS_GET_PARAMETER_COUNT:
                            value = 80;
                            if (self.shortReplyArmed) { size = 1; self.shortReplyReturned = true; }
                            break;
                        case OPCODE_PARAMETERS_GET_PARAMETER:
                            check(request.dataSize == 4, "legacy parameter index width");
                            memcpy(&value, payload, 4);
                            parameter = {static_cast<int16_t>(value), "legacy-layout", "", 0, 100, 30, false};
                            reply = &parameter; size = sizeof(parameter); break;
                        case OPCODE_PARAMETERS_GET_ENUMERATION_COUNT:
                            check(request.dataSize == 4, "legacy enumeration ID width");
                            value = 2; break;
                        case OPCODE_PARAMETERS_GET_ENUMERATION:
                            check(request.dataSize == 8, "legacy enumeration record width");
                            memcpy(&value, payload + 4, 4);
                            enumeration.value = value;
                            strcpy(enumeration.name, "legacy-enum");
                            reply = &enumeration; size = sizeof(enumeration); break;
                        default: check(false, "unexpected metadata opcode");
                    }
                    output->length += aap_midi2_generate_aapxs_sysex8(reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(output + 1) + output->length),
                        (8192 - sizeof(*output) - output->length) / 4, conversion, sizeof(conversion), 0,
                        request.request_id, request.urid, request.uri, request.opcode,
                        static_cast<const uint8_t*>(reply), size);
                    check(output->length > 0, "legacy metadata reply encoded");
                    input->length = 0;
                }
            } else if (self.echo) {
                auto input = static_cast<AAPMidiBufferHeader*>(buffer->get_buffer(buffer, 1));
                memcpy(output, input, sizeof(*input) + input->length);
            } else {
                uint32_t parameter[]{0x40B01100, UINT32_MAX};
                output->length = sizeof(parameter); memcpy(output + 1, parameter, sizeof(parameter));
            }
            auto audio = static_cast<float*>(buffer->get_buffer(buffer, 0));
            for (int i = 0; i < 64; ++i) audio[i] = 0.75f;
            if (self.notifications) {
                self.host->request_process(self.host);
                auto parameters = static_cast<aap_parameters_host_extension_t*>(self.host->get_extension(self.host, AAP_PARAMETERS_EXTENSION_URI));
                parameters->notify_parameters_changed(parameters, self.host);
                auto presets = static_cast<aap_presets_host_extension_t*>(self.host->get_extension(self.host, AAP_PRESETS_EXTENSION_URI));
                presets->notify_preset_loaded(presets, self.host);
                presets->notify_presets_updated(presets, self.host);
                // First and repeated lookups must return the same prebuilt proxy.
                check(parameters == self.host->get_extension(self.host, AAP_PARAMETERS_EXTENSION_URI), "host proxy lookup is cached");
            }
            if (self.typed) {
                auto result = self.typed->callAndWait<int>(1, nullptr, 0, [](auto*) { return 1; });
                check(!result.isOk() && result.error == "RT caller", "sync typed call refused without locks");
                check(self.typed->callFunctionAsync(1, nullptr, 0, [](auto&, auto*, void*) {}) == -1, "async typed call refused before acceptance");
            }
        }, [](auto*) {}, [](auto* plugin, const char* uri) -> void* {
            auto& self = *static_cast<FakePlugin*>(plugin->plugin_specific);
            if (self.exposeParameters && !strcmp(uri, AAP_PARAMETERS_EXTENSION_URI)) return &self.parameters;
            if (self.exposePresets && !strcmp(uri, AAP_PRESETS_EXTENSION_URI)) return &self.presets;
            if (self.exposeBuses && !strcmp(uri, AAP_BUSES_EXTENSION_URI)) return &self.buses;
            if (self.exposeOfflineRendering && !strcmp(uri, AAP_OFFLINE_RENDERING_EXTENSION_URI)) return &self.offlineRendering;
            if (self.exposeTail && !strcmp(uri, AAP_TAIL_EXTENSION_URI)) return &self.tail;
            if (self.exposeLatency && !strcmp(uri, AAP_LATENCY_EXTENSION_URI)) return &self.latencyExtension;
            return nullptr;
        }, nullptr};
    AndroidAudioPluginFactory factory{
        [](auto* factory, const char*, auto* host) -> AndroidAudioPlugin* {
            auto* self = static_cast<FakePlugin*>(factory->factory_context); self->host = host;
            if (self->notifyOnInstantiate) {
                auto parameters = static_cast<aap_parameters_host_extension_t*>(host->get_extension(host, AAP_PARAMETERS_EXTENSION_URI));
                parameters->notify_parameters_changed(parameters, host);
            }
            return &self->api;
        }, [](auto* factory, auto*) {
            auto& self = *static_cast<FakePlugin*>(factory->factory_context);
            if (self.notifyOnRelease) {
                auto* parameters = static_cast<aap_parameters_host_extension_t*>(self.host->get_extension(self.host, AAP_PARAMETERS_EXTENSION_URI));
                check(parameters, "host facade and proxy survive plugin release");
                parameters->notify_parameters_changed(parameters, self.host);
            }
            if (self.released) self.released->store(true, std::memory_order_release);
        }, this};
};
struct FixtureInfo {
    PluginInformation info{false, "test", "Test", "Test", "", "1", "test", "", "", "", "Instrument", "", "", ""};
    PortInformation audio{0, "audio", AAP_CONTENT_TYPE_AUDIO, AAP_PORT_DIRECTION_OUTPUT};
    PortInformation input{1, "in", AAP_CONTENT_TYPE_MIDI2, AAP_PORT_DIRECTION_INPUT};
    PortInformation output{2, "out", AAP_CONTENT_TYPE_MIDI2, AAP_PORT_DIRECTION_OUTPUT};
    ParameterInformation parameter{17, "parameter", 0, 100, 30};
    FixtureInfo() { info.addDeclaredPort(&audio); info.addDeclaredPort(&input); info.addDeclaredPort(&output); info.addDeclaredParameter(&parameter); }
};
std::atomic<int> notifications{0};
std::atomic<int> busLayoutNotifications{0};
void notification(void*, const char* uri, int32_t, int32_t opcode, int32_t, aapxs_completion_callback completed, void* context, void* host, aapxs_error_callback) {
    check(!RealtimeScope::isActive(), "host notification IPC stays off processing"); ++notifications;
    if (!strcmp(uri, AAP_BUSES_EXTENSION_URI) && opcode == OPCODE_NOTIFY_BUS_LAYOUT_CHANGED) ++busLayoutNotifications;
    if (completed) completed(context, host);
}
void localProcessing() {
    FixtureInfo descriptor;
    PortInformation otherInput{3, "other", AAP_CONTENT_TYPE_MIDI2, AAP_PORT_DIRECTION_INPUT};
    descriptor.info.addDeclaredPort(&otherInput);
    PluginListSnapshot list;
    Callback callback;
    PluginService host(&list, &callback);
    FakePlugin fake; fake.notifications = true;
    TestLocal instance(&host, xs::AAPXSDefinitionRegistry::getStandardExtensions(), 1, &descriptor.info, &fake.factory, 8192);
    instance.setIpcExtensionMessageSender(notification, nullptr);
    // Allocate actual extension blocks used by production setup/proxy construction.
    auto store = instance.getSharedMemoryStore();
    for (auto& definition : *instance.getAAPXSRegistry()->items()) {
        if (!definition.uri || definition.data_capacity == 0) continue;
        auto index = store->getExtensionBufferCount();
        store->addExtensionFD(-1, definition.data_capacity);
        store->getExtensionUriToIndexMap()[definition.uri] = index;
    }
    instance.setupAAPXSInstances(); instance.completeInstantiation(); instance.setupAAPXS(); instance.setupTestBuffer();
    bool rejected = false;
    try { instance.controlExtension(0, "urn://example.com/unknown-extension", 1, 990); } catch (const std::runtime_error&) { rejected = true; }
    check(rejected, "an unknown extension request is rejected, not dispatched to an empty slot");
    // Buses are derived from the ports; only the first MIDI2 port of each direction is the main event bus.
    check(instance.getNumBuses(AAP_BUS_KIND_AUDIO, AAP_PORT_DIRECTION_INPUT) == 0, "no audio input bus");
    auto audioOut = instance.getBus(AAP_BUS_KIND_AUDIO, AAP_PORT_DIRECTION_OUTPUT, 0);
    check(audioOut && audioOut->getRole() == AAP_BUS_ROLE_MAIN && audioOut->getChannelCount() == 1 &&
          audioOut->getPortIndex(0) == 0 && std::string{audioOut->getLayout()} == AAP_BUS_LAYOUT_MONO, "main audio output bus");
    check(instance.getNumBuses(AAP_BUS_KIND_EVENT, AAP_PORT_DIRECTION_INPUT) == 1 &&
          instance.getBus(AAP_BUS_KIND_EVENT, AAP_PORT_DIRECTION_INPUT, 0)->getPortIndex() == 1 &&
          instance.getMainEventPortIndex(AAP_PORT_DIRECTION_INPUT) == 1, "main event input bus");
    check(instance.getMainEventPortIndex(AAP_PORT_DIRECTION_OUTPUT) == 2, "main event output bus");
    // Plugins see the buses through aap_buffer_t, once they find the buses host extension.
    check(fake.host && fake.host->get_extension(fake.host, AAP_BUSES_EXTENSION_URI), "buses host extension");
    // A plugin-initiated layout change goes to the host as a coalesced notification.
    auto busesHost = (aap_buses_host_extension_t*) fake.host->get_extension(fake.host, AAP_BUSES_EXTENSION_URI);
    busesHost->notify_buses_changed(busesHost, fake.host, AAP_BUSES_CHANGED_LAYOUT);
    auto busBuffer = instance.getAudioPluginBuffer();
    check(busBuffer->get_audio_channel_count(busBuffer, AAP_PORT_DIRECTION_OUTPUT, 0) == 1 &&
          busBuffer->get_audio_channels(busBuffer, AAP_PORT_DIRECTION_OUTPUT, 0)[0] == busBuffer->get_buffer(busBuffer, 0) &&
          busBuffer->get_audio_channels(busBuffer, AAP_PORT_DIRECTION_OUTPUT, 1) == nullptr, "audio bus channels");
    check(busBuffer->get_event_buffer(busBuffer, AAP_PORT_DIRECTION_INPUT, 0) == busBuffer->get_buffer(busBuffer, 1) &&
          busBuffer->get_event_buffer_capacity(busBuffer, AAP_PORT_DIRECTION_INPUT, 0) == 8192 &&
          busBuffer->get_event_buffer(busBuffer, AAP_PORT_DIRECTION_OUTPUT, 0) == busBuffer->get_buffer(busBuffer, 2), "event bus buffers");
    uint32_t raw[]{0x20903C7F};
    instance.addEventUmpInput(raw, sizeof(raw));
    instance.process(64, 0);
    // Stop additional notifications while checking the queue/readback and suspension behavior.
    fake.notifications = false;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while ((notifications < 4 || callback.process_requests < 1 || busLayoutNotifications < 1) &&
           std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    check(notifications >= 4 && callback.process_requests >= 1, "all standard notifications delivered");
    check(busLayoutNotifications >= 1, "bus layout change notification delivered");
    // Notification delivery precedes the worker's parameter scan. Join it before
    // testing explicit control exclusion, so a second control operation cannot
    // legitimately suspend the block we expect to resume.
    instance.stopExtensionWorker();
    check(instance.getParameterValueCache().getByIndex(0) == 100, "local output cache updated");
    uint32_t read[2]{};
    extern int32_t readLocalGuiListenerMidi2Output(LocalPluginInstance*, void*, int32_t);
    check(readLocalGuiListenerMidi2Output(&instance, read, 4) == 4, "partial GUI queue read");
    check(readLocalGuiListenerMidi2Output(&instance, read + 1, 4) == 4 && read[0] == 0x40B01100, "GUI remainder retained");
    auto before = fake.blocks.load();
    fake.captureMidi = true;
    auto midi = static_cast<AAPMidiBufferHeader*>(instance.getAudioPluginBuffer()->get_buffer(instance.getAudioPluginBuffer(), 1));
    auto other = static_cast<AAPMidiBufferHeader*>(instance.getAudioPluginBuffer()->get_buffer(instance.getAudioPluginBuffer(), 3));
    uint32_t queued[]{0x20804600};
    instance.addEventUmpInput(queued, sizeof(queued));
    {
        ProcessingQuiescence::Control suspension(instance.getRealtimeState().processing);
        uint32_t events[]{0x00200040, 0x20803C00}; // late timestamp and note-off
        midi->length = sizeof(events); memcpy(midi + 1, events, sizeof(events));
        other->length = 4; *reinterpret_cast<uint32_t*>(other + 1) = 0x21823D00;
        instance.process(64, 0);
        auto audio = static_cast<float*>(instance.getAudioPluginBuffer()->get_buffer(instance.getAudioPluginBuffer(), 0));
        check(audio[0] == 0 && fake.blocks == before, "suspended block is silent and skips DSP");
        uint32_t second[]{0x40914000, 0x80000000};
        midi->length = sizeof(second); memcpy(midi + 1, second, sizeof(second));
        other->length = 4; *reinterpret_cast<uint32_t*>(other + 1) = 0x2192417F;
        instance.process(64, 0);
        check(midi->length == 0 && other->length == 0 && fake.receivedWords == 0,
              "skipped blocks consume shared inputs without prematurely delivering MIDI");
    }
    uint32_t fresh[]{0x00200020, 0x2090457F};
    midi->length = sizeof(fresh); memcpy(midi + 1, fresh, sizeof(fresh));
    instance.process(64, 0);
    check(fake.blocks > before, "DSP resumes after control work");
    uint32_t expected[]{0x20804600, 0x20803C00, 0x40914000, 0x80000000, 0x00200020, 0x2090457F};
    check(fake.receivedWords == std::size(expected) && !memcmp(fake.receivedMidi.data(), expected, sizeof(expected)),
          "late note-off and MIDI2 note replay in order before fresh timestamped input");
    check(fake.otherWords == 2 && fake.otherMidi[0] == 0x21823D00 && fake.otherMidi[1] == 0x2192417F,
          "retained MIDI keeps its original port and order");
    check(midi->length == 0 && other->length == 0, "all input ports reset after DSP consumes them");
    instance.process(64, 0);
    check(fake.receivedWords == std::size(expected) && fake.otherWords == 2, "retained events delivered once");
    {
        ProcessingQuiescence::Control suspension(instance.getRealtimeState().processing);
        midi->length = 4; *reinterpret_cast<uint32_t*>(midi + 1) = 0x20904A7F;
        instance.process(64, 0);
    }
    instance.deactivate(); instance.activate();
    instance.process(64, 0);
    check(fake.receivedWords == std::size(expected), "deactivation discards stale retained notes before reactivation");
    instance.stopExtensionWorker();
    // Context release follows the same order as PluginHost::destroyInstance.
    for (const char* uri : {AAP_PARAMETERS_EXTENSION_URI, AAP_PRESETS_EXTENSION_URI}) {
        auto context = instance.getAAPXSDispatcher().getHostAAPXSByUri(uri);
        instance.getAAPXSRegistry()->items()->getByUri(uri)->release_instance_context(
                instance.getAAPXSRegistry()->items()->getByUri(uri), context->aapxs_context);
        context->aapxs_context = nullptr;
    }
}
void deferredMidiBuffers() {
    struct Buffer { AAPMidiBufferHeader header{}; std::array<uint32_t, 64> data{}; } buffer;
    DeferredMidiInput input(32);
    DeferredMidiInput recovery(16);
    {
        RealtimeScope realtime;
        buffer.data[0] = 0x00200010; buffer.data[1] = 0x20803C00; buffer.header.length = 8;
        input.capture(buffer.header);
        buffer.data[0] = 0x40813D00; buffer.data[1] = 0; buffer.header.length = 8;
        input.capture(buffer.header);
        buffer.data[0] = 0x00200030; buffer.data[1] = 0x2090407F; buffer.header.length = 8;
        input.capture(buffer.header, false);
        input.drain(buffer.header, 12);
        check(buffer.header.length == 12 && buffer.data[0] == 0x20803C00 && buffer.data[1] == 0x40813D00,
              "drain stops at a complete packet and retains newer input");
        input.age();
        buffer.data[0] = 0x00200040; buffer.data[1] = 0x2090417F; buffer.header.length = 8;
        input.capture(buffer.header, false); input.drain(buffer.header, 32);
        check(buffer.header.length == 12 && buffer.data[0] == 0x2090407F && buffer.data[1] == 0x00200040 && buffer.data[2] == 0x2090417F,
              "carried live input loses stale timing; new live timing remains intact");
        input.reset();
        for (unsigned i = 0; i < 16; ++i) {
            buffer.data[i * 2] = 0x40803C00; buffer.data[i * 2 + 1] = i;
        }
        buffer.header.length = 128; input.capture(buffer.header);
        for (unsigned i = 0; i < 16; ++i) {
            buffer.header.length = 0; input.drain(buffer.header, 8);
            check(buffer.header.length == 8 && buffer.data[1] == i, "FIFO packet order survives ring wrap");
            if (i < 4) {
                buffer.data[0] = 0x40803C00; buffer.data[1] = 16 + i; buffer.header.length = 8;
                input.capture(buffer.header);
            }
        }
        for (unsigned i = 16; i < 20; ++i) {
            buffer.header.length = 0; input.drain(buffer.header, 8);
            check(buffer.header.length == 8 && buffer.data[1] == i, "wrapped append retains full MIDI2 packets");
        }
        check(!input.pending(), "FIFO drains completely");
        buffer.data[0] = 0x20903C7F; buffer.data[1] = 0x43954800; buffer.data[2] = 0x80000000;
        buffer.header.length = 12; recovery.observe(buffer.header);
        bool midi1Off = false, midi2Off = false;
        for (unsigned block = 0; block < 16; ++block) {
            // Repeated overload must not restart recovery and starve later channels.
            for (unsigned i = 0; i < 20; ++i) buffer.data[i] = 0x20904A7F;
            buffer.header.length = 80; recovery.capture(buffer.header);
            recovery.drain(buffer.header, 8);
            for (unsigned offset = 0; offset < buffer.header.length / 4;) {
                auto word = buffer.data[offset];
                midi1Off |= word == 0x20803C00;
                midi2Off |= word == 0x43854800;
                offset += cmidi2_ump_get_num_bytes(word) / 4;
            }
            if (!recovery.pending()) break;
        }
        check(recovery.overflowCount() > 1 && midi1Off && midi2Off && !recovery.pending(),
              "overflow emits explicit MIDI1/MIDI2 note-offs on original groups/channels despite repeated overload");
    }
}
int32_t readCachedCount(TestLocal& instance, const char* uri, int32_t opcode) {
    instance.controlExtension(0, uri, opcode, 900);
    int32_t result{};
    memcpy(&result, instance.getAAPXSDispatcher().getPluginAAPXSByUri(uri)->serialization->data, sizeof(result));
    return result;
}
void countPolling() {
    FixtureInfo descriptor;
    PluginListSnapshot list; Callback callback; PluginService host(&list, &callback);
    FakePlugin fake; fake.exposeParameters = fake.exposePresets = true;
    TestLocal instance(&host, xs::AAPXSDefinitionRegistry::getStandardExtensions(), 9, &descriptor.info, &fake.factory, 8192);
    auto store = instance.getSharedMemoryStore();
    for (auto& definition : *instance.getAAPXSRegistry()->items()) {
        if (!definition.uri || definition.data_capacity == 0) continue;
        auto index = store->getExtensionBufferCount();
        auto backing = tmpfile(); check(backing, "extension backing file");
        int fd = dup(fileno(backing)); fclose(backing);
        check(fd > 0 && ftruncate(fd, definition.data_capacity) == 0, "extension backing size");
        store->addExtensionFD(fd, definition.data_capacity);
        store->getExtensionUriToIndexMap()[definition.uri] = index;
    }
    instance.setupAAPXSInstances(); instance.completeInstantiation(); instance.setupAAPXS(); instance.setupTestBuffer();
    auto& state = instance.getRealtimeState();
    auto countReads = fake.countReads.load();
    {
        auto shared = instance.getAAPXSDispatcher().getPluginAAPXSByUri(AAP_PARAMETERS_EXTENSION_URI)->serialization;
        const auto metadataCountReads = fake.countReads.load();
        // A metadata scan must not call unrelated count getters after every read.
        // In JUCE those getters can synchronously wait on a visible editor's thread.
        std::atomic<int> metadataReplies{0};
        state.recipient_requests.setSender([&](const AAPXSRequestContext& request) {
            check(!RealtimeScope::isActive(), "metadata completion stays off DSP");
            if (!strcmp(request.uri, AAP_PARAMETERS_EXTENSION_URI) && request.opcode == OPCODE_PARAMETERS_GET_PARAMETER) {
                aap_parameter_info_t info{}; memcpy(&info, request.serialization->data, sizeof(info));
                check(info.stable_id == 17 && !strcmp(info.display_name, "deferred-layout"), "metadata getter still returns plugin information");
            }
            ++metadataReplies; return true;
        });
        for (const auto opcode : {OPCODE_PARAMETERS_GET_PARAMETER, OPCODE_PARAMETERS_GET_PROPERTY,
                                 OPCODE_PARAMETERS_GET_ENUMERATION_COUNT, OPCODE_PARAMETERS_GET_ENUMERATION}) {
            int32_t payload[]{opcode == OPCODE_PARAMETERS_GET_PARAMETER ? 0 : 17, 0};
            const auto bytes = opcode == OPCODE_PARAMETERS_GET_PROPERTY || opcode == OPCODE_PARAMETERS_GET_ENUMERATION ? 8u : 4u;
            memcpy(shared->data, payload, bytes); shared->data_size = bytes;
            instance.controlExtension(0, AAP_PARAMETERS_EXTENSION_URI, opcode, 200 + opcode);
            aap_midi2_aapxs_parse_context request{};
            strcpy(request.uri, AAP_PARAMETERS_EXTENSION_URI); request.opcode = opcode;
            request.request_id = 300 + opcode; request.data = reinterpret_cast<uint8_t*>(payload); request.dataSize = bytes;
            instance.handleAAPXSInput(&request);
        }
        check(metadataReplies == 4 && fake.countReads == metadataCountReads,
              "Binder and SysEx8 metadata reads do not marshal parameter/preset count getters");
        auto preset = instance.getAAPXSDispatcher().getPluginAAPXSByUri(AAP_PRESETS_EXTENSION_URI)->serialization;
        int32_t presetPayload[]{0, 1}; memcpy(preset->data, presetPayload, sizeof(presetPayload));
        preset->data_size = sizeof(presetPayload);
        instance.controlExtension(0, AAP_PRESETS_EXTENSION_URI, OPCODE_GET_PRESET_DATA, 210);
        aap_midi2_aapxs_parse_context presetRequest{};
        strcpy(presetRequest.uri, AAP_PRESETS_EXTENSION_URI); presetRequest.opcode = OPCODE_GET_PRESET_DATA;
        presetRequest.request_id = 310; presetRequest.data = reinterpret_cast<uint8_t*>(presetPayload);
        presetRequest.dataSize = sizeof(presetPayload); instance.handleAAPXSInput(&presetRequest);
        check(metadataReplies == 5 && fake.countReads == metadataCountReads, "preset-name reads also avoid unrelated count refreshes");
        state.recipient_requests.setSender({});
    }
    std::promise<void> entered, release;
    auto resume = release.get_future().share();
    std::thread controller([&] {
        ProcessingQuiescence::Control suspension(state.processing);
        entered.set_value(); resume.wait();
    });
    entered.get_future().wait();
    auto binder = std::async(std::launch::async, [&] {
        instance.controlExtension(0, AAP_PARAMETERS_EXTENSION_URI, OPCODE_PARAMETERS_GET_PARAMETER_COUNT, 100);
        instance.controlExtension(0, AAP_PRESETS_EXTENSION_URI, OPCODE_GET_PRESET_COUNT, 101);
    });
    auto binderReady = binder.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    std::atomic<int> replies{0};
    std::array<int32_t, 2> values{};
    state.recipient_requests.setSender([&](const AAPXSRequestContext& request) {
        check(!RealtimeScope::isActive(), "cached reply encoding stays off DSP");
        auto i = request.request_id == 102 ? 0 : 1;
        memcpy(&values[i], request.serialization->data, 4);
        ++replies; return true;
    });
    auto input = static_cast<AAPMidiBufferHeader*>(instance.getAudioPluginBuffer()->get_buffer(instance.getAudioPluginBuffer(), 1));
    uint32_t wire[512]{}; uint8_t conversion[2048]{};
    auto size = aap_midi2_generate_aapxs_sysex8(wire, 512, conversion, sizeof(conversion), 0, 102, 0,
            AAP_PARAMETERS_EXTENSION_URI, OPCODE_PARAMETERS_GET_PARAMETER_COUNT, nullptr, 0);
    size += aap_midi2_generate_aapxs_sysex8(wire + size / 4, 512 - size / 4, conversion, sizeof(conversion), 0, 103, 0,
            AAP_PRESETS_EXTENSION_URI, OPCODE_GET_PRESET_COUNT, nullptr, 0);
    input->length = size; memcpy(input + 1, wire, size);
    instance.process(64, 0); // control is paused: handoff must still service polls
    auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (replies < 2 && std::chrono::steady_clock::now() < limit) std::this_thread::yield();
    bool midiReady = replies == 2;
    release.set_value(); controller.join(); binder.get();
    check(binderReady && midiReady && values[0] == 1 && values[1] == 40 && fake.countReads == countReads,
          "Binder and SysEx8 count polls complete during unrelated control without plugin calls or control suspension");
    std::atomic<int> refreshedNotifications{0};
    std::pair<TestLocal*, std::atomic<int>*> notificationContext{&instance, &refreshedNotifications};
    // The callback context is installed before the notification can wake the worker.
    instance.setIpcExtensionMessageSender([](void* context, const char*, int32_t, int32_t, int32_t,
            aapxs_completion_callback completed, void* callbackContext, void* hostContext, aapxs_error_callback) {
        auto& pair = *static_cast<std::pair<TestLocal*, std::atomic<int>*>*>(context);
        check(readCachedCount(*pair.first, AAP_PARAMETERS_EXTENSION_URI, OPCODE_PARAMETERS_GET_PARAMETER_COUNT) == 2 &&
              readCachedCount(*pair.first, AAP_PRESETS_EXTENSION_URI, OPCODE_GET_PRESET_COUNT) == 41,
              "fresh counts precede notification delivery");
        ++*pair.second; if (completed) completed(callbackContext, hostContext);
    }, &notificationContext);
    fake.parameterCount = 2; fake.presetCount = 41;
    {
        RealtimeScope realtime;
        auto parameters = static_cast<aap_parameters_host_extension_t*>(fake.host->get_extension(fake.host, AAP_PARAMETERS_EXTENSION_URI));
        auto presets = static_cast<aap_presets_host_extension_t*>(fake.host->get_extension(fake.host, AAP_PRESETS_EXTENSION_URI));
        parameters->notify_parameters_changed(parameters, fake.host);
        presets->notify_presets_updated(presets, fake.host);
    }
    limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (refreshedNotifications < 2 && std::chrono::steady_clock::now() < limit) std::this_thread::yield();
    check(refreshedNotifications == 2, "both count snapshots refreshed after processing notifications");
    instance.stopExtensionWorker();
    countReads = fake.countReads;
    instance.controlExtension(0, AAP_PARAMETERS_EXTENSION_URI, OPCODE_PARAMETERS_GET_PARAMETER_COUNT, 104);
    auto shared = instance.getAAPXSDispatcher().getPluginAAPXSByUri(AAP_PARAMETERS_EXTENSION_URI)->serialization;
    int32_t count; memcpy(&count, shared->data, 4);
    check(count == 2 && fake.countReads == countReads, "updated parameter poll reads snapshot without another plugin call");
    auto preset = instance.getAAPXSDispatcher().getPluginAAPXSByUri(AAP_PRESETS_EXTENSION_URI)->serialization;
    int32_t index = 0; memcpy(preset->data, &index, 4);
    instance.controlExtension(0, AAP_PRESETS_EXTENSION_URI, OPCODE_SET_PRESET_INDEX, 105);
    instance.controlExtension(0, AAP_PARAMETERS_EXTENSION_URI, OPCODE_PARAMETERS_GET_PARAMETER_COUNT, 106);
    memcpy(&count, shared->data, 4);
    check(count == 3 && readCachedCount(instance, AAP_PRESETS_EXTENSION_URI, OPCODE_GET_PRESET_COUNT) == 42, "unsafe control mutation refreshes counts even without a plugin notification");
    auto definition = instance.getAAPXSRegistry()->items()->getByUri(AAP_PARAMETERS_EXTENSION_URI);
    auto standardHandler = definition->process_incoming_plugin_aapxs_request;
    definition->process_incoming_plugin_aapxs_request = [](AAPXSDefinition*, AAPXSRecipientInstance* recipient,
            AndroidAudioPlugin*, AAPXSRequestContext* request) {
        int32_t custom = 777; memcpy(request->serialization->data, &custom, 4);
        request->serialization->data_size = 4;
        recipient->send_aapxs_reply(recipient, request);
    };
    instance.controlExtension(0, AAP_PARAMETERS_EXTENSION_URI, OPCODE_PARAMETERS_GET_PARAMETER_COUNT, 107);
    memcpy(&count, shared->data, 4);
    definition->process_incoming_plugin_aapxs_request = standardHandler;
    check(count == 777, "custom handler at the standard URI retains its own behavior instead of a cached reply");
    definition->process_incoming_plugin_aapxs_request = [](AAPXSDefinition*, AAPXSRecipientInstance* recipient,
            AndroidAudioPlugin*, AAPXSRequestContext* request) {
        request->serialization->data_size = 0;
        recipient->send_aapxs_reply(recipient, request);
    };
    countReads = fake.countReads;
    instance.controlExtension(0, AAP_PARAMETERS_EXTENSION_URI, OPCODE_PARAMETERS_GET_PARAMETER, 108);
    definition->process_incoming_plugin_aapxs_request = standardHandler;
    check(fake.countReads > countReads, "custom metadata opcode retains conservative count refresh");
    for (const char* uri : {AAP_PARAMETERS_EXTENSION_URI, AAP_PRESETS_EXTENSION_URI}) {
        auto context = instance.getAAPXSDispatcher().getHostAAPXSByUri(uri);
        instance.getAAPXSRegistry()->items()->getByUri(uri)->release_instance_context(
                instance.getAAPXSRegistry()->items()->getByUri(uri), context->aapxs_context);
        context->aapxs_context = nullptr;
    }
}
void extensionNeutralDispatch() {
    struct Example {
        std::atomic<int32_t> live{23}, snapshot{0};
        std::atomic<int> refreshes{0}, notifications{0};
    } example;
    constexpr auto uri = "urn:test:unrelated-extension";
    AAPXSDefinition definition{&example, uri, 4,
        [](auto* definition, auto* recipient, auto*, auto* request) {
            auto& state = *static_cast<Example*>(definition->aapxs_context);
            int32_t result;
            if (request->opcode == 37) result = state.snapshot.load();
            else if (request->opcode == 38) result = state.live.load();
            else result = ++state.live;
            memcpy(request->serialization->data, &result, 4); request->serialization->data_size = 4;
            recipient->send_aapxs_reply(recipient, request);
        }};
    definition.get_request_flags = [](auto*, bool host, int32_t opcode) -> uint32_t {
        if (host) return opcode == -7 ? AAPXS_REQUEST_COALESCE | AAPXS_REQUEST_STATE_CHANGED : 0;
        if (opcode == 37) return AAPXS_REQUEST_READ_ONLY | AAPXS_REQUEST_CONCURRENT;
        return opcode == 38 ? AAPXS_REQUEST_READ_ONLY : 0;
    };
    definition.on_plugin_state_changed = [](auto* definition, auto*, auto*) {
        auto& state = *static_cast<Example*>(definition->aapxs_context);
        state.snapshot = state.live.load(); ++state.refreshes;
    };
    std::vector<AAPXSDefinition> definitions;
    for (auto& d : *xs::AAPXSDefinitionRegistry::getStandardExtensions()) if (d.uri) definitions.push_back(d);
    definitions.push_back(definition);
    xs::AAPXSDefinitionRegistry registry(std::make_unique<xs::UridMapping>(), definitions);
    FixtureInfo descriptor; PluginListSnapshot list; Callback callback; PluginService host(&list, &callback, &registry);
    FakePlugin fake;
    TestLocal instance(&host, &registry, 4, &descriptor.info, &fake.factory, 8192);
    auto store = instance.getSharedMemoryStore();
    for (auto& d : registry) {
        if (!d.uri || !d.data_capacity) continue;
        auto index = store->getExtensionBufferCount(); auto backing = tmpfile();
        int fd = dup(fileno(backing)); fclose(backing); check(ftruncate(fd, d.data_capacity) == 0, "generic extension backing");
        store->addExtensionFD(fd, d.data_capacity); store->getExtensionUriToIndexMap()[d.uri] = index;
    }
    instance.setupAAPXSInstances(); instance.completeInstantiation(); instance.setupAAPXS(); instance.setupTestBuffer();
    auto refreshes = example.refreshes.load();
    std::promise<void> entered, release; auto resume = release.get_future().share();
    std::thread controller([&] { ProcessingQuiescence::Control gate(instance.getRealtimeState().processing); entered.set_value(); resume.wait(); });
    entered.get_future().wait();
    auto cached = std::async(std::launch::async, [&] { return readCachedCount(instance, uri, 37); });
    const auto ready = cached.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    release.set_value(); controller.join();
    check(ready && cached.get() == 23 && example.refreshes == refreshes, "foreign cached opcode follows declared concurrency/read-only policy");
    example.live = 99;
    check(readCachedCount(instance, uri, 38) == 99 && example.snapshot == 23 && example.refreshes == refreshes,
          "foreign read-only opcode does not invalidate snapshots");
    readCachedCount(instance, uri, 39);
    check(example.snapshot == 100 && example.refreshes > refreshes, "unannotated mutation refreshes extension-owned state");
    instance.setIpcExtensionMessageSender([](void* context, const char* uri, int32_t, int32_t opcode, int32_t,
            aapxs_completion_callback completed, void* completionContext, void* hostContext, aapxs_error_callback) {
        auto& state = *static_cast<Example*>(context);
        check(!strcmp(uri, "urn:test:unrelated-extension") && opcode == -7 && state.snapshot == 101,
              "foreign coalesced notification observes fresh extension-owned snapshot");
        ++state.notifications; if (completed) completed(completionContext, hostContext);
    }, &example);
    example.live = 101;
    AAPXSSerializationContext empty{}; AAPXSRequestContext notification{nullptr, nullptr, &empty, 0, uri, 1, -7};
    { RealtimeScope scope; for (unsigned n = 0; n < 1000; ++n) instance.sendHostAAPXSRequest(&notification); }
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (example.notifications == 0 && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    check(example.notifications > 0, "generic coalescer supports a nonstandard URI/opcode without DSP allocation/locks");
    instance.stopExtensionWorker();
}
void layoutReadiness() {
    FixtureInfo descriptor;
    PluginListSnapshot list;
    Callback callback;
    PluginService host(&list, &callback);
    FakePlugin fake; fake.exposeParameters = true; fake.notifyOnInstantiate = true;
    TestLocal instance(&host, xs::AAPXSDefinitionRegistry::getStandardExtensions(), 4, &descriptor.info, &fake.factory, 8192);
    auto store = instance.getSharedMemoryStore();
    for (auto& definition : *instance.getAAPXSRegistry()->items()) {
        if (!definition.uri || definition.data_capacity == 0) continue;
        auto index = store->getExtensionBufferCount();
        store->addExtensionFD(-1, definition.data_capacity);
        store->getExtensionUriToIndexMap()[definition.uri] = index;
    }
    std::promise<void> attempted;
    bool signaled = false; // worker only; callback installed before start
    instance.beforeWorkerWait = [&] { if (!signaled) { signaled = true; attempted.set_value(); } };
    instance.setIpcExtensionMessageSender(notification, nullptr);
    instance.setupAAPXSInstances(); // cached host proxies must exist during factory callbacks
    instance.completeInstantiation();
    internal::requestParameterLayoutRefresh(instance);
    check(attempted.get_future().wait_for(std::chrono::seconds(2)) == std::future_status::ready,
          "early layout request dispatched before extensions are ready");
    instance.setupAAPXS(); // readiness must wake the sleeping worker and preserve that request
    auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (strcmp(instance.getParameter(0)->getName(), "deferred-layout") && std::chrono::steady_clock::now() < limit)
        std::this_thread::yield();
    check(!strcmp(instance.getParameter(0)->getName(), "deferred-layout"), "early layout request publishes after readiness without audio or another notification");
    instance.stopExtensionWorker();
    for (const char* uri : {AAP_PARAMETERS_EXTENSION_URI, AAP_PRESETS_EXTENSION_URI}) {
        auto context = instance.getAAPXSDispatcher().getHostAAPXSByUri(uri);
        instance.getAAPXSRegistry()->items()->getByUri(uri)->release_instance_context(
                instance.getAAPXSRegistry()->items()->getByUri(uri), context->aapxs_context);
        context->aapxs_context = nullptr;
    }
}
void sharedTransportNegotiation() {
    auto* registry = xs::AAPXSDefinitionRegistry::getStandardExtensions();
    const char* uri = AAP_PARAMETERS_EXTENSION_URI;
    auto urid = registry->getUridMapping()->getUrid(uri);
    std::map<std::string, std::vector<uint8_t>> mappings;
    xs::AAPXSClientDispatcher client(registry);
    check(client.setupInstances(nullptr, [&](const char* key, auto* context) {
        auto& storage = mappings[key]; storage.resize(context->data_capacity);
        context->data = storage.data(); return true;
    }, nullptr, nullptr, nullptr), "negotiating host setup");
    auto* forward = client.getPluginAAPXSByUri(uri)->serialization;
    auto* reverse = client.getHostAAPXSByUri(uri)->serialization;
    check(forward != reverse && forward->data == reverse->data, "old peer keeps offset-zero payload view");
    check(client.getTransportCapabilities() == 0, "old plugin never acknowledges capabilities");
    auto& negotiation = mappings[AAPXS_TRANSPORT_URI];
    check(aapxsTransportMappedSize(negotiation.data(), negotiation.size(), forward->data_capacity,
              mappings[uri].size()) == mappings[uri].size(), "opted-in service maps reserved physical prefix");
    check(aapxsTransportMappedSize(nullptr, 0, forward->data_capacity, mappings[uri].size()) == forward->data_capacity,
          "legacy service still maps advertised logical capacity");
    check(aapxsTransportMappedSize(negotiation.data(), negotiation.size(), forward->data_capacity, forward->data_capacity) == forward->data_capacity,
          "short physical mapping cannot supply reserved prefix");
    auto assign = [&](const char* key, auto* context) {
        auto it = mappings.find(key);
        if (it != mappings.end()) { context->data = it->second.data(); context->data_capacity = it->second.size(); }
    };
    xs::AAPXSServiceDispatcher service(registry);
    service.setupInstances(nullptr, assign, nullptr, nullptr, nullptr);
    client.refreshTransport();
    check(client.getTransportCapabilities() == AAPXS_TRANSPORT_SUPPORTED, "new peer acknowledges transport");
    check(forward->data == service.getPluginAAPXSByUri(uri)->serialization->data, "forward mapping matches across peers");
    check(reverse->data == service.getHostAAPXSByUri(uri)->serialization->data, "reverse mapping matches across peers");
    check(forward->data != reverse->data && forward->data_capacity == registry->getByUri(uri)->data_capacity, "independent payloads with original logical capacity");
    check(registry->getUridMapping()->getUrid(uri) == urid && registry->getUridMapping()->getUrid(AAPXS_TRANSPORT_URI) == 0, "optional FDs do not change wire URIDs");
    std::promise<void> forwardWritten, reverseWritten;
    auto forwardReady = forwardWritten.get_future().share(), reverseReady = reverseWritten.get_future().share();
    auto makeChannel = [&](auto* block, std::promise<void>& written, auto otherReady) {
        return std::make_shared<AAPXSBinderChannel>(block, [&written, otherReady](const auto& request) {
            written.set_value(); otherReady.wait();
            request.callback(request.callback_user_data, nullptr); return true;
        });
    };
    auto forwardChannel = makeChannel(forward, forwardWritten, reverseReady);
    auto reverseChannel = makeChannel(reverse, reverseWritten, forwardReady);
    uint32_t a = 111, b = 222;
    AAPXSSerializationContext aData{&a, 4, 4}, bData{&b, 4, 4};
    std::atomic<int> replies{0};
    auto completed = [](void* context, void*) { ++*static_cast<std::atomic<int>*>(context); };
    AAPXSRequestContext aRequest{completed, &replies, &aData, urid, uri, 101, 7};
    AAPXSRequestContext bRequest{completed, &replies, &bData, urid, uri, 102, -7};
    std::thread aThread([&] { check(forwardChannel->send(&aRequest), "forward request accepted"); });
    std::thread bThread([&] { check(reverseChannel->send(&bRequest), "reverse request accepted"); });
    aThread.join(); bThread.join();
    check(replies == 2 && a == 111 && b == 222, "simultaneous directions cannot overwrite each other");

    // Actual size metadata keeps a small reply from copying a whole 1 MiB block.
    std::vector<uint8_t> replyBuffer(forward->data_capacity, 0x99);
    AAPXSSerializationContext ownReply{replyBuffer.data(), 4, replyBuffer.size()};
    uint32_t input = 42; memcpy(ownReply.data, &input, 4);
    auto exact = std::make_shared<AAPXSBinderChannel>(forward, [&](const auto& request) {
        client.publishBinderRequestSize(forward);
        auto* incoming = service.getPluginAAPXSByUri(uri)->serialization;
        service.receiveBinderRequest(incoming);
        check(incoming->data_size == 4 && *static_cast<uint32_t*>(incoming->data) == 42, "actual request size conveyed without changing POD");
        memset(incoming->data, 0x55, incoming->data_capacity);
        uint32_t result = 123; memcpy(incoming->data, &result, 4); incoming->data_size = 4;
        service.publishBinderReplySize(incoming);
        request.callback(request.callback_user_data, nullptr); return true;
    }, [&]() -> std::optional<size_t> { return client.getBinderReplySize(forward); });
    AAPXSRequestContext exactRequest{completed, &replies, &ownReply, urid, uri, 103, 7};
    check(exact->send(&exactRequest), "length-aware request accepted");
    check(ownReply.data_size == 4 && *static_cast<uint32_t*>(ownReply.data) == 123 && replyBuffer[4] == 0x99 && replyBuffer.back() == 0x99,
          "small reply leaves the rest of the request buffer untouched");
    reverse->data_size = 0;
    client.publishBinderRequestSize(reverse);
    auto* reversePeer = service.getHostAAPXSByUri(uri)->serialization;
    service.receiveBinderRequest(reversePeer);
    check(reversePeer->data_size == 0, "empty reverse request length");
    reversePeer->data_size = 0; service.publishBinderReplySize(reversePeer);
    check(client.getBinderReplySize(reverse) == 0, "empty reverse reply length");
    forward->data_size = forward->data_capacity + 1;
    client.publishBinderRequestSize(forward);
    bool rejected = false;
    try { service.receiveBinderRequest(service.getPluginAAPXSByUri(uri)->serialization); }
    catch (const std::runtime_error&) { rejected = true; }
    check(rejected, "oversized request header rejected before handler access");
    forward->data_size = 0;
    client.publishBinderRequestSize(forward);
    auto* forwardPeer = service.getPluginAAPXSByUri(uri)->serialization;
    forwardPeer->data_size = forwardPeer->data_capacity + 1;
    rejected = false;
    try { service.publishBinderReplySize(forwardPeer); } catch (const std::runtime_error&) { rejected = true; }
    check(rejected, "oversized reply length rejected before successful Binder completion");
    // A new service with an old host has only the original logical-sized block.
    xs::AAPXSServiceDispatcher oldHostService(registry);
    std::vector<uint8_t> oldBlock(registry->getByUri(uri)->data_capacity);
    oldHostService.setupInstances(nullptr, [&](const char* key, auto* context) {
        if (!strcmp(key, uri)) { context->data = oldBlock.data(); context->data_capacity = oldBlock.size(); }
    }, nullptr, nullptr, nullptr);
    check(oldHostService.getTransportCapabilities() == 0 &&
          oldHostService.getPluginAAPXSByUri(uri)->serialization->data == oldBlock.data() &&
          oldHostService.getHostAAPXSByUri(uri)->serialization->data == oldBlock.data(), "old host retains unchanged layout");
    // Missing reverse mapping disables directional negotiation at both ends.
    mappings.erase(aapxsHostDirectionUri(uri));
    xs::AAPXSServiceDispatcher incomplete(registry);
    incomplete.setupInstances(nullptr, assign, nullptr, nullptr, nullptr);
    check(!(incomplete.getTransportCapabilities() & AAPXS_TRANSPORT_DIRECTIONAL), "truncated transport cannot select out-of-bounds views");

    std::vector<AAPXSDefinition> previousExtensions;
    for (auto& definition : *registry)
        if (definition.uri && strcmp(definition.uri, AAP_LOGGING_EXTENSION_URI))
            previousExtensions.push_back(definition);
    xs::AAPXSDefinitionRegistry previousRegistry(std::make_unique<xs::UridMapping>(), previousExtensions);
    mappings.clear();
    xs::AAPXSClientDispatcher previousClient(&previousRegistry);
    check(previousClient.setupInstances(nullptr, [&](const char* key, auto* context) {
        auto& storage = mappings[key];
        storage.resize(context->data_capacity);
        context->data = storage.data();
        return true;
    }, nullptr, nullptr, nullptr), "host setup without logging");
    xs::AAPXSServiceDispatcher newerService(registry);
    check(newerService.setupInstances(nullptr, assign, nullptr, nullptr, nullptr), "service setup with logging");
    previousClient.refreshTransport();
    check(previousClient.getTransportCapabilities() == AAPXS_TRANSPORT_SUPPORTED,
          "a host without logging keeps directional transport for its existing extensions");
    auto* loggingDefinition = registry->getByUri(AAP_LOGGING_EXTENSION_URI);
    auto* loggingService = newerService.getHostAAPXSByUri(AAP_LOGGING_EXTENSION_URI);
    auto proxy = loggingDefinition->get_host_extension_proxy(loggingDefinition, loggingService, loggingService->serialization);
    check(!proxy.as_host_extension, "a host without a logging buffer does not expose a logging proxy");
}
void remoteProcessing() {
    FixtureInfo descriptor;
    FakePlugin fake; fake.echo = true;
    TestRemote instance(nullptr, xs::AAPXSDefinitionRegistry::getStandardExtensions(), &descriptor.info, &fake.factory, 8192);
    std::vector<std::vector<uint8_t>> blocks;
    void* transportDescriptor = nullptr;
    check(instance.setupAAPXSInstances([&](const char* uri, AAPXSSerializationContext* serialization) {
        blocks.emplace_back(serialization->data_capacity);
        serialization->data = blocks.back().data();
        if (!strcmp(uri, AAPXS_TRANSPORT_URI)) transportDescriptor = serialization->data;
        return true;
    }), "remote setup");
    __atomic_store_n(static_cast<uint32_t*>(transportDescriptor) + 3, AAPXS_TRANSPORT_SYSEX8, __ATOMIC_RELEASE);
    instance.getAAPXSDispatcher().refreshTransport();
    instance.setInstanceId(2); instance.completeInstantiation(); instance.setupTestBuffer();
    auto& dispatcher = instance.getAAPXSDispatcher();
    auto initiator = dispatcher.getPluginAAPXSByUri(AAP_PARAMETERS_EXTENSION_URI);
    xs::TypedAAPXS typed(AAP_PARAMETERS_EXTENSION_URI, initiator, initiator->serialization);
    fake.typed = &typed;
    std::promise<void> entered, release;
    auto resume = release.get_future().share();
    std::atomic<int> replies{0};
    uint32_t index = 0;
    typed.callFunctionAsync(OPCODE_PARAMETERS_GET_PARAMETER_COUNT, &index, sizeof(index),
        [&](const std::string& error, auto*, void*) {
            check(!RealtimeScope::isActive() && error.empty(), "remote completion on worker");
            ++replies; entered.set_value(); resume.wait();
        }, sizeof(uint32_t));
    instance.process(64, 0);
    check(entered.get_future().wait_for(std::chrono::seconds(2)) == std::future_status::ready, "reply arrives on worker");
    // A blocked user completion must not prevent another audio block.
    auto before = fake.blocks.load();
    instance.process(64, 0);
    check(fake.blocks == before + 1 && replies == 1, "processing continues during blocked callback");
    release.set_value(); instance.stopExtensionWorker(); fake.typed = nullptr;
}
void activeLayoutRefresh(bool negotiated) {
    FixtureInfo descriptor;
    FakePlugin fake; fake.metadataReplies = true;
    fake.negotiatedMetadata = negotiated;
    TestRemote instance(nullptr, xs::AAPXSDefinitionRegistry::getStandardExtensions(), &descriptor.info, &fake.factory, 8192);
    std::vector<std::vector<uint8_t>> blocks;
    void* transportDescriptor = nullptr;
    check(instance.setupAAPXSInstances([&](const char* uri, AAPXSSerializationContext* serialization) {
        blocks.emplace_back(serialization->data_capacity);
        serialization->data = blocks.back().data();
        if (!strcmp(uri, AAPXS_TRANSPORT_URI)) transportDescriptor = serialization->data;
        return true;
    }), "legacy remote setup");
    if (negotiated) {
        __atomic_store_n(static_cast<uint32_t*>(transportDescriptor) + 3, AAPXS_TRANSPORT_SYSEX8, __ATOMIC_RELEASE);
        instance.getAAPXSDispatcher().refreshTransport();
    }
    instance.setInstanceId(5); instance.completeInstantiation(); instance.setupTestBuffer();
    fake.metadataShared = instance.getAAPXSDispatcher().getPluginAAPXSByUri(AAP_PARAMETERS_EXTENSION_URI)->serialization;
    instance.setIpcExtensionMessageSender([](void* context, const char* uri, int32_t, int32_t size,
            int32_t requestId, int32_t opcode, aapxs_completion_callback callback, void* callbackContext, aapxs_error_callback errorCallback) {
        auto& fake = *static_cast<FakePlugin*>(context);
        check(!RealtimeScope::isActive(), "unsafe metadata stays off processing");
        ++fake.metadataRequests;
        auto shared = fake.metadataShared;
        int32_t index{}; if (size) memcpy(&index, shared->data, sizeof(index));
        aap_parameter_info_t parameter{};
        aap_parameter_enum_t enumeration{};
        int32_t value = 2;
        const void* reply{}; size_t replySize{};
        switch (opcode) {
            case OPCODE_PARAMETERS_GET_PARAMETER_COUNT:
                if (fake.shortReplyArmed) {
                    fake.shortReplyReturned = true;
                    errorCallback(callbackContext, &fake.api, "short parameter reply");
                    return true;
                }
                value = 80; reply = &value; replySize = sizeof(value); break;
            case OPCODE_PARAMETERS_GET_PARAMETER:
                check(size == 4, "Binder parameter index width");
                parameter = {static_cast<int16_t>(index), "legacy-layout", "", 0, 100, 30, false};
                reply = &parameter; replySize = sizeof(parameter); break;
            case OPCODE_PARAMETERS_GET_ENUMERATION_COUNT:
                check(size == 4, "Binder enumeration ID width");
                reply = &value; replySize = sizeof(value); break;
            case OPCODE_PARAMETERS_GET_ENUMERATION:
                check(size == 8, "Binder enumeration record width");
                memcpy(&index, static_cast<uint8_t*>(shared->data) + 4, 4);
                enumeration.value = index; strcpy(enumeration.name, "legacy-enum");
                reply = &enumeration; replySize = sizeof(enumeration); break;
            default: check(false, "unexpected legacy Binder opcode");
        }
        // Only the older service mirrors Binder replies into its MIDI output.
        memcpy(shared->data, reply, replySize); shared->data_size = replySize;
        if (fake.shortMetadataReply && opcode == OPCODE_PARAMETERS_GET_PARAMETER && parameter.stable_id == 79) {
            fake.shortReplyArmed = true;
        }
        if (!fake.negotiatedMetadata) {
            uint32_t ump[512]{}; uint8_t conversion[2048]{};
            auto length = aap_midi2_generate_aapxs_sysex8(ump, 512, conversion, sizeof(conversion),
                0, requestId, 0, uri, opcode, static_cast<const uint8_t*>(reply), replySize);
            check(length && fake.legacyReplies.tryPush(ump, length), "legacy reply queue stays bounded");
        }
        callback(callbackContext, &fake.api);
        return true;
    });
    std::atomic<int> changes{0};
    std::atomic<bool> failedScanSettled{false};
    std::atomic<bool> pausedScanSettled{false};
    instance.beforeWorkerWait = [&] {
        if (fake.shortReplyReturned && !instance.getRealtimeState().layout_scan) failedScanSettled = true;
        if (fake.metadataRequests > 0 && !instance.getRealtimeState().layout_scan &&
            instance.getRealtimeState().layout_refresh.load()) pausedScanSettled = true;
    };
    instance.parametersChangedHandler = [&](auto& remote) {
        check(remote.getNumParameters() == 80, "publish complete legacy layout");
        ++changes;
    };
    internal::requestParameterLayoutRefresh(instance);
    // No audio: the scan must remain asynchronous, without Binder reads or
    // partial publication. Actual processing then drives one request per reply.
    std::this_thread::sleep_for(std::chrono::milliseconds(negotiated ? 20 : 1100));
    check(changes == 0 && instance.getNumParameters() == 1, "old layout retained without audio progress");
    check(fake.metadataRequests == 0, "startup emits no metadata requests without audio");
    if (negotiated) {
        // One audio exchange delivers the initial RT-safe count. Every remaining
        // read is Binder-only and must finish without further audio progress.
        instance.process(64, 0);
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
        while (changes == 0 && std::chrono::steady_clock::now() < deadline)
            std::this_thread::yield();
        instance.stopExtensionWorker();
        check(changes == 1 && fake.metadataRequests == 321,
              "negotiated active scan finishes without per-read MIDI drain barriers");
        check(!strcmp(instance.getParameter(79)->getName(), "legacy-layout"), "complete negotiated layout published");
        return;
    }
    // Start one read, then stop audio for longer than the pacing timeout. No
    // second notification is sent: the original refresh must survive both the
    // startup gap and a later pause, and complete once processing resumes.
    instance.process(64, 0);
    auto started = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (fake.metadataRequests == 0 && std::chrono::steady_clock::now() < started) std::this_thread::yield();
    check(fake.metadataRequests == 1, "first progress admits one legacy Binder read");
    auto paused = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!pausedScanSettled && std::chrono::steady_clock::now() < paused)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    check(pausedScanSettled && changes == 0 && fake.metadataRequests == 1,
          "paused legacy scan is retained after timeout without retries or partial publication");
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (changes == 0 && std::chrono::steady_clock::now() < deadline) {
        instance.process(64, 0);
        std::this_thread::yield();
    }
    check(changes == 1 && fake.metadataRequests == 642, "retained scan restarts and completes with a MIDI drain barrier between Binder reads");
    auto* previous = instance.getParameter(0);
    fake.shortMetadataReply = true;
    internal::requestParameterLayoutRefresh(instance);
    deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (!failedScanSettled && std::chrono::steady_clock::now() < deadline) {
        instance.process(64, 0);
        std::this_thread::yield();
    }
    check(failedScanSettled, "late short metadata reply delivered after partial scan progress");
    instance.stopExtensionWorker();
    check(changes == 1 && instance.getNumParameters() == 80 && instance.getParameter(0) == previous,
          "failed asynchronous scan retains complete previous layout without a changed callback");
    check(!strcmp(instance.getParameter(79)->getName(), "legacy-layout"), "last parameter published");
}
void supersededLayoutRefresh(bool negotiated, bool failedOldReply) {
    FixtureInfo descriptor;
    FakePlugin fake; fake.metadataReplies = true; fake.negotiatedMetadata = negotiated;
    TestRemote instance(nullptr, xs::AAPXSDefinitionRegistry::getStandardExtensions(), &descriptor.info, &fake.factory, 8192);
    std::vector<std::vector<uint8_t>> blocks;
    void* descriptorData = nullptr;
    check(instance.setupAAPXSInstances([&](const char* uri, auto* serialization) {
        blocks.emplace_back(serialization->data_capacity);
        serialization->data = blocks.back().data();
        if (!strcmp(uri, AAPXS_TRANSPORT_URI)) descriptorData = serialization->data;
        return true;
    }), "superseded scan setup");
    if (negotiated) {
        __atomic_store_n(static_cast<uint32_t*>(descriptorData) + 3, AAPXS_TRANSPORT_SYSEX8, __ATOMIC_RELEASE);
        instance.getAAPXSDispatcher().refreshTransport();
    }
    instance.setInstanceId(5); instance.completeInstantiation(); instance.setupTestBuffer();
    fake.metadataShared = instance.getAAPXSDispatcher().getPluginAAPXSByUri(AAP_PARAMETERS_EXTENSION_URI)->serialization;
    std::promise<void> held;
    aapxs_completion_callback oldCompletion = nullptr;
    aapxs_error_callback oldError = nullptr;
    void* oldContext = nullptr;
    std::atomic<bool> newer{false}, boundaryObserved{false};
    std::atomic<int> changes{0};
    fake.metadataHandler = [&](int32_t size, int32_t requestId, int32_t opcode, aapxs_completion_callback callback,
                              void* context, aapxs_error_callback errorCallback) {
        check(!RealtimeScope::isActive(), "superseded metadata stays off DSP");
        ++fake.metadataRequests;
        auto shared = fake.metadataShared;
        int32_t index{}; if (size) memcpy(&index, shared->data, sizeof(index));
        aap_parameter_info_t parameter{};
        aap_parameter_enum_t enumeration{};
        int32_t count = 2;
        const void* reply = &count;
        size_t replySize = sizeof(count);
        auto publishReply = [&] {
            memcpy(shared->data, reply, replySize); shared->data_size = replySize;
            if (!negotiated) {
                uint32_t ump[512]{}; uint8_t conversion[2048]{};
                auto length = aap_midi2_generate_aapxs_sysex8(ump, 512, conversion, sizeof(conversion),
                    0, requestId, 0, AAP_PARAMETERS_EXTENSION_URI, opcode,
                    static_cast<const uint8_t*>(reply), replySize);
                check(length && fake.legacyReplies.tryPush(ump, length), "superseded legacy replies stay bounded");
            }
        };
        switch (opcode) {
            case OPCODE_PARAMETERS_GET_PARAMETER_COUNT:
                count = 80; break;
            case OPCODE_PARAMETERS_GET_PARAMETER:
                parameter = {static_cast<int16_t>(index), "current-layout", "", 0, 100, 30, false};
                reply = &parameter; replySize = sizeof(parameter);
                if (!newer && index == 0) {
                    strcpy(parameter.display_name, "obsolete-layout");
                    publishReply();
                    oldCompletion = callback; oldError = errorCallback; oldContext = context;
                    held.set_value();
                    return true; // retain the actual transport request until released
                }
                break;
            case OPCODE_PARAMETERS_GET_ENUMERATION_COUNT: break;
            case OPCODE_PARAMETERS_GET_ENUMERATION:
                memcpy(&index, static_cast<uint8_t*>(shared->data) + 4, 4);
                enumeration.value = index; strcpy(enumeration.name, "current-enum");
                reply = &enumeration; replySize = sizeof(enumeration); break;
            default: check(false, "unexpected superseded scan opcode");
        }
        publishReply();
        callback(context, &fake.api);
        return true;
    };
    instance.setIpcExtensionMessageSender([](void* context, const char*, int32_t, int32_t size,
            int32_t requestId, int32_t opcode, aapxs_completion_callback callback, void* callbackContext, aapxs_error_callback errorCallback) {
        return static_cast<FakePlugin*>(context)->metadataHandler(size, requestId, opcode, callback, callbackContext, errorCallback);
    });
    auto initialSnapshot = internal::getParameterMetadataSnapshot(instance);
    std::atomic<int> legacyNotifications{0}, metadataNotifications{0};
    internal::setParameterLayoutChangedListener(instance, [&] { ++legacyNotifications; });
    internal::setParameterMetadataChangedListener(instance, [&] {
        auto snapshot = internal::getParameterMetadataSnapshot(instance);
        check(snapshot.revision > initialSnapshot.revision && snapshot.parameters.size() == 80 &&
              !strcmp(snapshot.parameters.front().getName(), "current-layout"),
              "bulk metadata snapshot pairs a new revision with a complete current layout");
        ++metadataNotifications;
    });
    instance.parametersChangedHandler = [&](auto& remote) {
        check(remote.getNumParameters() == 80 && !strcmp(remote.getParameter(0)->getName(), "current-layout"),
              "obsolete partial layout is never published");
        ++changes;
    };
    instance.beforeWorkerWait = [&] {
        if (newer && instance.getRealtimeState().layout_refresh.load()) boundaryObserved = true;
    };
    auto driveUntil = [&](auto predicate) {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
        while (!predicate() && std::chrono::steady_clock::now() < deadline) {
            instance.process(64, 0); std::this_thread::yield();
        }
        check(predicate(), "superseded scan makes progress");
    };
    internal::requestParameterLayoutRefresh(instance);
    auto heldResult = held.get_future();
    driveUntil([&] { return heldResult.wait_for(std::chrono::seconds(0)) == std::future_status::ready; });
    newer = true;
    // A burst must not queue abandoned replacement requests behind the held read.
    for (int n = 0; n < 20; ++n) internal::requestParameterLayoutRefresh(instance);
    driveUntil([&] { return boundaryObserved.load(); });
    check(fake.metadataRequests == 2 && changes == 0, "supersession waits only for the outstanding read");
    if (failedOldReply) oldError(oldContext, &fake.api, "obsolete reply failed");
    else oldCompletion(oldContext, &fake.api);
    driveUntil([&] { return changes.load() != 0; });
    instance.stopExtensionWorker();
    check(legacyNotifications == 1 && metadataNotifications == 1,
          "public C++ handler, legacy Kotlin listener and snapshot publisher coexist");
    check(changes == 1 && fake.metadataRequests == (negotiated ? 323 : 643),
          "skip the obsolete scan tail and publish only one complete replacement");
}
void guardProbes() {
    rlimit noCore{0, 0};
    setrlimit(RLIMIT_CORE, &noCore);
    for (int operation = 0; operation < 3; ++operation) {
        auto child = fork();
        check(child >= 0, "guard probe fork");
        if (child == 0) {
            freopen("/dev/null", "w", stderr);
            RealtimeScope rt;
            if (operation == 0) { std::mutex mutex; mutex.lock(); }
            if (operation == 1) { NanoSleepLock mutex; mutex.try_lock(); }
            if (operation == 2) { auto* data = ::operator new(1); (void) data; }
            _exit(0);
        }
        int status{};
        waitpid(child, &status, 0);
        bool caught = WIFSIGNALED(status) && (WTERMSIG(status) == SIGABRT || WTERMSIG(status) == SIGILL || WTERMSIG(status) == SIGTRAP);
        if (!caught)
            fprintf(stderr, "Guard probe %d returned status %d\n", operation, status);
        check(caught, "guard catches lock/try-lock/allocation probes");
    }
}
void sharedObjectScope() {
    auto* path = getenv("AAPXS_RT_SCOPE_DSO_PATH");
    if (!path) return;
    auto* handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    check(handle, "hidden SDK consumer loads");
    auto consumer = reinterpret_cast<bool(*)()>(dlsym(handle, "aap_rt_scope_consumer"));
    check(consumer && !consumer(), "consumer starts outside processing");
    {
        RealtimeScope scope;
        check(consumer(), "hidden SDK consumer shares core processing annotation");
        { RealtimeScope nested; check(consumer(), "nested processing scope"); }
        check(consumer(), "nested exit retains outer scope");
    }
    check(!consumer(), "processing annotation leaves shared object");
    dlclose(handle);
}
struct OwningService : PluginService {
    using PluginService::PluginService;
    void adopt(PluginInstance* instance) { instances.push_back(instance); }
};
struct ControlRequest {
    std::atomic<bool> entered{false}, release{false};
    std::atomic<bool> destroyed{false};
    PluginHost* host{nullptr};
    PluginInstance* instance{nullptr};
    bool destroy{false};
    AAPXSDefinition definition{this, "urn:aap:rt-control-test", 4,
        [](auto* definition, auto*, auto*, auto*) {
            auto& self = *static_cast<ControlRequest*>(definition->aapxs_context);
            check(!RealtimeScope::isActive(), "incoming extension runs off processing");
            self.entered = true;
            if (self.destroy) self.host->destroyInstance(self.instance);
            else while (!self.release) std::this_thread::yield();
        }};
    struct TeardownMarker { std::atomic<bool>* completed; };
    ControlRequest() {
        definition.get_host_extension_proxy = [](auto* definition, auto* initiator, auto*) {
            auto* self = static_cast<ControlRequest*>(definition->aapxs_context);
            initiator->aapxs_context = new TeardownMarker{&self->destroyed};
            return AAPXSExtensionServiceProxy{initiator->aapxs_context,
                    [](AAPXSExtensionServiceProxy*) -> void* { return nullptr; }};
        };
        definition.release_instance_context = [](auto*, void* context) {
            auto* marker = static_cast<TeardownMarker*>(context);
            auto* completed = marker->completed;
            delete marker;
            completed->store(true, std::memory_order_release);
        };
    }
};
void deferredRecipientReply() {
    FixtureInfo descriptor;
    PluginListSnapshot list;
    Callback callback;
    struct Requests {
        std::promise<std::shared_ptr<xs::DeferredAAPXSReply>> incoming[2];
        std::atomic<int> received{0};
    } requests;
    AAPXSDefinition definition{&requests, "urn:aap:deferred-reply-test", 4,
        [](auto* def, auto*, auto*, auto* context) {
            check(!RealtimeScope::isActive(), "deferred handler off processing");
            auto reply = xs::retainAAPXSReply(context);
            check(bool(reply), "actual recipient request retainable");
            auto& requests = *static_cast<Requests*>(def->aapxs_context);
            requests.incoming[requests.received++].set_value(reply);
        }};
    std::vector<AAPXSDefinition> definitions;
    for (auto& def : *xs::AAPXSDefinitionRegistry::getStandardExtensions())
        if (def.uri) definitions.push_back(def);
    definitions.push_back(definition);
    xs::AAPXSDefinitionRegistry registry(std::make_unique<xs::UridMapping>(), definitions);
    OwningService host(&list, &callback, &registry);
    FakePlugin fake;
    auto* instance = new TestLocal(&host, &registry, 7, &descriptor.info, &fake.factory, 8192);
    host.adopt(instance);
    auto store = instance->getSharedMemoryStore();
    for (auto& def : registry) {
        if (!def.uri || !def.data_capacity) continue;
        auto index = store->getExtensionBufferCount();
        store->addExtensionFD(-1, def.data_capacity);
        store->getExtensionUriToIndexMap()[def.uri] = index;
    }
    instance->setupAAPXSInstances(); instance->completeInstantiation(); instance->setupAAPXS(); instance->setupTestBuffer();
    uint32_t message[512]{}; uint8_t conversion[2048]{}; uint32_t value = 123;
    auto urid = registry.getUridMapping()->getUrid(definition.uri);
    auto size = aap_midi2_generate_aapxs_sysex8(message, 512, conversion, sizeof(conversion),
            0, 201, urid, definition.uri, 1, reinterpret_cast<uint8_t*>(&value), sizeof(value));
    auto buffer = instance->getAudioPluginBuffer();
    auto input = static_cast<AAPMidiBufferHeader*>(buffer->get_buffer(buffer, 1));
    input->length = size; memcpy(input + 1, message, size);
    instance->process(64, 0);
    auto future = requests.incoming[0].get_future();
    check(future.wait_for(std::chrono::seconds(2)) == std::future_status::ready, "actual delayed request received");
    auto reply = future.get();
    // The audio port and parser may be reused after dispatch. Complete from a
    // different thread, with only the retained handle, then parse the actual wire.
    memset(input + 1, 0x55, size); input->length = 0;
    std::thread completion([reply] {
        auto& request = reply->request();
        check(*static_cast<uint32_t*>(request.serialization->data) == 123, "incoming payload owned after port reuse");
        *static_cast<uint32_t*>(request.serialization->data) = 321;
        request.serialization->data_size = 4;
        check(reply->complete(), "deferred completion publishes to real instance queue");
        check(!reply->complete(), "real deferred reply publishes once");
    });
    completion.join();
    auto output = static_cast<AAPMidiBufferHeader*>(buffer->get_buffer(buffer, 2));
    output->length = 0;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!output->length && std::chrono::steady_clock::now() < deadline) instance->process(64, 0);
    uint8_t payload[1024]{}, scratch[2048]{};
    aap_midi2_aapxs_parse_context parsed{};
    aap_midi2_aapxs_parse_context_prepare(&parsed, payload, scratch, sizeof(scratch));
    check(output->length && aap_midi2_parse_aapxs_sysex8(&parsed, reinterpret_cast<uint8_t*>(output + 1), output->length), "deferred legacy SysEx8 reply parses");
    check(parsed.request_id == 201 && parsed.urid == urid && parsed.opcode == 1 && parsed.dataSize == 4 &&
            *reinterpret_cast<uint32_t*>(parsed.data) == 321, "deferred reply preserves wire ID/opcode/payload");
    size = aap_midi2_generate_aapxs_sysex8(message, 512, conversion, sizeof(conversion),
            0, 202, urid, definition.uri, 1, reinterpret_cast<uint8_t*>(&value), sizeof(value));
    input->length = size; memcpy(input + 1, message, size);
    instance->process(64, 0);
    auto next = requests.incoming[1].get_future();
    check(next.wait_for(std::chrono::seconds(2)) == std::future_status::ready, "second deferred request received");
    reply = next.get();
    instance->stopExtensionWorker(); // detaches reply target before instance destruction
    host.destroyInstance(instance);
    check(*static_cast<uint32_t*>(reply->request().serialization->data) == 123, "retained data survives instance destruction");
    std::thread late([reply] { check(!reply->complete(), "delayed reply after actual teardown safely refused"); });
    late.join();
}
void incomingControlAndTeardown(bool destroy) {
    FixtureInfo descriptor;
    PluginListSnapshot list;
    Callback callback;
    ControlRequest request; request.destroy = destroy;
    std::vector<AAPXSDefinition> definitions;
    for (auto& definition : *xs::AAPXSDefinitionRegistry::getStandardExtensions())
        if (definition.uri) definitions.push_back(definition);
    definitions.push_back(request.definition);
    xs::AAPXSDefinitionRegistry registry(std::make_unique<xs::UridMapping>(), definitions);
    OwningService host(&list, &callback, &registry);
    FakePlugin fake;
    std::atomic<bool> released{false}; fake.released = &released; fake.notifyOnRelease = true;
    auto* instance = new TestLocal(&host, &registry, 3, &descriptor.info, &fake.factory, 8192);
    host.adopt(instance); request.host = &host; request.instance = instance;
    instance->setIpcExtensionMessageSender(notification, nullptr);
    auto store = instance->getSharedMemoryStore();
    for (auto& definition : registry) {
        if (!definition.uri || definition.data_capacity == 0) continue;
        auto index = store->getExtensionBufferCount();
        store->addExtensionFD(-1, definition.data_capacity);
        store->getExtensionUriToIndexMap()[definition.uri] = index;
    }
    instance->setupAAPXSInstances(); instance->completeInstantiation(); instance->setupAAPXS(); instance->setupTestBuffer();
    uint32_t message[512]{}; uint8_t conversion[2048]{};
    auto size = aap_midi2_generate_aapxs_sysex8(message, 512, conversion, sizeof(conversion),
            0, 99, registry.getUridMapping()->getUrid(request.definition.uri), request.definition.uri, 1, nullptr, 0);
    auto buffer = instance->getAudioPluginBuffer();
    auto header = static_cast<AAPMidiBufferHeader*>(buffer->get_buffer(buffer, 1));
    header->length = size; memcpy(header + 1, message, size);
    instance->process(64, 0); // only copies the request; worker dispatch may overlap later
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!request.entered && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    check(request.entered, "incoming control request delivered");
    if (!destroy) {
        auto before = fake.blocks.load();
        instance->process(64, 0);
        check(fake.blocks == before, "worker control excludes DSP without audio waiting");
        request.release = true;
        instance->stopExtensionWorker();
        instance->process(64, 0);
        check(fake.blocks > before, "processing resumes after incoming control");
        host.destroyInstance(instance);
    }
    while (!request.destroyed && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    check(released && request.destroyed, "worker callback destruction waits for handler, joins and releases all contexts");
}
// Sends a buses request through the actual service-side AAPXS handler.
template<typename T>
size_t callBusesHandler(LocalPluginInstance& instance, int32_t opcode, T& payload, size_t payloadSize) {
    auto definition = xs::AAPXSDefinitionRegistry::getStandardExtensions()->getByUri(AAP_BUSES_EXTENSION_URI);
    check(definition && definition->data_capacity >= (int32_t) sizeof(aap_buses_layout_snapshot_t), "buses AAPXS is standard");
    std::vector<uint8_t> buffer(definition->data_capacity);
    memcpy(buffer.data(), &payload, payloadSize);
    AAPXSSerializationContext serialization{buffer.data(), payloadSize, buffer.size()};
    bool replied = false;
    AAPXSRecipientInstance recipient{nullptr, &instance, &serialization,
        [](auto* self, auto*) { *static_cast<bool*>(self->aapxs_context) = true; }, nullptr};
    recipient.aapxs_context = &replied;
    AAPXSRequestContext request{nullptr, nullptr, &serialization, 0, AAP_BUSES_EXTENSION_URI, 1, opcode};
    definition->process_incoming_plugin_aapxs_request(definition, &recipient, instance.getPlugin(), &request);
    check(replied, "buses handler always replies");
    memcpy(&payload, buffer.data(), std::min(sizeof(T), serialization.data_size));
    return serialization.data_size;
}

bool callBusesApply(LocalPluginInstance& instance, aap_bus_layout_request_t request) {
    callBusesHandler(instance, OPCODE_BUSES_APPLY_LAYOUT, request, sizeof(request));
    int32_t accepted;
    memcpy(&accepted, &request, sizeof(accepted));
    return accepted == 1;
}

bool callBusesIsSupported(LocalPluginInstance& instance, aap_bus_layout_request_t request) {
    callBusesHandler(instance, OPCODE_BUSES_IS_LAYOUT_SUPPORTED, request, sizeof(request));
    int32_t supported;
    memcpy(&supported, &request, sizeof(supported));
    return supported == 1;
}

bool callBusesSetEnabled(LocalPluginInstance& instance, uint32_t busId, bool enabled) {
    aap_bus_enabled_request_t request{busId, enabled ? 1 : 0};
    callBusesHandler(instance, OPCODE_BUSES_SET_BUS_ENABLED, request, sizeof(request));
    int32_t accepted;
    memcpy(&accepted, &request, sizeof(accepted));
    return accepted == 1;
}

bool callBusesCommit(LocalPluginInstance& instance, aap_buffer_layout_t layout) {
    callBusesHandler(instance, OPCODE_BUSES_COMMIT_BUFFER_LAYOUT, layout, sizeof(layout));
    int32_t accepted;
    memcpy(&accepted, &layout, sizeof(accepted));
    return accepted == 1;
}

void busLayout() {
    for (bool pluginProvided : {true, false}) {
        for (bool negotiated : {true, false}) {
            FixtureInfo descriptor;
            PluginListSnapshot list;
            Callback callback;
            PluginService host(&list, &callback);
            FakePlugin fake; fake.exposeBuses = pluginProvided;
            TestLocal instance(&host, xs::AAPXSDefinitionRegistry::getStandardExtensions(), 1, &descriptor.info, &fake.factory, 8192);
            instance.completeInstantiation();
            instance.startPortConfiguration(); // as AudioPluginInterfaceImpl::endCreate() does
            // A host asks for the layout only if the plugin declares the extension; an older host never does.
            aap_buses_layout_snapshot_t layout{};
            if (negotiated)
                check(callBusesHandler(instance, OPCODE_BUSES_GET_LAYOUT, layout, 0) == sizeof(layout), "layout reply size");
            check(instance.isBusMode() == negotiated, "service bus mode follows the client request");
            instance.confirmPorts();

            if (!pluginProvided || !negotiated) {
                check(!negotiated || pluginProvided == ((layout.flags & AAP_BUSES_LAYOUT_PLUGIN_PROVIDED) != 0), "plugin-provided flag");
                // Legacy ports (from the metadata), also for an old client that never negotiated.
                check(instance.getNumPorts() == 3 && instance.getMainEventPortIndex(AAP_PORT_DIRECTION_INPUT) == 1,
                      "legacy port configuration");
                continue;
            }

            check((layout.flags & AAP_BUSES_LAYOUT_PLUGIN_PROVIDED) && layout.count == 5 && layout.generation > 0,
                  "plugin layout plus the framework event buses");
            check(layout.buses[0].role == AAP_BUS_ROLE_MAIN && layout.buses[2].role == AAP_BUS_ROLE_AUX &&
                  !strcmp(layout.buses[0].layout, AAP_BUS_LAYOUT_MONO), "roles and default layout are normalized");
            check(layout.buses[3].id == AAP_BUS_ID_MAIN_EVENT_INPUT && layout.buses[4].id == AAP_BUS_ID_MAIN_EVENT_OUTPUT,
                  "framework event buses");

            // in(1) + out(2) + aux out(1) + event in + event out
            check(instance.getNumPorts() == 6, "flattened ports");
            auto in = instance.getBus(AAP_BUS_KIND_AUDIO, AAP_PORT_DIRECTION_INPUT, 0);
            check(in && in->getId() == 10 && in->getChannelCount() == 1 && in->getPortIndex(0) == 0, "main input bus");
            auto out = instance.getBus(AAP_BUS_KIND_AUDIO, AAP_PORT_DIRECTION_OUTPUT, 0);
            check(out && out->getChannelCount() == 2 && out->getPortIndex(0) == 1 && out->getPortIndex(1) == 2 &&
                  std::string{instance.getPort(2)->getName()} == "Main Out R", "main output bus");
            auto aux = instance.getBus(AAP_BUS_KIND_AUDIO, AAP_PORT_DIRECTION_OUTPUT, 1);
            check(aux && aux->getRole() == AAP_BUS_ROLE_AUX && aux->getPortIndex(0) == 3, "aux output bus");
            check(instance.getMainEventPortIndex(AAP_PORT_DIRECTION_INPUT) == 4 &&
                  instance.getMainEventPortIndex(AAP_PORT_DIRECTION_OUTPUT) == 5 &&
                  instance.getPort(4)->getContentType() == AAP_CONTENT_TYPE_MIDI2, "event bus ports");

            // The client configures the same port list from the reported layout.
            TestRemote client(nullptr, xs::AAPXSDefinitionRegistry::getStandardExtensions(), &descriptor.info, &fake.factory, 8192);
            check(!client.isBusMode(), "no bus mode for a plugin that does not declare the extension");
            descriptor.info.addExtension(PluginExtensionInformation{false, AAP_BUSES_EXTENSION_URI});
            check(client.isBusMode(), "bus mode for a plugin that declares the extension");
            client.applyLayoutSnapshot(layout);
            check(client.getNumPorts() == instance.getNumPorts(), "client port count");
            for (int32_t i = 0; i < instance.getNumPorts(); i++)
                check(client.getPort(i)->getContentType() == instance.getPort(i)->getContentType() &&
                      client.getPort(i)->getPortDirection() == instance.getPort(i)->getPortDirection() &&
                      std::string{client.getPort(i)->getName()} == instance.getPort(i)->getName(), "client port agrees");

            // Changes notified before the host sets its handler are delivered to it when set.
            client.dispatchBusesChanged(AAP_BUSES_CHANGED_LAYOUT);
            uint32_t delivered = 0;
            client.setBusesChangedHandler([&](uint32_t flags) { delivered |= flags; });
            check(delivered == AAP_BUSES_CHANGED_LAYOUT, "pending bus changes delivered to a new handler");
            delivered = 0;
            client.setBusesChangedHandler({});
            client.setBusesChangedHandler([&](uint32_t flags) { delivered |= flags; });
            check(delivered == 0, "pending bus changes are delivered once");
            client.setBusesChangedHandler({});

            // Replacing the handler waits for a running call; the handler itself may replace it.
            std::promise<void> entered, release;
            auto released = release.get_future().share();
            client.setBusesChangedHandler([&](uint32_t) { entered.set_value(); released.wait(); });
            std::thread dispatcher{[&] { client.dispatchBusesChanged(AAP_BUSES_CHANGED_NAMES); }};
            entered.get_future().wait();
            auto cleared = std::async(std::launch::async, [&] { client.setBusesChangedHandler({}); });
            check(cleared.wait_for(std::chrono::milliseconds(100)) == std::future_status::timeout,
                  "clearing the handler waits for its running call");
            release.set_value();
            dispatcher.join();
            check(cleared.wait_for(std::chrono::seconds(5)) == std::future_status::ready, "clearing completes after the call");
            client.setBusesChangedHandler([&](uint32_t) { client.setBusesChangedHandler({}); });
            client.dispatchBusesChanged(AAP_BUSES_CHANGED_NAMES);
            client.dispatchBusesChanged(AAP_BUSES_CHANGED_NAMES);
            delivered = 0;
            client.setBusesChangedHandler([&](uint32_t flags) { delivered |= flags; });
            check(delivered == AAP_BUSES_CHANGED_NAMES, "a handler can clear itself");
            client.setBusesChangedHandler({});

            // Buffer layout: the client computes it, the service validates it.
            aap_buffer_layout_t bufferLayout{};
            check(computeBufferLayout(client, layout.generation, 256, 4096, bufferLayout).empty(), "compute buffer layout");
            check(bufferLayout.entry_count == 6 && bufferLayout.entries[1].offset % BUFFER_LAYOUT_ALIGNMENT == 0 &&
                  bufferLayout.entries[1].size == 256 * sizeof(float) && bufferLayout.entries[4].size == 4096 &&
                  bufferLayout.pool_size >= bufferLayout.entries[5].offset + 4096, "buffer layout entries");
            check(validateBufferLayout(bufferLayout, instance, 256, bufferLayout.pool_size).empty(), "valid buffer layout");
            check(!validateBufferLayout(bufferLayout, instance, 512, bufferLayout.pool_size).empty(), "frame count beyond the layout");
            check(!validateBufferLayout(bufferLayout, instance, 256, bufferLayout.pool_size - 1).empty(), "pool smaller than the layout");
            auto overlapping = bufferLayout;
            overlapping.entries[2].offset = overlapping.entries[1].offset + 4;
            check(!validateBufferLayout(overlapping, instance, 256, overlapping.pool_size).empty(), "overlapping entries");
            auto outOfBounds = bufferLayout;
            outOfBounds.entries[5].offset = UINT32_MAX - 2;
            check(!validateBufferLayout(outOfBounds, instance, 256, outOfBounds.pool_size).empty(), "entry out of bounds");

            // Commit: only for the current generation, and the instance becomes pool-based.
            auto stale = bufferLayout;
            stale.generation++;
            check(!callBusesCommit(instance, stale) && !instance.usesBufferPool(), "stale generation is rejected");
            check(callBusesCommit(instance, bufferLayout) && instance.usesBufferPool(), "buffer layout committed");
            // Preparing again from INACTIVE is possible only with a pool; the instance is UNPREPARED meanwhile.
            instance.forceState(PLUGIN_INSTANTIATION_STATE_INACTIVE);
            check(instance.beginPrepare().empty() && instance.getInstanceState() == PLUGIN_INSTANTIATION_STATE_UNPREPARED,
                  "prepare again with a pool");

            // Host-requested layout: rejected while active, or if the plugin does not accept it.
            decltype(fake.buses.is_layout_supported) isLayoutSupported{nullptr};
            decltype(fake.buses.apply_layout) applyLayout{nullptr};
            aap_bus_layout_request_t request{};
            request.count = 1;
            request.buses[0].id = 10;
            request.buses[0].channel_count = 2;
            instance.forceState(PLUGIN_INSTANTIATION_STATE_ACTIVE);
            check(!callBusesApply(instance, request), "no layout change while active");
            check(!callBusesIsSupported(instance, request) && fake.layoutQueries == 0, "no layout query while active");
            instance.forceState(PLUGIN_INSTANTIATION_STATE_INACTIVE);
            auto unsupported = request;
            unsupported.buses[0].channel_count = 3;
            check(!callBusesApply(instance, unsupported), "the plugin rejects a layout");
            check(!callBusesIsSupported(instance, unsupported) && callBusesIsSupported(instance, request) && fake.layoutQueries == 2,
                  "the plugin answers a layout query");
            aap_buses_layout_snapshot_t queried{};
            callBusesHandler(instance, OPCODE_BUSES_GET_LAYOUT, queried, 0);
            check(queried.generation == layout.generation && fake.inputChannels == 1 &&
                  instance.getInstanceState() == PLUGIN_INSTANTIATION_STATE_INACTIVE, "a layout query changes nothing");
            auto tooMany = request;
            tooMany.count = AAP_MAX_BUSES + 1;
            check(!callBusesIsSupported(instance, tooMany) && fake.layoutQueries == 2, "an invalid query does not reach the plugin");
            std::swap(fake.buses.is_layout_supported, isLayoutSupported);
            check(!callBusesIsSupported(instance, request), "a plugin without the query supports no layout");
            std::swap(fake.buses.is_layout_supported, isLayoutSupported);
            std::swap(fake.buses.apply_layout, applyLayout);
            check(!callBusesIsSupported(instance, request) && fake.layoutQueries == 2, "a plugin that cannot apply supports no layout");
            std::swap(fake.buses.apply_layout, applyLayout);
            check(callBusesApply(instance, request) && instance.getInstanceState() == PLUGIN_INSTANTIATION_STATE_UNPREPARED,
                  "the plugin accepts a layout; the instance has to be prepared again");
            check(!callBusesCommit(instance, bufferLayout), "a buffer layout for the former bus layout is stale");
            aap_buses_layout_snapshot_t applied{};
            callBusesHandler(instance, OPCODE_BUSES_GET_LAYOUT, applied, 0);
            check(applied.generation == layout.generation + 1 && applied.buses[0].channel_count == 2, "new bus layout");
            // A plugin-initiated layout change also invalidates the buffer layout for the former one.
            auto busesHost = (aap_buses_host_extension_t*) fake.host->get_extension(fake.host, AAP_BUSES_EXTENSION_URI);
            busesHost->notify_buses_changed(busesHost, fake.host, AAP_BUSES_CHANGED_NAMES);
            aap_buses_layout_snapshot_t unchanged{};
            callBusesHandler(instance, OPCODE_BUSES_GET_LAYOUT, unchanged, 0);
            check(unchanged.generation == applied.generation, "a name change keeps the generation");
            busesHost->notify_buses_changed(busesHost, fake.host, AAP_BUSES_CHANGED_LAYOUT);
            callBusesHandler(instance, OPCODE_BUSES_GET_LAYOUT, applied, 0);
            check(applied.generation == unchanged.generation + 1, "a layout change bumps the generation");
            client.applyLayoutSnapshot(applied);
            aap_buffer_layout_t newBufferLayout{};
            check(computeBufferLayout(client, applied.generation, 256, 4096, newBufferLayout).empty() &&
                  callBusesCommit(instance, newBufferLayout), "buffer layout for the new bus layout");
            check(instance.beginPrepare().empty() && instance.getNumPorts() == 7, "ports follow the new layout");

            auto generation = applied.generation;
            auto query = [&] {
                aap_buses_layout_snapshot_t current{};
                callBusesHandler(instance, OPCODE_BUSES_GET_LAYOUT, current, 0);
                return current;
            };
            auto auxOut = [&] { return client.getBus(AAP_BUS_KIND_AUDIO, AAP_PORT_DIRECTION_OUTPUT, 1); };
            check(auxOut()->isEnabled() && auxOut()->getChannelCount() == 1 && auxOut()->getLayoutChannelCount() == 1, "enabled bus");
            instance.forceState(PLUGIN_INSTANTIATION_STATE_ACTIVE);
            check(!callBusesSetEnabled(instance, 21, false), "no bus change while active");
            instance.forceState(PLUGIN_INSTANTIATION_STATE_INACTIVE);
            check(!callBusesSetEnabled(instance, 10, false), "a bus that is not optional cannot be disabled");
            check(!callBusesSetEnabled(instance, 99, true) && !callBusesSetEnabled(instance, AAP_BUS_ID_MAIN_EVENT_INPUT, false),
                  "only audio buses of the plugin can change");
            check(callBusesSetEnabled(instance, 21, true) && callBusesSetEnabled(instance, 10, true), "no change is fine");
            check(fake.busEnabledCalls == 0 && query().generation == generation &&
                  instance.getInstanceState() == PLUGIN_INSTANTIATION_STATE_INACTIVE, "the plugin is called only to change the state");
            fake.refuseBusEnabled = true;
            check(!callBusesSetEnabled(instance, 21, false) && query().generation == generation, "the plugin refuses");
            fake.refuseBusEnabled = false;
            check(callBusesSetEnabled(instance, 21, false) && instance.getInstanceState() == PLUGIN_INSTANTIATION_STATE_UNPREPARED &&
                  query().generation == generation + 1, "the bus is disabled; the instance has to be prepared again");
            check(!callBusesCommit(instance, newBufferLayout), "the former buffer layout is stale");
            auto disabled = query();
            client.applyLayoutSnapshot(disabled);
            check(!auxOut()->isEnabled() && auxOut()->getFlags() == AAP_BUS_FLAG_OPTIONAL && client.getNumPorts() == 6 &&
                  auxOut()->getChannelCount() == 0 && auxOut()->getPortIndex(0) == -1, "a disabled bus has no channel buffers");
            check(auxOut()->getLayoutChannelCount() == 1 && std::string{auxOut()->getLayout()} == AAP_BUS_LAYOUT_MONO,
                  "a disabled bus has its layout");
            check(client.getBus(AAP_BUS_KIND_EVENT, AAP_PORT_DIRECTION_INPUT, 0)->getLayoutChannelCount() == 0, "event bus");
            aap_buffer_layout_t smaller{};
            check(computeBufferLayout(client, disabled.generation, 256, 4096, smaller).empty() && callBusesCommit(instance, smaller) &&
                  instance.beginPrepare().empty() && instance.getNumPorts() == 6, "ports follow the disabled bus");
            check(callBusesSetEnabled(instance, 21, true), "the bus is enabled again");
            client.applyLayoutSnapshot(query());
            check(auxOut()->isEnabled() && auxOut()->getChannelCount() == 1 && client.getNumPorts() == 7, "with the same layout");
        }
    }
}

// The client side of the layout query.
void busesLayoutClient() {
    struct Fixture {
        uint8_t buffer[sizeof(aap_buses_layout_snapshot_t)]{};
        AAPXSSerializationContext serialization{buffer, 0, sizeof(buffer)};
        uint32_t id{};
        std::function<bool(AAPXSRequestContext*)> send;
        AAPXSInitiatorInstance initiator{this, nullptr, &serialization, 1,
            [](auto* self) { return static_cast<Fixture*>(self->aapxs_context)->id++; },
            [](auto* self, auto* request) { return static_cast<Fixture*>(self->aapxs_context)->send(request); }};
        xs::BusesClientAAPXS client{&initiator, &serialization};
    } f;
    f.send = [](auto* request) {
        aap_buses_layout_snapshot_t snapshot{};
        snapshot.generation = 3;
        snapshot.count = 1;
        memcpy(request->serialization->data, &snapshot, sizeof(snapshot));
        request->serialization->data_size = sizeof(snapshot);
        request->callback(request->callback_user_data, nullptr); return true;
    };
    auto layout = f.client.getLayout();
    check(layout.isOk() && layout.value.generation == 3 && layout.value.count == 1, "layout reply");
    f.send = [](auto* request) {
        request->serialization->data_size = 4;
        request->callback(request->callback_user_data, nullptr); return true;
    };
    check(!f.client.getLayout().isOk(), "short layout reply is an error");
    f.send = [](auto* request) {
        aap_buses_layout_snapshot_t snapshot{};
        snapshot.count = AAP_MAX_BUSES + 1;
        memcpy(request->serialization->data, &snapshot, sizeof(snapshot));
        request->serialization->data_size = sizeof(snapshot);
        request->callback(request->callback_user_data, nullptr); return true;
    };
    check(!f.client.getLayout().isOk(), "invalid bus count is an error");

    aap_bus_layout_request_t query{};
    query.count = 1;
    query.buses[0].id = 10;
    query.buses[0].channel_count = 2;
    int32_t reply = 1;
    size_t replySize = sizeof(reply);
    f.send = [&](auto* request) {
        check(request->opcode == OPCODE_BUSES_IS_LAYOUT_SUPPORTED &&
              !memcmp(request->serialization->data, &query, sizeof(query)), "layout query request");
        memcpy(request->serialization->data, &reply, sizeof(reply));
        request->serialization->data_size = replySize;
        request->callback(request->callback_user_data, nullptr); return true;
    };
    auto supported = f.client.isLayoutSupported(query);
    check(supported.isOk() && supported.value, "supported layout");
    reply = 0;
    supported = f.client.isLayoutSupported(query);
    check(supported.isOk() && !supported.value, "an unsupported layout is not an error");
    replySize = 0;
    supported = f.client.isLayoutSupported(query);
    check(supported.isOk() && !supported.value, "an older service supports no layout query");
    f.send = [](auto*) { return false; };
    check(!f.client.isLayoutSupported(query).isOk(), "a failed layout query is an error");
}

// Connects the actual typed client and C proxy to the actual service-side handler on one buffer.
void offlineRendering() {
    auto registry = xs::AAPXSDefinitionRegistry::getStandardExtensions();
    auto definition = registry->getByUri(AAP_OFFLINE_RENDERING_EXTENSION_URI);
    check(definition && definition->uri && definition->process_incoming_plugin_aapxs_request, "offline rendering AAPXS is standard");
    check(registry->getUridMapping()->getUrid(AAP_OFFLINE_RENDERING_EXTENSION_URI) > registry->getUridMapping()->getUrid(AAP_BUSES_EXTENSION_URI), "new extension does not shift existing URIDs");
    check(definition->get_request_flags == nullptr, "the mode change uses exclusive control dispatch");
    check(definition->is_command_rt_safe == nullptr, "the mode change is RT-unsafe");

    FixtureInfo descriptor;
    PluginListSnapshot list;
    Callback callback;
    PluginService host(&list, &callback);
    FakePlugin fake; fake.exposeOfflineRendering = true;
    TestLocal instance(&host, registry, 1, &descriptor.info, &fake.factory, 8192);
    instance.completeInstantiation();

    struct Fixture {
        uint8_t buffer[OFFLINE_RENDERING_SHARED_MEMORY_SIZE]{};
        AAPXSSerializationContext serialization{buffer, 0, sizeof(buffer)};
        uint32_t id{};
        std::function<bool(AAPXSRequestContext*)> send;
        AAPXSInitiatorInstance initiator{this, nullptr, &serialization, 1,
            [](auto* self) { return static_cast<Fixture*>(self->aapxs_context)->id++; },
            [](auto* self, auto* request) { return static_cast<Fixture*>(self->aapxs_context)->send(request); }};
        xs::OfflineRenderingClientAAPXS client{&initiator, &serialization};
    } f;
    int32_t replies = 0;
    AAPXSRecipientInstance recipient{&replies, &instance, &f.serialization,
        [](auto* self, auto*) { ++*static_cast<int32_t*>(self->aapxs_context); }, nullptr};
    f.send = [&](auto* request) {
        definition->process_incoming_plugin_aapxs_request(definition, &recipient, instance.getPlugin(), request);
        request->callback(request->callback_user_data, nullptr);
        return true;
    };
    auto setMode = [&](aap_offline_rendering_mode_t mode) {
        auto result = f.client.setOfflineMode(mode);
        check(result.isOk(), "a plugin result is not a transport error");
        return result.value;
    };

    auto proxy = f.client.asPluginExtension();
    check(proxy->set_offline_mode(proxy, instance.getPlugin(), AAP_OFFLINE_RENDERING_MODE_OFFLINE) == AAP_OFFLINE_RENDERING_RESULT_OK &&
          fake.offlineMode == AAP_OFFLINE_RENDERING_MODE_OFFLINE && replies == 1, "C proxy reaches the plugin");
    check(setMode(AAP_OFFLINE_RENDERING_MODE_REALTIME) == AAP_OFFLINE_RENDERING_RESULT_OK &&
          fake.offlineMode == AAP_OFFLINE_RENDERING_MODE_REALTIME, "back to realtime");
    aap_offline_rendering_result_t asyncResult = AAP_OFFLINE_RENDERING_RESULT_GENERIC_FAILURE;
    f.client.setOfflineModeAsync(AAP_OFFLINE_RENDERING_MODE_OFFLINE, [&](auto result) { asyncResult = result.value; });
    check(asyncResult == AAP_OFFLINE_RENDERING_RESULT_OK && fake.offlineMode == AAP_OFFLINE_RENDERING_MODE_OFFLINE, "async request");

    auto realtimeRequired = [&] {
        auto result = f.client.isRealtimeProcessingRequired();
        check(result.isOk(), "the realtime requirement query succeeds");
        return result.value;
    };
    check(!realtimeRequired() && !proxy->is_realtime_processing_required(proxy, instance.getPlugin()), "realtime processing is not required");
    fake.realtimeRequired = true;
    check(realtimeRequired() && proxy->is_realtime_processing_required(proxy, instance.getPlugin()), "realtime processing is required");
    check(xs::ServiceStandardExtensions{instance.getPlugin()}.isRealtimeProcessingRequired().value, "the service side reports the requirement");
    instance.forceState(PLUGIN_INSTANTIATION_STATE_ACTIVE);
    check(realtimeRequired(), "the requirement can be queried while active");
    instance.forceState(PLUGIN_INSTANTIATION_STATE_INACTIVE);
    auto queryFunction = std::exchange(fake.offlineRendering.is_realtime_processing_required, nullptr);
    check(!realtimeRequired(), "plugin without the function");
    fake.offlineRendering.is_realtime_processing_required = queryFunction;

    fake.offlineResult = AAP_OFFLINE_RENDERING_RESULT_GENERIC_FAILURE;
    check(setMode(AAP_OFFLINE_RENDERING_MODE_REALTIME) == AAP_OFFLINE_RENDERING_RESULT_GENERIC_FAILURE &&
          fake.offlineMode == AAP_OFFLINE_RENDERING_MODE_OFFLINE, "plugin refusal reaches the host");
    fake.offlineResult = AAP_OFFLINE_RENDERING_RESULT_OK;

    auto calls = fake.offlineModeCalls;
    // A newer peer can send a mode that this enum does not define, so it is sent as raw wire data.
    int32_t unknownMode = 2;
    memcpy(f.buffer, &unknownMode, sizeof(unknownMode));
    AAPXSRequestContext unknownRequest{nullptr, nullptr, &f.serialization, 0, AAP_OFFLINE_RENDERING_EXTENSION_URI, 1, OPCODE_SET_OFFLINE_MODE};
    definition->process_incoming_plugin_aapxs_request(definition, &recipient, instance.getPlugin(), &unknownRequest);
    int32_t unknownResult;
    memcpy(&unknownResult, f.buffer, sizeof(unknownResult));
    check(unknownResult == AAP_OFFLINE_RENDERING_RESULT_GENERIC_FAILURE && fake.offlineModeCalls == calls, "unknown mode never reaches the plugin");
    instance.forceState(PLUGIN_INSTANTIATION_STATE_ACTIVE);
    check(setMode(AAP_OFFLINE_RENDERING_MODE_REALTIME) == AAP_OFFLINE_RENDERING_RESULT_GENERIC_FAILURE && fake.offlineModeCalls == calls, "rejected while active");
    instance.forceState(PLUGIN_INSTANTIATION_STATE_INACTIVE);
    check(setMode(AAP_OFFLINE_RENDERING_MODE_REALTIME) == AAP_OFFLINE_RENDERING_RESULT_OK && fake.offlineModeCalls == calls + 1, "accepted when inactive");
    fake.exposeOfflineRendering = false;
    check(setMode(AAP_OFFLINE_RENDERING_MODE_OFFLINE) == AAP_OFFLINE_RENDERING_RESULT_GENERIC_FAILURE, "plugin without the extension");
    check(!realtimeRequired(), "no requirement without the extension");
    fake.exposeOfflineRendering = true;

    // A failed or malformed exchange is never reported as success.
    f.send = [](auto* request) {
        request->serialization->data_size = 0;
        request->callback(request->callback_user_data, nullptr); return true;
    };
    check(setMode(AAP_OFFLINE_RENDERING_MODE_OFFLINE) == AAP_OFFLINE_RENDERING_RESULT_GENERIC_FAILURE, "short reply");
    check(!realtimeRequired(), "short reply is not a requirement");
    f.send = [](auto* request) {
        request->error_callback(request->callback_user_data, nullptr, "dead"); return true;
    };
    check(!f.client.setOfflineMode(AAP_OFFLINE_RENDERING_MODE_OFFLINE).isOk(), "transport error is reported");
    check(proxy->set_offline_mode(proxy, instance.getPlugin(), AAP_OFFLINE_RENDERING_MODE_OFFLINE) == AAP_OFFLINE_RENDERING_RESULT_GENERIC_FAILURE, "C proxy maps a transport error to failure");
    check(!f.client.isRealtimeProcessingRequired().isOk() && !proxy->is_realtime_processing_required(proxy, instance.getPlugin()), "transport error in the requirement query");
}

// Blocks run on another thread here, to see whether they wait for the control work this thread holds.
// Connects the actual typed client and C proxy to the actual service-side handler on one buffer.
void tailLengthClient() {
    auto registry = xs::AAPXSDefinitionRegistry::getStandardExtensions();
    auto definition = registry->getByUri(AAP_TAIL_EXTENSION_URI);
    check(definition && definition->uri && definition->process_incoming_plugin_aapxs_request, "tail AAPXS is standard");
    check(registry->getUridMapping()->getUrid(AAP_TAIL_EXTENSION_URI) > registry->getUridMapping()->getUrid(AAP_OFFLINE_RENDERING_EXTENSION_URI), "new extension does not shift existing URIDs");
    check(definition->get_request_flags(definition, false, OPCODE_GET_TAIL_LENGTH) == (AAPXS_REQUEST_READ_ONLY | AAPXS_REQUEST_CONCURRENT), "the query reads a snapshot");
    check(definition->get_request_flags(definition, true, OPCODE_NOTIFY_TAIL_LENGTH_CHANGED) == (AAPXS_REQUEST_STATE_CHANGED | AAPXS_REQUEST_COALESCE), "the notification refreshes the snapshot");
    check(definition->is_command_rt_safe(definition, false, OPCODE_GET_TAIL_LENGTH) && !definition->is_command_rt_safe(definition, true, OPCODE_NOTIFY_TAIL_LENGTH_CHANGED), "only the query is RT-safe");

    FixtureInfo descriptor;
    PluginListSnapshot list;
    Callback callback;
    PluginService host(&list, &callback);
    FakePlugin fake; fake.exposeTail = true;
    TestLocal instance(&host, registry, 1, &descriptor.info, &fake.factory, 8192);
    instance.completeInstantiation();

    struct Fixture {
        uint8_t buffer[TAIL_SHARED_MEMORY_SIZE]{};
        AAPXSSerializationContext serialization{buffer, 0, sizeof(buffer)};
        uint32_t id{};
        std::function<bool(AAPXSRequestContext*)> send;
        AAPXSInitiatorInstance initiator{this, nullptr, &serialization, 1,
            [](auto* self) { return static_cast<Fixture*>(self->aapxs_context)->id++; },
            [](auto* self, auto* request) { return static_cast<Fixture*>(self->aapxs_context)->send(request); }};
        xs::TailClientAAPXS client{&initiator, &serialization};
    } f;
    // The recipient's aapxs_context belongs to the extension (its snapshot), so count replies elsewhere.
    static int32_t replies;
    replies = 0;
    AAPXSRecipientInstance recipient{nullptr, &instance, &f.serialization,
        [](auto*, auto*) { ++replies; }, nullptr};
    check(definition->initialize_recipient_instance(definition, &recipient, false), "recipient snapshot");
    f.send = [&](auto* request) {
        definition->process_incoming_plugin_aapxs_request(definition, &recipient, instance.getPlugin(), request);
        request->callback(request->callback_user_data, nullptr);
        return true;
    };

    // No snapshot yet: the handler asks the plugin.
    auto proxy = f.client.asPluginExtension();
    check(proxy->tail_length_in_seconds(proxy, instance.getPlugin()) == 1.5 && fake.tailReads == 1 && replies == 1, "C proxy reaches the plugin");
    double asyncResult = 0.0;
    f.client.getTailLengthAsync([&](auto result) { asyncResult = result.value; });
    check(asyncResult == 1.5, "async request");

    // Once refreshed, the snapshot answers without calling the plugin.
    definition->on_plugin_state_changed(definition, &recipient, instance.getPlugin());
    auto reads = fake.tailReads.load();
    fake.tailLength = 3.0;
    check(f.client.getTailLength().value == 1.5 && fake.tailReads == reads, "snapshot answers the query");
    definition->on_plugin_state_changed(definition, &recipient, instance.getPlugin());
    check(f.client.getTailLength().value == 3.0, "refreshed snapshot");
    fake.tailLength = INFINITY;
    definition->on_plugin_state_changed(definition, &recipient, instance.getPlugin());
    check(std::isinf(f.client.getTailLength().value), "infinite tail");
    fake.exposeTail = false;
    definition->on_plugin_state_changed(definition, &recipient, instance.getPlugin());
    check(f.client.getTailLength().value == 0.0, "plugin without the extension has no tail");
    fake.exposeTail = true;
    definition->release_recipient_instance(definition, &recipient, false);

    // A failed or malformed exchange is never reported as a length.
    f.send = [](auto* request) {
        request->serialization->data_size = 0;
        request->callback(request->callback_user_data, nullptr); return true;
    };
    check(f.client.getTailLength().value == 0.0, "short reply");
    f.send = [](auto* request) {
        request->error_callback(request->callback_user_data, nullptr, "dead"); return true;
    };
    check(!f.client.getTailLength().isOk(), "transport error is reported");
    check(proxy->tail_length_in_seconds(proxy, instance.getPlugin()) == 0.0, "C proxy maps a transport error to no tail");
}

// The plugin notifies from processing; the worker refreshes the snapshot before the host hears it.
void tailLengthNotification() {
    FixtureInfo descriptor;
    PluginListSnapshot list; Callback callback; PluginService host(&list, &callback);
    FakePlugin fake; fake.exposeTail = true;
    TestLocal instance(&host, xs::AAPXSDefinitionRegistry::getStandardExtensions(), 9, &descriptor.info, &fake.factory, 8192);
    auto store = instance.getSharedMemoryStore();
    for (auto& definition : *instance.getAAPXSRegistry()->items()) {
        if (!definition.uri || definition.data_capacity == 0) continue;
        auto index = store->getExtensionBufferCount();
        auto backing = tmpfile(); check(backing, "extension backing file");
        int fd = dup(fileno(backing)); fclose(backing);
        check(fd > 0 && ftruncate(fd, definition.data_capacity) == 0, "extension backing size");
        store->addExtensionFD(fd, definition.data_capacity);
        store->getExtensionUriToIndexMap()[definition.uri] = index;
    }
    instance.setupAAPXSInstances(); instance.completeInstantiation(); instance.setupAAPXS(); instance.setupTestBuffer();
    auto readTail = [&](uint32_t requestId) {
        instance.controlExtension(0, AAP_TAIL_EXTENSION_URI, OPCODE_GET_TAIL_LENGTH, requestId);
        double result{};
        memcpy(&result, instance.getAAPXSDispatcher().getPluginAAPXSByUri(AAP_TAIL_EXTENSION_URI)->serialization->data, sizeof(result));
        return result;
    };
    auto reads = fake.tailReads.load();
    check(readTail(900) == 1.5 && fake.tailReads == reads, "prepare() filled the snapshot");

    std::atomic<int> delivered{0};
    std::pair<decltype(readTail)*, std::atomic<int>*> context{&readTail, &delivered};
    instance.setIpcExtensionMessageSender([](void* context, const char* uri, int32_t, int32_t opcode, int32_t,
            aapxs_completion_callback completed, void* callbackContext, void* hostContext, aapxs_error_callback) {
        auto& pair = *static_cast<std::pair<decltype(readTail)*, std::atomic<int>*>*>(context);
        check(!strcmp(uri, AAP_TAIL_EXTENSION_URI) && opcode == OPCODE_NOTIFY_TAIL_LENGTH_CHANGED, "tail notification");
        check((*pair.first)(901) == 4.0, "fresh tail length precedes notification delivery");
        ++*pair.second; if (completed) completed(callbackContext, hostContext);
    }, &context);
    fake.tailLength = 4.0;
    {
        RealtimeScope realtime;
        auto tail = static_cast<aap_tail_host_extension_t*>(fake.host->get_extension(fake.host, AAP_TAIL_EXTENSION_URI));
        check(tail && tail->notify_tail_length_changed, "plugin gets the tail host extension");
        tail->notify_tail_length_changed(tail, fake.host);
    }
    auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (delivered < 1 && std::chrono::steady_clock::now() < limit) std::this_thread::yield();
    instance.stopExtensionWorker();
    check(delivered == 1, "notification delivered");
}

// Connects the actual typed client and C proxy to the actual service-side handler on one buffer.
void latencyClient() {
    auto registry = xs::AAPXSDefinitionRegistry::getStandardExtensions();
    auto definition = registry->getByUri(AAP_LATENCY_EXTENSION_URI);
    check(definition && definition->uri && definition->process_incoming_plugin_aapxs_request, "latency AAPXS is standard");
    check(registry->getUridMapping()->getUrid(AAP_LATENCY_EXTENSION_URI) > registry->getUridMapping()->getUrid(AAP_TAIL_EXTENSION_URI), "new extension does not shift existing URIDs");
    check(definition->get_request_flags(definition, false, OPCODE_GET_LATENCY) == AAPXS_REQUEST_READ_ONLY, "the query asks the plugin under exclusion");
    check(definition->get_request_flags(definition, true, OPCODE_NOTIFY_LATENCY_CHANGED) == AAPXS_REQUEST_COALESCE, "the notification has no snapshot to refresh");
    check(!definition->is_command_rt_safe, "no latency command is RT-safe");

    FixtureInfo descriptor;
    PluginListSnapshot list;
    Callback callback;
    PluginService host(&list, &callback);
    FakePlugin fake; fake.exposeLatency = true;
    TestLocal instance(&host, registry, 1, &descriptor.info, &fake.factory, 8192);
    instance.completeInstantiation();

    struct Fixture {
        uint8_t buffer[LATENCY_SHARED_MEMORY_SIZE]{};
        AAPXSSerializationContext serialization{buffer, 0, sizeof(buffer)};
        uint32_t id{};
        std::function<bool(AAPXSRequestContext*)> send;
        AAPXSInitiatorInstance initiator{this, nullptr, &serialization, 1,
            [](auto* self) { return static_cast<Fixture*>(self->aapxs_context)->id++; },
            [](auto* self, auto* request) { return static_cast<Fixture*>(self->aapxs_context)->send(request); }};
        xs::LatencyClientAAPXS client{&initiator, &serialization};
    } f;
    static int32_t replies;
    replies = 0;
    AAPXSRecipientInstance recipient{nullptr, &instance, &f.serialization,
        [](auto*, auto*) { ++replies; }, nullptr};
    f.send = [&](auto* request) {
        definition->process_incoming_plugin_aapxs_request(definition, &recipient, instance.getPlugin(), request);
        request->callback(request->callback_user_data, nullptr);
        return true;
    };

    auto proxy = f.client.asPluginExtension();
    check(proxy->latency_in_samples(proxy, instance.getPlugin()) == 256 && fake.latencyReads == 1 && replies == 1, "C proxy reaches the plugin");
    int32_t asyncResult = 0;
    f.client.getLatencyAsync([&](auto result) { asyncResult = result.value; });
    check(asyncResult == 256, "async request");
    // No snapshot: every query asks the plugin.
    fake.latency = 1024;
    check(f.client.getLatency().value == 1024 && fake.latencyReads == 3, "each query reads the plugin");
    fake.exposeLatency = false;
    check(f.client.getLatency().value == 0, "plugin without the extension has no latency");
    fake.exposeLatency = true;

    // A failed or malformed exchange is never reported as a latency.
    f.send = [](auto* request) {
        request->serialization->data_size = 0;
        request->callback(request->callback_user_data, nullptr); return true;
    };
    check(f.client.getLatency().value == 0, "short reply");
    f.send = [](auto* request) {
        request->error_callback(request->callback_user_data, nullptr, "dead"); return true;
    };
    check(!f.client.getLatency().isOk(), "transport error is reported");
    check(proxy->latency_in_samples(proxy, instance.getPlugin()) == 0, "C proxy maps a transport error to no latency");
}

// The plugin notifies from a non-RT thread; the worker delivers it and the host re-queries.
void latencyNotification() {
    FixtureInfo descriptor;
    PluginListSnapshot list; Callback callback; PluginService host(&list, &callback);
    FakePlugin fake; fake.exposeLatency = true;
    TestLocal instance(&host, xs::AAPXSDefinitionRegistry::getStandardExtensions(), 10, &descriptor.info, &fake.factory, 8192);
    auto store = instance.getSharedMemoryStore();
    for (auto& definition : *instance.getAAPXSRegistry()->items()) {
        if (!definition.uri || definition.data_capacity == 0) continue;
        auto index = store->getExtensionBufferCount();
        auto backing = tmpfile(); check(backing, "extension backing file");
        int fd = dup(fileno(backing)); fclose(backing);
        check(fd > 0 && ftruncate(fd, definition.data_capacity) == 0, "extension backing size");
        store->addExtensionFD(fd, definition.data_capacity);
        store->getExtensionUriToIndexMap()[definition.uri] = index;
    }
    instance.setupAAPXSInstances(); instance.completeInstantiation(); instance.setupAAPXS(); instance.setupTestBuffer();
    auto readLatency = [&](uint32_t requestId) {
        instance.controlExtension(0, AAP_LATENCY_EXTENSION_URI, OPCODE_GET_LATENCY, requestId);
        int32_t result{};
        memcpy(&result, instance.getAAPXSDispatcher().getPluginAAPXSByUri(AAP_LATENCY_EXTENSION_URI)->serialization->data, sizeof(result));
        return result;
    };
    auto reads = fake.latencyReads.load();
    check(readLatency(900) == 256 && fake.latencyReads == reads + 1, "the query asks the plugin");

    std::atomic<int> delivered{0};
    instance.setIpcExtensionMessageSender([](void* context, const char* uri, int32_t, int32_t opcode, int32_t,
            aapxs_completion_callback completed, void* callbackContext, void* hostContext, aapxs_error_callback) {
        check(!strcmp(uri, AAP_LATENCY_EXTENSION_URI) && opcode == OPCODE_NOTIFY_LATENCY_CHANGED, "latency notification");
        ++*static_cast<std::atomic<int>*>(context); if (completed) completed(callbackContext, hostContext);
    }, &delivered);
    fake.latency = 512;
    auto latency = static_cast<aap_latency_host_extension_t*>(fake.host->get_extension(fake.host, AAP_LATENCY_EXTENSION_URI));
    check(latency && latency->notify_latency_changed, "plugin gets the latency host extension");
    latency->notify_latency_changed(latency, fake.host);
    latency->notify_latency_changed(latency, fake.host);
    auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (delivered < 1 && std::chrono::steady_clock::now() < limit) std::this_thread::yield();
    instance.stopExtensionWorker();
    check(delivered >= 1 && delivered <= 2, "notification delivered");
    check(readLatency(901) == 512, "host re-query sees the new latency");
}

void offlineBlocksWaitForControl() {
    FixtureInfo descriptor;
    PluginListSnapshot list;
    Callback callback;
    PluginService host(&list, &callback);
    FakePlugin fake; fake.exposeOfflineRendering = true;
    auto registry = xs::AAPXSDefinitionRegistry::getStandardExtensions();
    TestLocal instance(&host, registry, 5, &descriptor.info, &fake.factory, 8192);
    instance.setIpcExtensionMessageSender(notification, nullptr);
    auto store = instance.getSharedMemoryStore();
    for (auto& definition : *registry) {
        if (!definition.uri || definition.data_capacity == 0) continue;
        auto index = store->getExtensionBufferCount();
        store->addExtensionFD(-1, definition.data_capacity);
        store->getExtensionUriToIndexMap()[definition.uri] = index;
    }
    instance.setupAAPXSInstances(); instance.completeInstantiation(); instance.setupAAPXS(); instance.setupTestBuffer();

    auto definition = registry->getByUri(AAP_OFFLINE_RENDERING_EXTENSION_URI);
    auto setMode = [&](int32_t mode) {
        int32_t buffer = mode;
        AAPXSSerializationContext serialization{&buffer, sizeof(buffer), sizeof(buffer)};
        int replied = 0;
        AAPXSRecipientInstance recipient{&replied, &instance, &serialization,
            [](auto* self, auto*) { ++*static_cast<int*>(self->aapxs_context); }, nullptr};
        AAPXSRequestContext request{nullptr, nullptr, &serialization, 0, AAP_OFFLINE_RENDERING_EXTENSION_URI, 1, OPCODE_SET_OFFLINE_MODE};
        instance.forceState(PLUGIN_INSTANTIATION_STATE_INACTIVE);
        definition->process_incoming_plugin_aapxs_request(definition, &recipient, instance.getPlugin(), &request);
        instance.forceState(PLUGIN_INSTANTIATION_STATE_ACTIVE);
        check(replied == 1, "the mode request is replied");
        return buffer;
    };
    auto audio = [&] { auto b = instance.getAudioPluginBuffer(); return static_cast<float*>(b->get_buffer(b, 0))[0]; };
    auto clearAudio = [&] { auto b = instance.getAudioPluginBuffer(); static_cast<float*>(b->get_buffer(b, 0))[0] = -1; };
    auto& processing = instance.getRealtimeState().processing;
    auto blockIsPending = [](std::future<void>& block) {
        return block.wait_for(std::chrono::milliseconds(100)) == std::future_status::timeout;
    };

    // Realtime: a block during control work is skipped at once, as silence.
    {
        internal::ProcessingQuiescence::Control control(processing);
        auto before = fake.blocks.load();
        clearAudio();
        auto block = std::async(std::launch::async, [&] { instance.process(64, 0); });
        check(!blockIsPending(block), "a realtime block does not wait for control work");
        block.get();
        check(fake.blocks == before && audio() == 0.0f, "a realtime block is silent during control work");
    }

    // A mode that the plugin refuses does not make the instance wait.
    fake.offlineResult = AAP_OFFLINE_RENDERING_RESULT_GENERIC_FAILURE;
    check(setMode(AAP_OFFLINE_RENDERING_MODE_OFFLINE) == AAP_OFFLINE_RENDERING_RESULT_GENERIC_FAILURE, "the plugin refuses");
    fake.offlineResult = AAP_OFFLINE_RENDERING_RESULT_OK;
    {
        internal::ProcessingQuiescence::Control control(processing);
        auto block = std::async(std::launch::async, [&] { instance.process(64, 0); });
        check(!blockIsPending(block), "a refused mode changes nothing");
        block.get();
    }

    // Offline: the block waits, and then the plugin actually renders it.
    check(setMode(AAP_OFFLINE_RENDERING_MODE_OFFLINE) == AAP_OFFLINE_RENDERING_RESULT_OK, "the plugin accepts");
    {
        auto before = fake.blocks.load();
        clearAudio();
        std::optional<internal::ProcessingQuiescence::Control> control;
        control.emplace(processing);
        auto block = std::async(std::launch::async, [&] { instance.process(64, 0); });
        check(blockIsPending(block), "an offline block waits for control work");
        check(fake.blocks == before && audio() == -1.0f, "and stays out of the plugin and the buffers meanwhile");
        control.reset();
        block.get();
        check(fake.blocks == before + 1 && audio() == 0.75f, "the waiting block is rendered, not silent");
    }

    // A waiting block does not stop control work from starting, or from finishing.
    {
        auto before = fake.blocks.load();
        std::optional<internal::ProcessingQuiescence::Control> first;
        first.emplace(processing);
        auto block = std::async(std::launch::async, [&] { instance.process(64, 0); });
        check(blockIsPending(block), "the block is waiting");
        first.reset();
        for (int i = 0; i < 200; i++)
            internal::ProcessingQuiescence::Control next(processing);
        block.get();
        check(fake.blocks == before + 1, "repeated control work does not lose the block");
    }

    // Control work on this very thread could never finish, so the block gives up.
    {
        auto before = fake.blocks.load();
        internal::ProcessingQuiescence::Control control(processing);
        instance.process(64, 0);
        check(fake.blocks == before, "a block on the control thread is skipped instead of hanging");
    }

    // Back in realtime mode, blocks are skipped again.
    check(setMode(AAP_OFFLINE_RENDERING_MODE_REALTIME) == AAP_OFFLINE_RENDERING_RESULT_OK, "back to realtime");
    {
        internal::ProcessingQuiescence::Control control(processing);
        auto block = std::async(std::launch::async, [&] { instance.process(64, 0); });
        check(!blockIsPending(block), "realtime blocks are skipped again");
        block.get();
    }

    // Stopping the instance releases a waiting block, instead of hanging the teardown.
    check(setMode(AAP_OFFLINE_RENDERING_MODE_OFFLINE) == AAP_OFFLINE_RENDERING_RESULT_OK, "offline again");
    {
        internal::ProcessingQuiescence::Control control(processing);
        auto block = std::async(std::launch::async, [&] { instance.process(64, 0); });
        check(blockIsPending(block), "the block is waiting");
        instance.stopExtensionWorker();
        check(!blockIsPending(block), "stopping releases the waiting block");
        block.get();
    }
}

int main() {
    tailLengthClient(); tailLengthNotification();
    latencyClient(); latencyNotification();
    offlineRendering();
    offlineBlocksWaitForControl();
    busesLayoutClient(); busLayout();
    guardProbes(); sharedObjectScope(); sharedTransportNegotiation(); deferredMidiBuffers(); localProcessing(); countPolling(); extensionNeutralDispatch(); layoutReadiness(); remoteProcessing(); activeLayoutRefresh(false); activeLayoutRefresh(true);
    supersededLayoutRefresh(true, false); supersededLayoutRefresh(true, true);
    supersededLayoutRefresh(false, false); supersededLayoutRefresh(false, true);
    incomingControlAndTeardown(false); incomingControlAndTeardown(true);
    deferredRecipientReply();
    puts("PASS: actual local/remote processing, cached proxies, notifications and suspension without locks or C++ allocation");
}
