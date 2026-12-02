#pragma once
#include "AYResource/IConverter.h"
#include "AYResource/assetsImpl/Audio.h"
#include "AYResource/IntermediateAsset.h"
#include "AYResource/Converter/AudioDecoder.h"
#include <memory>
#include <string>
#include <vector>

namespace ayt::resource
{

// ===== AudioConverter — 音频格式转换器 =====
// Cook WAV/MP3/OGG → .ayaudio (PCM). Decode via AudioDecoder (design §4.2.1).
class AudioConverter : public IConverter {
public:
    AudioConverter();
    explicit AudioConverter(const std::string& sourcePath);
    virtual ~AudioConverter() = default;

    // ===== IConverter =====
    void setSourcePath(const std::string& path) override;
    void setOutputDir(const std::string& dir) override;
    const std::string& getSourcePath() const { return sourcePath; }

    ConversionResult convert() override;
    const char* getSourceType() const override { return "Audio"; }

    bool isValid() const override { return !sourcePath.empty(); }

    // ===== 加载选项 =====
    void setLoadOption(IConverter::LoadOption option) override { loadOption = option; }
    IConverter::LoadOption getLoadOption() const { return loadOption; }

    // Zero keeps the decoded rate, mono/stereo layout, or sample depth.
    // File decoders normalize depth to 16 bits first. Batch input accepts
    // unsigned PCM8, signed PCM16/24, or float32 using the cooked convention.
    void setOutputSampleRate(UInt32 sampleRate) { outputSampleRate = sampleRate; }
    UInt32 getOutputSampleRate() const { return outputSampleRate; }

    void setOutputChannels(UInt32 channels) { outputChannels = channels; }
    UInt32 getOutputChannels() const { return outputChannels; }

    void setOutputBitsPerSample(UInt32 bits) { outputBitsPerSample = bits; }
    UInt32 getOutputBitsPerSample() const { return outputBitsPerSample; }

    // ===== 批量转换（从 IntermediateAsset） =====
    std::vector<ConversionResult::ConvertedResource> convertAll(
        const std::vector<AudioData>& audios,
        const std::string& baseName
    );

private:
    std::string sourcePath;
    std::string outputDir;
    LoadOption loadOption = IConverter::LoadOption::Full;
    UInt32 outputSampleRate = kEngineAudioSampleRate; // cook defaults to 48 kHz
    UInt32 outputChannels = 0;
    UInt32 outputBitsPerSample = 0;
    ayt::math::FGuid lastGuid;
};

} // namespace ayt::resource
