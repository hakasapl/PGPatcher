#include "patchers/PatcherMeshPostHairFlowMap.hpp"

#include "BSABuilder.hpp"
#include "NIFBuilder.hpp"
#include "PGDirectory.hpp"
#include "PGGlobals.hpp"
#include "TestUtil.hpp"
#include "common/BethesdaDirectory.hpp"
#include "pgutil/PGEnums.hpp"
#include "pgutil/PGMaterialState.hpp"
#include "pgutil/PGNIFUtil.hpp"
#include "pgutil/PGTypes.hpp"
#include "util/Logger.hpp"

#include "Geometry.hpp"
#include "NifFile.hpp"
#include "Shaders.hpp"
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <spdlog/common.h>

#include <cstddef>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

namespace {

namespace TestLog = TestUtil::TestLog;
using PGEnums::TextureSlots;
using PGEnums::TextureType;
using TestUtil::NIFBuilder;

constexpr const wchar_t* meshPath = L"meshes\\h\\hair.nif";
constexpr const wchar_t* hairDiffuse = L"textures\\h\\hair.dds";
constexpr const wchar_t* hairNormal = L"textures\\h\\hair_n.dds";
constexpr const wchar_t* hairFlow = L"textures\\h\\hair_flow.dds";
constexpr const wchar_t* customFlow = L"textures\\h\\custom_flow.dds";
constexpr const wchar_t* sidecarPath = L"textures\\h\\hair_n.json";

PGTypes::TextureSet hairSlots()
{
    PGTypes::TextureSet set;
    set[0] = hairDiffuse;
    set[1] = hairNormal;
    return set;
}

/**
 * @brief A data folder with a hair normal map, its "_flow" match and another flow map, and a mesh with one hair shape.
 * Each test writes its sidecar and then maps the folder with mapData().
 */
class PatcherMeshPostHairSidecarTest : public ::testing::Test {
protected:
    // gtest fixtures share their state with the tests through protected members.
    // NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes)
    TestUtil::TempDir m_dir;
    std::unique_ptr<PGDirectory> m_pgd;
    NIFBuilder m_builder;
    nifly::BSTriShape* m_shape = nullptr;
    nifly::BSLightingShaderProperty* m_shader = nullptr;
    // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes)

    [[nodiscard]] std::filesystem::path dataDir() const { return m_dir / L"Data"; }

    void SetUp() override
    {
        for (const auto* texture : { hairDiffuse, hairNormal, hairFlow, customFlow })
            TestUtil::writeFile(dataDir() / texture, "DDS");

        m_shape = m_builder.addShape("Hair", hairSlots());
        m_shader = m_builder.lightingShader(m_shape);
        m_shader->SetShaderType(nifly::BSLSP_HAIRTINT);
        TestLog::clear();
        Logger::markRunStart();
    }

    void TearDown() override { PGGlobals::setPGD(nullptr); }

    void writeSidecar(const std::string& text) const { TestUtil::writeFile(dataDir() / sidecarPath, text); }

    /// @brief Maps the data folder, with the "_flow" match as the texture mapping would list it unless told otherwise.
    void mapData(const std::vector<std::wstring>& archives = { },
                 bool shouldMapFlowMatch = true)
    {
        // Each mapping stands for a run of its own, which logs its warnings again.
        Logger::resetToRunStart();
        m_builder.save(dataDir() / meshPath);
        m_pgd = std::make_unique<PGDirectory>(dataDir(), m_dir / L"Output");
        if (!archives.empty())
            m_pgd->setArchiveLoadOrder(archives);

        m_pgd->populateFileMap(!archives.empty(), false);
        if (shouldMapFlowMatch)
            m_pgd->textureMap(TextureSlots::Backlight)[L"textures\\h\\hair"].insert(
                { .path = hairFlow, .type = TextureType::HairFlowMap });
        if (shouldMapFlowMatch)
            m_pgd->setTextureType(hairFlow, TextureType::HairFlowMap);
        PGGlobals::setPGD(m_pgd.get());
    }

    [[nodiscard]] nlohmann::json marker()
    {
        return PGMaterialState::extraDataToJSON(m_builder.nif(), *m_shader)[PGMaterialState::extraDataCSHairNormalFlow];
    }

    [[nodiscard]] bool apply(PGTypes::TextureSet& slots)
    {
        PatcherMeshPostHairFlowMap patcher(meshPath, &m_builder.nif());
        return patcher.applyPatch(slots, *m_shape);
    }

