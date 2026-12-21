
#ifndef AAP_CORE_STANDARD_EXTENSIONS_V2_H
#define AAP_CORE_STANDARD_EXTENSIONS_V2_H

#include <cstring>
#include <functional>
#include <string>
#include "aapxs-hosting-runtime.h"
#include "presets-aapxs.h"
#include "parameters-aapxs.h"
#include "state-aapxs.h"
#include "midi-aapxs.h"
#include "gui-aapxs.h"
#include "urid-aapxs.h"
#include "buses-aapxs.h"
#include "offline-rendering-aapxs.h"
#include "tail-aapxs.h"
#include "latency-aapxs.h"
#include "logging-aapxs.h"

namespace aap::xs {
    class StandardExtensions {
    protected:
        aap_state_t tmp_state{nullptr, 0};
        size_t tmp_state_capacity{0};

    public:
        virtual ~StandardExtensions() {
            if (tmp_state.data)
                free(tmp_state.data);
        }

        virtual int32_t getMidiMappingPolicy() = 0;

        // Parameters
        virtual int32_t getParameterCount() = 0;
        virtual aap_parameter_info_t getParameter(int32_t index) = 0;
        virtual double getParameterProperty(int32_t index, int32_t propertyId) = 0;
        virtual int32_t getEnumerationCount(int32_t index) = 0;
        virtual aap_parameter_enum_t getEnumeration(int32_t index, int32_t enumIndex) = 0;
        virtual aap_parameters_extension_t* asParametersExtension() { return nullptr; }

        // Presets
        virtual int32_t getPresetCount() = 0;
        virtual Result<bool> getPreset(int32_t index, aap_preset_t& preset) = 0;
        virtual std::string getPresetName(int32_t index) = 0;
        virtual Result<bool> setCurrentPresetIndex(int32_t index) = 0;
        virtual int32_t getPresetAsync(int32_t index, std::function<void(Result<aap_preset_t>)> callback) = 0;
        virtual int32_t setPresetIndexAsync(int32_t index, std::function<void(Result<bool>)> callback) = 0;
        virtual aap_presets_extension_t* asPresetsExtension() { return nullptr; }

        // State
        virtual Result<size_t> getStateSize() = 0;
        virtual Result<aap_state_t> getState() = 0;
        virtual Result<bool> setState(aap_state_t& stateToLoad) = 0;
        virtual int32_t requestStateAsync(std::function<void(Result<aap_state_t>)> callback) = 0;
        virtual int32_t setStateAsync(aap_state_t& stateToLoad, std::function<void(Result<bool>)> callback) = 0;
        Result<bool> setState(void* stateToLoad, int32_t dataSize) {
            if (aap::RealtimeScope::isActive()) return {false, "RT caller"};
            if (tmp_state_capacity < static_cast<size_t>(dataSize)) {
                if (tmp_state.data)
                    free(tmp_state.data);
                tmp_state.data = calloc(1, dataSize);
                tmp_state_capacity = dataSize;
            }
            tmp_state.data_size = dataSize;
            memcpy(tmp_state.data, stateToLoad, dataSize);
            return setState(tmp_state);
        }

        // Offline rendering
        virtual Result<aap_offline_rendering_result_t> setOfflineMode(aap_offline_rendering_mode_t mode) = 0;
        virtual Result<bool> isRealtimeProcessingRequired() = 0;

        // Tail
        virtual Result<double> getTailLength() = 0;

        // Latency
        virtual Result<int32_t> getLatency() = 0;

        // Gui
        virtual aap_gui_instance_id createGui(std::string pluginId, int32_t instanceId, void* audioPluginView) = 0;
        virtual int32_t showGui(aap_gui_instance_id guiInstanceId) = 0;
        virtual int32_t hideGui(aap_gui_instance_id guiInstanceId) = 0;
        virtual int32_t resizeGui(aap_gui_instance_id guiInstanceId, int32_t width, int32_t height) = 0;
        virtual int32_t destroyGui(aap_gui_instance_id guiInstanceId) = 0;
    };

