#include "AYResource.h"
#include "AYTest.h"

using namespace ayt::resource;

TEST_SUITE(ResourceBootstrapTests)

TEST_CASE(initialize_loaders_registers_core_types)
{
    CHECK(initializeLoaders());
    CHECK(areLoadersInitialized());

    CHECK(ResourceRegistry::getTypeFromExtension(".aymesh") == "Mesh");
    CHECK(ResourceRegistry::getTypeFromExtension(".aymat") == "Material");
    CHECK(ResourceRegistry::getTypeFromExtension(".aytex") == "Texture");
    CHECK(ResourceRegistry::getTypeFromExtension(".msh") == "Mesh");
    CHECK(ResourceRegistry::getTypeFromExtension(".mat") == "Material");
    CHECK(ResourceRegistry::getTypeFromExtension(".txr") == "Texture");

    auto meshLoader = ResourceRegistry::createLoader("Mesh");
    CHECK(meshLoader != nullptr);
    CHECK(meshLoader->getResourceType() == std::string("Mesh"));
}

#if defined(AY_RESOURCE_TEST_HAS_PARTICLE)
TEST_CASE(particle_packaging_metadata_is_independent_of_loose_audio)
{
    CHECK(initializeLoaders());
    CHECK(ResourceRegistry::getTypeFromPath("effects/example.pfx") == "ParticleEffect");
    CHECK(ResourceRegistry::getTypeFromPath("effects/example.ayparticle") == "ParticleEffect");
#if defined(AY_AUDIO_LOOSE_FORMATS)
    CHECK(ResourceRegistry::getTypeFromPath("example.wav") == "Audio");
#else
    CHECK(ResourceRegistry::getTypeFromPath("example.wav").empty());
#endif
}
#endif

// P3.x 刀 1 (2026-08-06) — verify the .aymask extension is wired to the
// SkeletonMaskLoader by the bootstrap. Without this registration,
// ResourceManager::load<ISkeletonMask>("x.aymask") returns nullptr and
// the AnimationSystem bridge falls back to fail-soft (no mask).
TEST_CASE(initialize_loaders_registers_skeletonmask)
{
    CHECK(initializeLoaders());
    CHECK(areLoadersInitialized());

    CHECK(ResourceRegistry::getTypeFromExtension(".aymask") == "SkeletonMask");

    auto loader = ResourceRegistry::createLoader("SkeletonMask");
    CHECK(loader != nullptr);
    CHECK(loader->getResourceType() == std::string("SkeletonMask"));
}

TEST_SUITE_END
