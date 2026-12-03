// AYTest_TilemapConverter.cpp — CM-2 (2026-08-11) acceptance cases.
//
// Covers the .aytilemap.json -> .tlm v3 Converter:
//   1. round-trip: author JSON -> convert() -> on-disk binary ->
//      TilemapAsset::loadFromBinary — every field asserted.
//   2. Guid determinism: same input twice -> same guid; one changed
//      tile -> different guid (cook-cache correctness).
//   3. defaults: absent "tiles" -> all defaultTileId; absent
//      "collisionFlags" -> empty table.
//   4. invalid inputs: missing source / bad JSON -> empty result,
//      no throw.
//   5. dispatch + path contract: IConverter::create(".aytilemap.json")
//      hits TilemapConverter (before the generic extension check) and
//      makeTilemapVirtualPath spelling is exact.

#include "AYResource.h"
#include "AYResource/AssetPath.h"
#include "AYResource/CookShip.h"
#include "AYResource/ImportJob.h"
#include "AYResource/LooseDependency.h"
#include "AYResource/assetsImpl/Texture.h"
#include "AYResource/assetsImpl/TilemapAsset.h"
#include "AYResource/Converter/TilemapConverter.h"
#include "AYResource/VirtualAssetPath.h"
#include "AYTest.h"
#include <AYIO/File.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <string>

using namespace ayt::resource;

namespace {

bool writeTextFile(const std::string& path, const std::string& content) {
    std::ofstream f(path, std::ios::binary);
    if (!f.is_open()) {
        return false;
    }
    f << content;
    return f.good();
}

bool fileExists(const std::string& path) {
    std::ifstream f(path);
    return f.is_open();
}

std::string readBinaryFile(const std::string& path, std::vector<UInt8>& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f.is_open()) {
        return "";
    }
    f.seekg(0, std::ios::end);
    const std::streamoff size = f.tellg();
    f.seekg(0, std::ios::beg);
    out.resize(static_cast<size_t>(size));
    if (size > 0) {
        f.read(reinterpret_cast<char*>(out.data()), size);
    }
    return path;
}

// 16x12 grid, 6 explicit tiles, solid+oneWay on tile 5 — the fixture
// used by the round-trip and guid cases.
const char* kAuthorJson =
    "{\n"
    "  \"name\": \"ground\",\n"
    "  \"cols\": 16, \"rows\": 12,\n"
    "  \"tileWidth\": 32, \"tileHeight\": 32,\n"
    "  \"defaultTileId\": 5,\n"
    "  \"mode\": \"narrow16\",\n"
    "  \"tiles\": [1, 2, 3, 4, 6, 7],\n"
    "  \"collisionFlags\": [\n"
    "    {\"tileId\": 5, \"flags\": \"solid|oneWay\"},\n"
    "    {\"tileId\": 9, \"flags\": \"0x4\"}\n"
    "  ]\n"
    "}\n";

const char* kOutputDir = ".";

constexpr std::array<unsigned char, 136> kRedPng{
    0x89,0x50,0x4e,0x47,0x0d,0x0a,0x1a,0x0a,0x00,0x00,0x00,0x0d,
    0x49,0x48,0x44,0x52,0x00,0x00,0x00,0x04,0x00,0x00,0x00,0x04,
    0x08,0x06,0x00,0x00,0x00,0xa9,0xf1,0x9e,0x7e,0x00,0x00,0x00,
    0x4f,0x49,0x44,0x41,0x54,0x78,0x01,0x01,0x44,0x00,0xbb,0xff,
    0x00,0xff,0x00,0x00,0xff,0xff,0x00,0x00,0xff,0xff,0x00,0x00,
    0xff,0xff,0x00,0x00,0xff,0x00,0xff,0x00,0x00,0xff,0xff,0x00,
    0x00,0xff,0xff,0x00,0x00,0xff,0xff,0x00,0x00,0xff,0x00,0xff,
    0x00,0x00,0xff,0xff,0x00,0x00,0xff,0xff,0x00,0x00,0xff,0xff,
    0x00,0x00,0xff,0x00,0xff,0x00,0x00,0xff,0xff,0x00,0x00,0xff,
    0xff,0x00,0x00,0xff,0xff,0x00,0x00,0xff,0x3c,0x40,0x1f,0xe1,
    0x52,0xed,0xff,0xa2,0x00,0x00,0x00,0x00,0x49,0x45,0x4e,0x44,
    0xae,0x42,0x60,0x82};

