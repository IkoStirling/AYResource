#include "AYResource.h"
#include "AYResource/assetsDefs/IFontAsset.h"
#include "AYResource/assetsImpl/FontAsset.h"
#include "AYResource/Loader/FontLoader.h"
#include "AYResource/Converter/FontConverter.h"
#include "AYTest.h"
#include "AYTestFixtures.h"
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <cstdio>

using namespace ayt::resource;

static bool fileExists(const std::string& path) {
    std::ifstream f(path);
    return f.is_open();
}

TEST_SUITE(FontLoaderTests)

    TEST_CASE(OfflineConverterUsesActualFontAndUnicodeScalars) {
        const char* windows = std::getenv("SystemRoot");
        if (!windows) SKIP_TEST("Windows font fixtures are unavailable");
        const auto directory = std::filesystem::path(windows) / "Fonts";
        const auto arial = directory / "arial.ttf";
        const auto consolas = directory / "consola.ttf";
        if (!std::filesystem::is_regular_file(arial) || !std::filesystem::is_regular_file(consolas)) {
            SKIP_TEST("Arial and Consolas font fixtures are unavailable");
        }

        ayt::test::ScratchDirectory scratch("font-converter");
        FontConverter converter(arial.string());
        converter.setOutputDir(scratch.path().string());
        converter.setAtlasSize(128, 128);
        converter.setCharacterSet("WiA\xc3\xa9" "A");
        const auto first = converter.convert();
        converter.setSourcePath(consolas.string());
        const auto second = converter.convert();
        CHECK(first.resources.size() == 1 && second.resources.size() == 1);
        if (first.resources.size() != 1 || second.resources.size() != 1) return;
        FontAsset proportional, fixed;
        const auto firstPath = (scratch.path() / first.resources[0].path).string();
        CHECK(proportional.load(firstPath));
        CHECK(fixed.load((scratch.path() / second.resources[0].path).string()));
        CHECK(proportional.getGlyphCount() == 4);
        float u, v, w, h, advance;
        CHECK(proportional.getGlyphInfo(0xe9, u, v, w, h, advance));
        CHECK(!proportional.getGlyphInfo(0xc3, u, v, w, h, advance));
        const size_t atlasSize = 128 * 128 * 4;
        const auto* left = proportional.getAtlasData();
        const auto* right = fixed.getAtlasData();
        CHECK(left && right && !std::equal(left, left + atlasSize, right));

        converter.setSourcePath((scratch.path() / "absent.ttf").string());
        CHECK(converter.convert().resources.empty());
        converter.setSourcePath(arial.string());
        converter.setFontSize(24);
        const auto updated = converter.convert();
        CHECK(updated.resources.size() == 1);
        CHECK(proportional.load(firstPath) && proportional.getFontSize() == 24);
        converter.setCharacterSet("\xc3");
        CHECK(converter.convert().resources.empty());
        CHECK(proportional.load(firstPath) && proportional.getFontSize() == 24);
    }

    TEST_CASE(CreateFontAsset) {
        FontAsset font;
        font.setName("TestFont");
        font.setFontSize(16);
        font.setAtlasSize(256, 256);

        CHECK(strcmp(font.getName(), "TestFont") == 0);
        CHECK(font.getFontSize() == 16);
        CHECK(font.getAtlasWidth() == 256);
        CHECK(font.getAtlasHeight() == 256);
    }

    TEST_CASE(AddGlyphs) {
        FontAsset font;
        font.setName("TestFont");
        font.setFontSize(16);
        font.setAtlasSize(256, 256);

        // 添加字形
        Glyph glyph;
        glyph.codepoint = 'A';
        glyph.u = 0.0f;
        glyph.v = 0.0f;
        glyph.w = 0.1f;
        glyph.h = 0.1f;
        glyph.advance = 0.05f;
        font.addGlyph(glyph);

        CHECK(font.getGlyphCount() == 1);

        // 查询字形
        float u, v, w, h, advance;
        CHECK(font.getGlyphInfo('A', u, v, w, h, advance) == true);
        CHECK(u == 0.0f);
        CHECK(v == 0.0f);
        CHECK(w == 0.1f);
        CHECK(h == 0.1f);
        CHECK(advance == 0.05f);

        // 不存在的字形
        CHECK(font.getGlyphInfo('Z', u, v, w, h, advance) == false);
    }

    TEST_CASE(SetAtlasData) {
        FontAsset font;
        font.setAtlasSize(64, 64);

        std::vector<UInt8> atlasData(64 * 64 * 4, 128);  // RGBA
        font.setAtlasData(atlasData.data(), atlasData.size());

        const UInt8* data = font.getAtlasData();
        CHECK(data != nullptr);
        CHECK(data[0] == 128);
    }

    TEST_CASE(SaveAndLoadBinary) {
        FontAsset original;
        original.setName("TestFont");
        original.setFontSize(16);
        original.setAtlasSize(128, 128);

        // 添加几个字形
        Glyph glyph;
        glyph.codepoint = 'A';
        glyph.u = 0.0f; glyph.v = 0.0f;
        glyph.w = 0.1f; glyph.h = 0.1f;
        glyph.advance = 0.05f;
        original.addGlyph(glyph);

        glyph.codepoint = 'B';
        glyph.u = 0.1f;
        original.addGlyph(glyph);

        std::vector<UInt8> atlasData(128 * 128 * 4, 255);
        original.setAtlasData(atlasData.data(), atlasData.size());

        // 保存到二进制
        std::vector<UInt8> binaryData;
        CHECK(original.saveToBinary(binaryData) == true);
        CHECK(binaryData.empty() == false);

        // 从二进制加载
        FontAsset loaded;
        CHECK(loaded.loadFromBinary(binaryData.data(), binaryData.size()) == true);

        CHECK(strcmp(loaded.getName(), original.getName()) == 0);
        CHECK(loaded.getFontSize() == original.getFontSize());
        CHECK(loaded.getGlyphCount() == original.getGlyphCount());
        CHECK(loaded.getAtlasWidth() == original.getAtlasWidth());
        CHECK(loaded.getAtlasHeight() == original.getAtlasHeight());
    }

    TEST_CASE(LoadNonExistentFile) {
        FontAsset font;
        CHECK(font.load("nonexistent.ayfont") == false);
    }

    TEST_CASE(CanLoad) {
        FontLoader loader;
        CHECK(loader.canLoad("font.ayfont") == true);
        CHECK(loader.canLoad("path/to/text.ayfont") == true);
        CHECK(loader.canLoad("test.aymesh") == false);
        CHECK(loader.canLoad("test.ayfontabc") == false);
    }

    TEST_CASE(GetResourceType) {
        FontLoader loader;
        CHECK(strcmp(loader.getResourceType(), "Font") == 0);
    }

TEST_SUITE_END
