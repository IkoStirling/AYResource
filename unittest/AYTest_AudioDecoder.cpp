#include "AYResource/Converter/AudioDecoder.h"
#include "AYResource/Converter/AudioConverter.h"
#include "AYResource/Loader/AudioLoader.h"
#include "AYResource/assetsImpl/Audio.h"
#include "AYResource/IConverter.h"
#include "AYResource/ImportJob.h"
#include "AYResource/ResourceRegistry.h"
#include "AYTest.h"
#include "AYTestFixtures.h"
#include "../src/ImportNativePath.h"

#include <AYIO/File.h>
#include <AYIO/Directory.h>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

using namespace ayt::resource;

namespace {

std::string testDir()
{
    const char* env = std::getenv("AY_TEST_TMPDIR");
    if (env && env[0] != '\0') {
        return std::string(env) + "/audio_decoder";
    }
    return "audio_decoder_tmp";
}

bool ensureDir(const std::string& dir)
{
    return ayt::io::createDirectory(dir) || ayt::io::directoryExists(dir);
}

bool writeBytes(const std::string& path, const void* data, size_t n)
{
    return ayt::io::File::atomicWrite(path, data, n);
}

// Minimal mono 16-bit PCM WAV (440Hz-ish silence-ish square pulse), 100 frames.
std::vector<uint8_t> makeTinyWav(uint32_t sampleRate, uint16_t channels, uint32_t frames)
{
    const uint16_t bits = 16;
    const uint32_t dataBytes = frames * channels * (bits / 8);
    std::vector<uint8_t> pcm(dataBytes, 0);
    for (uint32_t i = 0; i < frames; ++i) {
        const int16_t s = (i & 8) ? 8000 : -8000;
        for (uint16_t c = 0; c < channels; ++c) {
            const size_t off = (static_cast<size_t>(i) * channels + c) * 2;
            pcm[off] = static_cast<uint8_t>(s & 0xff);
            pcm[off + 1] = static_cast<uint8_t>((s >> 8) & 0xff);
        }
    }

    struct H {
        char riff[4] = {'R', 'I', 'F', 'F'};
        uint32_t fileSize = 0;
        char wave[4] = {'W', 'A', 'V', 'E'};
        char fmt_[4] = {'f', 'm', 't', ' '};
        uint32_t fmtSize = 16;
        uint16_t audioFormat = 1;
        uint16_t numChannels = 0;
        uint32_t sampleRate = 0;
        uint32_t byteRate = 0;
        uint16_t blockAlign = 0;
        uint16_t bitsPerSample = 16;
        char data[4] = {'d', 'a', 't', 'a'};
        uint32_t dataSize = 0;
    } h;
    h.numChannels = channels;
    h.sampleRate = sampleRate;
    h.blockAlign = static_cast<uint16_t>(channels * (bits / 8));
    h.byteRate = sampleRate * h.blockAlign;
    h.dataSize = dataBytes;
    h.fileSize = 36 + dataBytes;

    std::vector<uint8_t> out(sizeof(H) + dataBytes);
    std::memcpy(out.data(), &h, sizeof(H));
    std::memcpy(out.data() + sizeof(H), pcm.data(), dataBytes);
    return out;
}

} // namespace

TEST_SUITE(AudioDecoderTests)

    TEST_CASE(ConverterKeepsSourceRateAndTransformsRequestedChannelsAndDepth) {
        ayt::test::ScratchDirectory scratch("audio-converter-options");
        const std::string root = scratch.path().string();
        const std::string path = root + "/clip.wav";
        const auto wave = makeTinyWav(24000, 1, 24000);
        CHECK(writeBytes(path, wave.data(), wave.size()));
        AudioConverter converter(path);
        converter.setOutputDir(root);
        converter.setOutputSampleRate(0);
        converter.setOutputChannels(2);
        converter.setOutputBitsPerSample(8);
        const auto converted = converter.convert();
        CHECK(converted.resources.size() == 1);
        if (converted.resources.size() != 1) return;
        Audio audio;
        CHECK(audio.load(root + "/" + converted.resources[0].path));
        CHECK(audio.getSampleRate() == 24000);
        CHECK(audio.getChannels() == 2);
        CHECK(audio.getBitsPerSample() == 8);
        CHECK(audio.getDuration() == 1.0f);
        CHECK(audio.getDataBytesSize() == 48000);
        if (audio.getDataBytesSize() < 18) return;
        const UInt8* pcm = audio.getDataBytes();
        CHECK(pcm[0] == 97 && pcm[1] == 97);
        CHECK(pcm[16] == 159 && pcm[17] == 159);

        converter.setOutputChannels(3);
        CHECK(converter.convert().resources.empty());
        CHECK(audio.load(root + "/" + converted.resources[0].path));
        CHECK(audio.getBitsPerSample() == 8);
    }

    TEST_CASE(BatchConverterResamplesFramesAndRejectsPartialSourceFrames) {
        ayt::test::ScratchDirectory scratch("audio-converter-batch");
        const std::string root = scratch.path().string();
        AudioData clip;
        clip.sampleRate = 24000;
        clip.channels = 1;
        clip.bitsPerSample = 16;
        const auto wave = makeTinyWav(24000, 1, 24000);
        clip.audioData.assign(wave.begin() + 44, wave.end());
        AudioConverter converter;
        converter.setOutputDir(root);
        converter.setOutputSampleRate(48000);
        const auto converted = converter.convertAll({clip}, "batch");
        CHECK(converted.size() == 1);
        if (converted.size() != 1) return;
        Audio audio;
        CHECK(audio.load(root + "/" + converted[0].path));
        CHECK(audio.getSampleRate() == 48000);
        CHECK(audio.getDuration() == 1.0f);
        CHECK(audio.getDataBytesSize() == 96000);
        clip.audioData.pop_back();
        CHECK(converter.convertAll({clip}, "incomplete").empty());
    }

