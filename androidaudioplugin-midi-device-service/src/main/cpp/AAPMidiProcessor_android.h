
#ifndef AAP_MIDI_DEVICE_SERVICE_AAPMIDIPROCESSOR_ANDROID_H
#define AAP_MIDI_DEVICE_SERVICE_AAPMIDIPROCESSOR_ANDROID_H

#include <thread> // NDK has no jthread...
#include <android/sharedmem.h>
#include <oboe/Oboe.h>
#include "AAPMidiProcessor.h"
#include <aap/core/host/android/audio-plugin-host-android.h>
#include <aap/core/local_logging.h>

namespace aap::midi {

class AAPMidiProcessorAndroidPAL : public AAPMidiProcessorPAL {
public:
    virtual ~AAPMidiProcessorAndroidPAL() {}

    virtual void setBufferCapacityInFrames(int32_t size) = 0;
    virtual void setFramesPerDataCallback(int32_t size) = 0;
};

class AAPMidiProcessorAndroidStubPAL : public AAPMidiProcessorAndroidPAL {
    AAPMidiProcessor *owner;
    bool alive{true};
    void* audioData;

    std::unique_ptr<std::thread> callback_thread{nullptr};
    void runStreamingLoop() {
        while (alive) {
            sleep(1);
            owner->processAudioIO(audioData, 1024);
        }
    }

public:
    AAPMidiProcessorAndroidStubPAL(AAPMidiProcessor *owner)
        : AAPMidiProcessorAndroidPAL(), owner(owner) {
        audioData = calloc(sizeof(float), 1024 * 2);
    }

    ~AAPMidiProcessorAndroidStubPAL() {
        if (audioData)
            free(audioData);
    }

    int32_t setupStream() override { return 0; }
    int32_t startStreaming() override {
        if (callback_thread) {
            AAP_ASSERT_FALSE;
            return -1;
        }
        callback_thread = std::make_unique<std::thread>(static_cast<void(AAPMidiProcessorAndroidStubPAL::*)()>(&AAPMidiProcessorAndroidStubPAL::runStreamingLoop), this);
        return 0;
    }
    int32_t stopStreaming() override {
        if (!callback_thread) {
            AAP_ASSERT_FALSE;
            return -1;
        }
        alive = false;
        callback_thread->join();
        return 0;
    }

    inline void setBufferCapacityInFrames(int32_t size) override {}
    inline void setFramesPerDataCallback(int32_t size) override {}
    void midiInputReceived(uint8_t* bytes, size_t offset, size_t length, int64_t timestampInNanoseconds) override {
        for (size_t i = offset; i < offset + length; i++)
            aap::aprintf("  %x", bytes[i]);
    }
};

class AAPMidiProcessorOboePAL : public oboe::AudioStreamCallback, public AAPMidiProcessorAndroidPAL {
    AAPMidiProcessor *owner;
    oboe::AudioStreamBuilder builder{};
    std::unique_ptr<oboe::StabilizedCallback> callback{};
    std::shared_ptr<oboe::AudioStream> stream{};

public:
    AAPMidiProcessorOboePAL(AAPMidiProcessor *owner) : owner(owner) {
        callback = std::make_unique<oboe::StabilizedCallback>(this);
    }

    oboe::DataCallbackResult
    onAudioReady(oboe::AudioStream *audioStream, void *audioData, int32_t numFrames) override;

    int32_t setupStream() override;
    int32_t startStreaming() override;
    int32_t stopStreaming() override;

    inline void setBufferCapacityInFrames(int32_t size) override { builder.setBufferCapacityInFrames(size); }
    inline void setFramesPerDataCallback(int32_t size) override { builder.setFramesPerDataCallback(size); }
};

class AAPMidiProcessorAndroid : public AAPMidiProcessor {
    std::unique_ptr<AAPMidiProcessorAndroidPAL> androidPAL;
protected:
    AAPMidiProcessorAndroidPAL* pal() { return androidPAL.get(); }
public:
    AAPMidiProcessorAndroid(AudioDriverType audioDriverType = AAP_MIDI_PROCESSOR_AUDIO_DRIVER_TYPE_OBOE)
        : androidPAL(audioDriverType == AAP_MIDI_PROCESSOR_AUDIO_DRIVER_TYPE_STUB ? (std::unique_ptr<AAPMidiProcessorAndroidPAL>)
            std::make_unique<AAPMidiProcessorAndroidStubPAL>(this) :
            std::make_unique<AAPMidiProcessorOboePAL>(this)) {}

    void initialize(aap::PluginClientConnectionList* connections,
                           int32_t sampleRate, int32_t oboeBurstFrameSize, int32_t channelCount,
                           int32_t aapFrameSize, int32_t midiBufferSize, int32_t midiTransport) {
        if (!connections) {
            AAP_ASSERT_FALSE;
            return;
        }
        androidPAL->setBufferCapacityInFrames(oboeBurstFrameSize);
        AAPMidiProcessor::initialize(connections, sampleRate, channelCount, aapFrameSize, midiBufferSize, midiTransport);
    }
};

}

#endif //AAP_MIDI_DEVICE_SERVICE_AAPMIDIPROCESSOR_ANDROID_H