// Four red columns followed by four blue columns, in each of four rows.
constexpr std::array<unsigned char, 79> kExpandedAtlasPng{
    0x89,0x50,0x4e,0x47,0x0d,0x0a,0x1a,0x0a,0x00,0x00,0x00,0x0d,
    0x49,0x48,0x44,0x52,0x00,0x00,0x00,0x08,0x00,0x00,0x00,0x04,
    0x08,0x06,0x00,0x00,0x00,0xb3,0xcd,0x7e,0xf0,0x00,0x00,0x00,
    0x16,0x49,0x44,0x41,0x54,0x78,0x9c,0x63,0xf8,0xcf,0xc0,0xf0,
    0x1f,0x19,0xa3,0x71,0xff,0x63,0x88,0x50,0x5f,0x01,0x00,0x51,
    0x14,0x3f,0xc1,0x68,0x30,0xba,0x45,0x00,0x00,0x00,0x00,0x49,
    0x45,0x4e,0x44,0xae,0x42,0x60,0x82};

bool writeRedPng(const std::string& path)
{
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(kRedPng.data()),
               static_cast<std::streamsize>(kRedPng.size()));
    return static_cast<bool>(file);
}

} // namespace

TEST_SUITE(TilemapConverterTests)

TEST_CASE(ImportAssetCooksRegisteredTilemapSourceSuffixes)
{
    for (const char* source : {"cm2_import.tls", "cm2_import.aytilemap.json"}) {
        CHECK(writeTextFile(source, kAuthorJson));
        CHECK(isImportSupportedExtension(source));
        ImportOptions options;
        options.sourcePath = source;
        options.outputDir = "cm2_import_output";
        options.force = true;
        const ImportResult result = importAsset(options);
        CHECK_MSG(result.ok, result.error.c_str());
        CHECK_INT_EQ(result.conversion.resources.size(), 1u);
        if (result.conversion.resources.size() != 1u) continue;
        const auto& resource = result.conversion.resources.front();
        CHECK(resource.type == "Tilemap");
        CHECK(fileExists(options.outputDir + "/" + resource.path));
    }
}

TEST_CASE(SameNamedSourcesInSeparateProjectFoldersCookIndependently)
{
    namespace fs = std::filesystem;
    const auto assetRoot = fs::absolute("cm_tilemap_project/Assets");
    const auto worldA = assetRoot / "WorldA" / "ground.tls";
    const auto worldB = assetRoot / "WorldB" / "ground.aytilemap.json";
    const std::string unicodeFolder = "World-\xf0\x9f\x8c\x8d";
    const auto unicodeSource = assetRoot / fs::u8path(unicodeFolder) / "ground.tls";
    fs::create_directories(worldA.parent_path());
    fs::create_directories(worldB.parent_path());
    fs::create_directories(unicodeSource.parent_path());
    const auto utf8 = [](const fs::path& path) {
        const auto encoded = path.generic_u8string();
        return std::string(encoded.begin(), encoded.end());
    };
    const auto cook = [&](const fs::path& source, unsigned tile, const std::string& name = "ground") {
        const std::string json =
            "{\"name\":\"" + name + "\",\"cols\":1,\"rows\":1,\"tileWidth\":16,\"tileHeight\":16,\"tiles\":["
            + std::to_string(tile) + "]}";
        CHECK(ayt::io::File::writeAllTextUtf8(utf8(source), json));
        TilemapConverter converter(utf8(source));
        converter.setOutputDir(utf8(assetRoot));
        return converter.convert();
    };
    const auto first = cook(worldA, 11);
    const auto second = cook(worldB, 22, "outdated-name");
    const auto rootMap = cook(assetRoot / "ground.tls", 33);
    const auto unicodeMap = cook(unicodeSource, 44);
    CHECK(first.resources.size() == 1 && second.resources.size() == 1
          && rootMap.resources.size() == 1 && unicodeMap.resources.size() == 1);
    if (first.resources.size() != 1 || second.resources.size() != 1
        || rootMap.resources.size() != 1 || unicodeMap.resources.size() != 1) return;
    CHECK(first.resources.front().path == "tilemaps/WorldA/ground.tlm");
    CHECK(second.resources.front().path == "tilemaps/WorldB/ground.tlm");
    CHECK(rootMap.resources.front().path == "tilemaps/ground.tlm");
    CHECK(unicodeMap.resources.front().path == "tilemaps/" + unicodeFolder + "/ground.tlm");
    CHECK(makeTilemapVirtualPathFromSource(worldB.string(), assetRoot.string()) == second.resources.front().path);
#if defined(_WIN32)
    const auto otherAssetRootCase = assetRoot.parent_path() / "assets";
    CHECK(makeTilemapVirtualPathFromSource(worldA.string(), otherAssetRootCase.string()) == first.resources.front().path);
#endif
    const auto assertCookedTile = [&](const ConversionResult& result, unsigned expected) {
        const auto cooked = assetRoot / fs::u8path(result.resources.front().path);
        TilemapAsset map;
        CHECK(map.load(utf8(cooked)));
        const auto* tiles = map.getTileIds16();
        CHECK(tiles != nullptr && tiles[0] == expected);
        CHECK(fs::is_regular_file(fs::u8path(looseDependencySidecarPath(utf8(cooked)))));
    };
    assertCookedTile(first, 11);
    assertCookedTile(second, 22);
    assertCookedTile(rootMap, 33);
    assertCookedTile(unicodeMap, 44);
}