#if defined(_WIN32)
    TEST_CASE(AudioConverterWritesToDeepOutput) {
        ayt::test::ScratchDirectory scratch("audio-converter-deep-output");
        const auto source = (scratch.path() / "tone.wav").string();
        const auto wave = makeTinyWav(16000, 1, 32);
        CHECK(writeBytes(source, wave.data(), wave.size()));

        const auto output = scratch.path() / std::string(120, 'a') / std::string(120, 'b');
        const auto outputDir = output.generic_string();
        CHECK(outputDir.size() > 260);
        AudioConverter converter(source);
        converter.setOutputDir(outputDir);

        const auto single = converter.convert();
        CHECK(single.resources.size() == 1);
        CHECK(ayt::io::File::existsUtf8(outputDir + "/audio/tone.aud"));

        AudioData clip;
        clip.sampleRate = 16000;
        clip.channels = 1;
        clip.bitsPerSample = 16;
        clip.audioData.assign(wave.begin() + 44, wave.end());
        const auto batch = converter.convertAll({clip}, "batch");
        CHECK(batch.size() == 1);
        CHECK(ayt::io::File::existsUtf8(outputDir + "/audio/batch_0.aud"));

        std::error_code cleanupError;
        std::filesystem::remove_all(detail::importNativePath(output), cleanupError);
        CHECK(!cleanupError);
    }