    class ClientStandardExtensions : public StandardExtensions {
        bool initialized{false};
        MidiClientAAPXS* midi{nullptr};
        ParametersClientAAPXS* parameters{nullptr};
        PresetsClientAAPXS* presets{nullptr};
        StateClientAAPXS* state{nullptr};
        GuiClientAAPXS* gui{nullptr};
        UridClientAAPXS* urid{nullptr};
        BusesClientAAPXS* buses{nullptr};
        OfflineRenderingClientAAPXS* offline_rendering{nullptr};
        TailClientAAPXS* tail{nullptr};
        LatencyClientAAPXS* latency{nullptr};

    public:
        // These clients are owned by their AAPXS instance contexts. Hosting only borrows them.
        void* asNativePluginExtension(const char* uri) {
            if (!uri) return nullptr;
            if (!strcmp(uri, AAP_MIDI_EXTENSION_URI)) return midi ? midi->asPluginExtension() : nullptr;
            if (!strcmp(uri, AAP_PARAMETERS_EXTENSION_URI)) return parameters ? parameters->asPluginExtension() : nullptr;
            if (!strcmp(uri, AAP_PRESETS_EXTENSION_URI)) return presets ? presets->asPluginExtension() : nullptr;
            if (!strcmp(uri, AAP_STATE_EXTENSION_URI)) return state ? state->asPluginExtension() : nullptr;
            if (!strcmp(uri, AAP_URID_EXTENSION_URI)) return urid ? urid->asPluginExtension() : nullptr;
            if (!strcmp(uri, AAP_TAIL_EXTENSION_URI)) return tail ? tail->asPluginExtension() : nullptr;
            if (!strcmp(uri, AAP_LATENCY_EXTENSION_URI)) return latency ? latency->asPluginExtension() : nullptr;
            return nullptr;
        }
        void initialize(AAPXSClientDispatcher* dispatcher) {
            if (initialized)
                return;
            auto borrow = [dispatcher](const char* uri) -> TypedAAPXS* {
                auto* instance = dispatcher->getPluginAAPXSByUri(uri);
                return instance ? static_cast<TypedAAPXS*>(instance->typed_client) : nullptr;
            };
            midi = dynamic_cast<MidiClientAAPXS*>(borrow(AAP_MIDI_EXTENSION_URI));
            parameters = dynamic_cast<ParametersClientAAPXS*>(borrow(AAP_PARAMETERS_EXTENSION_URI));
            presets = dynamic_cast<PresetsClientAAPXS*>(borrow(AAP_PRESETS_EXTENSION_URI));
            state = dynamic_cast<StateClientAAPXS*>(borrow(AAP_STATE_EXTENSION_URI));
            gui = dynamic_cast<GuiClientAAPXS*>(borrow(AAP_GUI_EXTENSION_URI));
            urid = dynamic_cast<UridClientAAPXS*>(borrow(AAP_URID_EXTENSION_URI));
            buses = dynamic_cast<BusesClientAAPXS*>(borrow(AAP_BUSES_EXTENSION_URI));
            offline_rendering = dynamic_cast<OfflineRenderingClientAAPXS*>(borrow(AAP_OFFLINE_RENDERING_EXTENSION_URI));
            tail = dynamic_cast<TailClientAAPXS*>(borrow(AAP_TAIL_EXTENSION_URI));
            latency = dynamic_cast<LatencyClientAAPXS*>(borrow(AAP_LATENCY_EXTENSION_URI));
            initialized = true;
        }

        // Buses (framework-level; there is no corresponding plugin C extension proxy)
        BusesClientAAPXS* getBuses() { return buses; }

        // URID
        void map(uint8_t uridValue, const char* uri) { if (urid) urid->map(uridValue, uri); }

        // MIDI
        int32_t getMidiMappingPolicy() override { return midi ? midi->getMidiMappingPolicy() : AAP_PARAMETERS_MAPPING_POLICY_NONE; }

