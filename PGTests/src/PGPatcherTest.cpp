#include "PGPatcher.hpp"

#include "BSABuilder.hpp"
#include "DDSBuilder.hpp"
#include "FakeGame.hpp"
#include "NIFBuilder.hpp"
#include "PGDirectory.hpp"
#include "PGGlobals.hpp"
#include "PGModManager.hpp"
#include "PGPlugin.hpp"
#include "PGRunCache.hpp"
#include "PGTextures.hpp"
#include "PluginBuilder.hpp"
#include "PluginReader.hpp"
#include "TestUtil.hpp"
#include "common/BethesdaGame.hpp"
#include "patchers/PatcherMeshPostHairFlowMap.hpp"
#include "patchers/PatcherMeshPostRestoreDefaultShaders.hpp"
#include "patchers/PatcherMeshPreFixMeshLighting.hpp"
#include "patchers/PatcherMeshPreFixTextureSlotCount.hpp"
#include "patchers/PatcherMeshPreStockMarker.hpp"
#include "patchers/PatcherMeshShaderComplexMaterial.hpp"
#include "patchers/PatcherMeshShaderDefault.hpp"
#include "patchers/PatcherMeshShaderTruePBR.hpp"
#include "patchers/PatcherMeshShaderVanillaParallax.hpp"
#include "patchers/base/PatcherUtil.hpp"
#include "pgutil/PGEnums.hpp"
#include "pgutil/PGMaterialState.hpp"
#include "pgutil/PGMeshPermutationTracker.hpp"
#include "pgutil/PGNIFUtil.hpp"
#include "pgutil/PGTypes.hpp"
#include "util/FileUtil.hpp"

#include "Animation.hpp"
#include "ExtraData.hpp"
#include "Geometry.hpp"
#include "NifFile.hpp"
#include "Shaders.hpp"
#include "pgutil/PGGamePath.hpp"
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <spdlog/common.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

namespace TestLog = TestUtil::TestLog;
using PGEnums::ShapeShader;
using PGEnums::TextureSlots;
using PGEnums::TextureType;
using FormKey = PGMeshPermutationTracker::FormKey;
using TestUtil::NIFBuilder;
namespace PluginReader = TestUtil::PluginReader;
using TestUtil::PluginBuilder;

PGTypes::TextureSet slots(const std::wstring& diffuse,
                          const std::wstring& normal = L"")
{
    PGTypes::TextureSet set;
    set[0] = diffuse;
    set[1] = normal;
    return set;
}

std::shared_ptr<PGModManager::Mod> makeMod(const std::wstring& name,
                                           int priority,
                                           bool isEnabled = true)
{
    auto mod = std::make_shared<PGModManager::Mod>();
    mod->name = name;
    mod->priority = priority;
    mod->isEnabled = isEnabled;
    return mod;
}

PatcherUtil::ShaderPatcherMatch shaderMatch(const std::shared_ptr<PGModManager::Mod>& mod,
                                            ShapeShader shader,
                                            const std::wstring& path,
                                            ShapeShader transformTo = ShapeShader::Unknown)
{
    PatcherUtil::ShaderPatcherMatch match;
    match.mod = mod;
    match.shader = shader;
    match.match.matchedPath = path;
    match.shaderTransformTo = transformTo;
    return match;
}

/// @brief Everything about a shape a patcher could change: its material, the blocks it uses and its extra data.
nlohmann::json shapeState(nifly::NifFile& nif,
                          nifly::NiShape& shape)
{
    auto state = PatcherMeshPreStockMarker::captureStock(nif, shape);
    state["shader_block"] = shape.ShaderPropertyRef()->index;
    state["texture_set_block"] = nif.GetShader(&shape)->TextureSetRef()->index;
    state["alpha_block"] = shape.AlphaPropertyRef()->index;
    state["extra_data"] = shape.extraDataRefs.GetSize();

    const auto* const marker = PatcherMeshPreStockMarker::findMarker(nif, shape);
    if (marker)
        state["marker"] = marker->stringData.get();

    return state;
}

/**
 * @brief A data folder with meshes for every outcome of a patch run (complex material, parallax, nothing to do, a
 * facegen mesh) and their textures, mapped by the global PGDirectory, with a global PGTextures for the aspect ratio
 * checks.
 */
class PGPatcherTest : public ::testing::Test {
protected:
    // gtest fixtures share their state with the tests through protected members.
    // NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes)
    TestUtil::TempDir m_dir;
    std::unique_ptr<PGDirectory> m_pgd;
    PGTextures m_textures;
    uint32_t m_behindBlockID = 0; /** Block ID of the second shape of the marker mesh as it was built */
    // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes)

    static constexpr const wchar_t* stonePath = L"meshes\\pgtest\\stone.nif";
    static constexpr const wchar_t* woodPath = L"meshes\\pgtest\\wood.nif";
    static constexpr const wchar_t* plainPath = L"meshes\\pgtest\\plain.nif";
    static constexpr const wchar_t* sharedPath = L"meshes\\pgtest\\shared.nif";
    static constexpr const wchar_t* markerPath = L"meshes\\pgtest\\marker.nif";
    static constexpr const wchar_t* facegenPath
        = L"meshes\\actors\\character\\facegendata\\facegeom\\pgtest.esp\\00000800.nif";

    [[nodiscard]] std::filesystem::path dataDir() const { return m_dir / L"Data"; }
    [[nodiscard]] std::filesystem::path outDir() const { return m_dir / L"Output"; }

    void SetUp() override
    {
        for (const auto* texture : {
                 L"textures\\pgtest\\stone.dds",
                 L"textures\\pgtest\\stone_n.dds",
                 L"textures\\pgtest\\stone_p.dds",
                 L"textures\\pgtest\\stone_m.dds",
                 L"textures\\pgtest\\wood.dds",
                 L"textures\\pgtest\\wood_n.dds",
                 L"textures\\pgtest\\wood_p.dds",
                 L"textures\\pgtest\\plain.dds",
                 L"textures\\pgtest\\plain_n.dds",
             }) {
            TestUtil::DDSBuilder::writeDDS(dataDir() / PGGamePath::toNative(texture), 16, 16);
        }

        const auto writeMesh = [this](const wchar_t* path, const std::wstring& base) {
            NIFBuilder builder;
            builder.addShape("Shape",
                             slots(L"textures\\pgtest\\" + base + L".dds", L"textures\\pgtest\\" + base + L"_n.dds"));
            builder.save(dataDir() / PGGamePath::toNative(path));
        };
        writeMesh(stonePath, L"stone");
        writeMesh(woodPath, L"wood");
        writeMesh(plainPath, L"plain");
        writeMesh(facegenPath, L"stone");

        // Two shapes on one shader and one texture set, the second one excluded from shader patching.
        NIFBuilder shared;
        auto* patched
            = shared.addShape("Patched", slots(L"textures\\pgtest\\stone.dds", L"textures\\pgtest\\stone_n.dds"));
        auto* ignored = shared.addShaderlessShape("Ignored");
        ignored->ShaderPropertyRef()->index = patched->ShaderPropertyRef()->index;
        shared.addBooleanExtraData(ignored, "PG_IGNORE", true);
        shared.save(dataDir() / PGGamePath::toNative(sharedPath));

        // A shape whose PG_STOCK block removes its alpha property, with a second shape behind it in the block list.
        NIFBuilder marked;
        auto* alphaShape
            = marked.addShape("Alpha", slots(L"textures\\pgtest\\plain.dds", L"textures\\pgtest\\plain_n.dds"));
        marked.addAlphaProperty(alphaShape);
        marked.addStringExtraData(alphaShape, PatcherMeshPreStockMarker::extraDataName, R"({"alpha_property": null})");
        auto* behind
            = marked.addShape("Behind", slots(L"textures\\pgtest\\plain.dds", L"textures\\pgtest\\plain_n.dds"));
        m_behindBlockID = marked.nif().GetBlockID(behind);
        marked.save(dataDir() / PGGamePath::toNative(markerPath));

        std::filesystem::create_directories(outDir());
        TestUtil::writeFile(outDir() / L"meta.ini", "[General]");

        m_pgd = std::make_unique<PGDirectory>(dataDir(), outDir());
        m_pgd->populateFileMap(false, false);
        m_pgd->mapFiles({ }, { }, { { L"textures\\pgtest\\stone_m.dds", TextureType::ComplexMaterial } }, { }, false);
        m_pgd->waitForMeshMapping();
        PGGlobals::setPGD(m_pgd.get());
        PGGlobals::setPGTextures(&m_textures);
        PGRunCache::initialize(outDir() / PGRunCache::s_cacheFilename, false);
        PGPatcher::resetRunState();

        PatcherUtil::PatcherMeshSet meshPatchers;
        meshPatchers.prePatchers.emplace_back(PatcherMeshPreStockMarker::factory());
        meshPatchers.prePatchers.emplace_back(PatcherMeshPreFixMeshLighting::factory());
        meshPatchers.prePatchers.emplace_back(PatcherMeshPreFixTextureSlotCount::factory());
        meshPatchers.shaderPatchers.emplace(PatcherMeshShaderDefault::shaderType(),
                                            PatcherMeshShaderDefault::factory());
        meshPatchers.shaderPatchers.emplace(PatcherMeshShaderVanillaParallax::shaderType(),
                                            PatcherMeshShaderVanillaParallax::factory());
        meshPatchers.shaderPatchers.emplace(PatcherMeshShaderComplexMaterial::shaderType(),
                                            PatcherMeshShaderComplexMaterial::factory());
        meshPatchers.postPatchers.emplace_back(PatcherMeshPostRestoreDefaultShaders::factory());
        PGPatcher::loadPatchers(meshPatchers, { });
    }

    void TearDown() override
    {
        PatcherMeshPreStockMarker::loadOptions(false);
        PGGlobals::fileSaver().waitForCompletion();
        PGRunCache::discard();
        PGRunCache::initialize(outDir() / PGRunCache::s_cacheFilename, false);
        PGPatcher::resetRunState();
        PGPatcher::loadPatchers(PatcherUtil::PatcherMeshSet(), PatcherUtil::PatcherTextureSet());
        PGGlobals::setPGMM(nullptr);
        PGGlobals::setPGTextures(nullptr);
        PGGlobals::setPGD(nullptr);
    }

