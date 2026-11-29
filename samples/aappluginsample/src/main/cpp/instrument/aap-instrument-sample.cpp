
#include <aap/android-audio-plugin.h>
#include <cstdio>
#include <cstring>
#include <string>
#include <math.h>
#include <aap/core/local_logging.h>
#include <aap/ext/logging.h>
#include <aap/ext/presets.h>
#include <aap/ext/state.h>
#include <aap/ext/midi.h>
#include <aap/ext/plugin-info.h>
#include <aap/ext/parameters.h>
#include <aap/ext/gui.h>
#include <aap/ext/buses.h>
#include <assert.h>
#include <atomic>
#include <algorithm>
#include <cstdlib>
#include <sys/system_properties.h>
#include <unistd.h>
#include "cmidi2.h"

extern "C" {
#include "ayumi.h"
}

#define AAP_APP_LOG_TAG "AAPInstrumentSample"

#define AYUMI_AAP_PARAM_ENVELOPE 0x0F
// Plugin Parameter index is MIDI_CC, including below.
#define AYUMI_AAP_MIDI_CC_ENVELOPE_H 0x10
#define AYUMI_AAP_MIDI_CC_ENVELOPE_M 0x11
#define AYUMI_AAP_MIDI_CC_ENVELOPE_L 0x12
#define AYUMI_AAP_MIDI_CC_ENVELOPE_SHAPE 0x13

typedef struct AyumiHandle {
    struct ayumi* impl;
    int mixer[3];
    int32_t volume{14};
    float pan{0.5f};
    int32_t envelope;
    int32_t envelope_shape{14};
    int32_t extra_enums{0};
    int32_t pitchbend;
    double sample_rate;
    bool active;
    bool note_on_state[3];
    int32_t midi_protocol;
    AndroidAudioPluginHost host;
    std::string plugin_id;
    std::atomic<bool> state_parameter_outputs_pending{false};
    // debug-only: see sample_plugin_prepare()
    uint32_t debug_bogus_midi2_out_length{0};
#ifndef NDEBUG
    uint32_t debug_control_delay_ms{0};
#endif
} AyumiHandle;

typedef struct AyumiState {
    uint32_t version;
    int32_t mixer[3];
    int32_t volume;
    float pan;
    int32_t envelope;
    int32_t envelope_shape;
    int32_t extra_enums;
    int32_t pitchbend;
    uint8_t note_on_state[3];
} AyumiState;

static constexpr uint32_t AYUMI_STATE_VERSION = 2;

static double ayumi_parameter_min(uint16_t index) {
    switch (index) {
        case CMIDI2_CC_BANK_SELECT:
            return 0.0;
        case CMIDI2_CC_VOLUME:
            return 0.0;
        case CMIDI2_CC_PAN:
            return 0.0;
        case AYUMI_AAP_PARAM_ENVELOPE:
            return 0.0;
        case AYUMI_AAP_MIDI_CC_ENVELOPE_SHAPE:
            return 0.0;
        case AYUMI_AAP_MIDI_CC_ENVELOPE_SHAPE + 1:
            return 0.0;
        default:
            return 0.0;
    }
}

static double ayumi_parameter_max(uint16_t index) {
    switch (index) {
        case CMIDI2_CC_BANK_SELECT:
            return 4.0;
        case CMIDI2_CC_VOLUME:
            return 14.0;
        case CMIDI2_CC_PAN:
            return 1.0;
        case AYUMI_AAP_PARAM_ENVELOPE:
            return 65535.0;
        case AYUMI_AAP_MIDI_CC_ENVELOPE_SHAPE:
            return 15.0;
        case AYUMI_AAP_MIDI_CC_ENVELOPE_SHAPE + 1:
            return 4.0;
        default:
            return 1.0;
    }
}