        // Parameters
        int32_t getParameterCount() override { return parameters ? parameters->getParameterCount() : -1; }
        aap_parameter_info_t getParameter(int32_t index) override { return parameters ? parameters->getParameter(index) : aap_parameter_info_t{}; }
        double getParameterProperty(int32_t index, int32_t propertyId) override { return parameters ? parameters->getProperty(index, propertyId) : 0.0; }
        int32_t getEnumerationCount(int32_t index) override { return parameters ? parameters->getEnumerationCount(index) : 0; }
        aap_parameter_enum_t getEnumeration(int32_t index, int32_t enumIndex) override { return parameters ? parameters->getEnumeration(index, enumIndex) : aap_parameter_enum_t{}; }
        aap_parameters_extension_t* asParametersExtension() override { return parameters ? parameters->asPluginExtension() : nullptr; }

        // Presets
        int32_t getPresetCount() override { return presets ? presets->getPresetCount() : 0; }
        // OBSOLETE: use getPresetAsync() instead.
        Result<bool> getPreset(int32_t index, aap_preset_t& preset) override {
            if (aap::RealtimeScope::isActive()) return {false, "RT caller"};
            if (!presets) return {false, "presets extension unavailable"};
            auto error = presets->getPreset(index, preset);
            return Result<bool>{error.empty(), error};
        }
        std::string getPresetName(int32_t index) override {
            if (!presets) return "";
            aap_preset_t preset{};
            presets->getPreset(index, preset);
            return preset.name;
        }
        // OBSOLETE: use setPresetIndexAsync() instead.
        Result<bool> setCurrentPresetIndex(int32_t index) override {
            if (aap::RealtimeScope::isActive()) return {false, "RT caller"};
            if (!presets) return {false, "presets extension unavailable"};
            auto error = presets->setPresetIndex(index);
            return Result<bool>{error.empty(), error};
        }
        int32_t getPresetAsync(int32_t index, std::function<void(Result<aap_preset_t>)> callback) override {
            if (aap::RealtimeScope::isActive()) return -1;
            if (!presets) { if (callback) callback({{}, "presets extension unavailable"}); return -1; }
            return presets->getPresetAsync(index, std::move(callback));
        }
        int32_t setPresetIndexAsync(int32_t index, std::function<void(Result<bool>)> callback) override {
            if (aap::RealtimeScope::isActive()) return -1;
            if (!presets) { if (callback) callback({{}, "presets extension unavailable"}); return -1; }
            return presets->setPresetIndexAsync(index, std::move(callback));
        }
        aap_presets_extension_t* asPresetsExtension() override { return presets ? presets->asPluginExtension() : nullptr; }

        // State
        Result<size_t> getStateSize() override { if (aap::RealtimeScope::isActive()) return {0, "RT caller"}; return state ? state->getStateSize() : Result<size_t>{0, "state extension unavailable"}; }
        // OBSOLETE: use requestStateAsync() instead.
        Result<aap_state_t> getState() override {
            if (aap::RealtimeScope::isActive()) return {{nullptr, 0}, "RT caller"};
            if (!state) return {{nullptr, 0}, "state extension unavailable"};
            if (tmp_state_capacity < static_cast<size_t>(STATE_SHARED_MEMORY_SIZE)) {
                if (tmp_state.data)
                    free(tmp_state.data);
                tmp_state.data = calloc(1, STATE_SHARED_MEMORY_SIZE);
                tmp_state_capacity = STATE_SHARED_MEMORY_SIZE;
            }
            tmp_state.data_size = tmp_state_capacity;
            auto error = state->getState(tmp_state);
            return Result<aap_state_t>{tmp_state, error};
        }
        // OBSOLETE: use setStateAsync() instead.
        Result<bool> setState(aap_state_t& stateToLoad) override {
            if (aap::RealtimeScope::isActive()) return {false, "RT caller"};
            if (!state) return {false, "state extension unavailable"};
            auto error = state->setState(stateToLoad);
            return Result<bool>{error.empty(), error};
        }
        int32_t requestStateAsync(std::function<void(Result<aap_state_t>)> callback) override {
            if (aap::RealtimeScope::isActive()) return -1;
            if (!state) { if (callback) callback({{}, "state extension unavailable"}); return -1; }
            return state->requestStateAsync(std::move(callback));
        }
        int32_t setStateAsync(aap_state_t& stateToLoad, std::function<void(Result<bool>)> callback) override {
            if (aap::RealtimeScope::isActive()) return -1;
            if (!state) { if (callback) callback({{}, "state extension unavailable"}); return -1; }
            return state->setStateAsync(stateToLoad, std::move(callback));
        }