    [[nodiscard]] nifly::NifFile loadOutput(const std::filesystem::path& relPath) const
    {
        return PGNIFUtil::loadNIFFromBytes(FileUtil::fileBytes(outDir() / PGGamePath::toNative(relPath)), false);
    }

    /// @brief Runs a mesh through the shape pipeline for one plugin use.
    static PGPatcher::MeshMeta runPipeline(nifly::NifFile& nif,
                                           std::unordered_map<unsigned,
                                                              PGTypes::TextureSet>& alternateTextures,
                                           const PGPlugin::MeshUseAttributes& use = PGPlugin::MeshUseAttributes())
    {
        PGPatcher::MeshMeta meta;
        std::unordered_set<unsigned> nonAltTexShapes;
        const bool isProcessed = PGPatcher::processNIF(L"meshes\\pgtest\\ignored.nif",
                                                       &nif,
                                                       meta,
                                                       use,
                                                       use.isSinglepassMATO,
                                                       FormKey(),
                                                       use.recType,
                                                       alternateTextures,
                                                       nonAltTexShapes);
        EXPECT_TRUE(isProcessed);
        return meta;
    }

    /// @brief Runs a mesh through the shape pipeline for one plugin use without alternate textures.
    static PGPatcher::MeshMeta runPipeline(nifly::NifFile& nif)
    {
        std::unordered_map<unsigned, PGTypes::TextureSet> alternateTextures;
        return runPipeline(nif, alternateTextures);
    }
};

TEST_F(PGPatcherTest,
       PatchMeshesWritesThePatchedMeshesAndTheirMetadata)
{
    EXPECT_TRUE(PGPatcher::isOutputEmpty()); // meta.ini does not count
    EXPECT_FALSE(PGPatcher::hasConflictData());

    std::vector<std::pair<size_t, size_t>> progress;
    std::vector<PGPatcher::MeshPatchStage> stages;
    PGPatcher::patchMeshes(
        false,
        true,
        { },
        false,
        false,
        false,
        false,
        [&progress](size_t done, size_t total) { progress.emplace_back(done, total); },
        [&stages](PGPatcher::MeshPatchStage stage) { stages.push_back(stage); });
    PGGlobals::fileSaver().waitForCompletion();

    ASSERT_FALSE(progress.empty());
    EXPECT_EQ(progress.back(), std::make_pair(size_t { 6 }, size_t { 6 }));
    EXPECT_EQ(stages, (std::vector<PGPatcher::MeshPatchStage> { PGPatcher::MeshPatchStage::Patching }));
    EXPECT_FALSE(PGPatcher::isOutputEmpty());
    EXPECT_TRUE(PGPatcher::hasConflictData());

    // Complex material wins over parallax for the stone.
    ASSERT_TRUE(std::filesystem::exists(outDir() / PGGamePath::toNative(stonePath)));
    const auto stone = loadOutput(stonePath);
    auto* stoneShader = dynamic_cast<nifly::BSLightingShaderProperty*>(stone.GetShader(stone.GetShapes().at(0)));
    ASSERT_NE(stoneShader, nullptr);
    EXPECT_EQ(stoneShader->GetShaderType(), nifly::BSLSP_ENVMAP);
    EXPECT_TRUE(PGNIFUtil::hasShaderFlag(stoneShader, nifly::SLSF1_ENVIRONMENT_MAPPING));
    const auto stoneSlots = PGNIFUtil::textureSlots(&stone, stone.GetShapes().at(0));
    EXPECT_EQ(stoneSlots[5], L"textures\\pgtest\\stone_m.dds");
    EXPECT_EQ(stoneSlots[4], PatcherMeshShaderComplexMaterial::s_dynCubemapPath.wstring());
    EXPECT_TRUE(stoneSlots[3].empty());
    EXPECT_EQ(m_pgd->isGenerated(stonePath), true);

    // Only a height map exists for the wood.
    ASSERT_TRUE(std::filesystem::exists(outDir() / PGGamePath::toNative(woodPath)));
    const auto wood = loadOutput(woodPath);
    auto* woodShader = dynamic_cast<nifly::BSLightingShaderProperty*>(wood.GetShader(wood.GetShapes().at(0)));
    ASSERT_NE(woodShader, nullptr);
    EXPECT_EQ(woodShader->GetShaderType(), nifly::BSLSP_PARALLAX);
    EXPECT_EQ(PGNIFUtil::textureSlots(&wood, wood.GetShapes().at(0))[3], L"textures\\pgtest\\wood_p.dds");

    // Nothing applies to the plain mesh, so it is not written; the facegen mesh is patched like any other.
    EXPECT_FALSE(std::filesystem::exists(outDir() / PGGamePath::toNative(plainPath)));
    EXPECT_TRUE(std::filesystem::exists(outDir() / PGGamePath::toNative(facegenPath)));

    // The diff lists the meshes that were written.
    const auto diff = PGPatcher::diffJSON();
    EXPECT_EQ(diff.size(), 5U) << diff.dump();
    ASSERT_TRUE(diff.contains("meshes\\pgtest\\stone.nif"));
    EXPECT_NE(diff["meshes\\pgtest\\stone.nif"]["crc32original"], diff["meshes\\pgtest\\stone.nif"]["crc32patched"]);
    EXPECT_FALSE(diff.contains("meshes\\pgtest\\plain.nif"));

    // The conflict viewer metadata lists every match of the dummy use.
    const auto meta = PGPatcher::patchMeta();
    ASSERT_TRUE(meta.contains(stonePath));
    const FormKey dummy { .modKey = L"", .formID = 0, .subMODL = "" };
    EXPECT_EQ(meta.at(stonePath).formKeys, (std::vector<FormKey> { dummy }));
    ASSERT_TRUE(meta.at(stonePath).shapeMeta.contains(0));
    const auto& shapeMeta = meta.at(stonePath).shapeMeta.at(0);
    EXPECT_EQ(shapeMeta.shapeName, "Shape");
    ASSERT_TRUE(shapeMeta.matches.contains(dummy));
    const auto& matches = shapeMeta.matches.at(dummy);
    ASSERT_EQ(matches.size(), 4U); // complex material, parallax and the default for the diffuse and the normal
    EXPECT_EQ(matches[0].shader, ShapeShader::ComplexMaterial);
    EXPECT_EQ(matches[0].matchedPath, L"textures\\pgtest\\stone_m.dds");
    EXPECT_EQ(matches[1].shader, ShapeShader::VanillaParallax);
    EXPECT_EQ(matches[1].matchedPath, L"textures\\pgtest\\stone_p.dds");
    EXPECT_EQ(matches[2].shader, ShapeShader::None);
    EXPECT_EQ(matches[2].matchedPath, L"textures\\pgtest\\stone.dds");
    EXPECT_EQ(matches[3].shader, ShapeShader::None);
    EXPECT_EQ(matches[3].matchedPath, L"textures\\pgtest\\stone_n.dds");
    EXPECT_TRUE(shapeMeta.prePatchersApplied.empty());
    EXPECT_TRUE(shapeMeta.postPatchersApplied.empty());
    ASSERT_TRUE(meta.contains(plainPath));
    const auto& plainMatches = meta.at(plainPath).shapeMeta.at(0).matches.at(dummy);
    ASSERT_EQ(plainMatches.size(), 2U); // only the default, for the diffuse and the normal
    EXPECT_EQ(plainMatches[0].shader, ShapeShader::None);
    EXPECT_EQ(plainMatches[1].shader, ShapeShader::None);

    // Resetting forgets the run.
    PGPatcher::resetRunState();
    EXPECT_FALSE(PGPatcher::hasConflictData());
    EXPECT_TRUE(PGPatcher::patchMeta().empty());
    EXPECT_TRUE(PGPatcher::diffJSON().empty());

    // The texture phase has nothing to do without texture patchers or hooks.
    progress.clear();
    PGPatcher::patchTextures(false, [&progress](size_t done, size_t total) { progress.emplace_back(done, total); });
    ASSERT_FALSE(progress.empty());
    EXPECT_EQ(progress.back().first, progress.back().second);
    EXPECT_EQ(progress.back().second, 9U);
}

TEST_F(PGPatcherTest,
       AHairSidecarMarksFacegenHair)
{
    // The facegen mesh is hair whose normal map has a sidecar.
    NIFBuilder hair;
    auto* shape = hair.addShape("Hair", slots(L"textures\\pgtest\\stone.dds", L"textures\\pgtest\\stone_n.dds"));
    hair.lightingShader(shape)->SetShaderType(nifly::BSLSP_HAIRTINT);
    hair.save(dataDir() / PGGamePath::toNative(facegenPath));
    TestUtil::writeFile(dataDir() / L"textures/pgtest/stone_n.json", R"({ "normal_flow": true })");
    m_pgd->populateFileMap(false, false);
    m_pgd->mapFiles({ }, { }, { { L"textures\\pgtest\\stone_m.dds", TextureType::ComplexMaterial } }, { }, false);
    m_pgd->waitForMeshMapping();

    PatcherUtil::PatcherMeshSet meshPatchers;
    meshPatchers.shaderPatchers.emplace(PatcherMeshShaderDefault::shaderType(), PatcherMeshShaderDefault::factory());
    meshPatchers.postPatchers.emplace_back(PatcherMeshPostHairFlowMap::factory());
    PGPatcher::loadPatchers(meshPatchers, { });
    PGPatcher::patchMeshes(false, true);
    PGGlobals::fileSaver().waitForCompletion();

    ASSERT_TRUE(std::filesystem::exists(outDir() / PGGamePath::toNative(facegenPath)));
    const auto facegen = loadOutput(facegenPath);
    const auto* const shader
        = dynamic_cast<nifly::BSLightingShaderProperty*>(facegen.GetShader(facegen.GetShapes().at(0)));
    ASSERT_NE(shader, nullptr);
    EXPECT_EQ(PGMaterialState::extraDataToJSON(facegen, *shader)[PGMaterialState::extraDataCSHairNormalFlow],
              nlohmann::json::array({ { { "type", "NiIntegerExtraData" }, { "value", 1 } } }));
}

