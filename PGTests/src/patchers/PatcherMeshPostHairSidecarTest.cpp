#include "patchers/PatcherMeshPostHairFlowMap.hpp"

#include "BSABuilder.hpp"
#include "NIFBuilder.hpp"
#include "PGDirectory.hpp"
#include "PGGlobals.hpp"
#include "PGRunObserver.hpp"
#include "TestUtil.hpp"
#include "common/BethesdaDirectory.hpp"
#include "pgutil/PGEnums.hpp"
#include "pgutil/PGGamePath.hpp"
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
constexpr const wchar_t* hairBacklight = L"textures\\h\\hair_b.dds";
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
            TestUtil::writeFile(dataDir() / PGGamePath::toNative(texture), "DDS");

        m_shape = m_builder.addShape("Hair", hairSlots());
        m_shader = m_builder.lightingShader(m_shape);
        m_shader->SetShaderType(nifly::BSLSP_HAIRTINT);
        TestLog::clear();
        Logger::markRunStart();
    }

    void TearDown() override { PGGlobals::setPGD(nullptr); }

    void writeSidecar(const std::string& text) const
    {
        TestUtil::writeFile(dataDir() / PGGamePath::toNative(sidecarPath), text);
    }

    /// @brief Maps the data folder, with the "_flow" match as the texture mapping would list it unless told otherwise.
    void mapData(const std::vector<std::wstring>& archives = { },
                 bool shouldMapFlowMatch = true)
    {
        // Each mapping stands for a run of its own, which logs its warnings again.
        Logger::resetToRunStart();
        m_builder.save(dataDir() / PGGamePath::toNative(meshPath));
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

const nlohmann::json s_integerMarker = nlohmann::json::array({ { { "type", "NiIntegerExtraData" }, { "value", 1 } } });

/// @brief Keeps the files reported as unreadable.
class ReadFailureObserver final : public PGRunObserver {
public:
    // The test reads the records directly.
    // NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes)
    std::vector<std::filesystem::path> readFailures;
    // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes)

    void recordTextureReadFailure(const std::filesystem::path& path) override { readFailures.push_back(path); }
};

/// @brief Installs an observer for its lifetime, so a failing test does not leave it installed for the next.
class ScopedObserver {
public:
    explicit ScopedObserver(PGRunObserver& observer) { PGRunObserver::install(&observer); }
    ~ScopedObserver() { PGRunObserver::install(nullptr); }
    ScopedObserver(const ScopedObserver&) = delete;
    ScopedObserver& operator=(const ScopedObserver&) = delete;
    ScopedObserver(ScopedObserver&&) = delete;
    ScopedObserver& operator=(ScopedObserver&&) = delete;
};

TEST_F(PatcherMeshPostHairSidecarTest,
       NormalFlowAddsTheMarkerOnceAndSkipsTheFlowMap)
{
    writeSidecar(R"({ "normal_flow": true })");
    mapData();

    auto slots = hairSlots();
    EXPECT_TRUE(apply(slots));
    EXPECT_EQ(marker(), s_integerMarker);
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
    EXPECT_EQ(PGMaterialState::extraDataToJSON(saved, *savedShader)["CSHairNormalFlow"], s_integerMarker);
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
    EXPECT_EQ(marker(), s_integerMarker);
    // normal_flow wins over flow_map.
    EXPECT_TRUE(slots[7].empty());
}

TEST_F(PatcherMeshPostHairSidecarTest,
       NormalFlowClearsAFlowMapLeftInSlot7)
{
    writeSidecar(R"({ "normal_flow": true })");
    mapData();
    PGNIFUtil::setShaderFlag(m_shader, nifly::SLSF2_BACK_LIGHTING);

    // Community Shaders reads slot 7 of marked hair as back light colour.
    auto slots = hairSlots();
    slots[7] = hairFlow;
    EXPECT_TRUE(apply(slots));
    EXPECT_EQ(marker(), s_integerMarker);
    EXPECT_TRUE(slots[7].empty());
    EXPECT_FALSE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF2_BACK_LIGHTING));
}

TEST_F(PatcherMeshPostHairSidecarTest,
       NormalFlowKeepsABackLightMapInSlot7)
{
    writeSidecar(R"({ "normal_flow": true })");
    TestUtil::writeFile(dataDir() / PGGamePath::toNative(hairBacklight), "DDS");
    mapData();
    m_pgd->setTextureType(hairBacklight, TextureType::Backlight);
    ASSERT_EQ(m_pgd->textureType(hairBacklight), TextureType::Backlight);
    PGNIFUtil::setShaderFlag(m_shader, nifly::SLSF2_BACK_LIGHTING);

    // A texture typed as a back light map is the author's back light.
    auto slots = hairSlots();
    slots[7] = hairBacklight;
    EXPECT_TRUE(apply(slots));
    EXPECT_EQ(marker(), s_integerMarker);
    EXPECT_EQ(slots[7], hairBacklight);
    EXPECT_TRUE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF2_BACK_LIGHTING));
}