    static bool warned(const std::string& needle) { return TestLog::contains(spdlog::level::warn, needle); }
};

const nlohmann::json integerMarker = nlohmann::json::array({ { { "type", "NiIntegerExtraData" }, { "value", 1 } } });

TEST_F(PatcherMeshPostHairSidecarTest,
       NormalFlowAddsTheMarkerOnceAndSkipsTheFlowMap)
{
    writeSidecar(R"({ "normal_flow": true })");
    mapData();

    auto slots = hairSlots();
    EXPECT_TRUE(apply(slots));
    EXPECT_EQ(marker(), integerMarker);
    EXPECT_TRUE(slots[7].empty());
    EXPECT_FALSE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF2_BACK_LIGHTING));

    // A second run finds the marker and adds no second block.
    const auto numBlocks = m_builder.nif().GetHeader().GetNumBlocks();
    EXPECT_FALSE(apply(slots));
    EXPECT_EQ(m_builder.nif().GetHeader().GetNumBlocks(), numBlocks);

    // The block hangs off the shader in the saved mesh, not off the shape.
    const auto saved = PGNIFUtil::loadNIFFromBytes(m_builder.bytes());
    auto* savedShape = saved.GetShapes().at(0);
    const auto* savedShader = dynamic_cast<nifly::BSLightingShaderProperty*>(saved.GetShader(savedShape));
    ASSERT_NE(savedShader, nullptr);
    EXPECT_EQ(PGMaterialState::extraDataToJSON(saved, *savedShader)["CSHairNormalFlow"], integerMarker);
    EXPECT_EQ(savedShape->extraDataRefs.GetSize(), 0U);
}

TEST_F(PatcherMeshPostHairSidecarTest,
       NormalFlowAppliesToHairWithBackLighting)
{
    writeSidecar(R"({ "normal_flow": true, "flow_map": "textures\\h\\custom_flow.dds" })");
    mapData();
    PGNIFUtil::setShaderFlag(m_shader, nifly::SLSF2_BACK_LIGHTING);

    auto slots = hairSlots();
    EXPECT_TRUE(apply(slots));
    EXPECT_EQ(marker(), integerMarker);
    // normal_flow wins over flow_map.
    EXPECT_TRUE(slots[7].empty());
}

TEST_F(PatcherMeshPostHairSidecarTest,
       ABlockTheMeshCameWithIsLeftAlone)
{
    writeSidecar(R"({ "normal_flow": true })");
    m_builder.addStringExtraData(m_shader, PGMaterialState::extraDataCSHairNormalFlow, "author");
    mapData();

    auto slots = hairSlots();
    EXPECT_FALSE(apply(slots));
    ASSERT_TRUE(marker().is_array());
    EXPECT_EQ(marker().size(), 1U);
    EXPECT_EQ(marker().at(0).at("type"), "NiStringExtraData");
    EXPECT_TRUE(warned("other than one NiIntegerExtraData of 1"));
}

TEST_F(PatcherMeshPostHairSidecarTest,
       FlowMapWinsOverTheFlowMatchAndBackLighting)
{
    writeSidecar(R"({ "flow_map": "Textures/H/Custom_Flow.DDS" })");
    mapData();
    PGNIFUtil::setShaderFlag(m_shader, nifly::SLSF2_BACK_LIGHTING);

    auto slots = hairSlots();
    EXPECT_TRUE(apply(slots));
    EXPECT_EQ(slots[7], customFlow);
    EXPECT_TRUE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF2_BACK_LIGHTING));
    EXPECT_TRUE(marker().is_null());
}

TEST_F(PatcherMeshPostHairSidecarTest,
       AFlowMapThatIsNotThereFallsBackToTheFlowMatch)
{
    writeSidecar(R"({ "flow_map": "textures\\h\\missing.dds" })");
    mapData();

    auto slots = hairSlots();
    EXPECT_TRUE(apply(slots));
    EXPECT_EQ(slots[7], hairFlow);
    EXPECT_TRUE(warned("is not in the load order"));
}

TEST_F(PatcherMeshPostHairSidecarTest,
       MalformedSidecarsAreIgnoredWithAWarning)
{
    for (const auto* text : { "not json", "[ true ]" }) {
        writeSidecar(text);
        mapData();
        TestLog::clear();

        auto slots = hairSlots();
        EXPECT_TRUE(apply(slots)) << text;
        EXPECT_EQ(slots[7], hairFlow) << text;
        EXPECT_TRUE(warned("it is not a JSON object")) << text;
        PGNIFUtil::clearShaderFlag(m_shader, nifly::SLSF2_BACK_LIGHTING);
    }

    // A key with the wrong type is ignored, and the others still apply.
    writeSidecar(R"({ "normal_flow": "yes", "flow_map": "textures\\h\\custom_flow.dds" })");
    mapData();
    TestLog::clear();
    auto slots = hairSlots();
    EXPECT_TRUE(apply(slots));
    EXPECT_EQ(slots[7], customFlow);
    EXPECT_TRUE(marker().is_null());
    EXPECT_TRUE(warned("it is not true or false"));
}