TEST_F(PGPatcherTest,
       ShapeBlockIDsAreTakenBeforeAnyBlockIsDeleted)
{
    PGPatcher::patchMeshes(false, true);
    PGGlobals::fileSaver().waitForCompletion();

    // The stock marker deleted the alpha property of the first shape, which renumbered the second shape.
    ASSERT_TRUE(std::filesystem::exists(outDir() / PGGamePath::toNative(markerPath)));
    const auto marked = loadOutput(markerPath);
    nifly::NiShape* alphaShape = nullptr;
    for (auto* const shape : marked.GetShapes())
        if (shape->name.get() == "Alpha")
            alphaShape = shape;
    ASSERT_NE(alphaShape, nullptr);
    EXPECT_EQ(marked.GetAlphaProperty(alphaShape), nullptr);

    // The metadata still names the second shape by the block ID it has in the mesh as shipped.
    const auto meta = PGPatcher::patchMeta();
    ASSERT_TRUE(meta.contains(markerPath));
    ASSERT_TRUE(meta.at(markerPath).shapeMeta.contains(1));
    EXPECT_EQ(meta.at(markerPath).shapeMeta.at(1).shapeName, "Behind");
    EXPECT_EQ(meta.at(markerPath).shapeMeta.at(1).blockID, m_behindBlockID);
}

TEST_F(PGPatcherTest,
       ShapesSharingAShaderArePatchedIndependently)
{
    PGPatcher::patchMeshes(false, true);
    PGGlobals::fileSaver().waitForCompletion();

    ASSERT_TRUE(std::filesystem::exists(outDir() / PGGamePath::toNative(sharedPath)));
    const auto shared = loadOutput(sharedPath);
    nifly::NiShape* patched = nullptr;
    nifly::NiShape* ignored = nullptr;
    for (auto* const shape : shared.GetShapes())
        if (shape->name.get() == "Patched")
            patched = shape;
        else if (shape->name.get() == "Ignored")
            ignored = shape;
    ASSERT_NE(patched, nullptr);
    ASSERT_NE(ignored, nullptr);

    // The patched shape got its own shader and texture set with the complex material result.
    auto* const patchedShader = dynamic_cast<nifly::BSLightingShaderProperty*>(shared.GetShader(patched));
    auto* const ignoredShader = dynamic_cast<nifly::BSLightingShaderProperty*>(shared.GetShader(ignored));
    ASSERT_NE(patchedShader, nullptr);
    ASSERT_NE(ignoredShader, nullptr);
    EXPECT_NE(patchedShader, ignoredShader);
    EXPECT_NE(patchedShader->textureSetRef.index, ignoredShader->textureSetRef.index);
    EXPECT_EQ(patchedShader->GetShaderType(), nifly::BSLSP_ENVMAP);
    EXPECT_TRUE(PGNIFUtil::hasShaderFlag(patchedShader, nifly::SLSF1_ENVIRONMENT_MAPPING));
    EXPECT_EQ(PGNIFUtil::textureSlots(&shared, patched)[5], L"textures\\pgtest\\stone_m.dds");

    // The ignored shape keeps the shader and the textures the mesh shipped with.
    EXPECT_EQ(ignoredShader->GetShaderType(), nifly::BSLSP_DEFAULT);
    EXPECT_FALSE(PGNIFUtil::hasShaderFlag(ignoredShader, nifly::SLSF1_ENVIRONMENT_MAPPING));
    EXPECT_EQ(PGNIFUtil::textureSlots(&shared, ignored),
              slots(L"textures\\pgtest\\stone.dds", L"textures\\pgtest\\stone_n.dds"));
}

TEST_F(PGPatcherTest,
       AnIgnoredShapeComesOutOfThePipelineAsTheMeshShippedIt)
{
    // Every shape would get a stock marker, as with the "Only Generate DynDOLOD Files" option.
    PatcherMeshPreStockMarker::loadOptions(true);

    NIFBuilder builder;
    auto& nif = builder.nif();
    const auto stoneSlots = slots(L"textures\\pgtest\\stone.dds", L"textures\\pgtest\\stone_n.dds");

    // The marker on the shape. Its PG_STOCK block and the other pre patchers would change it, and it matches the
    // complex material.
    auto* onShape = builder.addShape("OnShape", stoneSlots);
    builder.addBooleanExtraData(onShape, "PG_IGNORE", true);
    builder.lightingShader(onShape)->softlighting = 0.9F;
    builder.textureSet(onShape)->textures.resize(3);
    builder.addAlphaProperty(onShape, 4845, 64);
    builder.addStringExtraData(onShape,
                               PatcherMeshPreStockMarker::extraDataName,
                               R"({"alpha_property": null, "textures": {"0": "textures\\pgtest\\wood.dds"}})");

    // The marker on the shader. The post patcher would restore the default shader and clear the height map, which does
    // not exist, from the alternate texture.
    auto* onShader = builder.addShape("OnShader", stoneSlots, nifly::BSLSP_PARALLAX);
    builder.addBooleanExtraData(builder.lightingShader(onShader), "PG_IGNORE", true);
    builder.addAlphaProperty(onShader);

    // A shape behind them gets the whole pipeline.
    auto* plain = builder.addShape("Plain", stoneSlots);

    auto onShaderAlternate = stoneSlots;
    onShaderAlternate[3] = L"textures\\pgtest\\missing_p.dds";
    std::unordered_map<unsigned, PGTypes::TextureSet> alternateTextures = { { 1, onShaderAlternate } };

    const auto onShapeBefore = shapeState(nif, *onShape);
    const auto onShaderBefore = shapeState(nif, *onShader);
    const auto meta = runPipeline(nif, alternateTextures);

    EXPECT_EQ(shapeState(nif, *onShape), onShapeBefore);
    EXPECT_EQ(shapeState(nif, *onShader), onShaderBefore);
    EXPECT_EQ(alternateTextures.at(1), onShaderAlternate);

    // Both still show up in the conflict viewer metadata, with nothing applied.
    ASSERT_EQ(meta.shapeMeta.size(), 3U);
    for (size_t shapeIdx = 0; shapeIdx < 2; shapeIdx++) {
        EXPECT_TRUE(meta.shapeMeta.at(shapeIdx).prePatchersApplied.empty());
        EXPECT_TRUE(meta.shapeMeta.at(shapeIdx).postPatchersApplied.empty());
        EXPECT_TRUE(meta.shapeMeta.at(shapeIdx).matches.empty());
    }

    EXPECT_EQ(builder.lightingShader(plain)->GetShaderType(), nifly::BSLSP_ENVMAP);
    EXPECT_EQ(PGNIFUtil::textureSlots(&nif, plain)[5], L"textures\\pgtest\\stone_m.dds");
    EXPECT_NE(PatcherMeshPreStockMarker::findMarker(nif, *plain), nullptr);
}

TEST_F(PGPatcherTest,
       PrePatchedParallaxIsRemovedForSinglePassMaterialUses)
{
    // The wood mesh as a parallax mod ships it, with a height map that exists.
    auto woodSlots = slots(L"textures\\pgtest\\wood.dds", L"textures\\pgtest\\wood_n.dds");
    woodSlots[3] = L"textures\\pgtest\\wood_p.dds";

    const auto patchFor = [&woodSlots](bool isSinglepassMATO) {
        NIFBuilder builder;
        auto* const shape = builder.addShape("Shape", woodSlots, nifly::BSLSP_PARALLAX);
        PGNIFUtil::setShaderFlag(builder.lightingShader(shape), nifly::SLSF1_PARALLAX);

        PGPlugin::MeshUseAttributes use;
        use.isSinglepassMATO = isSinglepassMATO;
        use.recType = PGPlugin::ModelRecordType::StaticObject;
        std::unordered_map<unsigned, PGTypes::TextureSet> alternateTextures;
        const auto meta = runPipeline(builder.nif(), alternateTextures, use);

        const auto* const shader = builder.lightingShader(shape);
        return std::make_tuple(shader->GetShaderType(),
                               PGNIFUtil::hasShaderFlag(shader, nifly::SLSF1_PARALLAX),
                               PGNIFUtil::textureSlots(&builder.nif(), shape),
                               meta.shapeMeta.at(0).postPatchersApplied);
    };

    // A static without a single pass material object keeps parallax.
    const auto [plainType, isPlainParallax, plainSlots, plainPostPatchers] = patchFor(false);
    EXPECT_EQ(plainType, nifly::BSLSP_PARALLAX);
    EXPECT_TRUE(isPlainParallax);
    EXPECT_EQ(plainSlots, woodSlots);
    EXPECT_TRUE(plainPostPatchers.empty());

    // A static with one gets the default shader, as Auto Parallax gives it in game.
    const auto [singlePassType, isSinglePassParallax, singlePassSlots, singlePassPostPatchers] = patchFor(true);
    EXPECT_EQ(singlePassType, nifly::BSLSP_DEFAULT);
    EXPECT_FALSE(isSinglePassParallax);
    EXPECT_EQ(singlePassSlots, slots(L"textures\\pgtest\\wood.dds", L"textures\\pgtest\\wood_n.dds"));
    EXPECT_EQ(singlePassPostPatchers, (std::vector<std::string> { "RestoreDefaultShaders" }));
}

TEST_F(PGPatcherTest,
       AnIgnoredShapeKeepsTheBlocksItSharesWithAPatchedShape)
{
    for (const bool isIgnoredFirst : { true, false }) {
        NIFBuilder builder;
        auto& nif = builder.nif();

        // Shapes are patched in order, so the result must not depend on which of the two comes first.
        nifly::BSTriShape* ignored = nullptr;
        if (isIgnoredFirst)
            ignored = builder.addShaderlessShape("Ignored");

        auto* patched
            = builder.addShape("Patched", slots(L"textures\\pgtest\\stone.dds", L"textures\\pgtest\\stone_n.dds"));
        builder.textureSet(patched)->textures.resize(3);
        builder.addAlphaProperty(patched, 4845, 64);

        // Restoring the stock alpha threshold writes the alpha property of the patched shape.
        builder.addStringExtraData(
            patched, PatcherMeshPreStockMarker::extraDataName, R"({"alpha_property": {"threshold": 200}})");

        if (!isIgnoredFirst)
            ignored = builder.addShaderlessShape("Ignored");

        ignored->ShaderPropertyRef()->index = patched->ShaderPropertyRef()->index;
        ignored->AlphaPropertyRef()->index = patched->AlphaPropertyRef()->index;
        builder.addBooleanExtraData(ignored, "PG_IGNORE", true);

        const auto ignoredBefore = shapeState(nif, *ignored);
        std::ignore = runPipeline(nif);

        EXPECT_EQ(shapeState(nif, *ignored), ignoredBefore) << isIgnoredFirst;

        EXPECT_NE(patched->ShaderPropertyRef()->index, ignored->ShaderPropertyRef()->index);
        EXPECT_EQ(builder.lightingShader(patched)->GetShaderType(), nifly::BSLSP_ENVMAP);
        EXPECT_EQ(builder.textureSet(patched)->textures.size(), 9U);
        EXPECT_EQ(PGNIFUtil::textureSlots(&nif, patched)[5], L"textures\\pgtest\\stone_m.dds");
        ASSERT_NE(nif.GetAlphaProperty(patched), nullptr);
        EXPECT_EQ(nif.GetAlphaProperty(patched)->threshold, 200U);
    }
}

