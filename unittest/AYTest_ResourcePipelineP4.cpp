// AYTest_ResourcePipelineP4.cpp — P4: cookShipPackage → openDatabase → load from pak

#include "AYResource.h"
#include "AYResource/CookShip.h"
#include "AYResource/assetsImpl/Mesh.h"
#include "AYMockResource.h"
#include "AYTest.h"
#include "AYTestFixtures.h"

#include <AYIO/File.h>
#include <AYIO/Path.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <vector>

using namespace ayt::resource;

namespace {

const std::string kAssets = "ayresource_p4_assets";
const std::string kShip = "ayresource_p4_ship";

bool writeBytes(const std::string& path, const std::vector<UInt8>& data)
{
    std::ofstream out(path, std::ios::binary);
    if (!out) {
        return false;
    }
    out.write(reinterpret_cast<const char*>(data.data()),
              static_cast<std::streamsize>(data.size()));
    return static_cast<bool>(out);
}

void resetManager()
{
    initializeLoaders();
    ResourceManager::instance().setOnHotReload({});
    ResourceManager::instance().setAutoWatchLoadedResources(false);
    ResourceManager::instance().unloadAll();
    ResourceManager::instance().setDatabase(ayt::storage::IStorageDatabase::create(":memory:"));
}

void cleanup()
{
    std::error_code ec;
    std::filesystem::remove_all(kAssets, ec);
    std::filesystem::remove_all(kShip, ec);
}

} // namespace

TEST_SUITE(ResourcePipelineP4Tests)

TEST_CASE(preloading_tagged_package_resources_loads_dependencies_and_reports_ready)
{
    resetManager();
    ayt::test::ScratchDirectory scratch("preload-tagged-package");
    const auto pak = (scratch.path() / "tagged.pak").string();
    auto writer = ayt::storage::IPackageWriter::create(pak);
    CHECK(writer != nullptr);
    if (!writer) return;
    writer->setCompressionAlgo(ayt::storage::CompressionAlgo::None);
    constexpr char payload[] = "test resource";
    CHECK(writer->addData(payload, sizeof(payload), "parent.mock"));
    CHECK(writer->addData(payload, sizeof(payload), "child.mock"));
    CHECK(writer->flush());
    writer.reset();

    ResourceRegistry::registerLoader("MockResource", +[]() -> std::unique_ptr<IResourceLoader> {
        return std::make_unique<MockResourceLoader>();
    });
    auto db = ayt::storage::IStorageDatabase::create(":memory:");
    CHECK(db != nullptr);
    if (!db) return;
    CHECK(db->insertResource({"parent.mock", "MockResource", "mock", 0, 0, pak, ""}));
    CHECK(db->insertResource({"child.mock", "MockResource", "mock", 0, 0, pak, ""}));
    CHECK(db->addDependency("parent.mock", "child.mock"));
    CHECK(db->addTag("parent.mock", "Warm", "loading"));
    auto& manager = ResourceManager::instance();
    manager.setDatabase(std::move(db));
    manager.preloadResourcesWithTag("Warm", "loading");
    CHECK(manager.getLoadState("parent.mock") == ResourceLoadState::Ready);
    CHECK(manager.getLoadState("child.mock") == ResourceLoadState::Ready);
    CHECK(manager.isLoaded("child.mock"));
    CHECK(manager.load<MockResource>("parent.mock") != nullptr);
    resetManager();
}