        // Offline rendering
        Result<aap_offline_rendering_result_t> setOfflineMode(aap_offline_rendering_mode_t mode) override {
            if (aap::RealtimeScope::isActive()) return { AAP_OFFLINE_RENDERING_RESULT_GENERIC_FAILURE, "cannot set offline rendering mode when the instance is active"};
            if (!offline_rendering) return { AAP_OFFLINE_RENDERING_RESULT_GENERIC_FAILURE, "offline rendering extension unavailable"};
            return offline_rendering->setOfflineMode(mode);
        }
        Result<bool> isRealtimeProcessingRequired() override {
            if (aap::RealtimeScope::isActive()) return {false, "RT caller"};
            if (!offline_rendering) return {false, "offline rendering extension unavailable"};
            return offline_rendering->isRealtimeProcessingRequired();
        }

        // Tail
        Result<double> getTailLength() override {
            if (aap::RealtimeScope::isActive()) return {0.0, "RT caller"};
            if (!tail) return {0.0, "tail extension unavailable"};
            return tail->getTailLength();
        }

        // Latency
        Result<int32_t> getLatency() override {
            if (aap::RealtimeScope::isActive()) return {0, "RT caller"};
            if (!latency) return {0, "latency extension unavailable"};
            return latency->getLatency();
        }

        // Gui
        aap_gui_instance_id createGui(std::string pluginId, int32_t instanceId, void* audioPluginView) override { return gui ? gui->createGui(pluginId, instanceId, audioPluginView) : -1; }
        int32_t showGui(aap_gui_instance_id guiInstanceId) override { return gui ? gui->showGui(guiInstanceId) : -1; }
        int32_t hideGui(aap_gui_instance_id guiInstanceId) override { return gui ? gui->hideGui(guiInstanceId) : -1; }
        int32_t resizeGui(aap_gui_instance_id guiInstanceId, int32_t width, int32_t height) override { return gui ? gui->resizeGui(guiInstanceId, width, height) : -1; }
        int32_t destroyGui(aap_gui_instance_id guiInstanceId) override { return gui ? gui->destroyGui(guiInstanceId) : -1; }
    };

    class ServiceStandardExtensions : public StandardExtensions {
        AndroidAudioPlugin* plugin;
        aap_midi_extension_t* midi;
        aap_parameters_extension_t* parameters;
        aap_presets_extension_t* presets;
        aap_state_extension_t* state;
        aap_gui_extension_t* gui;
        aap_offline_rendering_extension_t* offline_rendering;
        aap_tail_extension_t* tail;
        aap_latency_extension_t* latency;

    public:
        ServiceStandardExtensions(AndroidAudioPlugin* plugin) : plugin(plugin) {
            midi = (aap_midi_extension_t*) plugin->get_extension(plugin, AAP_MIDI_EXTENSION_URI);
            parameters = (aap_parameters_extension_t*) plugin->get_extension(plugin, AAP_PARAMETERS_EXTENSION_URI);
            presets = (aap_presets_extension_t*) plugin->get_extension(plugin, AAP_PRESETS_EXTENSION_URI);
            state = (aap_state_extension_t*) plugin->get_extension(plugin, AAP_STATE_EXTENSION_URI);
            offline_rendering = (aap_offline_rendering_extension_t*) plugin->get_extension(plugin, AAP_OFFLINE_RENDERING_EXTENSION_URI);
            tail = (aap_tail_extension_t*) plugin->get_extension(plugin, AAP_TAIL_EXTENSION_URI);
            latency = (aap_latency_extension_t*) plugin->get_extension(plugin, AAP_LATENCY_EXTENSION_URI);
        }