TEST_F(PGPatcherTest,
       AShapeThatCannotChangeWithoutChangingAnIgnoredShapeIsLeftAlone)
{
    NIFBuilder builder;
    auto& nif = builder.nif();

    // A shader with a controller stays shared, so every write to the first shape would reach the second one.
    auto* tied = builder.addShape("Tied", slots(L"textures\\pgtest\\stone.dds", L"textures\\pgtest\\stone_n.dds"));
    auto* ignored = builder.addShaderlessShape("Ignored");
    ignored->ShaderPropertyRef()->index = tied->ShaderPropertyRef()->index;
    builder.addBooleanExtraData(ignored, "PG_IGNORE", true);
    auto controller = std::make_unique<nifly::BSLightingShaderPropertyFloatController>();
    controller->targetRef.index = tied->ShaderPropertyRef()->index;
    builder.lightingShader(tied)->controllerRef.index = nif.GetHeader().AddBlock(std::move(controller));

    const auto tiedBefore = shapeState(nif, *tied);
    const auto ignoredBefore = shapeState(nif, *ignored);
    const auto meta = runPipeline(nif);

    EXPECT_EQ(shapeState(nif, *tied), tiedBefore);
    EXPECT_EQ(shapeState(nif, *ignored), ignoredBefore);
    EXPECT_EQ(builder.lightingShader(tied)->GetShaderType(), nifly::BSLSP_DEFAULT);
    ASSERT_EQ(meta.shapeMeta.size(), 2U);
    EXPECT_TRUE(meta.shapeMeta.at(0).matches.empty());
}

TEST_F(PGPatcherTest,
       PatchMeshesHonorsTheFacegenAndRecordTypeFilters)
{
    PGPatcher::patchMeshes(false, true, { }, false, true);
    PGGlobals::fileSaver().waitForCompletion();
    EXPECT_FALSE(std::filesystem::exists(outDir() / PGGamePath::toNative(facegenPath)));
    EXPECT_TRUE(std::filesystem::exists(outDir() / PGGamePath::toNative(stonePath)));
    EXPECT_FALSE(PGPatcher::patchMeta().contains(facegenPath));

    // Without plugin uses and without forcing the base patch nothing is patched.
    std::filesystem::remove_all(outDir() / L"meshes");
    m_pgd->clearGeneratedFiles();
    PGPatcher::resetRunState();
    PGPatcher::patchMeshes(false, false);
    PGGlobals::fileSaver().waitForCompletion();
    EXPECT_FALSE(std::filesystem::exists(outDir() / PGGamePath::toNative(stonePath)));
    EXPECT_TRUE(
        std::filesystem::exists(outDir() / PGGamePath::toNative(facegenPath))); // facegen meshes never have plugin uses
    EXPECT_TRUE(PGPatcher::patchMeta().contains(facegenPath));

    // Dummy uses pass the record type filter.
    std::filesystem::remove_all(outDir() / L"meshes");
    m_pgd->clearGeneratedFiles();
    PGPatcher::resetRunState();
    PGPatcher::patchMeshes(false, true, { PGPlugin::ModelRecordType::Weapon }, true, false);
    PGGlobals::fileSaver().waitForCompletion();
    EXPECT_TRUE(std::filesystem::exists(outDir() / PGGamePath::toNative(stonePath)));
}

TEST_F(PGPatcherTest,
       OutputDirectoryCleanupKeepsForeignFilesSafe)
{
    PGPatcher::patchMeshes(false, true);
    PGGlobals::fileSaver().waitForCompletion();
    TestUtil::writeFile(outDir() / L"PGPatcher.esp", "plugin");
    TestUtil::writeFile(outDir() / L"PG_1.esp", "plugin");
    TestUtil::writeFile(outDir() / L"ParallaxGen_Diff.json", "{}");
    TestUtil::writeFile(outDir() / PGRunCache::s_cacheFilename, "cache");
    TestUtil::writeFile(outDir() / L"textures/pgtest/stone_m.dds", "generated");
    TestUtil::writeFile(outDir() / L"pgpatcher_output.zip", "zip");

    // A file PGPatcher did not create stops the cleanup.
    TestUtil::writeFile(outDir() / L"readme.txt", "mine");
    PGPatcher::deleteOutputDir(true, false);
    EXPECT_TRUE(TestLog::contains(spdlog::level::critical, "Output directory has non-PGPatcher related files"));
    EXPECT_TRUE(std::filesystem::exists(outDir() / PGGamePath::toNative(stonePath)));
    EXPECT_TRUE(std::filesystem::exists(outDir() / L"PG_1.esp"));
    std::filesystem::remove(outDir() / L"readme.txt");

    // Keeping the incremental output keeps meshes, textures and the cache, and deletes the plugins and the diff.
    PGPatcher::deleteOutputDir(false, true);
    EXPECT_TRUE(std::filesystem::exists(outDir() / PGGamePath::toNative(stonePath)));
    EXPECT_TRUE(std::filesystem::exists(outDir() / L"textures/pgtest/stone_m.dds"));
    EXPECT_TRUE(std::filesystem::exists(outDir() / PGRunCache::s_cacheFilename));
    EXPECT_TRUE(std::filesystem::exists(outDir() / L"pgpatcher_output.zip")); // not a pre-output cleanup
    EXPECT_FALSE(std::filesystem::exists(outDir() / L"PGPatcher.esp"));
    EXPECT_FALSE(std::filesystem::exists(outDir() / L"PG_1.esp"));
    EXPECT_FALSE(std::filesystem::exists(outDir() / L"ParallaxGen_Diff.json"));
    EXPECT_TRUE(std::filesystem::exists(outDir() / L"meta.ini"));
    EXPECT_FALSE(PGPatcher::isOutputEmpty());

    // A full cleanup before a run leaves only the mod manager metadata.
    PGPatcher::deleteOutputDir(true, false);
    EXPECT_FALSE(std::filesystem::exists(outDir() / L"meshes"));
    EXPECT_FALSE(std::filesystem::exists(outDir() / L"textures"));
    EXPECT_FALSE(std::filesystem::exists(outDir() / PGRunCache::s_cacheFilename));
    EXPECT_FALSE(std::filesystem::exists(outDir() / L"pgpatcher_output.zip"));
    EXPECT_TRUE(std::filesystem::exists(outDir() / L"meta.ini"));
    EXPECT_TRUE(PGPatcher::isOutputEmpty());

    // A missing output directory is empty and needs no cleanup.
    std::filesystem::remove_all(outDir());
    EXPECT_TRUE(PGPatcher::isOutputEmpty());
    EXPECT_NO_THROW(PGPatcher::deleteOutputDir(true, false));
}

TEST_F(PGPatcherTest,
       AnUpdateFollowsTheJSONOfAHeightMap)
{
    // A run as the launcher makes one after the preparation: a new directory classifies the textures again, and a
    // previous output is updated in place.
    const auto run = [this](bool isUpdate) {
        PGRunCache::initialize(outDir() / PGRunCache::s_cacheFilename, true, !isUpdate);
        auto pgd = std::make_unique<PGDirectory>(dataDir(), outDir());
        pgd->populateFileMap(false, false);
        pgd->mapFiles({ }, { }, { { L"textures\\pgtest\\stone_m.dds", TextureType::ComplexMaterial } }, { }, false);
        pgd->waitForMeshMapping();
        PGGlobals::setPGD(pgd.get());
        m_pgd = std::move(pgd);

        PGPatcher::resetRunState();
        PGRunCache::beginRun();
        EXPECT_EQ(PGRunCache::hasPreviousRun(), isUpdate);
        if (PGRunCache::hasPreviousRun()) {
            PGPatcher::deleteOutputDir(true, true);
            PGRunCache::snapshotOutputDirectory();
        } else {
            PGPatcher::deleteOutputDir();
        }
        PGPatcher::patchMeshes(false, true);
        PGPatcher::patchTextures(false);
        PGGlobals::fileSaver().waitForCompletion();
        EXPECT_TRUE(PGRunCache::finishRun(true));
    };
    const auto shaderType = [this](const wchar_t* path) {
        const auto nif = loadOutput(path);
        const auto* const shader = nif.GetShader(nif.GetShapes().at(0));
        return shader ? shader->GetShaderType() : std::numeric_limits<uint32_t>::max();
    };
    // Every mesh but the wood is skipped by an update (info lines are never suppressed as repeats).
    const auto updatesSkippingAllButTheWood
        = [] { return TestLog::count(spdlog::level::info, "Update cache: 5 of 6 meshes are unchanged"); };
    const auto jsonPath = dataDir() / L"textures/pgtest/wood_p.json";

    run(false);
    ASSERT_TRUE(std::filesystem::exists(outDir() / PGGamePath::toNative(woodPath)));
    EXPECT_EQ(shaderType(woodPath), nifly::BSLSP_PARALLAX);
    const auto stoneWritten = std::filesystem::last_write_time(outDir() / PGGamePath::toNative(stonePath));

    // The JSON disables the height map: the update patches the wood again, which leaves nothing to write.
    TestUtil::writeFile(jsonPath, R"({"disabled": true})");
    auto updates = updatesSkippingAllButTheWood();
    run(true);
    EXPECT_EQ(updatesSkippingAllButTheWood(), updates + 1);
    EXPECT_FALSE(std::filesystem::exists(outDir() / PGGamePath::toNative(woodPath)));
    EXPECT_FALSE(PGPatcher::diffJSON().contains("meshes\\pgtest\\wood.nif"));
    // The stone does not use the height map, so its output was kept.
    EXPECT_EQ(std::filesystem::last_write_time(outDir() / PGGamePath::toNative(stonePath)), stoneWritten);

    // Enabled again, the height map is back.
    TestUtil::writeFile(jsonPath, R"({"disabled": false})");
    updates = updatesSkippingAllButTheWood();
    run(true);
    EXPECT_EQ(updatesSkippingAllButTheWood(), updates + 1);
    ASSERT_TRUE(std::filesystem::exists(outDir() / PGGamePath::toNative(woodPath)));
    EXPECT_EQ(shaderType(woodPath), nifly::BSLSP_PARALLAX);
    EXPECT_EQ(std::filesystem::last_write_time(outDir() / PGGamePath::toNative(stonePath)), stoneWritten);
}

