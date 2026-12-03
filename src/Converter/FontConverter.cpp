#include "AYResource/Converter/FontConverter.h"
#include <AYAssetFormat/AssetFormat.h>
#include "AYResource/Loader/FontLoader.h"
#include "AYResource/assetsImpl/FontAsset.h"
#include <AYIO/File.h>
#include <AYString/Utf8.h>
#include <AYStorage/Guid.h>
#include <AYLog.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <cctype>
#include <filesystem>
#include <fstream>
#include <memory>
#include <unordered_set>

namespace ayt::resource
{

// ===== 工具函数 =====

static bool writeFile(const std::string& path, const void* data, size_t size) {
    return ayt::io::File::atomicWrite(path, data, size);
}

static std::string getBaseName(const std::string& path) {
    size_t pos = path.find_last_of("/\\");
    if (pos == std::string::npos) {
        return path;
    }
    size_t dotPos = path.find_last_of('.');
    if (dotPos != std::string::npos && dotPos > pos) {
        return path.substr(pos + 1, dotPos - pos - 1);
    }
    return path.substr(pos + 1);
}

static std::string getExtension(const std::string& path) {
    size_t dotPos = path.find_last_of('.');
    if (dotPos == std::string::npos) {
        return "";
    }
    return path.substr(dotPos + 1);
}

// ===== 默认字符集 =====
static const char* AY_DEFAULT_CHARSET =
    " !\"#$%&'()*+,-./0123456789:;<=>?"
    "@ABCDEFGHIJKLMNOPQRSTUVWXYZ[\\]^_"
    "`abcdefghijklmnopqrstuvwxyz{|}~";

// ===== FontConverter =====

FontConverter::FontConverter() = default;

FontConverter::FontConverter(const std::string& sourcePath)
    : sourcePath(sourcePath) {}

void FontConverter::setSourcePath(const std::string& path) {
    sourcePath = path;
}

void FontConverter::setOutputDir(const std::string& dir) {
    outputDir = dir;
}

namespace {

std::vector<UInt8> readFontSource(const std::string& filename) {
    constexpr std::streamoff maxSourceBytes = 64 * 1024 * 1024;
    if (!ayt::string::isValidUtf8(filename) || filename.find('\0') != std::string::npos) return {};
    std::ifstream stream(std::filesystem::u8path(filename), std::ios::binary | std::ios::ate);
    const auto length = stream.tellg();
    if (length <= 0 || length > maxSourceBytes) return {};
    std::vector<UInt8> bytes(static_cast<size_t>(length));
    stream.seekg(0);
    if (!stream.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
        return {};
    }
    return bytes;
}

UInt32 readCodepoint(std::string_view charset, size_t& offset) {
    const auto first = static_cast<UInt8>(charset[offset++]);
    if (first < 0x80) return first;
    const unsigned count = first < 0xe0 ? 1 : first < 0xf0 ? 2 : 3;
    UInt32 value = first & (0x7f >> (count + 1));
    for (unsigned i = 0; i < count; ++i) {
        value = (value << 6) | (static_cast<UInt8>(charset[offset++]) & 0x3f);
    }
    return value;
}

bool renderAtlas(FT_Face face, std::string_view charset, UInt32 width, UInt32 height, FontAsset& font) {
    std::vector<UInt8> atlas(static_cast<size_t>(width) * height * 4, 0);
    std::unordered_set<UInt32> seen;
    UInt32 x = 1;
    UInt32 y = 1;
    UInt32 rowHeight = 0;
    for (size_t offset = 0; offset < charset.size();) {
        const UInt32 codepoint = readCodepoint(charset, offset);
        if (!seen.insert(codepoint).second) continue;
        const auto index = FT_Get_Char_Index(face, codepoint);
        if (index == 0 || FT_Load_Glyph(face, index, FT_LOAD_RENDER) != 0) return false;

        const auto& bitmap = face->glyph->bitmap;
        Glyph glyph{};
        glyph.codepoint = codepoint;
        glyph.advance = static_cast<float>(face->glyph->advance.x) / (64.0f * width);
        if (bitmap.width == 0 || bitmap.rows == 0) {
            font.addGlyph(glyph);
            continue;
        }

        const bool mono = bitmap.pixel_mode == FT_PIXEL_MODE_MONO;
        if (!bitmap.buffer || (!mono && (bitmap.pixel_mode != FT_PIXEL_MODE_GRAY || bitmap.num_grays < 2)) ||
            bitmap.width > width - 2 || bitmap.rows > height - 2) {
            return false;
        }
        if (x + bitmap.width >= width) {
            x = 1;
            y += rowHeight + 1;
            rowHeight = 0;
        }
        if (y + bitmap.rows >= height) return false;

        const auto pitch = static_cast<std::ptrdiff_t>(bitmap.pitch);
        for (UInt32 row = 0; row < bitmap.rows; ++row) {
            const auto* pixels = pitch >= 0 ? bitmap.buffer + row * pitch
                : bitmap.buffer + (bitmap.rows - 1 - row) * -pitch;
            for (UInt32 column = 0; column < bitmap.width; ++column) {
                const size_t at = (static_cast<size_t>(y + row) * width + x + column) * 4;
                const UInt8 coverage = mono
                    ? ((pixels[column / 8] & (0x80 >> (column % 8))) ? 255 : 0)
                    : static_cast<UInt8>(pixels[column] * 255u / (bitmap.num_grays - 1));
                atlas[at] = atlas[at + 1] = atlas[at + 2] = 255;
                atlas[at + 3] = coverage;
            }
        }
        glyph.u = static_cast<float>(x) / width;
        glyph.v = static_cast<float>(y) / height;
        glyph.w = static_cast<float>(bitmap.width) / width;
        glyph.h = static_cast<float>(bitmap.rows) / height;
        font.addGlyph(glyph);
        x += bitmap.width + 1;
        if (rowHeight < bitmap.rows) rowHeight = bitmap.rows;
    }
    font.setAtlasData(atlas.data(), atlas.size());
    return true;
}

} // namespace

ConversionResult FontConverter::convert() {
    ConversionResult result;

    if (!isValid()) {
        return result;
    }

    std::string ext = getExtension(sourcePath);
    for (auto& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    if (ext != "ttf" && ext != "otf") {
        return result;
    }

    constexpr UInt32 maxAtlasSide = 4096;
    const std::string_view charset = characterSet.empty() ? std::string_view(AY_DEFAULT_CHARSET) : characterSet;
    if (!ayt::string::isValidUtf8(charset) || fontSize == 0 || fontSize > maxAtlasSide ||
        atlasWidth < 3 || atlasWidth > maxAtlasSide || atlasHeight < 3 || atlasHeight > maxAtlasSide) {
        return result;
    }
    const auto source = readFontSource(sourcePath);
    if (source.empty()) return result;
    FT_Library library = nullptr;
    if (FT_Init_FreeType(&library) != 0) return result;
    const std::unique_ptr<FT_LibraryRec_, decltype(&FT_Done_FreeType)> libraryGuard(library, FT_Done_FreeType);
    FT_Face face = nullptr;
    if (FT_New_Memory_Face(library, source.data(), static_cast<FT_Long>(source.size()), 0, &face) != 0) {
        return result;
    }
    const std::unique_ptr<FT_FaceRec_, decltype(&FT_Done_Face)> faceGuard(face, FT_Done_Face);
    if (FT_Select_Charmap(face, FT_ENCODING_UNICODE) != 0 || FT_Set_Pixel_Sizes(face, 0, fontSize) != 0) {
        return result;
    }

    FontAsset font;
    font.setName(getBaseName(sourcePath));
    font.setFontSize(fontSize);
    font.setAtlasSize(atlasWidth, atlasHeight);

    if (!renderAtlas(face, charset, atlasWidth, atlasHeight, font)) return result;

    std::vector<UInt8> binaryData;
    if (!font.saveToBinary(binaryData)) {
        return result;
    }

    std::string baseName = getBaseName(sourcePath);
    std::string outputFileName = ayt::asset_format::appendSuffix(
        baseName, ayt::asset_format::Id::Font);
    std::string virtualPath = "fonts/" + outputFileName;

    if (!outputDir.empty()) {
        std::string fullPath = outputDir + "/" + virtualPath;
        if (!ayt::io::File::atomicWriteUtf8(fullPath, binaryData.data(), binaryData.size())) {
            return result;
        }
    }

    ConversionResult::ConvertedResource res;
    res.path = virtualPath;
    res.type = "Font";
    res.size = static_cast<uint64_t>(binaryData.size());
    // F1.9: previously res.guid was left default-constructed; sidecar
    // + DB indexes then collided. Hash the saved binary data.
    res.guid = ayt::storage::Guid::computeFromData(binaryData.data(), binaryData.size());
    result.resources.push_back(res);

    return result;
}

std::vector<ConversionResult::ConvertedResource> FontConverter::convertAll(
    const std::vector<FontData>& fonts,
    const std::string& baseName
) {
    std::vector<ConversionResult::ConvertedResource> results;

    for (size_t i = 0; i < fonts.size(); i++) {
        const auto& fontData = fonts[i];
        std::string name = fontData.name.empty()
            ? ayt::asset_format::appendSuffix(
                  baseName + "_" + std::to_string(i), ayt::asset_format::Id::Font)
            : ayt::asset_format::appendSuffix(
                  fontData.name, ayt::asset_format::Id::Font);

        std::string virtualPath = "fonts/" + name;

        FontAsset font;
        font.setName(fontData.name.empty() ? name : fontData.name);
        font.setFontSize(fontData.fontSize > 0 ? fontData.fontSize : fontSize);
        font.setAtlasSize(atlasWidth, atlasHeight);

        for (const auto& g : fontData.glyphs) {
            Glyph glyph;
            glyph.codepoint = g.codepoint;
            glyph.u = g.u;
            glyph.v = g.v;
            glyph.w = g.w;
            glyph.h = g.h;
            glyph.advance = g.advance;
            font.addGlyph(glyph);
        }

        if (!fontData.atlasData.empty()) {
            font.setAtlasData(fontData.atlasData.data(), fontData.atlasData.size());
        }

        std::vector<UInt8> binaryData;
        if (!font.saveToBinary(binaryData)) {
            continue;
        }

        if (!outputDir.empty()) {
            std::string fullPath = outputDir + "/" + virtualPath;
            if (!ayt::io::File::exists(fullPath)) {
                // F3.1: skip + warn instead of pushing a phantom entry.
                if (!writeFile(fullPath, binaryData.data(), binaryData.size())) {
                    ayt::log::warn("[FontConverter] failed to write %s; skipping",
                                   fullPath.c_str());
                    continue;
                }
            }
        }

        ConversionResult::ConvertedResource res;
        res.path = virtualPath;
        res.type = "Font";
        res.size = static_cast<uint64_t>(binaryData.size());
        // F1.9: hash the saved bytes; v0 left res.guid default.
        res.guid = ayt::storage::Guid::computeFromData(binaryData.data(), binaryData.size());
        results.push_back(res);
    }

    return results;
}

} // namespace ayt::resource