// ─── #1 — round-trip through disk + loadFromBinary. ────────────────
TEST_CASE(TilemapJsonToBinaryRoundTrip)
{
    CHECK(writeTextFile("cm2_ground.aytilemap.json", kAuthorJson));

    TilemapConverter converter("cm2_ground.aytilemap.json");
    converter.setOutputDir(kOutputDir);
    CHECK_TRUE(converter.isValid());
    ConversionResult result = converter.convert();
    CHECK_INT_EQ(static_cast<int>(result.resources.size()), 1);

    const ConversionResult::ConvertedResource& res = result.resources[0];
    CHECK_TRUE(res.path == "tilemaps/ground.tlm");
    CHECK_TRUE(std::string(res.type) == "Tilemap");
    CHECK(res.size > 0u);
    CHECK_FALSE(res.guid.isZero());
    CHECK_TRUE(fileExists("tilemaps/ground.tlm"));

    // Load the cooked binary back and assert every field.
    std::vector<UInt8> binary;
    readBinaryFile("tilemaps/ground.tlm", binary);
    CHECK_FALSE(binary.empty());

    TilemapAsset loaded;
    CHECK_TRUE(loaded.loadFromBinary(binary.data(), binary.size()));
    CHECK_INT_EQ(loaded.getCols(), 16u);
    CHECK_INT_EQ(loaded.getRows(), 12u);
    CHECK_INT_EQ(loaded.getTileWidth(), 32u);
    CHECK_INT_EQ(loaded.getTileHeight(), 32u);
    CHECK(loaded.getPackMode() == TilemapPackMode::Narrow16);
    CHECK_INT_EQ(loaded.getDefaultTileId(), 5u);
    CHECK_INT_EQ(loaded.getTileIdCount(), 16u * 12u);
    CHECK_NOT_NULL(loaded.getTileIds16());
    CHECK_INT_EQ(loaded.getTileIds16()[0], 1u);
    CHECK_INT_EQ(loaded.getTileIds16()[1], 2u);
    CHECK_INT_EQ(loaded.getTileIds16()[5], 7u);
    CHECK_INT_EQ(loaded.getTileIds16()[6], 5u);   // beyond tiles list = default
    CHECK_INT_EQ(loaded.getTileIds16()[191], 5u);

    CHECK_INT_EQ(loaded.getTileCollisionFlagCount(), 2u);
    CHECK_INT_EQ(loaded.getTileCollisionFlags()[0].tileId, 5u);
    CHECK(loaded.getTileCollisionFlags()[0].flags
          == (TileCollisionFlagBits::Solid | TileCollisionFlagBits::OneWay));
    CHECK_INT_EQ(loaded.getTileCollisionFlags()[1].tileId, 9u);
    CHECK_INT_EQ(loaded.getTileCollisionFlags()[1].flags,
                 TileCollisionFlagBits::Slope_L);

    std::remove("cm2_ground.aytilemap.json");
    std::remove("tilemaps/ground.tlm");
}

// ─── #2 — guid determinism + sensitivity to a single tile change. ──
TEST_CASE(TilemapConverterGuidDeterministic)
{
    CHECK(writeTextFile("cm2_guid_a.aytilemap.json", kAuthorJson));

    TilemapConverter a("cm2_guid_a.aytilemap.json");
    const ConversionResult ra = a.convert();
    const ConversionResult rb = a.convert();  // same source, twice
    CHECK_INT_EQ(static_cast<int>(ra.resources.size()), 1);
    CHECK_INT_EQ(static_cast<int>(rb.resources.size()), 1);
    CHECK(ra.resources[0].guid == rb.resources[0].guid);

    // One tile value changed => guid must differ (cook-cache correctness).
    std::string changed = kAuthorJson;
    const size_t pos = changed.find("[1, 2, 3, 4, 6, 7]");
    CHECK(pos != std::string::npos);
    changed.replace(pos, std::string("[1, 2, 3, 4, 6, 7]").size(), "[1, 2, 9, 4, 6, 7]");
    CHECK(writeTextFile("cm2_guid_b.aytilemap.json", changed));

    TilemapConverter b("cm2_guid_b.aytilemap.json");
    const ConversionResult rc = b.convert();
    CHECK_INT_EQ(static_cast<int>(rc.resources.size()), 1);
    CHECK_FALSE(rc.resources[0].guid == ra.resources[0].guid);

    std::remove("cm2_guid_a.aytilemap.json");
    std::remove("cm2_guid_b.aytilemap.json");
}