static void flush_parameter_outputs(AyumiHandle* context, aap_buffer_t* buffer) {
    auto outHeader = (AAPMidiBufferHeader*) buffer->get_event_buffer(buffer, AAP_PORT_DIRECTION_OUTPUT, 0);
    if (!outHeader)
        return;
    outHeader->length = 0;
    auto outputCapacity = buffer->get_event_buffer_capacity(buffer, AAP_PORT_DIRECTION_OUTPUT, 0);
    if (outputCapacity <= static_cast<int32_t>(sizeof(AAPMidiBufferHeader)))
        return;
    auto outputBytes = (uint8_t*) outHeader + sizeof(AAPMidiBufferHeader);
    auto remainingCapacity = static_cast<size_t>(outputCapacity - sizeof(AAPMidiBufferHeader));
    if (!context->state_parameter_outputs_pending.exchange(false, std::memory_order_acq_rel))
        return;

    auto writeParameter = [&](uint8_t group,
                              uint8_t channel,
                              uint8_t key,
                              uint16_t extra,
                              uint16_t index,
                              double value,
                              size_t& written) {
        if (written + 16 > remainingCapacity)
            return false;
        auto message = (uint32_t*) (outputBytes + written);
        aapMidi2ParameterSysex8(message, message + 1, message + 2, message + 3,
                                group,
                                channel,
                                key,
                                extra,
                                index,
                                aapParameterPlainToTransportUint32(ayumi_parameter_min(index), ayumi_parameter_max(index), value));
        written += 16;
        return true;
    };

    size_t written = 0;
    writeParameter(0, 0, 0, 0, CMIDI2_CC_BANK_SELECT,
                   static_cast<float>(context->mixer[0] >> 5), written);
    writeParameter(0, 0, 0, 0, CMIDI2_CC_VOLUME,
                   static_cast<float>(context->volume), written);
    writeParameter(0, 0, 0, 0, CMIDI2_CC_PAN,
                   context->pan, written);
    writeParameter(0, 0, 0, 0, AYUMI_AAP_PARAM_ENVELOPE,
                   static_cast<float>(context->envelope & 0xFFFF), written);
    writeParameter(0, 0, 0, 0, AYUMI_AAP_MIDI_CC_ENVELOPE_SHAPE,
                   static_cast<float>(context->envelope_shape), written);
    writeParameter(0, 0, 0, 0, AYUMI_AAP_MIDI_CC_ENVELOPE_SHAPE + 1,
                   static_cast<float>(context->extra_enums), written);
    outHeader->length = written;
}

static void apply_ayumi_state(AyumiHandle* context, const AyumiState& state) {
    context->volume = state.volume;
    context->pan = state.pan;
    context->envelope = state.envelope;
    context->envelope_shape = state.envelope_shape;
    context->extra_enums = state.extra_enums;
    context->pitchbend = state.pitchbend;
    ayumi_set_envelope(context->impl, context->envelope);
    ayumi_set_envelope_shape(context->impl, context->envelope_shape);
    for (int i = 0; i < 3; i++) {
        context->mixer[i] = state.mixer[i];
        context->note_on_state[i] = state.note_on_state[i] != 0;
        ayumi_set_pan(context->impl, i, context->pan, 0);
        ayumi_set_volume(context->impl, i, context->volume);
        auto mixer = context->mixer[i] >> 5;
        auto tone_switch = mixer & 1;
        auto noise_switch = (mixer >> 1) & 1;
        auto env_switch = (mixer >> 2) & 1;
        if (!context->note_on_state[i])
            ayumi_set_mixer(context->impl, i, 1, 1, 0);
        else
            ayumi_set_mixer(context->impl, i, tone_switch, noise_switch, env_switch);
    }
    context->state_parameter_outputs_pending.store(true, std::memory_order_release);
}


void sample_plugin_delete(
        AndroidAudioPluginFactory *pluginFactory,
        AndroidAudioPlugin *instance) {
    auto context = (AyumiHandle*) instance->plugin_specific;
    delete context->impl;
    delete context;
    delete instance;
}