TEST_F(PatcherMeshPostHairSidecarTest,
       ReservedKeysChangeNothing)
{
    writeSidecar(R"({ "strand_map": "textures\\h\\strand.dds", "roughness": 80 })");
    mapData();

    auto slots = hairSlots();
    EXPECT_TRUE(apply(slots));
    EXPECT_EQ(slots[7], hairFlow);
    EXPECT_TRUE(marker().is_null());
    EXPECT_TRUE(slots[2].empty());
}

TEST_F(PatcherMeshPostHairSidecarTest,
       ASidecarInAnArchiveApplies)
{
    TestUtil::BSABuilder archive;
    archive.addFile("textures\\h\\hair_n.json", R"({ "normal_flow": true })");
    archive.write(dataDir() / L"Hair.bsa");
    mapData({ L"Hair.bsa" });
    ASSERT_TRUE(m_pgd->isBSAFile(sidecarPath));

    auto slots = hairSlots();
    EXPECT_TRUE(apply(slots));
    EXPECT_EQ(marker(), integerMarker);
}

TEST_F(PatcherMeshPostHairSidecarTest,
       AReadThatMaySucceedLaterIsPassedOnAndOtherFailuresAreWarnings)
{
    writeSidecar(R"({ "normal_flow": true })");
    mapData();

    m_pgd->setFileReader(
        [](const std::filesystem::path&) -> std::vector<std::byte> { throw BethesdaDirectory::ReadFailure("busy"); });
    auto slots = hairSlots();
    EXPECT_THROW(std::ignore = apply(slots), BethesdaDirectory::ReadFailure);
    EXPECT_TRUE(marker().is_null());

    m_pgd->setFileReader(
        [](const std::filesystem::path&) -> std::vector<std::byte> { throw std::runtime_error("broken"); });
    EXPECT_TRUE(apply(slots));
    EXPECT_EQ(slots[7], hairFlow);
    EXPECT_TRUE(marker().is_null());
    EXPECT_TRUE(warned("it could not be read"));
}

TEST_F(PatcherMeshPostHairSidecarTest,
       ATextureSetWithoutSlot7IsLeftToTheFlowMatch)
{
    writeSidecar(R"({ "flow_map": "textures\\h\\custom_flow.dds" })");
    mapData();

    // A texture set without slot 7 cannot hold the flow map.
    m_builder.textureSet(m_shape)->textures.resize(6);
    auto slots = hairSlots();
    EXPECT_TRUE(apply(slots));
    EXPECT_EQ(slots[7], hairFlow);
    EXPECT_TRUE(warned("too few for the flow map"));

    // Eight slots end with slot 7.
    PGNIFUtil::clearShaderFlag(m_shader, nifly::SLSF2_BACK_LIGHTING);
    m_builder.textureSet(m_shape)->textures.resize(8);
    slots = hairSlots();
    EXPECT_TRUE(apply(slots));
    EXPECT_EQ(slots[7], customFlow);
}

TEST_F(PatcherMeshPostHairSidecarTest,
       ASidecarNeedsNoFlowMatch)
{
    writeSidecar(R"({ "flow_map": "textures\\h\\custom_flow.dds" })");
    mapData({ }, false);
    auto slots = hairSlots();
    EXPECT_TRUE(apply(slots));
    EXPECT_EQ(slots[7], customFlow);

    // Without the flow map and without a match nothing changes.
    PGNIFUtil::clearShaderFlag(m_shader, nifly::SLSF2_BACK_LIGHTING);
    writeSidecar(R"({ "flow_map": "textures\\h\\missing.dds" })");
    mapData({ }, false);
    slots = hairSlots();
    EXPECT_FALSE(apply(slots));
    EXPECT_TRUE(slots[7].empty());
    EXPECT_FALSE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF2_BACK_LIGHTING));
}

TEST_F(PatcherMeshPostHairSidecarTest,
       AnAnimatedSharedShaderGetsNoMarker)
{
    writeSidecar(R"({ "normal_flow": true })");
    // A second shape on the same shader, which a controller keeps shared.
    std::ignore = m_builder.addShaderFloatController(m_shape, 0);
    auto* other = m_builder.addShape("Other", hairSlots());
    other->ShaderPropertyRef()->index = m_shape->ShaderPropertyRef()->index;
    mapData();

    auto slots = hairSlots();
    EXPECT_FALSE(apply(slots));
    EXPECT_TRUE(marker().is_null());
    EXPECT_TRUE(warned("shares an animated shader"));

    // A flow map is not written either, so the "_flow" match applies as it did before sidecars.
    writeSidecar(R"({ "flow_map": "textures\\h\\custom_flow.dds" })");
    mapData();
    TestLog::clear();
    slots = hairSlots();
    EXPECT_TRUE(apply(slots));
    EXPECT_EQ(slots[7], hairFlow);
    EXPECT_TRUE(warned("shares an animated shader"));
}

}