TEST_F(PatcherMeshPostHairSidecarTest,
       AMarkedMeshGetsNoFlowMap)
{
    // Marked by the mesh author, with a value other than 1, which Community Shaders also reads as marked.
    PGNIFUtil::addShaderIntegerExtraData(m_builder.nif(), *m_shader, PGMaterialState::extraDataCSHairNormalFlow, 2);
    writeSidecar(R"({ "flow_map": "textures\\h\\custom_flow.dds" })");
    mapData();

    auto slots = hairSlots();
    EXPECT_FALSE(apply(slots));
    EXPECT_TRUE(slots[7].empty());
    EXPECT_FALSE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF2_BACK_LIGHTING));

    // Without a sidecar the "_flow" match is skipped too.
    std::filesystem::remove(dataDir() / PGGamePath::toNative(sidecarPath));
    mapData();
    slots = hairSlots();
    EXPECT_FALSE(apply(slots));
    EXPECT_TRUE(slots[7].empty());
}

TEST_F(PatcherMeshPostHairSidecarTest,
       ABlockTheMeshCameWithIsLeftAloneAndTheFlowMatchApplies)
{
    writeSidecar(R"({ "normal_flow": true })");
    m_builder.addStringExtraData(m_shader, PGMaterialState::extraDataCSHairNormalFlow, "author");
    mapData();

    // Community Shaders ignores a string block, so the hair keeps the flow map it had before sidecars.
    auto slots = hairSlots();
    EXPECT_TRUE(apply(slots));
    EXPECT_EQ(slots[7], hairFlow);
    ASSERT_TRUE(marker().is_array());
    EXPECT_EQ(marker().size(), 1U);
    EXPECT_EQ(marker().at(0).at("type"), "NiStringExtraData");
    EXPECT_TRUE(warned("does not read as a marker"));
}

TEST_F(PatcherMeshPostHairSidecarTest,
       AMarkerOfZeroIsNoMarker)
{
    writeSidecar(R"({ "normal_flow": true })");
    PGNIFUtil::addShaderIntegerExtraData(m_builder.nif(), *m_shader, PGMaterialState::extraDataCSHairNormalFlow, 0);
    mapData();

    auto slots = hairSlots();
    EXPECT_TRUE(apply(slots));
    EXPECT_EQ(slots[7], hairFlow);
    EXPECT_EQ(marker().size(), 1U);
    EXPECT_EQ(marker().at(0).at("value"), 0);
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
    writeSidecar(R"({ "strand_map": "textures\\h\\strand.dds", "roughness_scale": 0.8 })");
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
    EXPECT_EQ(marker(), s_integerMarker);
}

TEST_F(PatcherMeshPostHairSidecarTest,
       AReadThatMaySucceedLaterIsReportedAndOtherFailuresAreWarnings)
{
    writeSidecar(R"({ "normal_flow": true })");
    mapData();

    // Reported like an unreadable texture, so PGLite patches the mesh again at a later open.
    ReadFailureObserver observer;
    m_pgd->setFileReader(
        [](const std::filesystem::path&) -> std::vector<std::byte> { throw BethesdaDirectory::ReadFailure("busy"); });
    auto slots = hairSlots();
    const ScopedObserver scopedObserver(observer);
    EXPECT_TRUE(apply(slots));
    EXPECT_EQ(slots[7], hairFlow);
    EXPECT_TRUE(marker().is_null());
    EXPECT_EQ(observer.readFailures, std::vector<std::filesystem::path> { sidecarPath });

    // Any other failure is a warning and is not reported for a retry.
    PGNIFUtil::clearShaderFlag(m_shader, nifly::SLSF2_BACK_LIGHTING);
    TestLog::clear();
    m_pgd->setFileReader(
        [](const std::filesystem::path&) -> std::vector<std::byte> { throw std::runtime_error("broken"); });
    slots = hairSlots();
    EXPECT_TRUE(apply(slots));
    EXPECT_EQ(slots[7], hairFlow);
    EXPECT_TRUE(marker().is_null());
    EXPECT_TRUE(warned("it could not be read: broken"));
    EXPECT_EQ(observer.readFailures.size(), 1U);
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

    // The "_flow" match applies as it did before sidecars.
    auto slots = hairSlots();
    EXPECT_TRUE(apply(slots));
    EXPECT_EQ(slots[7], hairFlow);
    EXPECT_TRUE(marker().is_null());
    EXPECT_TRUE(warned("shares an animated shader"));

    // A flow map is not written either.
    PGNIFUtil::clearShaderFlag(m_shader, nifly::SLSF2_BACK_LIGHTING);
    writeSidecar(R"({ "flow_map": "textures\\h\\custom_flow.dds" })");
    mapData();
    TestLog::clear();
    slots = hairSlots();
    EXPECT_TRUE(apply(slots));
    EXPECT_EQ(slots[7], hairFlow);
    EXPECT_TRUE(warned("shares an animated shader"));
}

}