void sample_plugin_prepare(AndroidAudioPlugin *plugin, int32_t sampleRate, aap_buffer_t *buffer) {
    /* do something */
    auto context = (AyumiHandle*) plugin->plugin_specific;
    auto host = context->host;
    auto handle = (AyumiHandle*) plugin->plugin_specific;
    // The bus accessors on aap_buffer_t are available only with the buses host extension.
    // (This plugin is always built with an aap-core that provides it.)
    auto buses = host.get_extension(&host, AAP_BUSES_EXTENSION_URI);
    assert(buses);
    (void) buses;

    /* clock_rate / (sample_rate * 8 * 8) must be < 1.0 */
    ayumi_configure(handle->impl, 1, 2000000, (int) sampleRate);
    ayumi_set_noise(handle->impl, 4); // pink noise by default
    for (int i = 0; i < 3; i++) {
        handle->mixer[i] = 1 << 6; // tone, without envelope
        ayumi_set_pan(handle->impl, i, handle->pan, 0); // 0(L)...1(R)
        ayumi_set_mixer(handle->impl, i, 1, 1, 0); // should be quiet by default
        ayumi_set_envelope_shape(handle->impl, handle->envelope_shape); // see http://fmpdoc.fmp.jp/%E3%82%A8%E3%83%B3%E3%83%99%E3%83%AD%E3%83%BC%E3%83%97%E3%83%8F%E3%83%BC%E3%83%89%E3%82%A6%E3%82%A7%E3%82%A2/
        ayumi_set_envelope(handle->impl, 0x40); // somewhat slow
        ayumi_set_volume(handle->impl, i, handle->volume); // FIXME: max = 14?? 15 doesn't work
    }

    aap_plugin_info_t info{};
    if (plugin->get_plugin_info) {
        info = plugin->get_plugin_info(plugin);
    } else {
        auto pluginInfoExt = (aap_host_plugin_info_extension_t*) host.get_extension(&host, AAP_PLUGIN_INFO_EXTENSION_URI);
        if (pluginInfoExt && pluginInfoExt->get)
            info = pluginInfoExt->get(pluginInfoExt, &host, context->plugin_id.c_str());
    }
    auto* logging = static_cast<aap_logging_host_extension_t*>(host.get_extension(&host, AAP_LOGGING_EXTENSION_URI));
    if (logging && logging->log && info.plugin_id) {
        char message[AAP_MAX_EXTENSION_DATA_SIZE];
        std::snprintf(message, sizeof(message), "plugin-info test: displayName: %s", info.display_name(&info));
        logging->log(logging, &host, AAP_LOG_INFO, message);
        for (uint32_t i = 0; i < info.get_port_count(&info); i++) {
            auto port = info.get_port(&info, i);
            std::snprintf(message, sizeof(message), "  plugin-info test: port %u: %s %s %s",
                          port.index(&port),
                          port.content_type(&port) == AAP_CONTENT_TYPE_AUDIO ? "AUDIO" : port.content_type(&port) == AAP_CONTENT_TYPE_MIDI2 ? "MIDI2" : "Other",
                          port.direction(&port) == AAP_PORT_DIRECTION_INPUT ? "IN" : "OUT",
                          port.name(&port));
            logging->log(logging, &host, AAP_LOG_INFO, message);
        }
    }

#ifndef NDEBUG
    // Host robustness tests (aap-core#226, #227): report the MIDI2 buffer sizes we got, and if
    // `adb shell setprop debug.aap.sample.midi2_out_length <N>` is set, report a bogus MIDI2
    // output length N after every process().
    for (auto direction : {AAP_PORT_DIRECTION_INPUT, AAP_PORT_DIRECTION_OUTPUT})
        aap::a_log_f(AAP_LOG_LEVEL_INFO, AAP_APP_LOG_TAG, "MIDI2 %s buffer size: %d",
                     direction == AAP_PORT_DIRECTION_INPUT ? "input" : "output",
                     buffer->get_event_buffer_capacity(buffer, direction, 0));
    char bogusLength[PROP_VALUE_MAX]{};
    if (__system_property_get("debug.aap.sample.midi2_out_length", bogusLength) > 0)
        context->debug_bogus_midi2_out_length = (uint32_t) strtoul(bogusLength, nullptr, 0);
    char controlDelay[PROP_VALUE_MAX]{};
    if (__system_property_get("debug.aap.sample.control_delay_ms", controlDelay) > 0)
        context->debug_control_delay_ms = std::min(1000ul, strtoul(controlDelay, nullptr, 0));
#endif
}

void sample_plugin_activate(AndroidAudioPlugin *plugin) {
    auto context = (AyumiHandle*) plugin->plugin_specific;
    context->active = true;
}


double key_to_freq(double key) {
    // We use equal temperament
    // https://pages.mtu.edu/~suits/NoteFreqCalcs.html
    double ret = 220.0 * pow(1.059463, key - 45.0);
    return ret;
}