// ─── #3 — defaults: no tiles / no collisionFlags. ──────────────────
TEST_CASE(TilemapConverterDefaults)
{
    const char* minimal =
        "{\"name\": \"flat\", \"cols\": 4, \"rows\": 3,"
        " \"tileWidth\": 16, \"tileHeight\": 16,"
        " \"defaultTileId\": 7}\n";
    CHECK(writeTextFile("cm2_flat.aytilemap.json", minimal));

    TilemapConverter converter("cm2_flat.aytilemap.json");
    converter.setOutputDir(kOutputDir);
    const ConversionResult result = converter.convert();
    CHECK_INT_EQ(static_cast<int>(result.resources.size()), 1);

    std::vector<UInt8> binary;
    readBinaryFile("tilemaps/flat.tlm", binary);
    CHECK_FALSE(binary.empty());

    TilemapAsset loaded;
    CHECK_TRUE(loaded.loadFromBinary(binary.data(), binary.size()));
    CHECK_INT_EQ(loaded.getCols(), 4u);
    CHECK_INT_EQ(loaded.getRows(), 3u);
    CHECK_INT_EQ(loaded.getTileIdCount(), 12u);
    CHECK_INT_EQ(loaded.getTileCollisionFlagCount(), 0u);
    for (UInt32 i = 0; i < 12u; ++i) {
        CHECK_INT_EQ(loaded.getTileIds16()[i], 7u);
    }

    std::remove("cm2_flat.aytilemap.json");
    std::remove("tilemaps/flat.tlm");
}

// ─── #4 — invalid inputs: missing source / bad JSON, no throw. ─────
TEST_CASE(TilemapConverterInvalidInputs)
{
    // Source file does not exist.
    TilemapConverter missing("cm2_does_not_exist.aytilemap.json");
    const ConversionResult r1 = missing.convert();
    CHECK_INT_EQ(static_cast<int>(r1.resources.size()), 0);

    // Source exists but is not valid JSON.
    CHECK(writeTextFile("cm2_bad.aytilemap.json", "this is not json {"));
    TilemapConverter bad("cm2_bad.aytilemap.json");
    const ConversionResult r2 = bad.convert();
    CHECK_INT_EQ(static_cast<int>(r2.resources.size()), 0);

    // Invalid geometry must also fail cleanly (no garbage binary).
    CHECK(writeTextFile("cm2_zero.aytilemap.json",
                        "{\"name\": \"z\", \"cols\": 0, \"rows\": 0,"
                        " \"tileWidth\": 0, \"tileHeight\": 0}"));
    TilemapConverter zero("cm2_zero.aytilemap.json");
    const ConversionResult r3 = zero.convert();
    CHECK_INT_EQ(static_cast<int>(r3.resources.size()), 0);

    std::remove("cm2_bad.aytilemap.json");
    std::remove("cm2_zero.aytilemap.json");
}

// ─── #5 — dispatch + path spelling contract. ───────────────────────
TEST_CASE(TilemapConverterDispatchAndPath)
{
    // create() must route .aytilemap.json BEFORE the generic extension
    // check (last extension is "json").
    auto converter = IConverter::create("map.aytilemap.json");
    CHECK_NOT_NULL(converter.get());
    CHECK_TRUE(std::string(converter->getSourceType()) == "Tilemap");

    // Plain .json still has no converter.
    CHECK_NULL(IConverter::create("map.json").get());

    // Exact virtual-path spelling (single source of truth).
    CHECK_TRUE(makeTilemapVirtualPath("ground") == "tilemaps/ground.tlm");
    CHECK_TRUE(makeTilemapVirtualPath("hero_sheet") == "tilemaps/hero_sheet.tlm");
}

// ===== CM-5 (2026-08-12): animations JSON -> binary -> load =====

namespace {

const TileAnimationEntry* findAnimEntry(const TilemapAsset& t,
                                        UInt32 sourceTileId) {
    const UInt32 count = t.getAnimationCount();
    const TileAnimationEntry* entries = t.getAnimationEntries();
    for (UInt32 i = 0u; i < count; ++i) {
        if (entries[i].sourceTileId == sourceTileId) {
            return &entries[i];
        }
    }
    return nullptr;
}

} // namespace

