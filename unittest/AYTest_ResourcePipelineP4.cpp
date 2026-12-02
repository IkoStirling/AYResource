// AYTest_ResourcePipelineP4.cpp — P4: cookShipPackage → openDatabase → load from pak

#include "AYResource.h"
#include "AYResource/CookShip.h"
#include "AYResource/IConverter.h"
#include "AYResource/LooseDependency.h"
#include "AYResource/assetsImpl/Mesh.h"
#include "AYResource/assetsImpl/Audio.h"
#include "AYResource/assetsImpl/Texture.h"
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

TEST_CASE(ship_and_loose_dependencies_use_sidecar_aliases_and_whole_owner_paths)
{
    ayt::test::ScratchDirectory scratch("ship-sidecar-owner");
    for (const char* suffix : {".dep", ".aydep.json"}) {
        const auto root = scratch.path() / (suffix + 1);
        const auto assets = root / "assets";
        std::filesystem::create_directories(assets);
        Texture texture;
        texture.createSolidColor(2, 2, 15, 75, 150);
        std::vector<UInt8> bytes;
        CHECK(texture.saveToBinary(bytes));
        for (const char* name : {"GoldSword.txr", "Sword.txr", "Blue.txr", "Red.txr"}) {
            CHECK(writeBytes((assets / name).string(), bytes));
        }
        ConversionResult sidecar;
        sidecar.dependencies = {{"GoldSword.txr", "Blue.txr"}, {"Sword.txr", "Red.txr"}};
        const std::string document = sidecar.toJson();
        const auto owner = (assets / "GoldSword.txr").string();
        std::ofstream(assets / (std::string("GoldSword") + suffix), std::ios::binary) << document;

        const auto loose = collectLooseDependencies(owner);
        CHECK(loose == std::vector<std::string>{ayt::io::path::normalize((assets / "Blue.txr").string())});

        CookShipOptions options;
        options.assetsRoot = assets.string();
        options.outputDir = (root / "ship").string();
        options.compression = ayt::storage::CompressionAlgo::None;
        const auto packed = cookShipPackage(options);
        CHECK(packed.ok);
        CHECK(packed.fileCount == 4);
        CHECK(packed.dependencyCount == 1);
        if (!packed.ok) continue;
        auto database = ayt::storage::IStorageDatabase::create(packed.dbPath);
        CHECK(database && database->isOpen());
        if (database && database->isOpen()) {
            CHECK(database->getDependencies("GoldSword.txr") == std::vector<std::string>{"Blue.txr"});
        }
    }
}

TEST_CASE(ship_mount_retries_after_the_active_load_finishes)
{
    resetManager();
    ayt::test::ScratchDirectory scratch("mount-busy");
    const auto oldDb = (scratch.path() / "old.db").string();
    const auto newDb = (scratch.path() / "new.db").string();
    struct BlockingLoader : MockResourceLoader {
        static std::promise<void>& entered() {
            static std::promise<void> value;
            return value;
        }
        static std::promise<void>& release() {
            static std::promise<void> value;
            return value;
        }
        std::shared_ptr<IResource> load(const std::string& path) override {
            entered().set_value();
            release().get_future().wait();
            return MockResourceLoader::load(path);
        }
    };
    ResourceRegistry::registerLoader("MountBlockingMock", +[]() -> std::unique_ptr<IResourceLoader> {
        return std::make_unique<BlockingLoader>();
    });
    auto original = ayt::storage::IStorageDatabase::create(oldDb);
    auto replacement = ayt::storage::IStorageDatabase::create(newDb);
    CHECK(original && original->isOpen() && replacement && replacement->isOpen());
    if (!original || !original->isOpen() || !replacement || !replacement->isOpen()) return;
    CHECK(original->insertResource({"pending.mock", "MountBlockingMock", "", 0, 0, "", ""}));
    original->close();
    replacement->close();

    auto& manager = ResourceManager::instance();
    CHECK(manager.openDatabase(oldDb));
    BlockingLoader::entered() = std::promise<void>();
    BlockingLoader::release() = std::promise<void>();
    auto entered = BlockingLoader::entered().get_future();
    const auto pending = manager.loadAsync<MockResource>("pending.mock");
    const auto active = entered.wait_for(std::chrono::seconds(5));
    CHECK(active == std::future_status::ready);
    if (active == std::future_status::ready) {
        CHECK_FALSE(manager.openDatabase(newDb));
        CHECK(manager.hasDatabaseResource("pending.mock"));
    }
    BlockingLoader::release().set_value();
    CHECK(pending.get() != nullptr);
    CHECK(manager.openDatabase(newDb));
    CHECK_FALSE(manager.hasDatabaseResource("pending.mock"));
    resetManager();
}

TEST_CASE(opening_another_ship_mount_evicts_the_old_runtime_resource)
{
    resetManager();
    ayt::test::ScratchDirectory scratch("switch-ship");
    const auto build = [&](const char* label, UInt32 frames) {
        const auto root = scratch.path() / label;
        const auto assets = root / "assets";
        std::filesystem::create_directories(assets);
        Audio clip;
        clip.createSilence(frames);
        std::vector<UInt8> bytes;
        const bool wrote = clip.saveToBinary(bytes) && writeBytes((assets / "same.aud").string(), bytes);
        CHECK(wrote);
        CookShipOptions options;
        options.assetsRoot = assets.string();
        options.outputDir = (root / "ship").string();
        options.compression = ayt::storage::CompressionAlgo::None;
        return cookShipPackage(options);
    };
    const auto first = build("a", 32);
    const auto second = build("b", 96);
    CHECK(first.ok && second.ok);
    if (!first.ok || !second.ok) return;

    auto& manager = ResourceManager::instance();
    CHECK(manager.openDatabase(first.dbPath));
    const auto original = manager.load<IAudio>("same.aud");
    CHECK(original && original->getSampleCount() == 32);
    CHECK_FALSE(manager.openDatabase((scratch.path() / "missing" / "no.db").string()));
    CHECK(manager.load<IAudio>("same.aud") == original);

    CHECK(manager.openDatabase(second.dbPath));
    CHECK(manager.getLoadState("same.aud") == ResourceLoadState::NotLoaded);
    const auto replacement = manager.load<IAudio>("same.aud");
    CHECK(replacement && replacement != original && replacement->getSampleCount() == 96);
    CHECK(original && original->getSampleCount() == 32);
    CHECK(manager.openPaksCount() == 1);
    resetManager();
}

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