void ayumi_aap_process_midi_event(AyumiHandle *a, uint8_t *midi1Event) {
    int noise, tone_switch, noise_switch, env_switch;
    uint8_t * msg = midi1Event;
    int channel = msg[0] & 0xF;
    if (channel > 2)
        return;
    int mixer;
    switch (msg[0] & 0xF0) {
        case CMIDI2_STATUS_NOTE_OFF: note_off:
            if (!a->note_on_state[channel])
                break; // not at note on state
            ayumi_set_mixer(a->impl, channel, 1, 1, 0);
            a->note_on_state[channel] = false;
            break;
        case CMIDI2_STATUS_NOTE_ON:
            if (msg[2] == 0)
                goto note_off; // it is illegal though.
            if (a->note_on_state[channel])
                break; // busy
            mixer = a->mixer[channel];
            tone_switch = (mixer >> 5) & 1;
            noise_switch = (mixer >> 6) & 1;
            env_switch = (mixer >> 7) & 1;
            ayumi_set_mixer(a->impl, channel, tone_switch, noise_switch, env_switch);
            ayumi_set_tone(a->impl, channel, 2000000.0 / (16.0 * key_to_freq(msg[1])));
            a->note_on_state[channel] = true;
            break;
        case CMIDI2_STATUS_PROGRAM:
            noise = msg[1] & 0x1F;
            ayumi_set_noise(a->impl, noise);
            mixer = msg[1];
            tone_switch = (mixer >> 5) & 1;
            noise_switch = (mixer >> 6) & 1;
            // We cannot pass 8 bit message, so we remove env_switch here. Use BankMSB for it.
            env_switch = (a->mixer[channel] >> 7) & 1;
            a->mixer[channel] = msg[1];
            ayumi_set_mixer(a->impl, channel, tone_switch, noise_switch, env_switch);
            break;
        case CMIDI2_STATUS_CC:
            switch (msg[1]) {
                case CMIDI2_CC_BANK_SELECT:
                    mixer = msg[1];
                    tone_switch = mixer & 1;
                    noise_switch = (mixer >> 1) & 1;
                    env_switch = (mixer >> 2) & 1;
                    a->mixer[channel] = msg[1] << 5;
                    ayumi_set_mixer(a->impl, channel, tone_switch, noise_switch, env_switch);
                    break;
                case CMIDI2_CC_PAN:
                    ayumi_set_pan(a->impl, channel, msg[2] / 128.0, 0);
                    break;
                case CMIDI2_CC_VOLUME:
                    ayumi_set_volume(a->impl, channel, (msg[2] > 119 ? 119 : msg[2]) / 8); // FIXME: max is 14?? 15 doesn't work
                    break;
                case AYUMI_AAP_MIDI_CC_ENVELOPE_H:
                    a->envelope = (a->envelope & 0x3FFF) + (msg[2] << 14);
                    ayumi_set_envelope(a->impl, a->envelope);
                    break;
                case AYUMI_AAP_MIDI_CC_ENVELOPE_M:
                    a->envelope = (a->envelope & 0xC07F) + (msg[2] << 7);
                    ayumi_set_envelope(a->impl, a->envelope);
                    break;
                case AYUMI_AAP_MIDI_CC_ENVELOPE_L:
                    a->envelope = (a->envelope & 0xFF80) + msg[2];
                    ayumi_set_envelope(a->impl, a->envelope);
                    break;
                case AYUMI_AAP_MIDI_CC_ENVELOPE_SHAPE:
                    ayumi_set_envelope_shape(a->impl, msg[2] & 0xF);
                    break;
            }
            break;
        case CMIDI2_STATUS_PITCH_BEND:
            a->pitchbend = (msg[1] << 7) + msg[2];
            break;
        default:
            break;
    }
}

bool readMidi2Parameter(uint8_t *group, uint8_t* channel, uint8_t* key, uint8_t* extra,
                        uint16_t *index, double *value, cmidi2_ump* ump) {
    if (cmidi2_ump_get_message_type(ump) != CMIDI2_MESSAGE_TYPE_SYSEX8_MDS)
        return false;
    auto raw = (uint32_t*) ump;
    uint32_t transportValue;
    auto result = aapReadMidi2ParameterSysex8(group, channel, key, extra, index, &transportValue,
                                 *raw, *(raw + 1), *(raw + 2), *(raw + 3));
    if (result)
        *value = aapParameterTransportUint32ToPlain(ayumi_parameter_min(*index), ayumi_parameter_max(*index), transportValue);
    return result;
}