TEST_CASE(TilemapConverterAnimationsRoundTrip)
{
    const char* json =
        "{\"name\": \"anim\", \"cols\": 4, \"rows\": 4,"
        " \"tileWidth\": 32, \"tileHeight\": 32, \"defaultTileId\": 0,"
        " \"tiles\": [2, 2, 9, 9],"
        " \"animations\": ["
        "   {\"sourceTileId\": 2, \"frames\": ["
        "     {\"tileId\": 10, \"durationMs\": 100},"
        "     {\"tileId\": 11, \"durationMs\": 200}]},"
        "   {\"sourceTileId\": 9, \"frames\":"
        "     [{\"tileId\": 20, \"durationMs\": 0}]}"
        " ]}\n";
    CHECK(writeTextFile("cm5_anim.aytilemap.json", json));

    TilemapConverter converter("cm5_anim.aytilemap.json");
    converter.setOutputDir(kOutputDir);
    const ConversionResult result = converter.convert();
    CHECK_INT_EQ(static_cast<int>(result.resources.size()), 1);

    std::vector<UInt8> binary;
    readBinaryFile("tilemaps/anim.tlm", binary);
    CHECK_FALSE(binary.empty());

    TilemapAsset loaded;
    CHECK_TRUE(loaded.loadFromBinary(binary.data(), binary.size()));
    CHECK_INT_EQ(loaded.getAnimationCount(), 2u);
    const TileAnimationEntry* e2 = findAnimEntry(loaded, 2u);
    CHECK_NOT_NULL(e2);
    CHECK_INT_EQ(e2->frameCount, 2u);
    CHECK_INT_EQ(e2->frames[0].frameTileId, 10u);
    CHECK_INT_EQ(e2->frames[0].durationMs, 100u);
    CHECK_INT_EQ(e2->frames[1].frameTileId, 11u);
    CHECK_INT_EQ(e2->frames[1].durationMs, 200u);
    const TileAnimationEntry* e9 = findAnimEntry(loaded, 9u);
    CHECK_NOT_NULL(e9);
    CHECK_INT_EQ(e9->frameCount, 1u);
    CHECK_INT_EQ(e9->frames[0].frameTileId, 20u);
    CHECK_INT_EQ(e9->frames[0].durationMs, 0u);  // zero duration allowed

    std::remove("cm5_anim.aytilemap.json");
    std::remove("tilemaps/anim.tlm");
}

TEST_CASE(TilemapConverterAnimationsGuidSensitive)
{
    const char* json =
        "{\"name\": \"g\", \"cols\": 2, \"rows\": 2,"
        " \"tileWidth\": 16, \"tileHeight\": 16, \"defaultTileId\": 0,"
        " \"animations\": [{\"sourceTileId\": 2, \"frames\": ["
        "   {\"tileId\": 10, \"durationMs\": 100}]}]}\n";
    CHECK(writeTextFile("cm5_guid_a.aytilemap.json", json));

    TilemapConverter a("cm5_guid_a.aytilemap.json");
    const ConversionResult ra = a.convert();
    CHECK_INT_EQ(static_cast<int>(ra.resources.size()), 1);

    // Same input twice -> deterministic (cook-cache key stability).
    const ConversionResult ra2 = a.convert();
    CHECK_TRUE(ra2.resources[0].guid == ra.resources[0].guid);

    // One durationMs changed -> guid must differ (the animation bytes feed
    // the guid; a missed field here silently breaks cook caching).
    std::string changed = json;
    const size_t pos = changed.find("100");
    CHECK(pos != std::string::npos);
    changed.replace(pos, 3u, "250");
    CHECK(writeTextFile("cm5_guid_b.aytilemap.json", changed));

    TilemapConverter b("cm5_guid_b.aytilemap.json");
    const ConversionResult rb = b.convert();
    CHECK_INT_EQ(static_cast<int>(rb.resources.size()), 1);
    CHECK_FALSE(rb.resources[0].guid == ra.resources[0].guid);

    std::remove("cm5_guid_a.aytilemap.json");
    std::remove("cm5_guid_b.aytilemap.json");
}

TEST_CASE(TilemapConverterAnimationsEmptyFramesAborts)
{
    // An entry with no frames is never written to disk; the converter must
    // abort (empty result) rather than emit a file the loader rejects.
    const char* json =
        "{\"name\": \"bad\", \"cols\": 2, \"rows\": 2,"
        " \"tileWidth\": 16, \"tileHeight\": 16, \"defaultTileId\": 0,"
        " \"animations\": [{\"sourceTileId\": 2, \"frames\": []}]}\n";
    CHECK(writeTextFile("cm5_bad.aytilemap.json", json));

    TilemapConverter converter("cm5_bad.aytilemap.json");
    converter.setOutputDir(kOutputDir);
    const ConversionResult result = converter.convert();
    CHECK_INT_EQ(static_cast<int>(result.resources.size()), 0);
    CHECK_FALSE(fileExists("tilemaps/bad.tlm"));

    std::remove("cm5_bad.aytilemap.json");
}