        // MIDI
        int32_t getMidiMappingPolicy() override { return midi ? midi->get_mapping_policy(midi, plugin) : 0; }

        // Parameters
        // Plugins may leave optional members NULL.
        int32_t getParameterCount() override { return parameters && parameters->get_parameter_count ? parameters->get_parameter_count(parameters, plugin) : -1; }
        aap_parameter_info_t getParameter(int32_t index) override { return parameters && parameters->get_parameter ? parameters->get_parameter(parameters, plugin, index) : aap_parameter_info_t{}; }
        double getParameterProperty(int32_t index, int32_t propertyId) override { return parameters && parameters->get_parameter_property ? parameters->get_parameter_property(parameters, plugin, index, propertyId) : 0.0; }
        int32_t getEnumerationCount(int32_t index) override { return parameters && parameters->get_enumeration_count ? parameters->get_enumeration_count(parameters, plugin, index) : 0; }
        aap_parameter_enum_t getEnumeration(int32_t index, int32_t enumIndex) override { return parameters && parameters->get_enumeration ? parameters->get_enumeration(parameters, plugin, index, enumIndex) : aap_parameter_enum_t{}; }

        // Presets
        int32_t getPresetCount() override { return presets ? presets->get_preset_count(presets, plugin) : 0; }
        Result<bool> getPreset(int32_t index, aap_preset_t& preset) override {
            if (!presets)
                return Result<bool>{false, "presets extension not implemented"};
            presets->get_preset(presets, plugin, index, &preset, nullptr, nullptr);
            return Result<bool>{true, ""};
        }
        std::string getPresetName(int32_t index) override {
            if (!presets)
                return "";
            aap_preset_t preset{};
            getPreset(index, preset);
            return preset.name;
        }
        Result<bool> setCurrentPresetIndex(int32_t index) override {
            if (!presets)
                return Result<bool>{false, "presets extension not implemented"};
            presets->set_preset_index(presets, plugin, index);
            return Result<bool>{true, ""};
        }
        // Service side is in-process: complete synchronously and invoke the callback inline.
        int32_t getPresetAsync(int32_t index, std::function<void(Result<aap_preset_t>)> callback) override {
            aap_preset_t preset{};
            auto ret = getPreset(index, preset);
            if (callback)
                callback(Result<aap_preset_t>{preset, ret.error});
            return 0;
        }
        int32_t setPresetIndexAsync(int32_t index, std::function<void(Result<bool>)> callback) override {
            auto ret = setCurrentPresetIndex(index);
            if (callback)
                callback(ret);
            return 0;
        }

        // State
        Result<size_t> getStateSize() override {
            if (!state || !state->get_state_size)
                return {0, "state extension not implemented"};
            return {state->get_state_size(state, plugin), ""};
        }
        Result<aap_state_t> getState() override {
            auto sizeResult = getStateSize();
            if (!sizeResult.isOk())
                return {aap_state_t{nullptr, 0}, sizeResult.error};
            auto stateSize = sizeResult.value;
            if (tmp_state.data_size < static_cast<size_t>(stateSize)) {
                if (tmp_state.data)
                    free(tmp_state.data);
                tmp_state.data = calloc(1, stateSize);
            }
            tmp_state.data_size = stateSize;
            if (state)
                state->get_state(state, plugin, &tmp_state);
            return Result<aap_state_t>{tmp_state, ""};
        }
        Result<bool> setState(aap_state_t& stateToLoad) override {
            if (state)
                state->set_state(state, plugin, &stateToLoad);
            return Result<bool>{true, ""};
        }
        // Service side is in-process: complete synchronously and invoke the callback inline.
        int32_t requestStateAsync(std::function<void(Result<aap_state_t>)> callback) override {
            auto ret = getState();
            if (callback)
                callback(ret);
            return 0;
        }
        int32_t setStateAsync(aap_state_t& stateToLoad, std::function<void(Result<bool>)> callback) override {
            auto ret = setState(stateToLoad);
            if (callback)
                callback(ret);
            return 0;
        }