void sample_plugin_process(AndroidAudioPlugin *plugin,
                           aap_buffer_t *buffer,
                           int32_t frameCount,
                           int64_t timeoutInNanoseconds) {

    auto context = (AyumiHandle*) plugin->plugin_specific;
    if (!context->active)
        return;

    flush_parameter_outputs(context, buffer);

    volatile auto aapmb = (AAPMidiBufferHeader*) buffer->get_event_buffer(buffer, AAP_PORT_DIRECTION_INPUT, 0);

    uint32_t currentTicks = 0;

    // The main output bus; mono if the host gives only one channel.
    auto numOuts = buffer->get_audio_channel_count(buffer, AAP_PORT_DIRECTION_OUTPUT, 0);
    if (!aapmb || numOuts == 0)
        return;
    auto outs = buffer->get_audio_channels(buffer, AAP_PORT_DIRECTION_OUTPUT, 0);
    auto outL = outs[0];
    auto outR = numOuts > 1 ? outs[1] : outs[0];

    auto midi2ptr = ((uint32_t*) (void*) aapmb) + 8;
    CMIDI2_UMP_SEQUENCE_FOREACH(midi2ptr, aapmb->length, ev) {
        auto ump = (cmidi2_ump *) ev;
        uint8_t paramGroup, paramChannel, paramKey{0}, paramExtra{0};
        uint16_t paramIndex;
        double paramValue;
        uint32_t intValue;
        bool relative{false};
        if (cmidi2_ump_get_message_type(ump) == CMIDI2_MESSAGE_TYPE_UTILITY &&
            cmidi2_ump_get_status_code(ump) == CMIDI2_UTILITY_STATUS_JR_TIMESTAMP) {
            uint32_t max = currentTicks + (uint32_t) (cmidi2_ump_get_jr_timestamp_timestamp(ump) / 31250.0 * context->sample_rate);
            auto numFrames = buffer->num_frames(buffer);
            max = max < numFrames ? max : numFrames;
            for (uint32_t i = currentTicks; i < max; i++) {
                ayumi_process(context->impl);
                ayumi_remove_dc(context->impl);
                outL[i] = (float) context->impl->left;
                outR[i] = (float) context->impl->right;
            }
            currentTicks = max;
            continue;
        } else if (readMidi2Parameter(&paramGroup, &paramChannel, &paramKey, &paramExtra, &paramIndex, &paramValue, ump)) {
            intValue = static_cast<int32_t>(paramValue);
        } else if (cmidi2_ump_get_message_type(ump) == CMIDI2_MESSAGE_TYPE_MIDI_2_CHANNEL) {
            switch (cmidi2_ump_get_status_code(ump)) {
                // enable this if it supports per-note parameters.
                case CMIDI2_STATUS_PER_NOTE_ACC:
                    paramKey = cmidi2_ump_get_midi2_pnacc_note(ump); // FIXME: implement it maybe?
                    break;
                case CMIDI2_STATUS_RELATIVE_NRPN:
                    relative = true; // FIXME: implement it maybe?
                    break;
                case CMIDI2_STATUS_NRPN:
                    break;
                default:
                    // FIXME: fully down-convert to MIDI1 and process it (sysex can be lengthier)
                    uint8_t midi1Bytes[16];
                    if (cmidi2_convert_single_ump_to_midi1(midi1Bytes, 16, ump) > 0)
                        ayumi_aap_process_midi_event(context, midi1Bytes);
                    continue;
            }
            paramGroup = cmidi2_ump_get_group(ump);
            paramChannel = cmidi2_ump_get_channel(ump);
            paramIndex = cmidi2_ump_get_midi2_nrpn_msb(ump) * 0x80 + cmidi2_ump_get_midi2_nrpn_lsb(ump);
            intValue = (uint32_t) aapParameterTransportUint32ToPlain(ayumi_parameter_min(paramIndex), ayumi_parameter_max(paramIndex), cmidi2_ump_get_midi2_nrpn_data(ump));
        } else {
            // FIXME: fully down-convert to MIDI1 and process it (sysex can be lengthier)
            uint8_t midi1Bytes[16];
            if (cmidi2_convert_single_ump_to_midi1(midi1Bytes, 16, ump) > 0)
                ayumi_aap_process_midi_event(context, midi1Bytes);
            continue;
        }

        // process parameter changes
        switch (paramIndex & 0xFF) {
            case CMIDI2_CC_BANK_SELECT: {
                auto mixer = intValue & 0xFF;
                auto tone_switch = mixer & 1;
                auto noise_switch = (mixer >> 1) & 1;
                auto env_switch = (mixer >> 2) & 1;
                context->mixer[paramChannel] = mixer << 5;
                ayumi_set_mixer(context->impl, paramChannel, tone_switch, noise_switch,
                                env_switch);
                context->state_parameter_outputs_pending.store(true, std::memory_order_release);
                break;
            }
            case CMIDI2_CC_PAN: {
                float pan = static_cast<float>(paramValue);
                context->pan = pan;
                ayumi_set_pan(context->impl, paramChannel, pan, 0);
                context->state_parameter_outputs_pending.store(true, std::memory_order_release);
                break;
            }
            case CMIDI2_CC_VOLUME: {
                auto volume = static_cast<int32_t>(paramValue);
                context->volume = volume;
                ayumi_set_volume(context->impl, paramChannel, volume);
                context->state_parameter_outputs_pending.store(true, std::memory_order_release);
                break;
            }
            case AYUMI_AAP_PARAM_ENVELOPE: {
                auto env = static_cast<int32_t>(paramValue) & 0xFFFF;
                context->envelope = env;
                ayumi_set_envelope(context->impl, context->envelope);
                context->state_parameter_outputs_pending.store(true, std::memory_order_release);
                break;
            }
            case AYUMI_AAP_MIDI_CC_ENVELOPE_SHAPE: {
                auto shape = static_cast<int32_t>(paramValue);
                context->envelope_shape = shape;
                ayumi_set_envelope_shape(context->impl, shape);
                context->state_parameter_outputs_pending.store(true, std::memory_order_release);
                break;
            }
            case AYUMI_AAP_MIDI_CC_ENVELOPE_SHAPE + 1:
                context->extra_enums = static_cast<int32_t>(paramValue);
                context->state_parameter_outputs_pending.store(true, std::memory_order_release);
                break;
        }
    }

    auto numFrames = buffer->num_frames(buffer);
    if (frameCount > numFrames) {
        aap::a_log_f(AAP_LOG_LEVEL_ERROR, AAP_APP_LOG_TAG, "frameCount passed at process() is bigger than aap_buffer_t num_frames().");
        numFrames = frameCount;
    }
    for (int32_t i = currentTicks; i < numFrames; i++) {
        ayumi_process(context->impl);
        ayumi_remove_dc(context->impl);
        outL[i] = (float) context->impl->left;
        outR[i] = (float) context->impl->right;
    }

#ifndef NDEBUG
    auto midi2Out = (AAPMidiBufferHeader*) buffer->get_event_buffer(buffer, AAP_PORT_DIRECTION_OUTPUT, 0);
    if (context->debug_bogus_midi2_out_length > 0 && midi2Out)
        midi2Out->length = context->debug_bogus_midi2_out_length;
#endif
}