TEST_CASE(TilemapConverterWithoutAnimationsLoadsWithEmptyTable)
{
    // kAuthorJson has no "animations" field: the cooked file must load with
    // an empty animation table (additive capability, back-compat).
    CHECK(writeTextFile("cm5_plain.aytilemap.json", kAuthorJson));

    TilemapConverter converter("cm5_plain.aytilemap.json");
    converter.setOutputDir(kOutputDir);
    const ConversionResult result = converter.convert();
    CHECK_INT_EQ(static_cast<int>(result.resources.size()), 1);

    std::vector<UInt8> binary;
    readBinaryFile("tilemaps/ground.tlm", binary);
    CHECK_FALSE(binary.empty());

    TilemapAsset loaded;
    CHECK_TRUE(loaded.loadFromBinary(binary.data(), binary.size()));
    CHECK_INT_EQ(loaded.getAnimationCount(), 0u);
    CHECK_INT_EQ(loaded.getTileCollisionFlagCount(), 2u);  // rest intact

    std::remove("cm5_plain.aytilemap.json");
    std::remove("tilemaps/ground.tlm");
}

TEST_CASE(TilemapConverterV3AuthoringDataRoundTrip)
{
    CHECK(writeRedPng("cm_editor_sheet.png"));
    const char* json =
        "{\"name\":\"rich\",\"cols\":2,\"rows\":1,"
        "\"tileWidth\":16,\"tileHeight\":16,\"defaultTileId\":0,"
        "\"tiles\":[2,3],"
        "\"layers\":[{\"visible\":true,\"tiles\":[2,3]},"
        "{\"visible\":false,\"tiles\":[3,2]}],"
        "\"shadows\":{\"colorRgba\":287454020,\"masks\":[1,10]},"
        "\"tileAssets\":{\"atlases\":[{\"atlasId\":7,"
        "\"sourcePath\":\"cm_editor_sheet.png\","
        "\"imageWidth\":4,\"imageHeight\":4}],"
        "\"entries\":[{\"tileId\":2,\"atlasId\":7,"
        "\"sourceRect\":[0,0,2,2],\"tintRgba\":4278255615},"
        "{\"tileId\":3,\"atlasId\":7,"
        "\"sourceRect\":[2,2,2,2]}]}}";
    CHECK(writeTextFile("cm_editor_v3.aytilemap.json", json));
    TilemapConverter converter("cm_editor_v3.aytilemap.json");
    converter.setOutputDir(kOutputDir);
    const ConversionResult result = converter.convert();
    CHECK_INT_EQ(static_cast<int>(result.resources.size()), 2);
    CHECK_INT_EQ(static_cast<int>(result.dependencies.size()), 1);
    CHECK_TRUE(result.resources[0].type == "Tilemap");
    const auto textureResource = std::find_if(
        result.resources.begin(), result.resources.end(),
        [](const ConversionResult::ConvertedResource& resource) {
            return resource.type == "Texture";
        });
    CHECK_TRUE(textureResource != result.resources.end());
    CHECK_TRUE(result.dependencies[0].from == "tilemaps/rich.tlm");
    CHECK_TRUE(textureResource != result.resources.end()
        && result.dependencies[0].to == textureResource->path);
    const std::string sidecarPath =
        looseDependencySidecarPath("tilemaps/rich.tlm");
    CHECK_TRUE(fileExists(sidecarPath));
    const ConversionResult sidecar = ConversionResult::fromJson(
        ayt::io::File::readAllText(sidecarPath));
    CHECK_INT_EQ(static_cast<int>(sidecar.dependencies.size()), 1);
    CHECK_TRUE(sidecar.dependencies[0].from
        == "tilemaps/rich.tlm");
    CHECK_TRUE(textureResource != result.resources.end()
        && sidecar.dependencies[0].to == textureResource->path);

    std::vector<UInt8> binary;
    readBinaryFile("tilemaps/rich.tlm", binary);
    TilemapAsset loaded;
    CHECK_TRUE(loaded.loadFromBinary(binary.data(), binary.size()));
    CHECK_INT_EQ(loaded.getLayerCount(), 2u);
    CHECK_TRUE(loaded.isLayerVisible(0u));
    CHECK_FALSE(loaded.isLayerVisible(1u));
    CHECK_INT_EQ(loaded.getLayerTileIds16(0u)[0], 2u);
    CHECK_INT_EQ(loaded.getLayerTileIds16(1u)[0], 3u);
    CHECK_INT_EQ(loaded.getAtlasCount(), 1u);
    CHECK_TRUE(textureResource != result.resources.end()
        && std::string(loaded.getAtlasEntries()[0].sourcePath)
            == textureResource->path);
    CHECK_INT_EQ(loaded.getVisualCount(), 2u);
    CHECK_INT_EQ(loaded.getVisualEntries()[0].sourceX, 0u);
    CHECK_INT_EQ(loaded.getVisualEntries()[0].tintRgba, 4278255615u);
    CHECK_INT_EQ(loaded.getShadowColorRgba(), 287454020u);
    CHECK_INT_EQ(loaded.getShadowMaskCount(), 2u);
    CHECK_INT_EQ(loaded.getShadowMasks()[1], 10u);

    if (textureResource != result.resources.end()) {
        std::vector<UInt8> textureBinary;
        readBinaryFile(textureResource->path, textureBinary);
        Texture texture;
        CHECK_TRUE(texture.loadFromBinary(
            textureBinary.data(), textureBinary.size()));
        CHECK_TRUE(texture.getFormat() == TextureFormat::RGBA8);
        CHECK_INT_EQ(texture.getMipmapCount(), 1u);
        std::remove(textureResource->path.c_str());
    }

    std::remove("cm_editor_sheet.png");
    std::remove("cm_editor_v3.aytilemap.json");
    std::remove("tilemaps/rich.tlm");
    std::remove(sidecarPath.c_str());
}