TEST_F(PGPatcherTest,
       VanillaStyleSlotPathsMatchTheTexturesTheEngineLoads)
{
    // Vanilla meshes store the folder their textures were built in; the engine loads them from the textures folder.
    NIFBuilder builder;
    auto* const shape = builder.addShape("Shape",
                                         slots(L"SkyrimHD\\build\\pc\\data\\textures\\pgtest\\wood.dds",
                                               L"skyrimhd\\build\\pc\\data\\textures\\pgtest\\wood_n.dds"));
    std::ignore = runPipeline(builder.nif());

    // The height map of the wood is found, and the paths the shape had stay as the mesh stores them.
    EXPECT_EQ(builder.lightingShader(shape)->GetShaderType(), nifly::BSLSP_PARALLAX);
    EXPECT_EQ(PGNIFUtil::textureSlot(&builder.nif(), shape, TextureSlots::Parallax), "textures\\pgtest\\wood_p.dds");
    std::string diffuse;
    builder.nif().GetTextureSlot(shape, diffuse, 0);
    EXPECT_EQ(diffuse, "SkyrimHD\\build\\pc\\data\\textures\\pgtest\\wood.dds");
}

TEST_F(PGPatcherTest,
       PrePatchedParallaxIsKeptWhenItsHeightPathResolvesToAHeightMap)
{
    // A parallax mod's mesh with vanilla style paths, whose height map does not share the diffuse's name.
    auto plainSlots = slots(L"skyrimhd\\build\\pc\\data\\textures\\pgtest\\plain.dds",
                            L"skyrimhd\\build\\pc\\data\\textures\\pgtest\\plain_n.dds");
    plainSlots[3] = L"skyrimhd\\build\\pc\\data\\textures\\pgtest\\wood_p.dds";
    NIFBuilder builder;
    auto* const shape = builder.addShape("Shape", plainSlots, nifly::BSLSP_PARALLAX);
    PGNIFUtil::setShaderFlag(builder.lightingShader(shape), nifly::SLSF1_PARALLAX);
    const auto meta = runPipeline(builder.nif());

    // Disable Pre-Patched Materials finds the height map the engine loads, so the shape keeps parallax.
    const auto* const shader = builder.lightingShader(shape);
    EXPECT_EQ(shader->GetShaderType(), nifly::BSLSP_PARALLAX);
    EXPECT_TRUE(PGNIFUtil::hasShaderFlag(shader, nifly::SLSF1_PARALLAX));
    EXPECT_TRUE(meta.shapeMeta.at(0).postPatchersApplied.empty());
    std::string height;
    builder.nif().GetTextureSlot(shape, height, 3);
    EXPECT_EQ(height, "skyrimhd\\build\\pc\\data\\textures\\pgtest\\wood_p.dds");
}

TEST_F(PGPatcherTest,
       MeshesOfAModWithIgnoredMeshesAreNotPatched)
{
    static constexpr const wchar_t* archivedPath = L"meshes\\pgignored\\archived.nif";
    static constexpr const wchar_t* loosePath = L"meshes\\pgignored\\loose.nif";
    static constexpr const wchar_t* keptPath = L"meshes\\pgignored\\kept.nif";

    // A game with the same height mapped mesh in the archive of one mod and loose in two others, deployed by Vortex.
    // The archive's mod ships the height map loose, so it is a known mod even without its archive.
    const TestUtil::FakeGame fake;
    for (const auto* texture : {
             L"textures\\pgignored\\wood.dds",
             L"textures\\pgignored\\wood_n.dds",
             L"textures\\pgignored\\wood_p.dds",
         }) {
        TestUtil::DDSBuilder::writeDDS(fake.dataDir() / PGGamePath::toNative(texture), 16, 16);
    }
    NIFBuilder builder;
    builder.addShape("Shape", slots(L"textures\\pgignored\\wood.dds", L"textures\\pgignored\\wood_n.dds"));
    const auto mesh = builder.bytes();
    fake.addPlugin(L"ArchiveMod.esp");
    TestUtil::BSABuilder archive;
    archive.addFile("meshes\\pgignored\\archived.nif", mesh);
    archive.write(fake.dataDir() / L"ArchiveMod.bsa");
    fake.writeDataFile(loosePath, mesh);
    fake.writeDataFile(keptPath, mesh);

    const TestUtil::TempDir staging;
    for (const auto* folder : { L"ArchiveMod-1-1-1", L"LooseMod-2-1-1", L"KeptMod-3-1-1" })
        std::filesystem::create_directories(staging / folder);
    nlohmann::json deployment;
    deployment["stagingPath"] = TestUtil::pathToUTF8(staging.path());
    deployment["files"] = nlohmann::json::array({
        { { "relPath", "ArchiveMod.bsa" }, { "source", "ArchiveMod-1-1-1" } },
        { { "relPath", "textures\\pgignored\\wood_p.dds" }, { "source", "ArchiveMod-1-1-1" } },
        { { "relPath", "meshes\\pgignored\\loose.nif" }, { "source", "LooseMod-2-1-1" } },
        { { "relPath", "meshes\\pgignored\\kept.nif" }, { "source", "KeptMod-3-1-1" } },
    });
    TestUtil::writeFile(fake.dataDir() / L"vortex.deployment.json", deployment.dump());
    PGModManager pgmm(PGModManager::ModManagerType::Vortex);
    pgmm.populateModFileMapVortex(fake.dataDir());
    const auto archiveMod = pgmm.mod(L"ArchiveMod");
    const auto looseMod = pgmm.mod(L"LooseMod");
    ASSERT_NE(archiveMod, nullptr);
    ASSERT_NE(looseMod, nullptr);
    // A new mod with a height map is enabled (PGModManager::updateStateFromModlist()), and only the height maps of
    // enabled mods are used.
    archiveMod->isEnabled = true;
    PGGlobals::setPGMM(&pgmm);

    BethesdaGame game = fake.game();
    PGDirectory pgd(&game, outDir());
    pgd.populateFileMap(true, false);
    pgd.mapFiles({ }, { }, { }, { }, false);
    pgd.waitForMeshMapping();
    PGGlobals::setPGD(&pgd);

    const auto patch = [this, &pgd] {
        std::filesystem::remove_all(outDir() / L"meshes");
        pgd.clearGeneratedFiles();
        PGPatcher::resetRunState();
        PGPatcher::patchMeshes(false, true);
        PGGlobals::fileSaver().waitForCompletion();
    };
    const auto isPatched
        = [this](const wchar_t* path) { return std::filesystem::exists(outDir() / PGGamePath::toNative(path)); };

    // The meshes of the mod that deployed the archive and of the first loose mesh's mod are ignored.
    archiveMod->areMeshesIgnored = true;
    looseMod->areMeshesIgnored = true;
    patch();
    EXPECT_FALSE(isPatched(archivedPath));
    EXPECT_FALSE(isPatched(loosePath));
    EXPECT_TRUE(isPatched(keptPath));
    EXPECT_FALSE(PGPatcher::patchMeta().contains(archivedPath));
    EXPECT_FALSE(PGPatcher::patchMeta().contains(loosePath));

    // With their meshes no longer ignored, both get the height map like the other one.
    archiveMod->areMeshesIgnored = false;
    looseMod->areMeshesIgnored = false;
    patch();
    EXPECT_TRUE(isPatched(archivedPath));
    EXPECT_TRUE(isPatched(loosePath));
    EXPECT_TRUE(isPatched(keptPath));

    // The fixture's directory is the global one again before this one goes away.
    PGGlobals::setPGD(m_pgd.get());
}

/**
 * @brief A game whose master has a record for every outcome of the object bounds, and the meshes they use: the stone
 * and the wood are patched (the stone is used by a static and an activator, the wood by a tree), the plain mesh is not
 * (a tree, grass and a static use it), and the forest has a twig that a True PBR rule deletes (a tree uses it). Every
 * shape sits away from the origin, so the bounds are recognizable.
 */
class PGPatcherObjectBoundsTest : public ::testing::Test {
protected:
    // gtest fixtures share their state with the tests through protected members.
    // NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes)
    TestUtil::FakeGame m_fake;
    std::optional<BethesdaGame> m_game;
    std::unique_ptr<PGDirectory> m_pgd;
    PGTextures m_textures;
    // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes)

    static constexpr uint32_t stoneStaticID = 0x000800;
    static constexpr uint32_t woodTreeID = 0x000801;
    static constexpr uint32_t plainTreeID = 0x000802;
    static constexpr uint32_t plainStaticID = 0x000803;
    static constexpr uint32_t stoneActivatorID = 0x000804;
    static constexpr uint32_t plainGrassID = 0x000805;
    static constexpr uint32_t forestTreeID = 0x000806;

    // The quad of the meshes moved to x 5.5 to 6.5, y -3.5 to -2.5 and z 2.5, truncated toward zero.
    static constexpr PGTypes::ObjectBounds meshBounds { .min = { 5, -3, 2 }, .max = { 6, -2, 2 } };
    // The forest has a second quad far away, which the output mesh no longer has.
    static constexpr PGTypes::ObjectBounds forestOriginalBounds { .min = { 5, -3, 2 }, .max = { 101, 101, 100 } };

    [[nodiscard]] std::filesystem::path outDir() const { return m_fake.gameDir() / L"Output"; }
    [[nodiscard]] std::filesystem::path cacheFile() const { return outDir() / PGRunCache::s_cacheFilename; }