void sample_plugin_deactivate(AndroidAudioPlugin *plugin) {
    auto context = (AyumiHandle*) plugin->plugin_specific;
    context->active = false;
}

aap_plugin_info_t sample_plugin_get_plugin_info(AndroidAudioPlugin *plugin) {
    auto* context = (AyumiHandle*) plugin->plugin_specific;
    auto* hostExt = (aap_host_plugin_info_extension_t*) context->host.get_extension(&context->host, AAP_PLUGIN_INFO_EXTENSION_URI);
    assert(hostExt != nullptr);
    aap_plugin_info_t ret = hostExt->get(hostExt, &context->host, context->plugin_id.c_str());
    return ret;
}

// State extension

size_t sample_plugin_get_state_size(aap_state_extension_t* ext, AndroidAudioPlugin* plugin) {
#ifndef NDEBUG
    // A finite delay in an explicitly unsafe debug control call makes MIDI
    // delivery during quiescence reproducible. No delay or property lookup in DSP.
    auto context = static_cast<AyumiHandle*>(plugin->plugin_specific);
    if (context->debug_control_delay_ms) usleep(context->debug_control_delay_ms * 1000);
#endif
    aap::a_log_f(AAP_LOG_LEVEL_INFO, AAP_APP_LOG_TAG, "get_state_size -> %zu", sizeof(AyumiState));
    return sizeof(AyumiState);
}