TEST_CASE(ReplacedAtlasUsesCookedImageDimensionsWithoutRescalingPixelRects)
{
    namespace fs = std::filesystem;
    const fs::path root = "cm_atlas_expansion";
    const fs::path atlasPath = root / "atlas.png";
    const fs::path sourcePath = root / "reuse.tls";
    const fs::path output = root / "output";
    fs::create_directories(root);
    CHECK(writeRedPng(atlasPath.string()));
    CHECK(writeTextFile(sourcePath.string(),
        R"({"name":"reuse","cols":1,"rows":1,"tileWidth":16,"tileHeight":16,"tiles":[37],
             "tileAssets":{"atlases":[{"atlasId":1,"sourcePath":"atlas.png","imageWidth":4,"imageHeight":4}],
                           "entries":[{"tileId":37,"atlasId":1,"sourceRect":[0,0,4,4]}]}})"));
    TilemapConverter converter(sourcePath.string());
    converter.setOutputDir(output.string());
    const auto original = converter.convert();
    CHECK(original.resources.size() == 2);
    {
        std::ofstream expanded(atlasPath, std::ios::binary | std::ios::trunc);
        expanded.write(reinterpret_cast<const char*>(kExpandedAtlasPng.data()),
                       static_cast<std::streamsize>(kExpandedAtlasPng.size()));
        CHECK(expanded.good());
    }
    const auto resized = converter.convert();
    CHECK(resized.resources.size() == 2 && resized.dependencies.size() == 1);
    if (original.resources.size() != 2 || resized.resources.size() != 2) return;
    CHECK(original.resources[1].path != resized.resources[1].path);
    TilemapAsset map;
    Texture texture;
    const auto mapBytes = ayt::io::File::readAllBytes((output / resized.resources[0].path).string());
    const auto textureBytes = ayt::io::File::readAllBytes((output / resized.resources[1].path).string());
    CHECK(map.loadFromBinary(mapBytes.data(), mapBytes.size()));
    CHECK(texture.loadFromBinary(textureBytes.data(), textureBytes.size()));
    CHECK(texture.getWidth() == 8 && texture.getHeight() == 4);
    CHECK(map.getAtlasCount() == 1 && map.getVisualCount() == 1);
    if (map.getAtlasCount() != 1 || map.getVisualCount() != 1) return;
    CHECK(map.getAtlasEntries()[0].imageWidth == texture.getWidth());
    CHECK(map.getAtlasEntries()[0].imageHeight == texture.getHeight());
    CHECK(map.getVisualEntries()[0].sourceX == 0 && map.getVisualEntries()[0].sourceWidth == 4);
}

TEST_CASE(TilemapConverterAtlasWriteFailureDoesNotPublishSuccess)
{
    namespace fs = std::filesystem;
    const fs::path root = "cm_tilemap_write_failure";
    const fs::path sourceRoot = root / "source";
    const fs::path outputRoot = root / "output";
    std::error_code cleanupError;
    fs::remove_all(root, cleanupError);
    CHECK(fs::create_directories(sourceRoot));
    CHECK(fs::create_directories(outputRoot));
    CHECK(writeRedPng((sourceRoot / "atlas.png").string()));

    const char* json =
        "{\"name\":\"write_failure\",\"cols\":1,\"rows\":1,"
        "\"tileWidth\":4,\"tileHeight\":4,\"defaultTileId\":1,"
        "\"tiles\":[1],\"tileAssets\":{\"atlases\":[{"
        "\"atlasId\":9,\"sourcePath\":\"atlas.png\","
        "\"imageWidth\":4,\"imageHeight\":4}],\"entries\":[{"
        "\"tileId\":1,\"atlasId\":9,\"sourceRect\":[0,0,4,4]}]}}";
    const fs::path sourcePath = sourceRoot / "write_failure.aytilemap.json";
    CHECK(writeTextFile(sourcePath.string(), json));

    // A regular file at the required output directory makes atomicWrite fail
    // deterministically. The failed atlas must abort the whole conversion so
    // no tilemap binary or dependency sidecar advertises a missing texture.
    CHECK(writeTextFile((outputRoot / "textures").string(), "blocked"));
    TilemapConverter converter(sourcePath.string());
    converter.setOutputDir(outputRoot.string());
    const ConversionResult result = converter.convert();
    CHECK(result.resources.empty());
    CHECK(result.dependencies.empty());
    CHECK_FALSE(fs::exists(outputRoot / "tilemaps/write_failure.tlm"));
    CHECK_FALSE(fs::exists(outputRoot / "tilemaps/write_failure.dep"));

    fs::remove_all(root, cleanupError);
}