    void SetUp() override
    {
        for (const auto* texture : {
                 L"textures\\pgbounds\\stone.dds",
                 L"textures\\pgbounds\\stone_n.dds",
                 L"textures\\pgbounds\\stone_m.dds",
                 L"textures\\pgbounds\\wood.dds",
                 L"textures\\pgbounds\\wood_n.dds",
                 L"textures\\pgbounds\\wood_p.dds",
                 L"textures\\pgbounds\\plain.dds",
                 L"textures\\pgbounds\\plain_n.dds",
                 L"textures\\pgbounds\\forest.dds",
                 L"textures\\pgbounds\\forest_n.dds",
                 L"textures\\pgbounds\\twig.dds",
                 L"textures\\pgbounds\\twig_n.dds",
             }) {
            TestUtil::DDSBuilder::writeDDS(m_fake.dataDir() / PGGamePath::toNative(texture), 16, 16);
        }

        const auto addShape = [](NIFBuilder& builder,
                                 const std::string& name,
                                 const std::wstring& base,
                                 const nifly::Vector3& translation) {
            auto* shape = builder.addShape(
                name, slots(L"textures\\pgbounds\\" + base + L".dds", L"textures\\pgbounds\\" + base + L"_n.dds"));
            shape->transform.translation = translation;
        };
        const auto writeMesh = [&](const wchar_t* path, const std::wstring& base) {
            NIFBuilder builder;
            addShape(builder, "Shape", base, nifly::Vector3(5.5F, -3.5F, 2.5F));
            builder.save(m_fake.dataDir() / PGGamePath::toNative(path));
        };
        writeMesh(L"meshes\\pgbounds\\stone.nif", L"stone");
        writeMesh(L"meshes\\pgbounds\\wood.nif", L"wood");
        writeMesh(L"meshes\\pgbounds\\plain.nif", L"plain");
        {
            NIFBuilder forest;
            addShape(forest, "Trunk", L"forest", nifly::Vector3(5.5F, -3.5F, 2.5F));
            addShape(forest, "Twig", L"twig", nifly::Vector3(100.5F, 100.5F, 100.5F));
            forest.save(m_fake.dataDir() / L"meshes/pgbounds/forest.nif");
        }
        TestUtil::writeFile(m_fake.dataDir() / L"PBRNIFPatcher/pgbounds.json",
                            R"([{"match_diffuse": "pgbounds\\twig", "delete": true}])");
        std::filesystem::create_directories(outDir());

        // PGPlugin stays initialized for the rest of the process, so these records must not name a mesh of another
        // test: the meshes of this fixture have a folder of their own.
        TestUtil::PluginBuilder master("Skyrim.esm", true);
        master.addStatic(stoneStaticID, "StoneSTAT", "pgbounds\\stone.nif");
        master.addModelRecord("TREE", woodTreeID, "WoodTREE", "pgbounds\\wood.nif");
        master.addModelRecord("TREE", plainTreeID, "PlainTREE", "pgbounds\\plain.nif");
        master.addStatic(plainStaticID, "PlainSTAT", "pgbounds\\plain.nif");
        master.addModelRecord("ACTI", stoneActivatorID, "StoneACTI", "pgbounds\\stone.nif");
        master.addModelRecord("GRAS", plainGrassID, "PlainGRAS", "pgbounds\\plain.nif");
        master.addModelRecord("TREE", forestTreeID, "ForestTREE", "pgbounds\\forest.nif");
        m_fake.writeDataFile(L"Skyrim.esm", master.bytes());
        m_game.emplace(m_fake.game());
        PGPlugin::initialize(*m_game, TestUtil::executableDir());
        PGPlugin::populateObjs();

        m_pgd = std::make_unique<PGDirectory>(m_fake.dataDir(), outDir());
        m_pgd->populateFileMap(false, false);
        m_pgd->mapFiles({ }, { }, { { L"textures\\pgbounds\\stone_m.dds", TextureType::ComplexMaterial } }, { }, false);
        m_pgd->waitForMeshMapping();
        PGGlobals::setPGD(m_pgd.get());
        PGGlobals::setPGTextures(&m_textures);
        PGRunCache::initialize(cacheFile(), false);
        PGPatcher::resetRunState();

        PatcherUtil::PatcherMeshSet meshPatchers;
        meshPatchers.prePatchers.emplace_back(PatcherMeshPreFixTextureSlotCount::factory());
        meshPatchers.shaderPatchers.emplace(PatcherMeshShaderDefault::shaderType(),
                                            PatcherMeshShaderDefault::factory());
        meshPatchers.shaderPatchers.emplace(PatcherMeshShaderVanillaParallax::shaderType(),
                                            PatcherMeshShaderVanillaParallax::factory());
        meshPatchers.shaderPatchers.emplace(PatcherMeshShaderComplexMaterial::shaderType(),
                                            PatcherMeshShaderComplexMaterial::factory());
        meshPatchers.shaderPatchers.emplace(PatcherMeshShaderTruePBR::shaderType(),
                                            PatcherMeshShaderTruePBR::factory());
        PatcherMeshShaderTruePBR::loadOptions(true, false);
        PatcherMeshShaderTruePBR::loadStatics(m_pgd->pbrJSONs(), false);
        meshPatchers.postPatchers.emplace_back(PatcherMeshPostRestoreDefaultShaders::factory());
        PGPatcher::loadPatchers(meshPatchers, { });
    }

    void TearDown() override
    {
        PGGlobals::fileSaver().waitForCompletion();
        PGRunCache::discard();
        PGRunCache::initialize(cacheFile(), false);
        PGPatcher::resetRunState();
        PGPatcher::loadPatchers(PatcherUtil::PatcherMeshSet(), PatcherUtil::PatcherTextureSet());
        PGPlugin::resetPatchingState();
        PGGlobals::setPGTextures(nullptr);
        PGGlobals::setPGD(nullptr);
    }

    /// @brief Patches the meshes and returns the plugin with the overrides, which is only written by savePlugin().
    [[nodiscard]] std::filesystem::path patchMeshes(bool shouldRecalculateBounds,
                                                    const std::unordered_set<PGPlugin::ModelRecordType>& recTypes = { },
                                                    bool shouldCheckRecTypes = false)
    {
        PGPatcher::patchMeshes(
            false, false, recTypes, shouldCheckRecTypes, false, false, false, { }, { }, shouldRecalculateBounds);
        PGGlobals::fileSaver().waitForCompletion();
        return outDir() / L"PG_1.esp";
    }

    /// @brief Patches the meshes, saves the plugins next to them and returns the plugin with the overrides.
    [[nodiscard]] std::filesystem::path patchAndSave(bool shouldRecalculateBounds)
    {
        const auto plugin = patchMeshes(shouldRecalculateBounds);
        PGPlugin::savePlugin(outDir(), PGPlugin::ESMMode::PGPatcherOnly);
        return plugin;
    }

    /// @brief What the records of a run have to hold when the bounds are recalculated.
    static void expectRecalculatedBounds(const std::filesystem::path& plugin)
    {
        // Trees and grass get the bounds of the mesh PG outputs, and those of the original mesh when it is not output.
        EXPECT_EQ(PluginReader::objectBounds(plugin, "TREE", woodTreeID), meshBounds);
        EXPECT_EQ(PluginReader::objectBounds(plugin, "TREE", plainTreeID), meshBounds);
        EXPECT_EQ(PluginReader::objectBounds(plugin, "GRAS", plainGrassID), meshBounds);

        // The output mesh of the forest has no twig anymore, so its bounds are the ones of the trunk and not the ones
        // of the original mesh.
        EXPECT_NE(PluginReader::objectBounds(plugin, "TREE", forestTreeID), forestOriginalBounds);
        EXPECT_EQ(PluginReader::objectBounds(plugin, "TREE", forestTreeID), meshBounds);

        // The other record types keep their own OBND, whether PG outputs their mesh or not.
        EXPECT_EQ(PluginReader::objectBounds(plugin, "STAT", stoneStaticID), std::nullopt);
        EXPECT_EQ(PluginReader::objectBounds(plugin, "STAT", plainStaticID), std::nullopt);
        EXPECT_EQ(PluginReader::objectBounds(plugin, "ACTI", stoneActivatorID), std::nullopt);
    }
};

TEST_F(PGPatcherObjectBoundsTest,
       TreeAndGrassRecordsGetTheBoundsOfTheirMeshWhenAsked)
{
    const auto plugin = patchAndSave(true);
    ASSERT_TRUE(std::filesystem::exists(outDir() / L"meshes/pgbounds/stone.nif"));
    ASSERT_TRUE(std::filesystem::exists(outDir() / L"meshes/pgbounds/wood.nif"));
    ASSERT_TRUE(std::filesystem::exists(outDir() / L"meshes/pgbounds/forest.nif"));
    EXPECT_FALSE(std::filesystem::exists(outDir() / L"meshes/pgbounds/plain.nif"));
    expectRecalculatedBounds(plugin);
}

TEST_F(PGPatcherObjectBoundsTest,
       NoRecordIsUpdatedWithoutTheOption)
{
    const auto plugin = patchAndSave(false);
    EXPECT_TRUE(std::filesystem::exists(outDir() / L"meshes/pgbounds/stone.nif"));
    EXPECT_FALSE(std::filesystem::exists(plugin)); // no record changed
}

TEST_F(PGPatcherObjectBoundsTest,
       AnOutputThatOnlyHoldsOverridesIsNotEmpty)
{
    // Only the grass is patched, and nothing patches its mesh, so the only change of the run is its OBND.
    const auto plugin = patchMeshes(true, { PGPlugin::ModelRecordType::Grass }, true);
    EXPECT_TRUE(PGPatcher::isOutputEmpty());
    EXPECT_TRUE(PGPlugin::hasModifiedRecords());

    PGPlugin::savePlugin(outDir(), PGPlugin::ESMMode::PGPatcherOnly);
    EXPECT_EQ(PluginReader::objectBounds(plugin, "GRAS", plainGrassID), meshBounds);
    EXPECT_EQ(PluginReader::objectBounds(plugin, "TREE", plainTreeID), std::nullopt); // its type is not patched
}

TEST_F(PGPatcherObjectBoundsTest,
       TheBoundsSurviveAnIncrementalRun)
{
    PGRunCache::initialize(cacheFile(), true, true);
    PGRunCache::setConfigFingerprint(1);
    PGRunCache::setPluginFingerprint(1);
    const auto plugin = patchAndSave(true);
    expectRecalculatedBounds(plugin);
    ASSERT_TRUE(PGRunCache::finishRun(true));

    // The next run finds nothing changed, so it replays the previous results instead of patching the meshes.
    PGPatcher::resetRunState();
    PGPlugin::resetPatchingState();
    m_pgd->clearGeneratedFiles(); // a new run starts with a file map that does not hold the previous output
    std::filesystem::remove(plugin);
    PGRunCache::initialize(cacheFile(), true, false);
    PGRunCache::setConfigFingerprint(1);
    PGRunCache::setPluginFingerprint(1);
    PGRunCache::snapshotOutputDirectory();
    TestLog::clear();
    const auto replayedPlugin = patchAndSave(true);
    EXPECT_TRUE(TestLog::contains(spdlog::level::info, "Update cache: 4 of 4 meshes are unchanged"));
    expectRecalculatedBounds(replayedPlugin);
}