        // Offline rendering
        Result<aap_offline_rendering_result_t> setOfflineMode(aap_offline_rendering_mode_t mode) override {
            if (aap::RealtimeScope::isActive()) return { AAP_OFFLINE_RENDERING_RESULT_GENERIC_FAILURE, "cannot set offline rendering mode when the instance is active"};
            if (!offline_rendering) return { AAP_OFFLINE_RENDERING_RESULT_GENERIC_FAILURE, "offline rendering extension unavailable"};
            auto result = offline_rendering->set_offline_mode(offline_rendering, plugin, mode);
            return { result, result == AAP_OFFLINE_RENDERING_RESULT_OK ? "" : "Plugin failed to set offline rendering mode"};
        }
        Result<bool> isRealtimeProcessingRequired() override {
            if (aap::RealtimeScope::isActive()) return {false, "RT caller"};
            if (!offline_rendering || !offline_rendering->is_realtime_processing_required) return {false, "offline rendering extension unavailable"};
            return {offline_rendering->is_realtime_processing_required(offline_rendering, plugin), ""};
        }

        // Tail
        Result<double> getTailLength() override {
            if (!tail || !tail->tail_length_in_seconds) return {0.0, "tail extension unavailable"};
            return {tail->tail_length_in_seconds(tail, plugin), ""};
        }

        // Latency
        Result<int32_t> getLatency() override {
            if (aap::RealtimeScope::isActive()) return {0, "RT caller"};
            if (!latency || !latency->latency_in_samples) return {0, "latency extension unavailable"};
            return {latency->latency_in_samples(latency, plugin), ""};
        }

        // Gui
        aap_gui_instance_id createGui(std::string pluginId, int32_t instanceId, void* audioPluginView) override { return gui ? gui->create(gui, plugin, pluginId.c_str(), instanceId, audioPluginView) : -1; }
        int32_t showGui(aap_gui_instance_id guiInstanceId) override { return gui ? gui->show ? gui->show(gui, plugin, guiInstanceId) : AAP_GUI_ERROR_NO_SHOW_DEFINED : AAP_GUI_ERROR_NO_GUI_DEFINED; }
        int32_t hideGui(aap_gui_instance_id guiInstanceId) override {
            if (gui)
                if (gui->hide)
                    gui->hide(gui, plugin, guiInstanceId);
                else
                    return AAP_GUI_ERROR_NO_HIDE_DEFINED;
            else
                return AAP_GUI_ERROR_NO_GUI_DEFINED;
            return 0;
        }
        int32_t resizeGui(aap_gui_instance_id guiInstanceId, int32_t width, int32_t height) override { return gui ? gui->resize ? gui->resize(gui, plugin, guiInstanceId, width, height) : AAP_GUI_ERROR_NO_RESIZE_DEFINED : AAP_GUI_ERROR_NO_GUI_DEFINED; }
        int32_t destroyGui(aap_gui_instance_id guiInstanceId) override {
            if (gui)
                if (gui->destroy)
                    gui->destroy(gui, plugin, guiInstanceId);
                else
                    return AAP_GUI_ERROR_NO_DESTROY_DEFINED;
            else
                return AAP_GUI_ERROR_NO_GUI_DEFINED;
            return 0;
        }
    };

    class StandardHostExtensions {

        // MIDI

        // Parameters
        virtual void notifyParametersChanged() = 0;

        // Presets
        virtual void notifyPresetLoaded() = 0;
        virtual void notifyPresetsUpdated() = 0;

        // Tail
        virtual void notifyTailLengthChanged() = 0;

        // Latency
        virtual void notifyLatencyChanged() = 0;

        // Logging
        virtual void log(aap_log_severity severity, const char* message) = 0;

        // State

        // GUI

    };

    class ClientStandardHostExtensions : public StandardHostExtensions {
        AndroidAudioPluginHost* host;
        aap_parameters_host_extension_t* parameters;
        aap_presets_host_extension_t* presets;
        aap_tail_host_extension_t* tail;
        aap_latency_host_extension_t* latency;
        aap_logging_host_extension_t* logging;