TEST_CASE(TilemapV3PackagesAtlasDependencyAndLoadsWithoutLooseFiles)
{
    namespace fs = std::filesystem;
    const fs::path assetRoot = "cm_tilemap_ship_assets";
    const fs::path shipRoot = "cm_tilemap_ship_output";
    std::error_code cleanupError;
    fs::remove_all(assetRoot, cleanupError);
    cleanupError.clear();
    fs::remove_all(shipRoot, cleanupError);
    CHECK(fs::create_directories(assetRoot));

    const fs::path atlasPath = assetRoot / "atlas.png";
    CHECK(writeRedPng(atlasPath.string()));
    const fs::path sourcePath = assetRoot / "portable.aytilemap.json";
    const char* json =
        "{\"name\":\"portable\",\"cols\":1,\"rows\":1,"
        "\"tileWidth\":4,\"tileHeight\":4,\"defaultTileId\":1,"
        "\"tiles\":[1],\"tileAssets\":{\"atlases\":[{"
        "\"atlasId\":9,\"sourcePath\":\"atlas.png\","
        "\"imageWidth\":4,\"imageHeight\":4}],\"entries\":[{"
        "\"tileId\":1,\"atlasId\":9,\"sourceRect\":[0,0,4,4]}]}}";
    CHECK(writeTextFile(sourcePath.string(), json));

    TilemapConverter converter(sourcePath.string());
    converter.setOutputDir(assetRoot.string());
    const ConversionResult converted = converter.convert();
    CHECK_INT_EQ(static_cast<int>(converted.resources.size()), 2);
    CHECK_INT_EQ(static_cast<int>(converted.dependencies.size()), 1);
    const fs::path runtimeMap = assetRoot / "tilemaps/portable.tlm";
    const fs::path sidecar = assetRoot / "tilemaps/portable.dep";
    CHECK(fs::is_regular_file(runtimeMap));
    CHECK(fs::is_regular_file(sidecar));

    TilemapAsset looseMap;
    CHECK(looseMap.load(runtimeMap.string()));
    setAssetRoot(assetRoot.string());
    const std::vector<std::string> intrinsic =
        collectIntrinsicDependencies(runtimeMap.string(), looseMap);
    CHECK_INT_EQ(static_cast<int>(intrinsic.size()), 1);
    CHECK_TRUE(!intrinsic.empty() && fs::is_regular_file(intrinsic[0]));
    setAssetRoots({});

    CookShipOptions options;
    options.assetsRoot = assetRoot.string();
    options.outputDir = shipRoot.string();
    options.compression = ayt::storage::CompressionAlgo::None;
    const CookShipResult package = cookShipPackage(options);
    CHECK(package.ok);
    CHECK_INT_EQ(package.fileCount, 2u);
    CHECK_INT_EQ(package.dependencyCount, 1u);

    // The package is the only remaining source. Loading the Tilemap must use
    // the DB edge to preload its root-relative cooked atlas from the pak.
    fs::remove_all(assetRoot, cleanupError);
    auto& manager = ResourceManager::instance();
    manager.setOnHotReload({});
    manager.setAutoWatchLoadedResources(false);
    manager.unloadAll();
    setAssetRoots({});
    CHECK(manager.openDatabase(package.dbPath));
    const std::string mapLogical = "tilemaps/portable.tlm";
    const auto map = manager.load<ITilemap>(mapLogical);
    CHECK_NOT_NULL(map.get());
    CHECK_INT_EQ(map ? map->getAtlasCount() : 0u, 1u);
    const std::string atlasLogical = map && map->getAtlasCount() == 1u
        ? map->getAtlasEntries()[0].sourcePath : "";
    CHECK_TRUE(atlasLogical.rfind("textures/", 0u) == 0u);
    CHECK_TRUE(manager.isLoaded(atlasLogical));
    const auto texture = manager.load<ITexture>(atlasLogical);
    CHECK_NOT_NULL(texture.get());
    CHECK_INT_EQ(texture ? texture->getWidth() : 0u, 4u);
    CHECK_INT_EQ(texture ? texture->getHeight() : 0u, 4u);

    manager.unloadAll();
    manager.setDatabase(ayt::storage::IStorageDatabase::create(":memory:"));
    fs::remove_all(shipRoot, cleanupError);
}

TEST_SUITE_END