TEST(PGPatcherSortTest,
     ShaderMatchesAreSortedByModPriorityShaderAndPath)
{
    const auto high = makeMod(L"High", 10);
    const auto low = makeMod(L"Low", 1);
    std::vector<PatcherUtil::ShaderPatcherMatch> matches {
        shaderMatch(nullptr, ShapeShader::TruePBR, L"textures\\z.dds"),
        shaderMatch(low, ShapeShader::ComplexMaterial, L"textures\\b.dds"),
        shaderMatch(high, ShapeShader::VanillaParallax, L"textures\\c.dds"),
        shaderMatch(high, ShapeShader::VanillaParallax, L"textures\\a.dds"),
        shaderMatch(high, ShapeShader::VanillaParallax, L"textures\\d.dds", ShapeShader::ComplexMaterial),
        shaderMatch(nullptr, ShapeShader::None, L"textures\\y.dds"),
    };
    PGPatcher::sortMatches(matches);

    // Matches with a mod come first, higher priority first; then the better (transformed) shader, then the path.
    ASSERT_EQ(matches.size(), 6U);
    EXPECT_EQ(matches[0].match.matchedPath, L"textures\\d.dds"); // high, upgraded to complex material
    EXPECT_EQ(matches[1].match.matchedPath, L"textures\\a.dds");
    EXPECT_EQ(matches[2].match.matchedPath, L"textures\\c.dds");
    EXPECT_EQ(matches[3].match.matchedPath, L"textures\\b.dds"); // low priority mod
    EXPECT_EQ(matches[4].match.matchedPath, L"textures\\z.dds"); // no mod, PBR
    EXPECT_EQ(matches[5].match.matchedPath, L"textures\\y.dds"); // no mod, default
}

TEST(PGPatcherSortTest,
     MatchMetadataIsSortedByTheGivenModOrder)
{
    const auto first = makeMod(L"First", 0);
    const auto second = makeMod(L"Second", 0);
    const auto unknown = makeMod(L"Unknown", 0);
    const auto meta = [](const std::shared_ptr<PGModManager::Mod>& mod,
                         ShapeShader shader,
                         const wchar_t* path,
                         ShapeShader transformTo = ShapeShader::Unknown) {
        PGPatcher::MatchMeta match;
        match.mod = mod;
        match.shader = shader;
        match.matchedPath = path;
        match.shaderTransformTo = transformTo;
        return match;
    };
    std::vector<PGPatcher::MatchMeta> matches {
        meta(nullptr, ShapeShader::TruePBR, L"textures\\none.dds"),
        meta(unknown, ShapeShader::TruePBR, L"textures\\unknown.dds"),
        meta(second, ShapeShader::ComplexMaterial, L"textures\\second.dds"),
        meta(first, ShapeShader::VanillaParallax, L"textures\\first_b.dds"),
        meta(first, ShapeShader::VanillaParallax, L"textures\\first_a.dds"),
        meta(first, ShapeShader::VanillaParallax, L"textures\\first_c.dds", ShapeShader::ComplexMaterial),
    };
    PGPatcher::sortMatches(matches, { first, second });

    ASSERT_EQ(matches.size(), 6U);
    EXPECT_EQ(matches[0].matchedPath, L"textures\\first_c.dds");
    EXPECT_EQ(matches[1].matchedPath, L"textures\\first_a.dds");
    EXPECT_EQ(matches[2].matchedPath, L"textures\\first_b.dds");
    EXPECT_EQ(matches[3].matchedPath, L"textures\\second.dds");
    // Mods that are not in the list and no mod at all rank last, in path order.
    EXPECT_EQ(matches[4].matchedPath, L"textures\\none.dds");
    EXPECT_EQ(matches[5].matchedPath, L"textures\\unknown.dds");
}

TEST_F(PGPatcherTest,
       TheMatchesDigestFollowsTheSlotsAndThePatchers)
{
    const auto stone = slots(L"textures\\pgtest\\stone.dds", L"textures\\pgtest\\stone_n.dds");
    const auto digest
        = PGPatcher::computeMatchesDigest(stonePath, stone, false, PGPlugin::ModelRecordType::StaticObject);
    EXPECT_EQ(PGPatcher::computeMatchesDigest(stonePath, stone, false, PGPlugin::ModelRecordType::StaticObject),
              digest);
    EXPECT_NE(PGPatcher::computeMatchesDigest(
                  stonePath, slots(L"textures\\pgtest\\wood.dds"), false, PGPlugin::ModelRecordType::StaticObject),
              digest);
    EXPECT_NE(PGPatcher::computeMatchesDigest(
                  stonePath, slots(L"textures\\pgtest\\plain.dds"), false, PGPlugin::ModelRecordType::StaticObject),
              digest);

    // Fewer patchers, fewer matches, another digest.
    PatcherUtil::PatcherMeshSet onlyDefault;
    onlyDefault.shaderPatchers.emplace(PatcherMeshShaderDefault::shaderType(), PatcherMeshShaderDefault::factory());
    PGPatcher::loadPatchers(onlyDefault, { });
    EXPECT_NE(PGPatcher::computeMatchesDigest(stonePath, stone, false, PGPlugin::ModelRecordType::StaticObject),
              digest);
}

/**
 * @brief A game whose master uses a static and an armor addon mesh, with a BodySlide ShapeData mesh, a facegen head and
 * an unused mesh beside them: what the PGLite mode of the runner picks from.
 */
class PGPatcherPGLiteModeTest : public ::testing::Test {
protected:
    // gtest fixtures share their state with the tests through protected members.
    // NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes)
    TestUtil::FakeGame m_fake;
    std::optional<BethesdaGame> m_game;
    std::unique_ptr<PGDirectory> m_pgd;
    PGTextures m_textures;
    // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes)

    static constexpr const wchar_t* staticPath = L"meshes\\pglitemode\\rock.nif";
    static constexpr const wchar_t* addonPath = L"meshes\\pglitemode\\boots.nif";
    static constexpr const wchar_t* unusedPath = L"meshes\\pglitemode\\unused.nif";
    static constexpr const wchar_t* shapeDataPath = L"calientetools\\bodyslide\\shapedata\\pglitemode\\body.nif";
    static constexpr const wchar_t* facegenPath
        = L"meshes\\actors\\character\\facegendata\\facegeom\\pglitemode.esp\\00000800.nif";

    [[nodiscard]] std::filesystem::path outDir() const { return m_fake.gameDir() / L"Output"; }

    void SetUp() override
    {
        // Only a height map exists for the wood, so every shape takes the parallax shader.
        for (const auto* texture : {
                 L"textures\\pglitemode\\wood.dds",
                 L"textures\\pglitemode\\wood_n.dds",
                 L"textures\\pglitemode\\wood_p.dds",
             }) {
            TestUtil::DDSBuilder::writeDDS(m_fake.dataDir() / PGGamePath::toNative(texture), 16, 16);
        }
        for (const auto* path : { staticPath, addonPath, unusedPath, shapeDataPath, facegenPath }) {
            NIFBuilder builder;
            builder.addShape("Shape", slots(L"textures\\pglitemode\\wood.dds", L"textures\\pglitemode\\wood_n.dds"));
            builder.save(m_fake.dataDir() / PGGamePath::toNative(path));
        }

        PluginBuilder master("Skyrim.esm", true);
        master.addStatic(0x000800, "RockSTAT", "pglitemode\\rock.nif");
        master.addArmorAddon(0x000801, "BootsAA", { .maleWorld = "pglitemode\\boots.nif" });
        m_fake.writeDataFile(L"Skyrim.esm", master.bytes());
        m_game.emplace(m_fake.game());
        PGPlugin::initialize(*m_game, TestUtil::executableDir());
        PGPlugin::populateObjs();

        std::filesystem::create_directories(outDir());
        TestUtil::writeFile(outDir() / L"meta.ini", "[General]");
        m_pgd = std::make_unique<PGDirectory>(m_fake.dataDir(), outDir());
        m_pgd->populateFileMap(false, false);
        m_pgd->mapFiles({ }, { }, { }, { }, false);
        m_pgd->waitForMeshMapping();
        PGGlobals::setPGD(m_pgd.get());
        PGGlobals::setPGTextures(&m_textures);
        PGRunCache::initialize(outDir() / PGRunCache::s_cacheFilename, false);
        PGPatcher::resetRunState();

        PatcherUtil::PatcherMeshSet meshPatchers;
        meshPatchers.prePatchers.emplace_back(PatcherMeshPreStockMarker::factory());
        meshPatchers.prePatchers.emplace_back(PatcherMeshPreFixTextureSlotCount::factory());
        meshPatchers.shaderPatchers.emplace(PatcherMeshShaderDefault::shaderType(),
                                            PatcherMeshShaderDefault::factory());
        meshPatchers.shaderPatchers.emplace(PatcherMeshShaderVanillaParallax::shaderType(),
                                            PatcherMeshShaderVanillaParallax::factory());
        PGPatcher::loadPatchers(meshPatchers, { });
    }

    void TearDown() override
    {
        PGGlobals::fileSaver().waitForCompletion();
        PGPatcher::resetRunState();
        PGPatcher::loadPatchers(PatcherUtil::PatcherMeshSet(), PatcherUtil::PatcherTextureSet());
        PatcherMeshPreStockMarker::loadOptions(false);
        PGPlugin::resetPatchingState();
        PGGlobals::setPGTextures(nullptr);
        PGGlobals::setPGD(nullptr);
    }

    /// @brief Whether the shape of an output mesh carries a stock marker block.
    [[nodiscard]] bool hasMarker(const std::filesystem::path& relPath) const
    {
        auto nif = PGNIFUtil::loadNIFFromBytes(FileUtil::fileBytes(outDir() / PGGamePath::toNative(relPath)), false);
        return PatcherMeshPreStockMarker::findMarker(nif, *nif.GetShapes().at(0)) != nullptr;
    }
};