void sample_plugin_get_state(aap_state_extension_t* ext, AndroidAudioPlugin* plugin, aap_state_t* state) {
    auto context = (AyumiHandle*) plugin->plugin_specific;
    aap::a_log_f(AAP_LOG_LEVEL_INFO, AAP_APP_LOG_TAG, "get_state requested buffer=%zu", state ? state->data_size : 0);
    auto output = (AyumiState*) state->data;
    output->version = AYUMI_STATE_VERSION;
    for (int i = 0; i < 3; i++) {
        output->mixer[i] = context->mixer[i];
        output->note_on_state[i] = context->note_on_state[i] ? 1 : 0;
    }
    output->volume = context->volume;
    output->pan = context->pan;
    output->envelope = context->envelope;
    output->envelope_shape = context->envelope_shape;
    output->extra_enums = context->extra_enums;
    output->pitchbend = context->pitchbend;
    state->data_size = sizeof(AyumiState);
    aap::a_log_f(AAP_LOG_LEVEL_INFO, AAP_APP_LOG_TAG, "get_state wrote %zu bytes", state->data_size);
}

void sample_plugin_set_state(aap_state_extension_t* ext, AndroidAudioPlugin* plugin, aap_state_t* input) {
    aap::a_log_f(AAP_LOG_LEVEL_INFO, AAP_APP_LOG_TAG, "set_state size=%zu", input ? input->data_size : 0);
    if (!input || !input->data || input->data_size < sizeof(AyumiState))
        return;

    auto context = (AyumiHandle*) plugin->plugin_specific;
    auto state = (AyumiState*) input->data;
    if (state->version != AYUMI_STATE_VERSION)
        return;
    apply_ayumi_state(context, *state);
}

aap_state_extension_t state_extension{nullptr,
                                      sample_plugin_get_state_size,
                                      sample_plugin_get_state,
                                      sample_plugin_set_state,
};

// Preset support

typedef struct preset_t {
    // a persistent ID.
    // It should be usable forever across instancing if it is not a user preset.
    // It does not have to match the preset "index"; the index is just an index within the collection.
    // Unlike index, there can be skipped numbers.
    int32_t id{0};

    // preset name, might not be unique even within a plugin
    char name[AAP_PRESETS_EXTENSION_MAX_NAME_LENGTH];

    const void* data;
    int32_t data_size;
} preset_t;

static constexpr AyumiState preset_data[] {
    {AYUMI_STATE_VERSION, {1 << 5, 1 << 5, 1 << 5}, 14, 0.5f, 0x0040, 14, 0, 0, {0, 0, 0}},
    {AYUMI_STATE_VERSION, {2 << 5, 2 << 5, 2 << 5}, 10, 0.25f, 0x0200, 12, 2, 0, {0, 0, 0}},
    {AYUMI_STATE_VERSION, {3 << 5, 3 << 5, 3 << 5}, 6, 0.75f, 0x0800, 10, 4, 0, {0, 0, 0}},
};

preset_t presets[3] {
    {0, "preset1", &preset_data[0], sizeof(preset_data[0])},
    {1, "preset2", &preset_data[1], sizeof(preset_data[1])},
    {2, "preset3", &preset_data[2], sizeof(preset_data[2])}
};

int32_t sample_plugin_get_preset_count(aap_presets_extension_t* ext, AndroidAudioPlugin* /*plugin*/) {
    return sizeof(presets) / sizeof(preset_t);
}

void sample_plugin_get_preset(aap_presets_extension_t* ext, AndroidAudioPlugin* /*plugin*/, int32_t index, aap_preset_t* preset, aapxs_completion_callback, void*) {
    auto count = sample_plugin_get_preset_count(ext, nullptr);
    if (index < 0 || index >= count) {
        preset->id = -1;
        preset->name[0] = 0;
        return;
    }
    preset->id = presets[index].id;
    strncpy(preset->name, presets[index].name, AAP_PRESETS_EXTENSION_MAX_NAME_LENGTH);
}