    public:
        ClientStandardHostExtensions(AndroidAudioPluginHost* host) : host(host) {
            parameters = (aap_parameters_host_extension_t*) host->get_extension(host, AAP_PARAMETERS_EXTENSION_URI);
            presets = (aap_presets_host_extension_t*) host->get_extension(host, AAP_PRESETS_EXTENSION_URI);
            tail = (aap_tail_host_extension_t*) host->get_extension(host, AAP_TAIL_EXTENSION_URI);
            latency = (aap_latency_host_extension_t*) host->get_extension(host, AAP_LATENCY_EXTENSION_URI);
            logging = (aap_logging_host_extension_t*) host->get_extension(host, AAP_LOGGING_EXTENSION_URI);
        }

        // MIDI

        // Parameters
        void notifyParametersChanged() override { parameters->notify_parameters_changed(parameters, host); }

        // Presets
        void notifyPresetLoaded() override { presets->notify_preset_loaded(presets, host); }
        void notifyPresetsUpdated() override { presets->notify_presets_updated(presets, host); }

        // Tail
        void notifyTailLengthChanged() override { if (tail && tail->notify_tail_length_changed) tail->notify_tail_length_changed(tail, host); }

        // Latency
        void notifyLatencyChanged() override { if (latency && latency->notify_latency_changed) latency->notify_latency_changed(latency, host); }

        // Logging
        void log(aap_log_severity severity, const char* message) override {
            if (!RealtimeScope::isActive() && message && logging && logging->log)
                logging->log(logging, host, severity, message);
        }

        // State

        // GUI
    };

    class ServiceStandardHostExtensions : public StandardHostExtensions {
        MidiServiceAAPXS midi;
        ParametersServiceAAPXS parameters;
        PresetsServiceAAPXS presets;
        StateServiceAAPXS state;
        GuiServiceAAPXS gui;
        TailServiceAAPXS tail;
        LatencyServiceAAPXS latency;
        LoggingServiceAAPXS* logging{nullptr};

    public:
        ServiceStandardHostExtensions(AAPXSServiceDispatcher* dispatcher, AAPXSSerializationContext* serialization) :
                midi(dispatcher->getHostAAPXSByUri(AAP_MIDI_EXTENSION_URI), serialization),
                parameters(dispatcher->getHostAAPXSByUri(AAP_PARAMETERS_EXTENSION_URI), serialization),
                presets(dispatcher->getHostAAPXSByUri(AAP_PRESETS_EXTENSION_URI), serialization),
                state(dispatcher->getHostAAPXSByUri(AAP_STATE_EXTENSION_URI), serialization),
                gui(dispatcher->getHostAAPXSByUri(AAP_GUI_EXTENSION_URI), serialization),
                tail(dispatcher->getHostAAPXSByUri(AAP_TAIL_EXTENSION_URI), serialization),
                latency(dispatcher->getHostAAPXSByUri(AAP_LATENCY_EXTENSION_URI), serialization) {
            if (auto* instance = dispatcher->getHostAAPXSByUri(AAP_LOGGING_EXTENSION_URI))
                logging = dynamic_cast<LoggingServiceAAPXS*>(static_cast<TypedAAPXS*>(instance->typed_client));
        }

        // MIDI

        // Parameters
        void notifyParametersChanged() override { parameters.notifyParametersChanged(); }

        // Presets
        void notifyPresetLoaded() override { presets.notifyPresetLoaded(); }
        void notifyPresetsUpdated() override { presets.notifyPresetsUpdated(); }

        // Tail
        void notifyTailLengthChanged() override { tail.notifyTailLengthChanged(); }

        // Latency
        void notifyLatencyChanged() override { latency.notifyLatencyChanged(); }

        // Logging
        void log(aap_log_severity severity, const char* message) override {
            if (logging) logging->log(severity, message);
        }

        // State

        // GUI
    };
}

#endif //AAP_CORE_STANDARD_EXTENSIONS_V2_H
