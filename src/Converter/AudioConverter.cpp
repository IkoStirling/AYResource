#include "AYResource/Converter/AudioConverter.h"
#include <AYAssetFormat/AssetFormat.h>
#include "AYResource/Converter/AudioDecoder.h"
#include "AYResource/Loader/AudioLoader.h"
#include <AYIO/File.h>
#include <AYIO/Directory.h>
#include <AYStorage/Guid.h>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>

namespace ayt::resource
{

AudioConverter::AudioConverter() = default;

AudioConverter::AudioConverter(const std::string& sourcePath)
    : sourcePath(sourcePath) {}

void AudioConverter::setSourcePath(const std::string& path) {
    sourcePath = path;
}

void AudioConverter::setOutputDir(const std::string& dir) {
    outputDir = dir;
}

static bool writeFile(const std::string& path, const void* data, size_t size) {
    return ayt::io::File::atomicWrite(path, data, size);
}

static std::string getFileName(const std::string& path) {
    size_t pos = path.find_last_of("/\\");
    if (pos == std::string::npos) {
        return path;
    }
    return path.substr(pos + 1);
}

static std::string getBaseName(const std::string& path) {
    std::string fileName = getFileName(path);
    size_t dotPos = fileName.find_last_of('.');
    if (dotPos == std::string::npos) {
        return fileName;
    }
    return fileName.substr(0, dotPos);
}

namespace {

bool supportedDepth(UInt32 bits) {
    return bits == 8 || bits == 16 || bits == 24 || bits == 32;
}

double readSample(const UInt8* src, UInt32 bits) {
    if (bits == 8) return (static_cast<int>(src[0]) - 128) / 128.0;
    UInt32 word = 0;
    for (UInt32 i = 0; i < bits / 8; ++i) {
        word |= UInt32{src[i]} << (i * 8);
    }
    if (bits == 32) {
        const float value = std::bit_cast<float>(word);
        return std::isfinite(value) ? value : 0.0;
    }
    const Int32 sign = Int32{1} << (bits - 1);
    const Int32 sample = (static_cast<Int32>(word) ^ sign) - sign;
    return static_cast<double>(sample) / sign;
}

void writeSample(UInt8* dst, UInt32 bits, double value) {
    UInt32 word = 0;
    if (bits == 32) {
        word = std::bit_cast<UInt32>(static_cast<float>(value));
    } else {
        const Int32 scale = Int32{1} << (bits - 1);
        const auto rounded = std::llround(std::clamp(value, -1.0, 1.0) * scale);
        const auto sample = (std::min)(rounded, static_cast<long long>(scale - 1));
        word = static_cast<UInt32>(bits == 8 ? sample + scale : sample);
    }
    for (UInt32 i = 0; i < bits / 8; ++i) {
        dst[i] = static_cast<UInt8>(word >> (i * 8));
    }
}

bool convertPcm(PcmBuffer& pcm, UInt32 rate, UInt32 channels, UInt32 bits) {
    constexpr auto maxBytes = (std::numeric_limits<UInt32>::max)();
    if (pcm.sampleRate == 0 || pcm.channels == 0 || pcm.channels > 2 ||
        !supportedDepth(pcm.bitsPerSample) || pcm.bytes.empty() || pcm.bytes.size() > maxBytes) {
        return false;
    }

    const size_t sourceSampleBytes = pcm.bitsPerSample / 8;
    const size_t sourceFrameBytes = pcm.channels * sourceSampleBytes;
    if (pcm.bytes.size() % sourceFrameBytes != 0 ||
        pcm.frameCount != pcm.bytes.size() / sourceFrameBytes) {
        return false;
    }

    if (rate == 0) rate = pcm.sampleRate;
    if (channels == 0) channels = pcm.channels;
    if (bits == 0) bits = pcm.bitsPerSample;
    if (channels > 2 || !supportedDepth(bits)) return false;
    if (rate == pcm.sampleRate && channels == pcm.channels && bits == pcm.bitsPerSample) {
        return true;
    }

    const UInt64 frames = (pcm.frameCount * rate + pcm.sampleRate / 2) / pcm.sampleRate;
    const size_t sampleBytes = bits / 8;
    const size_t frameBytes = channels * sampleBytes;
    if (frames == 0 || frames > maxBytes / frameBytes || frames > pcm.bytes.max_size() / frameBytes) {
        return false;
    }

    PcmBuffer converted;
    if (pcm.bitsPerSample == 16 && bits == 16 && channels == pcm.channels) {
        if (!resamplePcmS16(pcm, rate, converted)) return false;
        pcm = std::move(converted);
        return true;
    }

    converted.sampleRate = rate;
    converted.channels = static_cast<UInt16>(channels);
    converted.bitsPerSample = static_cast<UInt16>(bits);
    converted.frameCount = frames;
    converted.bytes.resize(static_cast<size_t>(frames) * frameBytes);
    const auto sampleAt = [&](UInt64 frame, UInt32 channel) {
        const auto* src = pcm.bytes.data() + frame * sourceFrameBytes;
        if (channels == 1 && pcm.channels == 2) {
            return (readSample(src, pcm.bitsPerSample) +
                    readSample(src + sourceSampleBytes, pcm.bitsPerSample)) * 0.5;
        }
        const auto index = pcm.channels == 1 ? 0 : channel;
        return readSample(src + index * sourceSampleBytes, pcm.bitsPerSample);
    };
    for (UInt64 frame = 0; frame < frames; ++frame) {
        const UInt64 position = frame * pcm.sampleRate;
        const UInt64 first = (std::min)(position / rate, pcm.frameCount - 1);
        const UInt64 next = (std::min)(first + 1, pcm.frameCount - 1);
        const double alpha = static_cast<double>(position % rate) / rate;
        auto* dst = converted.bytes.data() + frame * frameBytes;
        for (UInt32 channel = 0; channel < channels; ++channel) {
            const double value = std::lerp(sampleAt(first, channel), sampleAt(next, channel), alpha);
            writeSample(dst + channel * sampleBytes, bits, value);
        }
    }
    pcm = std::move(converted);
    return true;
}

} // namespace

ConversionResult AudioConverter::convert() {
    ConversionResult result;

    if (!isValid()) {
        return result;
    }

    PcmBuffer pcm;
    if (!decodeAudioFile(sourcePath, pcm) ||
        !convertPcm(pcm, outputSampleRate, outputChannels, outputBitsPerSample)) {
        return result;
    }

    Audio audio;
    audio.setName(getBaseName(sourcePath));
    audio.setFormat(pcm.sampleRate, pcm.channels, pcm.bitsPerSample, pcm.frameCount);
    audio.setData(std::move(pcm.bytes));
    audio.setLoaded(true);

    lastGuid = ayt::storage::Guid::computeFromData(audio.getDataBytes(), audio.getDataBytesSize());
    audio.setGuid(lastGuid);

    std::vector<UInt8> binaryData;
    if (!audio.saveToBinary(binaryData)) {
        return result;
    }

    std::string baseName = getBaseName(sourcePath);
    std::string outputFileName = ayt::asset_format::appendSuffix(
        baseName, ayt::asset_format::Id::Audio);
    std::string virtualPath = "audio/" + outputFileName;

    if (!outputDir.empty()) {
        std::string fullPath = outputDir + "/" + virtualPath;
        const std::string audioDir = outputDir + "/audio";
        (void)ayt::io::createDirectory(audioDir);
        if (!writeFile(fullPath, binaryData.data(), binaryData.size())) {
            return result;
        }
    }

    ConversionResult::ConvertedResource res;
    res.guid = lastGuid;
    res.path = virtualPath;
    res.type = "Audio";
    res.size = static_cast<uint64_t>(binaryData.size());
    result.resources.push_back(res);

    return result;
}

std::vector<ConversionResult::ConvertedResource> AudioConverter::convertAll(
    const std::vector<AudioData>& audios,
    const std::string& baseName
) {
    std::vector<ConversionResult::ConvertedResource> results;

    for (size_t i = 0; i < audios.size(); i++) {
        const auto& audioData = audios[i];
        std::string name = audioData.name.empty()
            ? ayt::asset_format::appendSuffix(
                  baseName + "_" + std::to_string(i), ayt::asset_format::Id::Audio)
            : ayt::asset_format::appendSuffix(
                  baseName + "_" + audioData.name, ayt::asset_format::Id::Audio);

        std::string virtualPath = "audio/" + name;

        if (audioData.sampleRate <= 0 || audioData.channels <= 0 || audioData.channels > 2 ||
            !supportedDepth(static_cast<UInt32>(audioData.bitsPerSample))) {
            continue;
        }
        const auto sourceFrameBytes = static_cast<size_t>(audioData.channels * (audioData.bitsPerSample / 8));
        PcmBuffer pcm{audioData.audioData, static_cast<UInt32>(audioData.sampleRate),
                      static_cast<UInt16>(audioData.channels), static_cast<UInt16>(audioData.bitsPerSample),
                      audioData.audioData.size() / sourceFrameBytes};
        if (!convertPcm(pcm, outputSampleRate, outputChannels, outputBitsPerSample)) {
            continue;
        }

        Audio audio;
        audio.setName(name);
        audio.setFormat(pcm.sampleRate, pcm.channels, pcm.bitsPerSample, pcm.frameCount);
        audio.setData(std::move(pcm.bytes));
        audio.setLoaded(true);

        lastGuid = ayt::storage::Guid::computeFromData(audio.getDataBytes(), audio.getDataBytesSize());
        audio.setGuid(lastGuid);

        std::vector<UInt8> binaryData;
        if (!audio.saveToBinary(binaryData)) {
            continue;
        }

        if (!outputDir.empty()) {
            std::string fullPath = outputDir + "/" + virtualPath;
            (void)ayt::io::createDirectory(outputDir + "/audio");
            if (!writeFile(fullPath, binaryData.data(), binaryData.size())) {
                continue;
            }
        }

        ConversionResult::ConvertedResource res;
        res.guid = lastGuid;
        res.path = virtualPath;
        res.type = "Audio";
        res.size = static_cast<uint64_t>(binaryData.size());
        results.push_back(res);
    }

    return results;
}

} // namespace ayt::resource