TEST_CASE(failed_republish_preserves_previous_package_and_database)
{
    namespace fs = std::filesystem;
    ayt::test::ScratchDirectory scratch("cook-ship-republish");
    const auto assets = scratch.path() / "assets";
    const auto ship = scratch.path() / "ship";
    fs::create_directories(assets);

    Mesh mesh;
    mesh.createCube(1.0f);
    std::vector<UInt8> bytes;
    const bool prepared = mesh.saveToBinary(bytes) && writeBytes((assets / "first.msh").string(), bytes);
    CHECK(prepared);
    if (!prepared) return;
    CookShipOptions options;
    options.assetsRoot = assets.string();
    options.outputDir = ship.string();
    options.compression = ayt::storage::CompressionAlgo::None;
    const auto first = cookShipPackage(options);
    CHECK(first.ok);
    if (!first.ok) return;
    const auto oldPak = ayt::io::File::readAllBytes(first.pakPath);
    const auto oldCatalog = ayt::io::File::readAllBytes(first.dbPath);
    CHECK_FALSE(oldPak.empty());
    CHECK_FALSE(oldCatalog.empty());

    const bool added = writeBytes((assets / "second.msh").string(), bytes);
    CHECK(added);
    if (!added) return;
    std::ofstream(ship / "blocked") << "ordinary file";
    options.pakFileName = "blocked/content.pak";
    CHECK_FALSE(cookShipPackage(options).ok);
    CHECK(ayt::io::File::readAllBytes(first.pakPath) == oldPak);
    CHECK(ayt::io::File::readAllBytes(first.dbPath) == oldCatalog);

    options.pakFileName = "content.pak";
#if defined(_WIN32)
    // Deny deletion of the existing catalog after both staged outputs have
    // been written. The package has already been moved aside when this fails.
    {
        ayt::io::File heldCatalog(first.dbPath, ayt::io::File::Mode::BinaryRead);
        CHECK(heldCatalog.isOpen());
        if (!heldCatalog.isOpen()) return;
        const auto failed = cookShipPackage(options);
        CHECK_FALSE(failed.ok);
        CHECK(failed.error.find("failed to save previous ship output") != std::string::npos);
        CHECK(ayt::io::File::readAllBytes(first.pakPath) == oldPak);
        CHECK(ayt::io::File::readAllBytes(first.dbPath) == oldCatalog);
    }
#endif

    const auto next = cookShipPackage(options);
    CHECK(next.ok);
    if (!next.ok) return;
    CHECK(next.fileCount == 2);
    auto indexes = ayt::storage::IStorageDatabase::create(next.dbPath);
    CHECK(indexes && indexes->isOpen());
    if (indexes && indexes->isOpen()) {
        CHECK(indexes->getResource("first.msh").has_value());
        CHECK(indexes->getResource("second.msh").has_value());
    }
    auto reader = ayt::storage::IPackageReader::open(next.pakPath);
    CHECK(reader && reader->isOpen());
    if (reader && reader->isOpen()) {
        CHECK(reader->read("first.msh") == bytes);
        CHECK(reader->read("second.msh") == bytes);
    }
    for (const auto& output : fs::directory_iterator(ship)) {
        CHECK(!output.path().filename().string().starts_with(".aycook-"));
    }
}

TEST_CASE(cook_ship_and_load_from_pak_via_db)
{
    cleanup();
    resetManager();

    const std::string meshDir = kAssets + "/meshes";
    std::filesystem::create_directories(meshDir);

    const std::string meshPath = meshDir + "/cube.msh";
    {
        auto mesh = std::make_shared<Mesh>();
        mesh->createCube(1.0f);
        std::vector<UInt8> bytes;
        CHECK(mesh->saveToBinary(bytes));
        CHECK(writeBytes(meshPath, bytes));
    }

    CookShipOptions opts;
    opts.assetsRoot = kAssets;
    opts.outputDir = kShip;
    opts.compression = ayt::storage::CompressionAlgo::None;

    const CookShipResult cooked = cookShipPackage(opts);
    CHECK(cooked.ok);
    CHECK(cooked.fileCount >= 1u);
    CHECK(ayt::io::File::exists(cooked.pakPath));
    CHECK(ayt::io::File::exists(cooked.dbPath));

    // Drop loose files so load must come from pak.
    std::filesystem::remove_all(kAssets);

    resetManager();
    CHECK(ResourceManager::instance().openDatabase(cooked.dbPath));

    const std::string logical = ayt::io::path::normalize("meshes/cube.msh");
    auto loaded = ResourceManager::instance().load<IMesh>(logical);
    CHECK(loaded != nullptr);
    CHECK(loaded->getVertexCount() > 0u);
    CHECK(ResourceManager::instance().getLoadState(logical) == ResourceLoadState::Ready);

    cleanup();
    resetManager();
}

TEST_SUITE_END