void sample_plugin_set_preset_index(aap_presets_extension_t* ext, AndroidAudioPlugin* plugin, int32_t index) {
    if (index < 0 || index >= sample_plugin_get_preset_count(ext, plugin))
        return;
    auto& preset = presets[index];
    aap_state_t state{const_cast<void*>(preset.data), static_cast<size_t>(preset.data_size)};
    sample_plugin_set_state(&state_extension, plugin, &state);
    aap::a_log_f(AAP_LOG_LEVEL_INFO, AAP_APP_LOG_TAG, "Preset changed to %d", index);
}

aap_presets_extension_t presets_extension{nullptr,
                                          sample_plugin_get_preset_count,
                                          sample_plugin_get_preset,
                                          sample_plugin_set_preset_index};

int32_t sample_plugin_gui_create(aap_gui_extension_t* ext, AndroidAudioPlugin* plugin, const char* pluginId, int32_t instanceId, void* audioPluginView) {
    aap::a_log(AAP_LOG_LEVEL_INFO, AAP_APP_LOG_TAG, "GUI created");
    return 1;
}

int32_t sample_plugin_gui_show(aap_gui_extension_t* ext, AndroidAudioPlugin* plugin, int32_t guiInstanceId) {
    aap::a_log(AAP_LOG_LEVEL_INFO, AAP_APP_LOG_TAG, "GUI shown");
    return AAP_GUI_RESULT_OK;
}

void sample_plugin_gui_hide(aap_gui_extension_t* ext, AndroidAudioPlugin* plugin, int32_t guiInstanceId) {
    aap::a_log(AAP_LOG_LEVEL_INFO, AAP_APP_LOG_TAG, "GUI hidden");
}

int32_t sample_plugin_gui_resize(aap_gui_extension_t* ext, AndroidAudioPlugin* plugin, int32_t guiInstanceId, int32_t width, int32_t height) {
    aap::a_log(AAP_LOG_LEVEL_INFO, AAP_APP_LOG_TAG, "GUI resized");
    return AAP_GUI_RESULT_OK;
}

void sample_plugin_gui_destroy(aap_gui_extension_t* ext, AndroidAudioPlugin* plugin, int32_t guiInstanceId) {
    aap::a_log(AAP_LOG_LEVEL_INFO, AAP_APP_LOG_TAG, "GUI destroyed");
}

aap_gui_extension_t gui_extension{nullptr,
                                  sample_plugin_gui_create,
                                  sample_plugin_gui_show,
                                  sample_plugin_gui_hide,
                                  sample_plugin_gui_resize,
                                  sample_plugin_gui_destroy};

void* sample_plugin_get_extension(AndroidAudioPlugin* plugin, const char *uri) {
    if (strcmp(uri, AAP_STATE_EXTENSION_URI) == 0)
        return &state_extension;
    if (strcmp(uri, AAP_PRESETS_EXTENSION_URI) == 0)
        return &presets_extension;
    if (strcmp(uri, AAP_GUI_EXTENSION_URI) == 0)
        return &gui_extension;
    return nullptr;
}

AndroidAudioPlugin *sample_plugin_new(
        AndroidAudioPluginFactory *pluginFactory,
        const char *pluginUniqueId,
        AndroidAudioPluginHost *host) {

    auto handle = new AyumiHandle();
    handle->host = *host;
    handle->plugin_id = pluginUniqueId;
    handle->active = false;
    handle->impl = (struct ayumi*) calloc(sizeof(struct ayumi), 1);
    handle->envelope = 0x40;

    handle->midi_protocol = 2; // this is for testing MIDI2 in port.

    return new AndroidAudioPlugin{
            handle,
            sample_plugin_prepare,
            sample_plugin_activate,
            sample_plugin_process,
            sample_plugin_deactivate,
            sample_plugin_get_extension,
            sample_plugin_get_plugin_info
    };
}

AndroidAudioPluginFactory factory{sample_plugin_new, sample_plugin_delete};

extern "C" AndroidAudioPluginFactory *GetAndroidAudioPluginFactory() {
    return &factory;
}
