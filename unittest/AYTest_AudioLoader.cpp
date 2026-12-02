#include "AYResource.h"
#include "AYResource/assetsDefs/IAudio.h"
#include "AYResource/assetsImpl/Audio.h"
#include "AYResource/Loader/AudioLoader.h"
#include "AYTest.h"
#include <fstream>
#include <cstdio>
#include <limits>

using namespace ayt::resource;

static bool fileExists(const std::string& path) {
    std::ifstream f(path);
    return f.is_open();
}

TEST_SUITE(AudioLoaderTests)

    TEST_CASE(AudioDurationUsesFrameCountForAllChannelLayouts) {
        constexpr UInt32 sampleRate = 48000;
        constexpr UInt64 frames = 60000;
        for (const UInt32 channels : {1u, 2u, 6u}) {
            Audio audio;
            audio.setFormat(sampleRate, channels, 16, frames);
            audio.setData(std::vector<UInt8>(frames * channels * sizeof(Int16)));
            std::vector<UInt8> encoded;
            CHECK(audio.saveToBinary(encoded));
            AudioLoader loader;
            const auto resource = std::dynamic_pointer_cast<IAudio>(
                loader.loadFromBinary(encoded.data(), encoded.size()));
            CHECK(resource != nullptr);
            if (resource) {
                CHECK(resource->getSampleCount() == frames);
                CHECK(resource->getDuration() == 1.25f);
            }
        }
    }

    TEST_CASE(CreateSilence) {
        Audio audio;
        audio.createSilence(44100);

        CHECK(audio.getSampleRate() == 44100);
        CHECK(audio.getChannels() == 1);
        CHECK(audio.getBitsPerSample() == 16);
        CHECK(audio.getSampleCount() == 44100);
        CHECK(audio.getDataSize() > 0);
        CHECK(audio.isLoaded() == true);
    }

    TEST_CASE(CreateSineWave) {
        Audio audio;
        audio.createSineWave(440.0f, 1.0f);

        CHECK(audio.getSampleRate() == 44100);
        CHECK(audio.getChannels() == 1);
        CHECK(audio.getBitsPerSample() == 16);
        CHECK(audio.getSampleCount() == 44100);
        CHECK(audio.getDataSize() > 0);
    }

    TEST_CASE(CreateFractionalSineWave) {
        Audio audio;
        for (const float duration : {0.5f, 1.25f}) {
            audio.createSineWave(440.0f, duration);
            CHECK(audio.isLoaded());
            CHECK(audio.getSampleCount() == static_cast<UInt64>(44100 * duration));
            CHECK(audio.getDataSize() == audio.getSampleCount() * sizeof(Int16));

            std::vector<UInt8> encoded;
            CHECK(audio.saveToBinary(encoded));
            Audio loaded;
            CHECK(loaded.loadFromBinary(encoded.data(), encoded.size()));
            CHECK(loaded.getDataSize() == audio.getDataSize());
        }
        audio.createSineWave(440.0f, (std::numeric_limits<float>::infinity)());
        CHECK_FALSE(audio.isLoaded());
        CHECK(audio.getSampleCount() == 0u);
        CHECK(audio.getDataSize() == 0u);
    }

    TEST_CASE(SaveAndLoadBinary) {
        Audio original;
        original.createSilence(22050);
        original._name = "TestAudio";

        // 保存到二进制
        std::vector<UInt8> binaryData;
        CHECK(original.saveToBinary(binaryData) == true);
        CHECK(binaryData.empty() == false);

        // 从二进制加载
        Audio loaded;
        CHECK(loaded.loadFromBinary(binaryData.data(), binaryData.size()) == true);

        CHECK(loaded.getSampleRate() == original.getSampleRate());
        CHECK(loaded.getChannels() == original.getChannels());
        CHECK(loaded.getBitsPerSample() == original.getBitsPerSample());
        CHECK(loaded.getSampleCount() == original.getSampleCount());
        CHECK(loaded.getDataSize() == original.getDataSize());
    }

    TEST_CASE(LoadNonExistentFile) {
        Audio audio;
        CHECK(audio.load("nonexistent.ayaudio") == false);
        CHECK(audio.isLoaded() == false);
    }

    TEST_CASE(CanLoad) {
        AudioLoader loader;
        CHECK(loader.canLoad("sound.ayaudio") == true);
        CHECK(loader.canLoad("path/to/audio.ayaudio") == true);
        CHECK(loader.canLoad("test.aymesh") == false);
        CHECK(loader.canLoad("test.ayaudioabc") == false);
    }

    TEST_CASE(GetResourceType) {
        AudioLoader loader;
        CHECK(strcmp(loader.getResourceType(), "Audio") == 0);
    }

    TEST_CASE(LoadFromBinary) {
        Audio original;
        original.createSilence(22050);

        std::vector<UInt8> binaryData;
        original.saveToBinary(binaryData);

        AudioLoader loader;
        auto resource = loader.loadFromBinary(binaryData.data(), binaryData.size());
        CHECK(resource != nullptr);

        auto audio = std::dynamic_pointer_cast<Audio>(resource);
        CHECK(audio != nullptr);
        CHECK(audio->getSampleCount() == original.getSampleCount());
    }

TEST_SUITE_END