TEST_F(PGPatcherPGLiteModeTest,
       PGLiteModePatchesWhatTheToolsReadWithStockBlocks)
{
    ASSERT_EQ(PGPlugin::modelUses(staticPath).size(), 1U); // the plugin layer sees the master
    PatcherMeshPreStockMarker::loadOptions(true);
    PGPatcher::patchMeshes(false, true, PGPlugin::defaultRecTypeSet(), true, false, false, true);
    PGGlobals::fileSaver().waitForCompletion();

    // The static's mesh is written, its shape with the block of its stock state.
    ASSERT_TRUE(std::filesystem::exists(outDir() / PGGamePath::toNative(staticPath)));
    EXPECT_TRUE(hasMarker(staticPath));

    // The armor addon's mesh, the facegen head and the unused mesh (forceBasePatch or not) are not what the tools
    // read. The ShapeData mesh is left to its own option, which is off.
    EXPECT_FALSE(std::filesystem::exists(outDir() / PGGamePath::toNative(addonPath)));
    EXPECT_FALSE(std::filesystem::exists(outDir() / PGGamePath::toNative(facegenPath)));
    EXPECT_FALSE(std::filesystem::exists(outDir() / PGGamePath::toNative(unusedPath)));
    EXPECT_FALSE(std::filesystem::exists(outDir() / PGGamePath::toNative(shapeDataPath)));

    // The diff lists the written meshes only.
    const auto diff = PGPatcher::diffJSON();
    EXPECT_EQ(diff.size(), 1U) << diff.dump();
    EXPECT_TRUE(diff.contains(TestUtil::pathToUTF8(staticPath)));
}

TEST_F(PGPatcherPGLiteModeTest,
       PGLiteModePatchesTheShapeDataWhenItsOptionIsOn)
{
    PatcherMeshPreStockMarker::loadOptions(true);
    PGPatcher::patchMeshes(false, false, PGPlugin::defaultRecTypeSet(), true, false, true, true);
    PGGlobals::fileSaver().waitForCompletion();

    ASSERT_TRUE(std::filesystem::exists(outDir() / PGGamePath::toNative(staticPath)));
    ASSERT_TRUE(std::filesystem::exists(outDir() / PGGamePath::toNative(shapeDataPath)));
    EXPECT_TRUE(hasMarker(shapeDataPath));
    EXPECT_FALSE(std::filesystem::exists(outDir() / PGGamePath::toNative(addonPath)));
}

TEST_F(PGPatcherPGLiteModeTest,
       PGLiteModeKeepsTheAllowedRecordTypes)
{
    // Statics are not allowed, so only the ShapeData mesh is written.
    PGPatcher::patchMeshes(false, false, { PGPlugin::ModelRecordType::ArmorAddon }, true, false, true, true);
    PGGlobals::fileSaver().waitForCompletion();
    EXPECT_FALSE(std::filesystem::exists(outDir() / PGGamePath::toNative(staticPath)));
    EXPECT_FALSE(std::filesystem::exists(outDir() / PGGamePath::toNative(addonPath)));
    EXPECT_TRUE(std::filesystem::exists(outDir() / PGGamePath::toNative(shapeDataPath)));
}

TEST_F(PGPatcherPGLiteModeTest,
       TheShapeDataIsNotPatchedWhenItsOptionIsOff)
{
    // Not even when every mesh is forced through the base patch.
    PGPatcher::patchMeshes(false, true, PGPlugin::defaultRecTypeSet(), true, false, false, false);
    PGGlobals::fileSaver().waitForCompletion();
    EXPECT_TRUE(std::filesystem::exists(outDir() / PGGamePath::toNative(staticPath)));
    EXPECT_TRUE(std::filesystem::exists(outDir() / PGGamePath::toNative(facegenPath)));
    EXPECT_FALSE(std::filesystem::exists(outDir() / PGGamePath::toNative(shapeDataPath)));
    EXPECT_FALSE(PGPatcher::patchMeta().contains(shapeDataPath));
}

TEST_F(PGPatcherPGLiteModeTest,
       TheRegularRunWritesNoStockBlocksOnPluginMeshes)
{
    PGPatcher::patchMeshes(false, false, PGPlugin::defaultRecTypeSet(), true, false, true, false);
    PGGlobals::fileSaver().waitForCompletion();
    ASSERT_TRUE(std::filesystem::exists(outDir() / PGGamePath::toNative(staticPath)));
    EXPECT_FALSE(hasMarker(staticPath));
    ASSERT_TRUE(std::filesystem::exists(outDir() / PGGamePath::toNative(addonPath)));
    EXPECT_FALSE(hasMarker(addonPath));
    ASSERT_TRUE(std::filesystem::exists(outDir() / PGGamePath::toNative(facegenPath)));
    ASSERT_TRUE(std::filesystem::exists(outDir() / PGGamePath::toNative(shapeDataPath)));
    EXPECT_TRUE(hasMarker(shapeDataPath)); // BodySlide ShapeData always carries one
    EXPECT_FALSE(std::filesystem::exists(outDir() / PGGamePath::toNative(unusedPath)));
}

TEST(PGPatcherUseFilterTest,
     IsUseUnpatchedFollowsTheIgnoreFlagAndTheRecordTypeFilter)
{
    const std::unordered_set<PGPlugin::ModelRecordType> allowed { PGPlugin::ModelRecordType::StaticObject };
    PGPlugin::MeshUseAttributes use;
    use.recType = PGPlugin::ModelRecordType::StaticObject;
    EXPECT_FALSE(PGPatcher::isUseUnpatched(use, allowed, true));
    EXPECT_FALSE(PGPatcher::isUseUnpatched(use, allowed, false));

    use.recType = PGPlugin::ModelRecordType::Weapon;
    EXPECT_TRUE(PGPatcher::isUseUnpatched(use, allowed, true));
    EXPECT_FALSE(PGPatcher::isUseUnpatched(use, allowed, false)); // the filter is off
    use.isDummyUse = true;
    EXPECT_FALSE(PGPatcher::isUseUnpatched(use, allowed, true)); // a dummy use has no record type to filter
    use.isDummyUse = false;

    use.recType = PGPlugin::ModelRecordType::StaticObject;
    use.isIgnored = true;
    EXPECT_TRUE(PGPatcher::isUseUnpatched(use, allowed, true));
    EXPECT_TRUE(PGPatcher::isUseUnpatched(use, allowed, false));
}

TEST_F(PGPatcherTest,
       ShapeMatchesReportsTheMatchProcessNIFApplies)
{
    // The stone has a parallax and a complex material map, the wood a parallax map, the plain mesh neither, and the
    // shared mesh a shape that PG_IGNORE keeps out.
    for (const auto* path : { stonePath, woodPath, plainPath, sharedPath }) {
        auto staged = PGNIFUtil::loadNIFFromBytes(FileUtil::fileBytes(dataDir() / PGGamePath::toNative(path)), false);
        const auto shapes = PGPatcher::shapeMatches(
            path, &staged, PGPlugin::MeshUseAttributes(), false, PGPlugin::ModelRecordType::Unknown, { });

        auto patched = PGNIFUtil::loadNIFFromBytes(FileUtil::fileBytes(dataDir() / PGGamePath::toNative(path)), false);
        const auto meta = runPipeline(patched);
        ASSERT_EQ(shapes.size(), meta.shapeMeta.size()) << TestUtil::pathToUTF8(path);
        for (size_t i = 0; i < shapes.size(); i++) {
            const auto& shapeMeta = meta.shapeMeta.at(i);
            EXPECT_EQ(shapes.at(i).blockID, shapeMeta.blockID);
            EXPECT_EQ(shapes.at(i).shapeName, shapeMeta.shapeName);

            // Without a mod manager every match is enabled, so the winner is the first match the patch recorded.
            const auto recorded = shapeMeta.matches.find(FormKey());
            const bool hasMatch = recorded != shapeMeta.matches.end() && !recorded->second.empty();
            ASSERT_EQ(shapes.at(i).winner.has_value(), hasMatch) << TestUtil::pathToUTF8(path) << " " << i;
            if (hasMatch) {
                EXPECT_EQ(shapes.at(i).winner->shader, recorded->second.front().shader);
                EXPECT_EQ(std::filesystem::path(shapes.at(i).winner->match.matchedPath),
                          recorded->second.front().matchedPath);
            }
        }
    }

    // The matches the comparison covers are real ones.
    auto stone = PGNIFUtil::loadNIFFromBytes(FileUtil::fileBytes(dataDir() / PGGamePath::toNative(stonePath)), false);
    const auto stoneShapes = PGPatcher::shapeMatches(
        stonePath, &stone, PGPlugin::MeshUseAttributes(), false, PGPlugin::ModelRecordType::Unknown, { });
    ASSERT_EQ(stoneShapes.size(), 1U);
    ASSERT_TRUE(stoneShapes.front().winner);
    EXPECT_EQ(stoneShapes.front().winner->shader, PGEnums::ShapeShader::ComplexMaterial);
    EXPECT_EQ(stoneShapes.front().winner->match.matchedPath, L"textures\\pgtest\\stone_m.dds");
    EXPECT_EQ(stoneShapes.front().slots.at(0), L"textures\\pgtest\\stone.dds");

    // An alternate texture of the use is what the patchers are asked about.
    auto wood = PGNIFUtil::loadNIFFromBytes(FileUtil::fileBytes(dataDir() / PGGamePath::toNative(woodPath)), false);
    const std::unordered_map<unsigned, PGTypes::TextureSet> alternateTextures
        = { { 0, slots(L"textures\\pgtest\\stone.dds", L"textures\\pgtest\\stone_n.dds") } };
    const auto woodShapes = PGPatcher::shapeMatches(
        woodPath, &wood, PGPlugin::MeshUseAttributes(), false, PGPlugin::ModelRecordType::Unknown, alternateTextures);
    ASSERT_EQ(woodShapes.size(), 1U);
    ASSERT_TRUE(woodShapes.front().winner);
    EXPECT_EQ(woodShapes.front().winner->match.matchedPath, L"textures\\pgtest\\stone_m.dds");

    EXPECT_THROW(std::ignore = PGPatcher::shapeMatches(
                     stonePath, nullptr, PGPlugin::MeshUseAttributes(), false, PGPlugin::ModelRecordType::Unknown, { }),
                 std::runtime_error);
}
}