#endif

    TEST_CASE(LooseWavRegistryAcceptsCaseVariantsOnlyWhenEnabled) {
        ayt::test::ScratchDirectory scratch("audio-extension-case");
        const auto wav = makeTinyWav(16000, 1, 32);
        for (const char* filename : {"take.wav", "take.WAV", "take.Wav"}) {
            const auto path = (scratch.path() / filename).string();
            CHECK(writeBytes(path, wav.data(), wav.size()));
            const auto resource = ResourceRegistry::loadByPath(path);
#if defined(AY_AUDIO_LOOSE_FORMATS)
            const auto audio = std::dynamic_pointer_cast<IAudio>(resource);
            CHECK(audio && audio->getSampleCount() == 32);
#else
            CHECK(resource == nullptr);
#endif
        }
    }

    TEST_CASE(CachedWavImportsPreserveTheCookedResourceGuid) {
        ayt::test::ScratchDirectory scratch("wavcache");
        const auto source = (scratch.path() / "tone.wav").string();
        const auto wav = makeTinyWav(48000, 2, 64);
        const bool wrote = writeBytes(source, wav.data(), wav.size());
        CHECK(wrote);
        if (!wrote) return;

        ImportOptions options;
        options.sourcePath = source;
        options.outputDir = (scratch.path() / "out").string();
        options.requireCharacterAssets = false;
        options.force = true;
        const auto fresh = importAsset(options);
        CHECK(fresh.ok && fresh.conversion.resources.size() == 1);
        if (!fresh.ok || fresh.conversion.resources.size() != 1) return;
        const auto& converted = fresh.conversion.resources.front();
        const auto audioPath = (scratch.path() / "out" / converted.path).string();
        const auto clip = std::dynamic_pointer_cast<Audio>(AudioLoader{}.load(audioPath));
        CHECK(clip && !converted.guid.isZero() && clip->getGuid() == converted.guid);

        options.force = false;
        const auto cached = importAsset(options);
        CHECK(cached.ok && cached.usedCache && cached.conversion.resources.size() == 1);
        if (cached.conversion.resources.size() == 1) {
            CHECK(cached.conversion.resources.front().guid == converted.guid);
        }

        auto metadata = nlohmann::json::parse(ayt::io::File::readAllText(fresh.depSidecarPath));
        metadata.at("resources").at(0).erase("guid");
        const auto legacy = metadata.dump();
        CHECK(ConversionResult::fromJson(legacy).resources.size() == 1);
        const bool rewrote = ayt::io::File::writeAllText(fresh.depSidecarPath, legacy);
        CHECK(rewrote);
        if (!rewrote) return;

        const auto rebuilt = importAsset(options);
        CHECK(rebuilt.ok && !rebuilt.usedCache && rebuilt.conversion.resources.size() == 1);
        if (rebuilt.conversion.resources.size() == 1) {
            CHECK(rebuilt.conversion.resources.front().guid == converted.guid);
        }
        const auto recached = importAsset(options);
        CHECK(recached.ok && recached.usedCache && recached.conversion.resources.size() == 1);
        if (recached.conversion.resources.size() == 1) {
            CHECK(recached.conversion.resources.front().guid == converted.guid);
        }
    }

    TEST_CASE(ExtensionHelpers) {
        CHECK(audioFileExtension("a.WAV") == "wav");
        CHECK(isLooseAudioExtension("mp3"));
        CHECK(isLooseAudioExtension("ogg"));
        CHECK(isCookedAudioExtension("ayaudio"));
        CHECK(isCookedAudioExtension("aud"));
        CHECK(!isLooseAudioExtension("ayaudio"));
    }

    TEST_CASE(DecodeTinyWav) {
        const std::string dir = testDir();
        CHECK(ensureDir(dir));
        const std::string wavPath = dir + "/tone.wav";
        const auto wav = makeTinyWav(22050, 1, 100);
        CHECK(writeBytes(wavPath, wav.data(), wav.size()));

        PcmBuffer pcm;
        CHECK(decodeAudioFile(wavPath, pcm));
        CHECK(!pcm.empty());
        CHECK(pcm.sampleRate == 22050);
        CHECK(pcm.channels == 1);
        CHECK(pcm.bitsPerSample == 16);
        CHECK(pcm.frameCount == 100);
        CHECK(pcm.bytes.size() == 200);
    }

    TEST_CASE(CookWavToAyaudioRoundtrip) {
        const std::string dir = testDir();
        CHECK(ensureDir(dir));
        const std::string wavPath = dir + "/cook_src.wav";
        const auto wav = makeTinyWav(44100, 2, 64);
        CHECK(writeBytes(wavPath, wav.data(), wav.size()));

        AudioConverter conv(wavPath);
        conv.setOutputDir(dir);
        const ConversionResult r = conv.convert();
        CHECK(r.resources.size() == 1);
        CHECK(r.resources[0].type == std::string("Audio"));

        const std::string cooked = dir + "/audio/cook_src.aud";
        CHECK(ayt::io::File::exists(cooked));

        AudioLoader loader;
        CHECK(loader.canLoad(cooked));
        auto res = loader.load(cooked);
        CHECK(res != nullptr);
        auto* audio = dynamic_cast<Audio*>(res.get());
        CHECK(audio != nullptr);
        CHECK(audio->getSampleRate() == kEngineAudioSampleRate);
        CHECK(audio->getChannels() == 2);
        CHECK(audio->getBitsPerSample() == 16);
        const UInt64 expectedFrames =
            (64u * kEngineAudioSampleRate + 44100u / 2u) / 44100u;
        CHECK(audio->getSampleCount() == expectedFrames);
        CHECK(audio->getDataSize() == expectedFrames * 2 * 2);
    }

    TEST_CASE(IConverterCreateForLooseAudio) {
        auto c = IConverter::create("x.wav");
        CHECK(c != nullptr);
        CHECK(std::string(c->getSourceType()) == "Audio");
        c = IConverter::create("y.MP3");
        CHECK(c != nullptr);
        c = IConverter::create("z.ogg");
        CHECK(c != nullptr);
    }

    TEST_CASE(DecodeRejectsGarbage) {
        const std::string dir = testDir();
        CHECK(ensureDir(dir));
        const std::string badMp3 = dir + "/bad.mp3";
        const std::string badOgg = dir + "/bad.ogg";
        const char junk[] = "not an audio file!!!!";
        CHECK(writeBytes(badMp3, junk, sizeof(junk) - 1));
        CHECK(writeBytes(badOgg, junk, sizeof(junk) - 1));

        PcmBuffer pcm;
        CHECK(!decodeAudioFile(badMp3, pcm));
        CHECK(pcm.empty());
        CHECK(!decodeAudioFile(badOgg, pcm));
        CHECK(pcm.empty());
    }

#if defined(AY_AUDIO_LOOSE_FORMATS)
    TEST_CASE(LooseLoaderLoadsWav) {
        const std::string dir = testDir();
        CHECK(ensureDir(dir));
        const std::string wavPath = dir + "/loose.wav";
        const auto wav = makeTinyWav(16000, 1, 32);
        CHECK(writeBytes(wavPath, wav.data(), wav.size()));

        AudioLoader loader;
        CHECK(loader.canLoad(wavPath));
        auto res = loader.load(wavPath);
        CHECK(res != nullptr);
        auto* audio = dynamic_cast<Audio*>(res.get());
        CHECK(audio != nullptr);
        CHECK(audio->getSampleRate() == 16000);
        CHECK(audio->getSampleCount() == 32);
        CHECK(audio->isLoaded());
    }
#endif

TEST_SUITE_END
