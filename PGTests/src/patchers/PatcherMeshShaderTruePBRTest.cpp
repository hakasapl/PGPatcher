#include "patchers/PatcherMeshShaderTruePBR.hpp"

#include "NIFBuilder.hpp"
#include "PGDirectory.hpp"
#include "PGGlobals.hpp"
#include "PGPlugin.hpp"
#include "TestUtil.hpp"
#include "patchers/base/PatcherMeshShader.hpp"
#include "pgutil/PGEnums.hpp"
#include "pgutil/PGNIFUtil.hpp"
#include "pgutil/PGTypes.hpp"

#include "Animation.hpp"
#include "BasicTypes.hpp"
#include "ExtraData.hpp"
#include "Geometry.hpp"
#include "NifFile.hpp"
#include "Shaders.hpp"
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <spdlog/common.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace {

namespace TestLog = TestUtil::TestLog;
using PGEnums::TextureSlots;
using PGEnums::TextureType;
using PatcherMatch = PatcherMeshShader::PatcherMatch;
using ModelRecordType = PGPlugin::ModelRecordType;
using TestUtil::NIFBuilder;
using ExtraData = std::map<size_t, std::tuple<nlohmann::json, std::wstring>>;

PGTypes::TextureSet slots(const std::wstring& diffuse,
                          const std::wstring& normal = L"")
{
    PGTypes::TextureSet set;
    set[0] = diffuse;
    set[1] = normal;
    return set;
}

/// @brief The entries behind a match, in application order.
std::vector<nlohmann::json> entriesOf(const PatcherMatch& match)
{
    std::vector<nlohmann::json> entries;
    if (!match.extraData)
        return entries;
    for (const auto& [sequence, data] : *std::static_pointer_cast<ExtraData>(match.extraData))
        entries.push_back(std::get<0>(data));
    return entries;
}

/**
 * @brief A data folder with PBR configs covering every way an entry can match, the PBR textures they point to and a
 * few vanilla textures, mapped by the global PGDirectory.
 */
class PatcherMeshShaderTruePBRTest : public ::testing::Test {
protected:
    // gtest fixtures share their state with the tests through protected members.
    // NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes)
    TestUtil::TempDir m_dir;
    std::unique_ptr<PGDirectory> m_pgd;
    NIFBuilder m_builder;
    nifly::BSTriShape* m_shape = nullptr;
    nifly::BSLightingShaderProperty* m_shader = nullptr;
    // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes)

    static constexpr const wchar_t* meshPath = L"meshes\\clutter\\stone.nif";

    [[nodiscard]] std::filesystem::path dataDir() const { return m_dir / L"Data"; }

    void SetUp() override
    {
        // Vanilla textures and the PBR textures the entries resolve to.
        for (const auto* texture : {
                 L"textures\\a\\stone.dds",
                 L"textures\\a\\stone_n.dds",
                 L"textures\\a\\wood.dds",
                 L"textures\\a\\wood_n.dds",
                 L"textures\\a\\cobble01.dds",
                 L"textures\\a\\exact.dds",
                 L"textures\\a\\fuzzy.dds",
                 L"textures\\a\\rmaos.dds",
                 L"textures\\a\\rmaos_rmaos.dds",
                 L"textures\\a\\keep_rmaos.dds",
                 L"textures\\c\\metal.dds",
                 L"textures\\c\\cloth.dds",
                 L"textures\\a\\missing.dds",
                 L"textures\\pbr\\a\\stone.dds",
                 L"textures\\pbr\\a\\stone_n.dds",
                 L"textures\\pbr\\a\\stone_rmaos.dds",
                 L"textures\\pbr\\a\\stone_g.dds",
                 L"textures\\pbr\\a\\stone_p.dds",
                 L"textures\\pbr\\a\\stone_s.dds",
                 L"textures\\pbr\\a\\oak_n.dds",
                 L"textures\\pbr\\a\\oak_rmaos.dds",
                 L"textures\\pbr\\a\\cobble01.dds",
                 L"textures\\pbr\\a\\cobble01_n.dds",
                 L"textures\\pbr\\a\\cobble01_rmaos.dds",
                 L"textures\\pbr\\a\\cobble01_cnr.dds",
                 L"textures\\pbr\\a\\cobble01_s.dds",
                 L"textures\\pbr\\a\\exact.dds",
                 L"textures\\pbr\\a\\exact_n.dds",
                 L"textures\\pbr\\a\\exact_rmaos.dds",
                 L"textures\\pbr\\a\\fuzzy.dds",
                 L"textures\\pbr\\a\\fuzzy_n.dds",
                 L"textures\\pbr\\a\\fuzzy_f.dds",
                 L"textures\\custom\\sub_s.dds",
                 L"textures\\pbr\\c\\metal.dds",
                 L"textures\\pbr\\c\\metal_n.dds",
                 L"textures\\pbr\\c\\metal_rmaos.dds",
                 L"textures\\pbr\\c\\cloth.dds",
                 L"textures\\pbr\\c\\cloth_n.dds",
                 L"textures\\pbr\\c\\cloth_rmaos.dds",
             }) {
            TestUtil::writeFile(dataDir() / texture, "DDS");
        }

        // An array config exercising the matching rules and most attributes.
        TestUtil::writeFile(dataDir() / L"pbrnifpatcher\\a.json", R"([
  {"texture": "a\\stone", "emissive": true, "parallax": true, "subsurface": true, "specular_level": 0.04,
   "roughness_scale": 1.5, "subsurface_color": [1, 0.5, 0.25], "subsurface_opacity": 0.8, "displacement_scale": 0.3,
   "zbuffer_write": false, "vertex_colors": true, "uv_scale": 2, "emissive_scale": 3,
   "emissive_color": [1, 0.5, 0.25, 1], "smooth_angle": false},
  {"match_normal": "a\\wood", "rename": "a\\oak", "lock_diffuse": true, "nif_filter": "furniture"},
  {"match_diffuse": "b\\brick", "delete": true},
  {"path_contains": "cobble", "multilayer": true, "coat_color": [0.1, 0.2, 0.3], "coat_specular_level": 0.5,
   "coat_roughness": 0.6, "coat_strength": 0.7, "coat_diffuse": true, "coat_parallax": true, "coat_normal": true,
   "inner_uv_scale": 4},
  {"match1": "a\\exact.dds", "glint": {"screen_space_scale": 1.5, "log_microfacet_density": 2.5,
   "microfacet_roughness": 0.3, "density_randomization": 0.4}},
  {"texture": "a\\fuzzy", "fuzz": {"color": [0.1, 0.2, 0.3], "weight": 0.9, "texture": true}, "hair": true,
   "lock_rmaos": true, "slot8": "custom\\sub_s.dds"},
  {"texture": "a\\missing"}
])");
        // An object config whose defaults fill in the entries.
        TestUtil::writeFile(dataDir() / L"pbrnifpatcher\\c.json",
                            R"({"default": {"specular_level": 0.1, "parallax": false},
    "entries": [{"texture": "c\\metal", "specular_level": 0.2}, {"texture": "c\\cloth"}]})");
        // A second entry for the stone from another config, an object without entries and a broken file.
        TestUtil::writeFile(dataDir() / L"pbrnifpatcher\\extra.json",
                            R"([{"texture": "a\\stone", "specular_level": 0.5}])");
        TestUtil::writeFile(dataDir() / L"pbrnifpatcher\\odd.json", R"({"something": 1})");
        TestUtil::writeFile(dataDir() / L"pbrnifpatcher\\broken.json", "[{");

        m_shape = m_builder.addShape("Stone", slots(L"textures\\a\\stone.dds", L"textures\\a\\stone_n.dds"));
        m_shader = m_builder.lightingShader(m_shape);
        m_builder.save(dataDir() / meshPath);

        m_pgd = std::make_unique<PGDirectory>(dataDir(), m_dir / L"Output");
        m_pgd->populateFileMap(false, false);
        // The file mapping lists the PBR configs and classifies the textures.
        m_pgd->mapFiles({ }, { }, { }, { }, false);
        m_pgd->waitForMeshMapping();
        m_pgd->setTextureType(L"textures\\a\\rmaos_rmaos.dds", TextureType::RMAOS);
        PGGlobals::setPGD(m_pgd.get());

        PatcherMeshShaderTruePBR::loadOptions(true, false);
        PatcherMeshShaderTruePBR::loadStatics(m_pgd->pbrJSONs(), false);
    }

    void TearDown() override
    {
        PatcherMeshShaderTruePBR::loadOptions(true, false);
        PGGlobals::setPGD(nullptr);
    }

    [[nodiscard]] static std::vector<PatcherMatch> matchesFor(PatcherMeshShaderTruePBR& patcher,
                                                              const PGTypes::TextureSet& oldSlots)
    {
        std::vector<PatcherMatch> matches;
        patcher.shouldApply(oldSlots, matches);
        return matches;
    }
};

TEST_F(PatcherMeshShaderTruePBRTest,
       LoadStaticsReadsEveryConfigAndReportsBrokenOnes)
{
    EXPECT_TRUE(TestLog::contains(spdlog::level::err, "Failed to parse JSON: pbrnifpatcher\\broken.json"));

    // 7 entries from a.json, 2 from c.json, 1 from extra.json; odd.json has no entries.
    const auto& configs = PatcherMeshShaderTruePBR::truePBRConfigs();
    EXPECT_EQ(configs.size(), 10U);
    EXPECT_EQ(configs.at(0)["match_diffuse"], "\\a\\stone"); // "texture" is an alias with the separator added
    EXPECT_EQ(configs.at(0)["json"], "pbrnifpatcher\\a.json");
    EXPECT_EQ(configs.at(1)["rename"], "\\a\\oak");
    EXPECT_EQ(configs.at(7)["specular_level"], 0.2); // its own value wins over the default
    EXPECT_EQ(configs.at(7)["parallax"], false); // the default fills in the rest
    EXPECT_EQ(configs.at(8)["specular_level"], 0.1);
    EXPECT_EQ(configs.at(9)["json"], "pbrnifpatcher\\extra.json");

    EXPECT_EQ(PatcherMeshShaderTruePBR::pathLookupJSONs().size(), 1U);
    EXPECT_EQ(PatcherMeshShaderTruePBR::truePBRNormalInverse().size(), 1U);
    EXPECT_EQ(PatcherMeshShaderTruePBR::truePBRDiffuseInverse().at(L"enots\\a\\"),
              (std::vector<size_t> { 0, 9 })); // keys are the reversed paths
    EXPECT_TRUE(
        PatcherMeshShaderTruePBR::truePBRMatchXMap().at(TextureSlots::Diffuse).contains(L"textures\\a\\exact.dds"));
    EXPECT_EQ(PatcherMeshShaderTruePBR::truePBRConfigFilenameFields(),
              (std::vector<std::string> { "match_normal", "match_diffuse", "rename" }));

    // Loading again replaces the configs instead of adding to them.
    PatcherMeshShaderTruePBR::loadStatics({ L"pbrnifpatcher\\extra.json" }, false);
    EXPECT_EQ(PatcherMeshShaderTruePBR::truePBRConfigs().size(), 1U);
    EXPECT_TRUE(PatcherMeshShaderTruePBR::pathLookupJSONs().empty());
    EXPECT_EQ(PatcherMeshShaderTruePBR::truePBRDiffuseInverse().at(L"enots\\a\\"), (std::vector<size_t> { 0 }));
    EXPECT_EQ(PatcherMeshShaderTruePBR::shaderType(), PGEnums::ShapeShader::TruePBR);
}

TEST_F(PatcherMeshShaderTruePBRTest,
       EntriesWithAKeyOfTheWrongTypeAreSkippedWithAWarning)
{
    // Every entry but the last is not an object or has a key that selects shapes or textures with a value of another
    // type. Each of them used to throw, while loading or while matching the first shape.
    TestUtil::writeFile(dataDir() / L"pbrnifpatcher\\types.json", R"([
  {"match_diffuse": 5},
  {"texture": ["a\\stone"]},
  {"match_normal": true, "specular_level": 0.3},
  {"path_contains": 5},
  {"match1": {"path": "a\\exact.dds"}},
  {"texture": "a\\stone", "nif_filter": 5},
  {"texture": "a\\stone", "rename": null},
  5,
  "a\\stone",
  {"texture": "a\\stone", "specular_level": 0.5}
])");
    // The defaults are merged into an entry before it is checked, and the values of an object holding the entries are
    // the entries.
    TestUtil::writeFile(dataDir() / L"pbrnifpatcher\\defaults.json",
                        R"({"default": {"path_contains": 5}, "entries": [{"texture": "c\\metal"}]})");
    TestUtil::writeFile(dataDir() / L"pbrnifpatcher\\entries.json",
                        R"({"default": {}, "entries": {"texture": "c\\cloth"}})");
    m_pgd->populateFileMap(false, false);
    ASSERT_NO_THROW(PatcherMeshShaderTruePBR::loadStatics(
        { L"pbrnifpatcher\\types.json", L"pbrnifpatcher\\defaults.json", L"pbrnifpatcher\\entries.json" }, false));

    const auto& configs = PatcherMeshShaderTruePBR::truePBRConfigs();
    ASSERT_EQ(configs.size(), 1U);
    EXPECT_EQ(configs.at(0)["specular_level"], 0.5);
    EXPECT_EQ(PatcherMeshShaderTruePBR::truePBRDiffuseInverse().size(), 1U);
    EXPECT_TRUE(PatcherMeshShaderTruePBR::truePBRNormalInverse().empty());
    EXPECT_TRUE(PatcherMeshShaderTruePBR::pathLookupJSONs().empty());
    EXPECT_TRUE(PatcherMeshShaderTruePBR::truePBRMatchXMap().empty());

    // The warning names the file, the position of the entry in it and the key.
    for (const auto* message : {
             R"(Skipping entry 1 of PBR json "pbrnifpatcher\types.json": "match_diffuse" is not a string (number))",
             R"(Skipping entry 2 of PBR json "pbrnifpatcher\types.json": "texture" is not a string (array))",
             R"(Skipping entry 3 of PBR json "pbrnifpatcher\types.json": "match_normal" is not a string (boolean))",
             R"(Skipping entry 4 of PBR json "pbrnifpatcher\types.json": "path_contains" is not a string (number))",
             R"(Skipping entry 5 of PBR json "pbrnifpatcher\types.json": "match1" is not a string (object))",
             R"(Skipping entry 6 of PBR json "pbrnifpatcher\types.json": "nif_filter" is not a string (number))",
             R"(Skipping entry 7 of PBR json "pbrnifpatcher\types.json": "rename" is not a string (null))",
             R"(Skipping entry 8 of PBR json "pbrnifpatcher\types.json": the entry is not an object (number))",
             R"(Skipping entry 9 of PBR json "pbrnifpatcher\types.json": the entry is not an object (string))",
             R"(Skipping entry 1 of PBR json "pbrnifpatcher\defaults.json": "path_contains" is not a string (number))",
             R"(Skipping entry 1 of PBR json "pbrnifpatcher\entries.json": the entry is not an object (string))",
         }) {
        EXPECT_TRUE(TestLog::contains(spdlog::level::warn, message)) << message;
    }
    EXPECT_EQ(TestLog::count(spdlog::level::warn, "Skipping entry"), 11U);

    // Only the valid entry matches, and matching no longer throws.
    PatcherMeshShaderTruePBR patcher(meshPath, &m_builder.nif());
    const auto matches = matchesFor(patcher, slots(L"textures\\a\\stone.dds", L"textures\\a\\stone_n.dds"));
    ASSERT_EQ(matches.size(), 1U);
    ASSERT_EQ(entriesOf(matches[0]).size(), 1U);
    EXPECT_EQ(entriesOf(matches[0])[0]["specular_level"], 0.5);
    EXPECT_TRUE(matchesFor(patcher, slots(L"textures\\a\\exact.dds")).empty());
    EXPECT_TRUE(matchesFor(patcher, slots(L"textures\\c\\metal.dds")).empty());
    EXPECT_TRUE(matchesFor(patcher, slots(L"textures\\c\\cloth.dds")).empty());
}

TEST_F(PatcherMeshShaderTruePBRTest,
       EntriesMatchByDiffuseNormalPathAndSlot)
{
    PatcherMeshShaderTruePBR patcher(meshPath, &m_builder.nif());
    EXPECT_TRUE(patcher.canApply(*m_shape, true, ModelRecordType::Grass)); // PBR applies to anything

    // The diffuse of the stone matches two configs, one match per config file, the later file first.
    auto matches = matchesFor(patcher, slots(L"textures\\a\\stone.dds", L"textures\\a\\stone_n.dds"));
    ASSERT_EQ(matches.size(), 2U);
    EXPECT_EQ(matches[0].matchedPath, L"pbrnifpatcher\\extra.json");
    EXPECT_EQ(matches[1].matchedPath, L"pbrnifpatcher\\a.json");
    ASSERT_EQ(entriesOf(matches[1]).size(), 1U);
    EXPECT_EQ(entriesOf(matches[1])[0]["match_diffuse"], "\\a\\stone");
    EXPECT_EQ(std::get<1>((*std::static_pointer_cast<ExtraData>(matches[1].extraData)).begin()->second),
              L"textures\\pbr\\a\\stone");
    const auto hash = patcher.matchExtraDataHash(matches[1]);
    EXPECT_NE(hash, 0U);
    EXPECT_EQ(patcher.matchExtraDataHash(matches[1]), hash);
    EXPECT_NE(patcher.matchExtraDataHash(matches[0]), hash);
    EXPECT_EQ(patcher.matchExtraDataHash(PatcherMatch { }), 0U);

    // A mesh that already points into textures\pbr matches as if it did not.
    matches = matchesFor(patcher, slots(L"textures\\pbr\\a\\stone.dds", L"textures\\pbr\\a\\stone_n.dds"));
    EXPECT_EQ(matches.size(), 2U);

    // The normal entry only applies to furniture meshes, unless the mesh is facegen or BodySlide data.
    const auto wood = slots(L"textures\\a\\wood.dds", L"textures\\a\\wood_n.dds");
    EXPECT_TRUE(matchesFor(patcher, wood).empty());
    PatcherMeshShaderTruePBR furniture(L"meshes\\furniture\\chair.nif", &m_builder.nif());
    matches = matchesFor(furniture, wood);
    ASSERT_EQ(matches.size(), 1U);
    EXPECT_EQ(std::get<1>(std::static_pointer_cast<ExtraData>(matches[0].extraData)->begin()->second),
              L"textures\\pbr\\a\\oak"); // renamed
    PGPlugin::MeshUseAttributes facegen;
    facegen.isFacegen = true;
    patcher.setMeshUse(facegen);
    EXPECT_EQ(matchesFor(patcher, wood).size(), 1U);
    patcher.setMeshUse(PGPlugin::MeshUseAttributes { });

    // Path contains and exact slot matches.
    EXPECT_EQ(matchesFor(patcher, slots(L"textures\\a\\cobble01.dds")).size(), 1U);
    EXPECT_EQ(matchesFor(patcher, slots(L"textures\\a\\exact.dds")).size(), 1U);
    EXPECT_TRUE(matchesFor(patcher, slots(L"textures\\a\\exactly.dds")).empty());

    // An entry whose textures do not exist is dropped, unless path checks are off.
    EXPECT_TRUE(matchesFor(patcher, slots(L"textures\\a\\missing.dds")).empty());
    std::unordered_map<std::string, std::string> options { { "no_path_check", "" }, { "print_nonexistent_paths", "" } };
    PatcherMeshShaderTruePBR::loadOptions(options);
    EXPECT_EQ(matchesFor(patcher, slots(L"textures\\a\\missing.dds")).size(), 1U);
    EXPECT_TRUE(TestLog::contains(spdlog::level::warn,
                                  "Texture \"textures\\pbr\\a\\missing.dds\" does not exist from PBR json "
                                  "\"pbrnifpatcher\\a.json\" when patching mesh \"meshes\\clutter\\stone.nif\""));
    PatcherMeshShaderTruePBR::loadOptions(true, false);
    EXPECT_TRUE(matchesFor(patcher, slots(L"textures\\a\\missing.dds")).empty());

    // Nothing matches nothing.
    EXPECT_TRUE(matchesFor(patcher, PGTypes::TextureSet { }).empty());
    EXPECT_TRUE(matchesFor(patcher, slots(L"textures\\a\\other.dds", L"textures\\a\\other_n.dds")).empty());
}

TEST_F(PatcherMeshShaderTruePBRTest,
       PrePatchedShapesMatchWithoutAConfig)
{
    PatcherMeshShaderTruePBR patcher(meshPath, &m_builder.nif());

    // A shape whose environment mask slot holds an RMAOS texture is already PBR.
    auto prePatched = slots(L"textures\\a\\rmaos.dds");
    prePatched[5] = L"textures\\a\\rmaos_rmaos.dds";
    auto matches = matchesFor(patcher, prePatched);
    ASSERT_EQ(matches.size(), 1U);
    EXPECT_EQ(matches[0].matchedPath, L"textures\\a\\rmaos_rmaos.dds");
    EXPECT_FALSE(matches[0].extraData);

    // Applying such a match changes nothing.
    auto applied = prePatched;
    patcher.applyPatch(applied, *m_shape, matches[0]);
    patcher.applyPatchSlots(applied, matches[0]);
    EXPECT_EQ(applied, prePatched);

    // Through the shape, the PBR flag with an existing RMAOS counts as well.
    m_builder.setTextures(m_shape, prePatched);
    PGNIFUtil::setShaderFlag(m_shader, nifly::SLSF2_UNUSED01);
    EXPECT_TRUE(patcher.shouldApply(*m_shape, matches));
    ASSERT_EQ(matches.size(), 2U);
    EXPECT_EQ(matches[0].matchedPath, meshPath);
    EXPECT_FALSE(matches[0].extraData);

    // Shapes without a lighting shader are no problem (nifly reports the source texture of an effect shader as the
    // diffuse slot, so one that matches no entry is used here).
    auto* effect = m_builder.addEffectShape("Glow", "textures\\fx\\glow.dds");
    EXPECT_FALSE(patcher.shouldApply(*effect, matches));
    EXPECT_NO_THROW(patcher.applyShader(*effect));
}

TEST_F(PatcherMeshShaderTruePBRTest,
       ApplyPatchSetsTheSlotsFlagsAndFieldsOfTheEntries)
{
    PatcherMeshShaderTruePBR patcher(meshPath, &m_builder.nif());
    m_shader->SetShaderType(nifly::BSLSP_ENVMAP);
    PGNIFUtil::setShaderFlag(m_shader, nifly::SLSF1_ENVIRONMENT_MAPPING);
    PGNIFUtil::setShaderFlag(m_shader, nifly::SLSF2_GLOW_MAP);
    PGNIFUtil::setShaderFlag(m_shader, nifly::SLSF2_ZBUFFER_WRITE);
    ASSERT_FALSE(m_shape->HasVertexColors());

    auto matches = matchesFor(patcher, slots(L"textures\\a\\stone.dds", L"textures\\a\\stone_n.dds"));
    ASSERT_EQ(matches.size(), 2U);
    auto patched = slots(L"textures\\a\\stone.dds", L"textures\\a\\stone_n.dds");
    patched[4] = L"textures\\cubemaps\\c_e.dds";
    patcher.applyPatch(patched, *m_shape, matches[1]); // the a.json entry

    EXPECT_EQ(patched[0], L"textures\\pbr\\a\\stone.dds");
    EXPECT_EQ(patched[1], L"textures\\pbr\\a\\stone_n.dds");
    EXPECT_EQ(patched[2], L"textures\\pbr\\a\\stone_g.dds"); // emissive
    EXPECT_EQ(patched[3], L"textures\\pbr\\a\\stone_p.dds"); // parallax
    EXPECT_TRUE(patched[4].empty()); // no cubemap for PBR
    EXPECT_EQ(patched[5], L"textures\\pbr\\a\\stone_rmaos.dds");
    EXPECT_TRUE(patched[6].empty());
    EXPECT_EQ(patched[7], L"textures\\pbr\\a\\stone_s.dds"); // subsurface

    EXPECT_EQ(m_shader->GetShaderType(), nifly::BSLSP_DEFAULT);
    EXPECT_TRUE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF2_UNUSED01));
    EXPECT_TRUE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF1_EXTERNAL_EMITTANCE));
    EXPECT_TRUE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF2_RIM_LIGHTING)); // subsurface
    EXPECT_FALSE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF1_ENVIRONMENT_MAPPING));
    EXPECT_FALSE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF2_GLOW_MAP));
    EXPECT_FALSE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF2_ZBUFFER_WRITE));
    EXPECT_FALSE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF2_BACK_LIGHTING));
    EXPECT_FALSE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF2_SOFT_LIGHTING));
    EXPECT_TRUE(m_shape->HasVertexColors());
    EXPECT_TRUE(m_shader->HasVertexColors());
    EXPECT_FLOAT_EQ(m_shader->glossiness, 0.04F); // specular level
    EXPECT_FLOAT_EQ(m_shader->specularStrength, 1.5F); // roughness scale
    EXPECT_EQ(m_shader->specularColor, nifly::Vector3(1, 0.5F, 0.25F)); // subsurface color
    EXPECT_FLOAT_EQ(m_shader->softlighting, 0.8F); // subsurface opacity
    EXPECT_FLOAT_EQ(m_shader->rimlightPower, 0.3F); // displacement scale
    EXPECT_FLOAT_EQ(m_shader->emissiveMultiple, 3);
    EXPECT_EQ(m_shader->emissiveColor, nifly::Vector3(1, 0.5F, 0.25F));
    EXPECT_FLOAT_EQ(m_shader->uvScale.u, 2);
    EXPECT_FLOAT_EQ(m_shader->uvScale.v, 2);

    // The slots alone give the same textures, and the other config only changes the specular level.
    PGTypes::TextureSet slotsOnly;
    patcher.applyPatchSlots(slotsOnly, matches[1]);
    EXPECT_EQ(slotsOnly[0], L"textures\\pbr\\a\\stone.dds");
    EXPECT_EQ(slotsOnly[7], L"textures\\pbr\\a\\stone_s.dds");
    patcher.applyPatch(patched, *m_shape, matches[0]);
    EXPECT_FLOAT_EQ(m_shader->glossiness, 0.5F);
    EXPECT_EQ(patched[0], L"textures\\pbr\\a\\stone.dds");
    EXPECT_EQ(patched[2], L"textures\\pbr\\a\\stone_g.dds"); // the second entry says nothing about emissive
    EXPECT_TRUE(patched[7].empty()); // but the subsurface slot follows the entry, which has no subsurface
    EXPECT_FALSE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF2_SOFT_LIGHTING));
}

TEST_F(PatcherMeshShaderTruePBRTest,
       ExactSlotRenameReplacesTheWholeTexturePath)
{
    TestUtil::writeFile(dataDir() / L"pbrnifpatcher\\rename.json", R"([
  {"match1": "textures\\a\\exact.dds", "rename": "textures\\pbr\\c\\metal"},
  {"match2": "a\\wood_n.dds", "rename": "textures\\pbr\\c\\cloth"}
])");
    m_pgd->populateFileMap(false, false);
    PatcherMeshShaderTruePBR::loadStatics({ L"pbrnifpatcher\\rename.json" }, false);
    PatcherMeshShaderTruePBR patcher(meshPath, &m_builder.nif());

    auto exact = slots(L"textures\\a\\exact.dds");
    auto matches = matchesFor(patcher, exact);
    ASSERT_EQ(matches.size(), 1U);
    patcher.applyPatchSlots(exact, matches[0]);
    EXPECT_EQ(exact[0], L"textures\\pbr\\c\\metal.dds");
    EXPECT_EQ(exact[1], L"textures\\pbr\\c\\metal_n.dds");
    EXPECT_EQ(exact[5], L"textures\\pbr\\c\\metal_rmaos.dds");

    auto wood = slots(L"textures\\a\\wood.dds", L"textures\\a\\wood_n.dds");
    matches = matchesFor(patcher, wood);
    ASSERT_EQ(matches.size(), 1U);
    patcher.applyPatchSlots(wood, matches[0]);
    EXPECT_EQ(wood[0], L"textures\\pbr\\c\\cloth.dds");
}

TEST_F(PatcherMeshShaderTruePBRTest,
       LockedSlotsRenamesAndSlotOverridesAreHonored)
{
    PatcherMeshShaderTruePBR furniture(L"meshes\\furniture\\chair.nif", &m_builder.nif());
    auto wood = slots(L"textures\\a\\wood.dds", L"textures\\a\\wood_n.dds");
    auto matches = matchesFor(furniture, wood);
    ASSERT_EQ(matches.size(), 1U);
    furniture.applyPatchSlots(wood, matches[0]);
    EXPECT_EQ(wood[0], L"textures\\a\\wood.dds"); // locked
    EXPECT_EQ(wood[1], L"textures\\pbr\\a\\oak_n.dds"); // renamed
    EXPECT_EQ(wood[5], L"textures\\pbr\\a\\oak_rmaos.dds");

    PatcherMeshShaderTruePBR patcher(meshPath, &m_builder.nif());
    auto fuzzy = slots(L"textures\\a\\fuzzy.dds");
    fuzzy[5] = L"textures\\a\\keep_rmaos.dds";
    matches = matchesFor(patcher, fuzzy);
    ASSERT_EQ(matches.size(), 1U);
    patcher.applyPatch(fuzzy, *m_shape, matches[0]);
    EXPECT_EQ(fuzzy[0], L"textures\\pbr\\a\\fuzzy.dds");
    EXPECT_EQ(fuzzy[5], L"textures\\a\\keep_rmaos.dds"); // lock_rmaos
    EXPECT_EQ(fuzzy[6], L"textures\\pbr\\a\\fuzzy_f.dds"); // fuzz texture
    EXPECT_EQ(fuzzy[7], L"textures\\custom\\sub_s.dds"); // slot8, with the textures folder added
    // Fuzz is a multilayer shader with soft lighting, hair adds back lighting.
    EXPECT_EQ(m_shader->GetShaderType(), nifly::BSLSP_MULTILAYERPARALLAX);
    EXPECT_TRUE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF2_SOFT_LIGHTING));
    EXPECT_TRUE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF2_BACK_LIGHTING));
    EXPECT_FALSE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF2_MULTI_LAYER_PARALLAX));
    EXPECT_FLOAT_EQ(m_shader->parallaxInnerLayerThickness, 0.1F);
    EXPECT_FLOAT_EQ(m_shader->parallaxRefractionScale, 0.2F);
    EXPECT_FLOAT_EQ(m_shader->parallaxInnerLayerTextureScale.u, 0.3F);
    EXPECT_FLOAT_EQ(m_shader->parallaxInnerLayerTextureScale.v, 0.9F);
}

TEST_F(PatcherMeshShaderTruePBRTest,
       MultilayerAndGlintEntriesSetTheirShaderParameters)
{
    PatcherMeshShaderTruePBR patcher(meshPath, &m_builder.nif());

    auto cobble = slots(L"textures\\a\\cobble01.dds");
    auto matches = matchesFor(patcher, cobble);
    ASSERT_EQ(matches.size(), 1U);
    patcher.applyPatch(cobble, *m_shape, matches[0]);
    EXPECT_EQ(cobble[0], L"textures\\pbr\\a\\cobble01.dds");
    EXPECT_EQ(cobble[1], L"textures\\pbr\\a\\cobble01_n.dds");
    EXPECT_EQ(cobble[5], L"textures\\pbr\\a\\cobble01_rmaos.dds");
    EXPECT_EQ(cobble[6], L"textures\\pbr\\a\\cobble01_cnr.dds"); // coat normal
    EXPECT_EQ(cobble[7], L"textures\\pbr\\a\\cobble01_s.dds"); // coat diffuse
    EXPECT_EQ(m_shader->GetShaderType(), nifly::BSLSP_MULTILAYERPARALLAX);
    EXPECT_TRUE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF2_MULTI_LAYER_PARALLAX));
    EXPECT_TRUE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF2_EFFECT_LIGHTING)); // coat diffuse
    EXPECT_TRUE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF2_SOFT_LIGHTING)); // coat parallax
    EXPECT_TRUE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF2_BACK_LIGHTING)); // coat normal
    EXPECT_EQ(m_shader->specularColor, nifly::Vector3(0.1F, 0.2F, 0.3F)); // coat color
    EXPECT_FLOAT_EQ(m_shader->parallaxRefractionScale, 0.5F); // coat specular level
    EXPECT_FLOAT_EQ(m_shader->parallaxInnerLayerThickness, 0.6F); // coat roughness
    EXPECT_FLOAT_EQ(m_shader->softlighting, 0.7F); // coat strength
    EXPECT_FLOAT_EQ(m_shader->parallaxInnerLayerTextureScale.u, 4);
    EXPECT_FLOAT_EQ(m_shader->parallaxInnerLayerTextureScale.v, 4);

    auto exact = slots(L"textures\\a\\exact.dds");
    matches = matchesFor(patcher, exact);
    ASSERT_EQ(matches.size(), 1U);
    patcher.applyPatch(exact, *m_shape, matches[0]);
    EXPECT_EQ(exact[0], L"textures\\pbr\\a\\exact.dds");
    EXPECT_EQ(exact[5], L"textures\\pbr\\a\\exact_rmaos.dds");
    EXPECT_TRUE(exact[6].empty());
    EXPECT_EQ(m_shader->GetShaderType(), nifly::BSLSP_MULTILAYERPARALLAX);
    EXPECT_TRUE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF2_FIT_SLOPE));
    EXPECT_FALSE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF2_MULTI_LAYER_PARALLAX));
    EXPECT_FALSE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF2_BACK_LIGHTING)); // no hair
    EXPECT_FALSE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF2_SOFT_LIGHTING)); // no fuzz
    EXPECT_FLOAT_EQ(m_shader->parallaxInnerLayerThickness, 1.5F);
    EXPECT_FLOAT_EQ(m_shader->parallaxRefractionScale, 2.5F);
    EXPECT_FLOAT_EQ(m_shader->parallaxInnerLayerTextureScale.u, 0.3F);
    EXPECT_FLOAT_EQ(m_shader->parallaxInnerLayerTextureScale.v, 0.4F);

    // A plain entry afterwards goes back to the default shader type.
    auto metal = slots(L"textures\\c\\metal.dds");
    matches = matchesFor(patcher, metal);
    ASSERT_EQ(matches.size(), 1U);
    patcher.applyPatch(metal, *m_shape, matches[0]);
    EXPECT_EQ(m_shader->GetShaderType(), nifly::BSLSP_DEFAULT);
    EXPECT_FLOAT_EQ(m_shader->glossiness, 0.2F);
    EXPECT_TRUE(metal[3].empty()); // parallax false from the defaults
}

TEST_F(PatcherMeshShaderTruePBRTest,
       ACoatColorThatIsNotAnArrayIsIgnored)
{
    // An object with three members passes the size check of the coat color.
    TestUtil::writeFile(dataDir() / L"pbrnifpatcher\\coat.json",
                        R"([{"texture": "a\\stone", "multilayer": true, "coat_color": {"r": 1, "g": 0, "b": 0},
                             "coat_strength": 0.7}])");
    m_pgd->populateFileMap(false, false);
    PatcherMeshShaderTruePBR::loadStatics({ L"pbrnifpatcher\\coat.json" }, false);

    PatcherMeshShaderTruePBR patcher(meshPath, &m_builder.nif());
    const auto stone = slots(L"textures\\a\\stone.dds", L"textures\\a\\stone_n.dds");
    const auto matches = matchesFor(patcher, stone);
    ASSERT_EQ(matches.size(), 1U);
    const auto specularColor = m_shader->specularColor;
    auto patched = stone;
    EXPECT_NO_THROW(patcher.applyPatch(patched, *m_shape, matches[0]));

    // The rest of the entry still applies.
    EXPECT_EQ(patched[0], L"textures\\pbr\\a\\stone.dds");
    EXPECT_EQ(m_shader->GetShaderType(), nifly::BSLSP_MULTILAYERPARALLAX);
    EXPECT_TRUE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF2_MULTI_LAYER_PARALLAX));
    EXPECT_EQ(m_shader->specularColor, specularColor);
    EXPECT_FLOAT_EQ(m_shader->softlighting, 0.7F); // coat strength
}

TEST_F(PatcherMeshShaderTruePBRTest,
       DeleteEntriesRemoveTheShape)
{
    NIFBuilder builder;
    auto* brick = builder.addShape("Brick", slots(L"textures\\b\\brick.dds", L"textures\\b\\brick_n.dds"));
    builder.addShape("Keep", slots(L"textures\\a\\stone.dds"));
    PatcherMeshShaderTruePBR patcher(meshPath, &builder.nif());

    // The textures of a deleted shape are not checked.
    std::vector<PatcherMatch> matches;
    EXPECT_TRUE(patcher.shouldApply(*brick, matches));
    ASSERT_EQ(matches.size(), 1U);
    EXPECT_EQ(entriesOf(matches[0])[0]["delete"], true);

    auto brickSlots = PGNIFUtil::textureSlots(&builder.nif(), brick);
    patcher.applyPatch(brickSlots, *brick, matches[0]);
    EXPECT_EQ(builder.nif().GetBlockID(brick), nifly::NIF_NPOS);
    ASSERT_EQ(builder.nif().GetShapes().size(), 1U);
    EXPECT_EQ(builder.nif().GetShapes()[0]->name.get(), "Keep");
}

TEST_F(PatcherMeshShaderTruePBRTest,
       EntriesAfterADeleteEntryAreNotApplied)
{
    TestUtil::writeFile(
        dataDir() / L"pbrnifpatcher\\delete.json",
        R"([{"texture": "b\\brick", "delete": true}, {"path_contains": "b\\", "specular_level": 0.5}])");
    m_pgd->populateFileMap(false, false);
    PatcherMeshShaderTruePBR::loadStatics({ L"pbrnifpatcher\\delete.json" }, false);

    // The shape shares its shader with another one, so the shader outlives the deleted shape.
    NIFBuilder builder;
    const auto brickTextures = slots(L"textures\\b\\brick.dds", L"textures\\b\\brick_n.dds");
    auto* keep = builder.addShape("Keep", brickTextures);
    auto* brick = builder.addShape("Brick", brickTextures);
    brick->ShaderPropertyRef()->index = keep->ShaderPropertyRef()->index;
    const auto* const sharedShader = builder.lightingShader(keep);
    const auto glossiness = sharedShader->glossiness;
    PatcherMeshShaderTruePBR patcher(meshPath, &builder.nif());

    // Both entries of the file match, the delete entry first.
    std::vector<PatcherMatch> matches;
    EXPECT_TRUE(patcher.shouldApply(*brick, matches));
    ASSERT_EQ(matches.size(), 1U);
    ASSERT_EQ(entriesOf(matches[0]).size(), 2U);
    EXPECT_EQ(entriesOf(matches[0])[0]["delete"], true);

    auto brickSlots = brickTextures;
    patcher.applyPatch(brickSlots, *brick, matches[0]);
    EXPECT_EQ(builder.nif().GetBlockID(brick), nifly::NIF_NPOS);
    ASSERT_EQ(builder.nif().GetShapes().size(), 1U);
    EXPECT_EQ(builder.nif().GetShapes()[0]->name.get(), "Keep");

    // The later entry reached neither the slots nor the shared shader through the deleted shape.
    EXPECT_EQ(brickSlots, brickTextures);
    EXPECT_FALSE(PGNIFUtil::hasShaderFlag(sharedShader, nifly::SLSF2_UNUSED01));
    EXPECT_FLOAT_EQ(sharedShader->glossiness, glossiness);
}

TEST_F(PatcherMeshShaderTruePBRTest,
       ADeletedShapeLeavesTheAlphaPropertyItSharesWithAnIgnoredShape)
{
    TestUtil::writeFile(dataDir() / L"pbrnifpatcher\\delete.json", R"([{"texture": "b\\brick", "delete": true}])");
    m_pgd->populateFileMap(false, false);
    PatcherMeshShaderTruePBR::loadStatics({ L"pbrnifpatcher\\delete.json" }, false);

    NIFBuilder builder;
    const auto brickTextures = slots(L"textures\\b\\brick.dds", L"textures\\b\\brick_n.dds");
    auto* ignored = builder.addShape("Ignored", brickTextures);
    builder.addBooleanExtraData(ignored, "PG_IGNORE", true);
    const auto* const alpha = builder.addAlphaProperty(ignored);
    auto* brick = builder.addShape("Brick", brickTextures);
    brick->AlphaPropertyRef()->index = ignored->AlphaPropertyRef()->index;
    PatcherMeshShaderTruePBR patcher(meshPath, &builder.nif());

    std::vector<PatcherMatch> matches;
    EXPECT_TRUE(patcher.shouldApply(*brick, matches));
    ASSERT_EQ(matches.size(), 1U);
    auto brickSlots = brickTextures;
    patcher.applyPatch(brickSlots, *brick, matches[0]);

    EXPECT_EQ(builder.nif().GetBlockID(brick), nifly::NIF_NPOS);
    EXPECT_EQ(builder.nif().GetAlphaProperty(ignored), alpha);
}

TEST_F(PatcherMeshShaderTruePBRTest,
       ApplyShaderAndGeometryAttributes)
{
    PatcherMeshShaderTruePBR patcher(meshPath, &m_builder.nif());
    m_shader->SetShaderType(nifly::BSLSP_PARALLAX);
    PGNIFUtil::setShaderFlag(m_shader, nifly::SLSF1_PARALLAX);
    PGNIFUtil::setShaderFlag(m_shader, nifly::SLSF1_FACEGEN_RGB_TINT);
    PGNIFUtil::setShaderFlag(m_shader, nifly::SLSF2_MULTI_LAYER_PARALLAX);
    patcher.applyShader(*m_shape);
    EXPECT_EQ(m_shader->GetShaderType(), nifly::BSLSP_DEFAULT);
    EXPECT_TRUE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF2_UNUSED01));
    EXPECT_FALSE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF1_PARALLAX));
    EXPECT_FALSE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF1_FACEGEN_RGB_TINT));
    EXPECT_FALSE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF2_MULTI_LAYER_PARALLAX));

    // Geometry attributes: an entry with smoothing, automatic UVs and vertex color changes.
    TestUtil::writeFile(dataDir() / L"pbrnifpatcher\\geometry.json",
                        R"([{"texture": "a\\stone", "smooth_angle": 60, "auto_uv": 2, "vertex_colors": true,
                             "vertex_color_lum_mult": 0.5, "vertex_color_sat_mult": 0.5}])");
    m_pgd->populateFileMap(false, false);
    PatcherMeshShaderTruePBR::loadStatics({ L"pbrnifpatcher\\geometry.json" }, false);
    m_shape->SetVertexColors(true);
    for (auto& vertex : m_shape->vertData)
        std::ranges::fill(vertex.colorData, static_cast<uint8_t>(100));
    const auto stone = slots(L"textures\\a\\stone.dds", L"textures\\a\\stone_n.dds");
    auto matches = matchesFor(patcher, stone);
    ASSERT_EQ(matches.size(), 1U);
    auto patched = stone;
    patcher.applyPatch(patched, *m_shape, matches[0]);
    EXPECT_GT(m_shader->uvScale.u, 1);
    EXPECT_FLOAT_EQ(m_shader->uvScale.u, m_shader->uvScale.v);
    // Half the distance to white: the gray gets brighter.
    EXPECT_GT(m_shape->vertData[0].colorData[0], 100);
    EXPECT_EQ(m_shape->vertData[0].colorData[0], m_shape->vertData[0].colorData[1]);

    const auto fromFactory = PatcherMeshShaderTruePBR::factory()(meshPath, &m_builder.nif());
    ASSERT_TRUE(fromFactory);
    EXPECT_EQ(fromFactory->patcherName(), "TruePBR");
}

TEST_F(PatcherMeshShaderTruePBRTest,
       PBRShapesLoseTheirEnvironmentMapScaleAndSpecularControllers)
{
    // Controlled variables of BSLightingShaderPropertyFloatController and colors of the color controller.
    constexpr uint32_t envMapScale = 8;
    constexpr uint32_t glossiness = 9;
    constexpr uint32_t specularStrength = 10;
    constexpr uint32_t emissiveMultiple = 11;
    constexpr uint32_t vOffset = 22;
    constexpr uint32_t emissiveColor = 1;
    const std::vector<uint32_t> floatVariables { 0, 8, 9, 10, 11, 12, 20, 21, 22, 23 };
    const std::vector<uint32_t> removedVariables { envMapScale, glossiness, specularStrength };
    const std::vector<uint32_t> colors { 0, 1 };

    TestUtil::writeFile(dataDir() / L"pbrnifpatcher\\envmap.json",
                        R"([{"texture": "a\\stone"}, {"texture": "c\\metal", "multilayer": true}])");
    m_pgd->populateFileMap(false, false);
    PatcherMeshShaderTruePBR::loadStatics({ L"pbrnifpatcher\\envmap.json" }, false);
    auto& nif = m_builder.nif();
    const auto& header = nif.GetHeader();
    PatcherMeshShaderTruePBR patcher(meshPath, &nif);
    const auto apply = [&](nifly::NiShape& shape, const std::wstring& diffuse) {
        auto patched = slots(diffuse);
        const auto matches = matchesFor(patcher, patched);
        ASSERT_EQ(matches.size(), 1U) << TestUtil::pathToUTF8(diffuse);
        patcher.applyPatch(patched, shape, matches[0]);
    };
    const auto chain = [&header](const nifly::NiShader& shader) {
        std::vector<const nifly::NiTimeController*> controllers;
        for (const auto* controller = header.GetBlock(shader.controllerRef); controller;
             controller = header.GetBlock(controller->nextControllerRef))
            controllers.push_back(controller);
        return controllers;
    };

    // An environment map shape like the vanilla ghost ash pile puddles, with a controller for every value a lighting
    // shader can animate. The game crashes loading a PBR shape that keeps the environment map scale controller, and
    // Community Shaders reads the glossiness and specular strength as other PBR values, so those go, and the others
    // stay in their order with their targets.
    m_shader->SetShaderType(nifly::BSLSP_ENVMAP);
    PGNIFUtil::setShaderFlag(m_shader, nifly::SLSF1_ENVIRONMENT_MAPPING);
    std::vector<const nifly::NiTimeController*> removed;
    std::vector<const nifly::NiTimeController*> kept;
    for (const auto variable : floatVariables) {
        const auto* const controller = m_builder.addShaderFloatController(m_shape, variable);
        if (std::ranges::find(removedVariables, variable) != removedVariables.end())
            removed.push_back(controller);
        else
            kept.push_back(controller);
    }
    for (const auto color : colors)
        kept.push_back(m_builder.addShaderColorController(m_shape, color));
    const auto blocksWithControllers = header.GetNumBlocks();
    apply(*m_shape, L"textures\\a\\stone.dds");
    EXPECT_EQ(m_shader->GetShaderType(), nifly::BSLSP_DEFAULT);
    EXPECT_TRUE(PGNIFUtil::hasShaderFlag(m_shader, nifly::SLSF2_UNUSED01));
    EXPECT_EQ(chain(*m_shader), kept);
    for (const auto* const controller : kept)
        EXPECT_EQ(controller->targetRef.index, nif.GetBlockID(m_shader));
    // The removed controllers are left in the file without a target or a next controller, so nothing can drive them.
    EXPECT_EQ(header.GetNumBlocks(), blocksWithControllers);
    ASSERT_EQ(removed.size(), removedVariables.size());
    for (const auto* const controller : removed) {
        EXPECT_TRUE(controller->targetRef.IsEmpty());
        EXPECT_TRUE(controller->nextControllerRef.IsEmpty());
    }

    // A multilayer entry makes another PBR shader type.
    auto* metal = m_builder.addShape("Metal", slots(L"textures\\c\\metal.dds"), nifly::BSLSP_ENVMAP);
    m_builder.addShaderFloatController(metal, envMapScale);
    const auto* const scroll = m_builder.addShaderFloatController(metal, vOffset);
    m_builder.addShaderFloatController(metal, glossiness);
    apply(*metal, L"textures\\c\\metal.dds");
    EXPECT_EQ(m_builder.lightingShader(metal)->GetShaderType(), nifly::BSLSP_MULTILAYERPARALLAX);
    EXPECT_EQ(chain(*m_builder.lightingShader(metal)), std::vector<const nifly::NiTimeController*> { scroll });

    // The plain PBR shader of a plugin use, on a glow shader with a pulsing glow like the vanilla heartstones, keeps
    // the glow.
    auto* plain = m_builder.addShape("Plain", slots(L"textures\\c\\cloth.dds"), nifly::BSLSP_GLOWMAP);
    const std::vector<const nifly::NiTimeController*> glow {
        m_builder.addShaderFloatController(plain, emissiveMultiple),
        m_builder.addShaderColorController(plain, emissiveColor),
    };
    m_builder.addShaderFloatController(plain, specularStrength);
    patcher.applyShader(*plain);
    EXPECT_EQ(m_builder.lightingShader(plain)->GetShaderType(), nifly::BSLSP_DEFAULT);
    EXPECT_EQ(chain(*m_builder.lightingShader(plain)), glow);
}

TEST_F(PatcherMeshShaderTruePBRTest,
       SmoothAngleOpensNoSeamsBetweenShapes)
{
    // A quad on either side of the stone's shares one of its edges and slopes down from there. All normals of the mesh
    // point up, so it shades as one surface.
    const auto addSlope = [this](const std::string& name, float offset, float slopeX, float seamX) {
        auto* const slope = m_builder.addShape(name, slots(L"textures\\a\\stone.dds", L"textures\\a\\stone_n.dds"));
        for (auto& vertex : slope->vertData) {
            vertex.vert.x += offset;
            vertex.vert.z = slopeX * (vertex.vert.x - seamX);
        }
        return slope;
    };
    auto* const gentle = addSlope("Gentle", 1, -1, 1); // 45 degrees.
    auto* const steep = addSlope("Steep", -1, 3, 0); // 72 degrees.
    auto* const flat = addSlope("Flat", 0, 0, 0); // On top of the stone, a third shape at the seam.
    auto* const folded = addSlope("Folded", -1, 1, 0); // 45 degrees, but the mesh has an edge there.
    auto* const locked = addSlope("Locked", 1, -1, 1); // On top of the gentle one, but the mesh locks its normals.
    auto lockedNormals = std::make_unique<nifly::NiIntegersExtraData>();
    lockedNormals->name.get() = "LOCKEDNORM";
    for (uint32_t vertex = 0; vertex < 4; vertex++)
        lockedNormals->integersData.push_back(vertex);
    m_builder.nif().AssignExtraData(locked, std::move(lockedNormals));
    const float half = std::sqrt(0.5F);
    m_builder.nif().SetNormalsForShape(folded, std::vector<nifly::Vector3>(4, { -half, 0, half }));
    TestUtil::writeFile(dataDir() / L"pbrnifpatcher\\smooth.json", R"([{"texture": "a\\stone", "smooth_angle": 60}])");
    m_pgd->populateFileMap(false, false);
    PatcherMeshShaderTruePBR::loadStatics({ L"pbrnifpatcher\\smooth.json" }, false);
    PatcherMeshShaderTruePBR patcher(meshPath, &m_builder.nif());

    const auto smooth = [&](nifly::NiShape& shape) {
        auto patched = slots(L"textures\\a\\stone.dds", L"textures\\a\\stone_n.dds");
        const auto matches = matchesFor(patcher, patched);
        ASSERT_EQ(matches.size(), 1U);
        patcher.applyPatch(patched, shape, matches[0]);
    };
    const auto normal
        = [this](nifly::NiShape* shape, size_t vert) { return m_builder.nif().GetNormalsForShape(shape)->at(vert); };
    constexpr float byteStep = 0.02F; // Normals are stored as bytes.

    smooth(*m_shape);
    smooth(*flat);
    smooth(*steep);
    smooth(*folded);
    smooth(*gentle);
    smooth(*locked);
    smooth(*m_shape); // A shape can match more than one entry.
    patcher.finishMesh();

    // Vertices 1 and 2 of the stone lie on vertices 0 and 3 of the gentle slope.
    for (const auto& [mine, theirs] : { std::pair { 1, 0 }, std::pair { 2, 3 } }) {
        const auto seam = normal(m_shape, mine);
        EXPECT_NEAR(seam.DistanceTo(normal(gentle, theirs)), 0, byteStep);
        EXPECT_NEAR(seam.DistanceTo(normal(flat, mine)), 0, byteStep);
        EXPECT_GT(seam.x, 0.2F) << "Between the faces.";
    }
    // The fold to the steep slope is sharper than the angle, the one to the folded slope an edge of the mesh, and away
    // from the seam nothing changes.
    EXPECT_NEAR(normal(m_shape, 0).z, 1, byteStep);
    EXPECT_NEAR(normal(locked, 0).z, 1, byteStep);
    EXPECT_NEAR(normal(folded, 1).z, half, byteStep);
    EXPECT_NEAR(normal(steep, 1).z, 1 / std::sqrt(10.0F), byteStep);
    EXPECT_NEAR(normal(gentle, 1).z, std::cos(45 * nifly::DEG2RAD), byteStep);
}

TEST_F(PatcherMeshShaderTruePBRTest,
       AlphaPropertyEntriesChangeCreateAndDeleteTheAlphaProperty)
{
    TestUtil::writeFile(dataDir() / L"pbrnifpatcher\\alpha.json", R"([
  {"texture": "a\\stone", "alphaprop_flags": 4845, "alphaprop_thresh": 64},
  {"texture": "c\\metal", "alphaprop_delete": true},
  {"texture": "c\\metal", "alphaprop_create": true},
  {"texture": "c\\cloth", "alphaprop_create": true, "alphaprop_flags": 4109, "alphaprop_thresh": 0},
  {"texture": "a\\cobble01", "alphaprop_delete": true, "alphaprop_create": true, "alphaprop_flags": 1},
  {"texture": "a\\exact", "alphaprop_flags": 65536, "alphaprop_thresh": 256, "alphaprop_create": "yes"},
  {"texture": "a\\fuzzy", "alphaprop_flags": -1, "alphaprop_thresh": 1.5, "alphaprop_create": true,
   "lock_rmaos": true}
])");
    m_pgd->populateFileMap(false, false);
    PatcherMeshShaderTruePBR::loadStatics({ L"pbrnifpatcher\\alpha.json" }, false);
    auto& nif = m_builder.nif();
    PatcherMeshShaderTruePBR patcher(meshPath, &nif);
    const auto apply = [&](nifly::NiShape& shape, const std::wstring& diffuse) {
        auto patched = slots(diffuse);
        const auto matches = matchesFor(patcher, patched);
        ASSERT_EQ(matches.size(), 1U) << TestUtil::pathToUTF8(diffuse);
        patcher.applyPatch(patched, shape, matches[0]);
    };

    // Flags and threshold only change an alpha property the shape already has.
    apply(*m_shape, L"textures\\a\\stone.dds");
    EXPECT_EQ(nif.GetAlphaProperty(m_shape), nullptr);
    const auto* const alpha = m_builder.addAlphaProperty(m_shape);
    apply(*m_shape, L"textures\\a\\stone.dds");
    EXPECT_EQ(alpha->flags, 4845U);
    EXPECT_EQ(alpha->threshold, 64U);

    // Create adds one with the defaults, or with the values of the entry. A delete entry removes the property first,
    // and the later entry of the same file adds the new one, so the old values are gone.
    auto* metal = m_builder.addShape("Metal", slots(L"textures\\c\\metal.dds"));
    m_builder.addAlphaProperty(metal, 4845, 64);
    const auto metalBlocks = nif.GetHeader().GetNumBlocks();
    apply(*metal, L"textures\\c\\metal.dds");
    ASSERT_NE(nif.GetAlphaProperty(metal), nullptr);
    EXPECT_EQ(nif.GetAlphaProperty(metal)->flags, 4844U);
    EXPECT_EQ(nif.GetAlphaProperty(metal)->threshold, 128U);
    EXPECT_EQ(nif.GetHeader().GetNumBlocks(), metalBlocks);
    auto* cloth = m_builder.addShape("Cloth", slots(L"textures\\c\\cloth.dds"));
    apply(*cloth, L"textures\\c\\cloth.dds");
    ASSERT_NE(nif.GetAlphaProperty(cloth), nullptr);
    EXPECT_EQ(nif.GetAlphaProperty(cloth)->flags, 4109U);
    EXPECT_EQ(nif.GetAlphaProperty(cloth)->threshold, 0U);

    // Delete wins over the other three attributes of the same entry.
    auto* cobble = m_builder.addShape("Cobble", slots(L"textures\\a\\cobble01.dds"));
    m_builder.addAlphaProperty(cobble);
    const auto numBlocks = nif.GetHeader().GetNumBlocks();
    apply(*cobble, L"textures\\a\\cobble01.dds");
    EXPECT_EQ(nif.GetAlphaProperty(cobble), nullptr);
    EXPECT_EQ(nif.GetHeader().GetNumBlocks(), numBlocks - 1);

    // Values outside the range of the field and booleans of another type are ignored.
    auto* exact = m_builder.addShape("Exact", slots(L"textures\\a\\exact.dds"));
    const auto* const exactAlpha = m_builder.addAlphaProperty(exact);
    apply(*exact, L"textures\\a\\exact.dds");
    EXPECT_EQ(exactAlpha->flags, 4844U);
    EXPECT_EQ(exactAlpha->threshold, 128U);
    auto* exactNoAlpha = m_builder.addShape("ExactNoAlpha", slots(L"textures\\a\\exact.dds"));
    apply(*exactNoAlpha, L"textures\\a\\exact.dds");
    EXPECT_EQ(nif.GetAlphaProperty(exactNoAlpha), nullptr);
    auto* fuzzy = m_builder.addShape("Fuzzy", slots(L"textures\\a\\fuzzy.dds"));
    apply(*fuzzy, L"textures\\a\\fuzzy.dds");
    ASSERT_NE(nif.GetAlphaProperty(fuzzy), nullptr);
    EXPECT_EQ(nif.GetAlphaProperty(fuzzy)->flags, 4844U);
    EXPECT_EQ(nif.GetAlphaProperty(fuzzy)->threshold, 128U);

    // An alpha property two shapes share is copied for the shape the entry changes.
    auto* sharedA = m_builder.addShape("SharedA", slots(L"textures\\a\\stone.dds"));
    auto* sharedB = m_builder.addShape("SharedB", slots(L"textures\\a\\stone.dds"));
    auto* sharedAlpha = m_builder.addAlphaProperty(sharedA);
    sharedB->AlphaPropertyRef()->index = sharedA->AlphaPropertyRef()->index;
    apply(*sharedA, L"textures\\a\\stone.dds");
    EXPECT_NE(sharedA->AlphaPropertyRef()->index, sharedB->AlphaPropertyRef()->index);
    EXPECT_EQ(nif.GetAlphaProperty(sharedB), sharedAlpha);
    EXPECT_EQ(sharedAlpha->flags, 4844U);
    ASSERT_NE(nif.GetAlphaProperty(sharedA), nullptr);
    EXPECT_EQ(nif.GetAlphaProperty(sharedA)->flags, 4845U);
    EXPECT_EQ(nif.GetAlphaProperty(sharedA)->threshold, 64U);
}

TEST_F(PatcherMeshShaderTruePBRTest,
       TheRemovedCubemapFieldsLeaveSlotFiveEmpty)
{
    // cubemap and lock_cubemap went with environment mapping: slot 5 is cleared whatever they say, and slot5 alone sets
    // it.
    PatcherMeshShaderTruePBR patcher(meshPath, &m_builder.nif());
    const auto cubemapSlotFor = [&patcher](const char* entryText) {
        PatcherMatch match;
        match.matchedPath = L"pbrnifpatcher\\x.json";
        match.extraData = std::make_shared<ExtraData>(
            ExtraData { { 0, { nlohmann::json::parse(entryText), L"textures\\pbr\\a\\stone" } } });
        auto patched = slots(L"textures\\a\\stone.dds", L"textures\\a\\stone_n.dds");
        patched[4] = L"textures\\cubemaps\\old_e.dds";
        patcher.applyPatchSlots(patched, match);
        return patched[4];
    };

    EXPECT_TRUE(cubemapSlotFor(R"({"texture": "a\\stone", "cubemap": "textures\\cubemaps\\x_e.dds"})").empty());
    EXPECT_TRUE(cubemapSlotFor(R"({"texture": "a\\stone", "cubemap": "textures\\cubemaps\\x_e.dds",
                                   "lock_cubemap": false})")
                    .empty());
    EXPECT_TRUE(cubemapSlotFor(R"({"texture": "a\\stone", "lock_cubemap": true})").empty());
    EXPECT_EQ(cubemapSlotFor(R"({"texture": "a\\stone", "slot5": "textures\\cubemaps\\x_e.dds"})"),
              L"textures\\cubemaps\\x_e.dds");
}

TEST_F(PatcherMeshShaderTruePBRTest,
       LoadStaticsRecordsWhereEachEntryComesFrom)
{
    // The position among the entries of its file, skipped entries counted, so an editor finds the entry again.
    TestUtil::writeFile(dataDir() / L"pbrnifpatcher\\skips.json", R"([5, {"texture": "c\\metal"}])");
    m_pgd->populateFileMap(false, false);
    PatcherMeshShaderTruePBR::loadStatics(
        { L"pbrnifpatcher\\a.json", L"pbrnifpatcher\\c.json", L"pbrnifpatcher\\skips.json" }, false);

    const auto& sources = PatcherMeshShaderTruePBR::truePBRConfigSources();
    ASSERT_EQ(sources.size(), PatcherMeshShaderTruePBR::truePBRConfigs().size());
    EXPECT_EQ(sources.at(0).file, L"pbrnifpatcher\\a.json");
    EXPECT_EQ(sources.at(0).index, 0U);
    EXPECT_EQ(sources.at(6).index, 6U);
    EXPECT_EQ(sources.at(7).file, L"pbrnifpatcher\\c.json"); // the entries of an object with defaults
    EXPECT_EQ(sources.at(7).index, 0U);
    EXPECT_EQ(sources.at(8).index, 1U);
    EXPECT_EQ(sources.at(9).file, L"pbrnifpatcher\\skips.json");
    EXPECT_EQ(sources.at(9).index, 1U);

    // Loading again replaces the sources too.
    PatcherMeshShaderTruePBR::loadStatics({ L"pbrnifpatcher\\extra.json" }, false);
    ASSERT_EQ(PatcherMeshShaderTruePBR::truePBRConfigSources().size(), 1U);
    EXPECT_EQ(PatcherMeshShaderTruePBR::truePBRConfigSources().at(0).file, L"pbrnifpatcher\\extra.json");
}

TEST_F(PatcherMeshShaderTruePBRTest,
       LoadedEntryPreparesAnEntryAsLoadStaticsDoes)
{
    std::string skipReason;
    const auto entry = PatcherMeshShaderTruePBR::loadedEntry(
        nlohmann::json::parse(R"({"texture": "c\\metal", "rename": "c\\steel", "specular_level": 0.3})"),
        nlohmann::json::parse(R"({"specular_level": 0.1, "parallax": false})"),
        L"pbrnifpatcher\\c.json",
        skipReason);
    ASSERT_TRUE(entry);
    EXPECT_EQ((*entry)["match_diffuse"], "\\c\\metal");
    EXPECT_EQ((*entry)["rename"], "\\c\\steel");
    EXPECT_EQ((*entry)["specular_level"], 0.3);
    EXPECT_EQ((*entry)["parallax"], false);
    EXPECT_EQ((*entry)["json"], "pbrnifpatcher\\c.json");

    // The entry loadStatics() made of the same file entry is equal to it.
    EXPECT_EQ(
        PatcherMeshShaderTruePBR::loadedEntry(nlohmann::json::parse(R"({"texture": "c\\metal",
                                                                             "specular_level": 0.2})"),
                                              nlohmann::json::parse(R"({"specular_level": 0.1, "parallax": false})"),
                                              L"pbrnifpatcher\\c.json",
                                              skipReason),
        PatcherMeshShaderTruePBR::truePBRConfigs().at(7));

    // A file without defaults passes null, and what loadStatics() skips comes back empty with the reason it logs.
    EXPECT_TRUE(PatcherMeshShaderTruePBR::loadedEntry(
        nlohmann::json::parse(R"({"texture": "a\\stone"})"), nlohmann::json(), L"pbrnifpatcher\\a.json", skipReason));
    EXPECT_FALSE(PatcherMeshShaderTruePBR::loadedEntry(5, nlohmann::json(), L"pbrnifpatcher\\a.json", skipReason));
    EXPECT_EQ(skipReason, "the entry is not an object (number)");
    EXPECT_FALSE(PatcherMeshShaderTruePBR::loadedEntry(
        nlohmann::json::parse(R"({"match_normal": true})"), nlohmann::json(), L"pbrnifpatcher\\a.json", skipReason));
    EXPECT_EQ(skipReason, "\"match_normal\" is not a string (boolean)");
}

TEST_F(PatcherMeshShaderTruePBRTest,
       ReplaceEntryChangesWhatTheEntryApplies)
{
    auto& nif = m_builder.nif();
    PatcherMeshShaderTruePBR patcher(meshPath, &nif);
    const auto metalLevel = [&patcher] {
        const auto matches = matchesFor(patcher, slots(L"textures\\c\\metal.dds"));
        return matches.empty() || entriesOf(matches.front()).empty()
            ? nlohmann::json()
            : entriesOf(matches.front()).back()["specular_level"];
    };
    ASSERT_EQ(metalLevel(), 0.2);

    std::string skipReason;
    auto edited = PatcherMeshShaderTruePBR::loadedEntry(nlohmann::json::parse(R"({"texture": "c\\metal",
                                                                                 "specular_level": 0.9})"),
                                                        nlohmann::json::parse(R"({"specular_level": 0.1})"),
                                                        L"pbrnifpatcher\\c.json",
                                                        skipReason);
    ASSERT_TRUE(edited);
    EXPECT_TRUE(PatcherMeshShaderTruePBR::replaceEntry(7, *edited));
    EXPECT_EQ(metalLevel(), 0.9);
    EXPECT_EQ(PatcherMeshShaderTruePBR::truePBRConfigs().at(7)["specular_level"], 0.9);

    // A path_contains entry is matched from its own copy, which is replaced as well.
    auto cobble = PatcherMeshShaderTruePBR::truePBRConfigs().at(3);
    ASSERT_TRUE(cobble.contains("path_contains"));
    cobble["coat_strength"] = 0.1;
    EXPECT_TRUE(PatcherMeshShaderTruePBR::replaceEntry(3, cobble));
    EXPECT_EQ(PatcherMeshShaderTruePBR::pathLookupJSONs().at(3)["coat_strength"], 0.1);
    const auto cobbleMatches = matchesFor(patcher, slots(L"textures\\a\\cobble01.dds"));
    ASSERT_FALSE(cobbleMatches.empty());
    EXPECT_EQ(entriesOf(cobbleMatches.front()).back()["coat_strength"], 0.1);

    EXPECT_FALSE(PatcherMeshShaderTruePBR::replaceEntry(1000, *edited));
}

TEST_F(PatcherMeshShaderTruePBRTest,
       MatchedEntriesListsTheEntriesOfAMatch)
{
    auto& nif = m_builder.nif();
    PatcherMeshShaderTruePBR patcher(meshPath, &nif);

    // The stone matches an entry of a.json and one of extra.json, one match per file.
    const auto matches = matchesFor(patcher, slots(L"textures\\a\\stone.dds", L"textures\\a\\stone_n.dds"));
    ASSERT_EQ(matches.size(), 2U);
    for (const auto& match : matches) {
        const auto entries = PatcherMeshShaderTruePBR::matchedEntries(match);
        if (match.matchedPath == L"pbrnifpatcher\\a.json")
            EXPECT_EQ(entries, (std::vector<size_t> { 0 }));
        else
            EXPECT_EQ(entries, (std::vector<size_t> { 9 }));
    }

    // A match without entries (a mesh that is PBR already) has none.
    EXPECT_TRUE(PatcherMeshShaderTruePBR::matchedEntries(PatcherMatch { .matchedPath = L"x" }).empty());
}

TEST_F(PatcherMeshShaderTruePBRTest,
       MissingTexturesListsTheTexturesAMatchLacks)
{
    PatcherMeshShaderTruePBR patcher(meshPath, &m_builder.nif());
    const auto metal = slots(L"textures\\c\\metal.dds");
    const auto matches = matchesFor(patcher, metal);
    ASSERT_EQ(matches.size(), 1U);
    EXPECT_TRUE(PatcherMeshShaderTruePBR::missingTextures(metal, matches[0]).empty());

    // An editor that turns emissive on for the metal, which has no glow map: shouldApply() would drop the match.
    const auto withEntry = [&matches](const char* key, bool value) {
        auto entries = *std::static_pointer_cast<ExtraData>(matches[0].extraData);
        std::get<0>(entries.rbegin()->second)[key] = value;
        auto edited = matches[0];
        edited.extraData = std::make_shared<ExtraData>(std::move(entries));
        return edited;
    };
    const auto emissive = withEntry("emissive", true);
    EXPECT_EQ(PatcherMeshShaderTruePBR::missingTextures(metal, emissive),
              (std::vector<std::wstring> { L"textures\\pbr\\c\\metal_g.dds" }));

    // A shape an entry deletes needs no textures, and a match without entries none either.
    const auto deleted = std::static_pointer_cast<ExtraData>(emissive.extraData);
    std::get<0>(deleted->rbegin()->second)["delete"] = true;
    EXPECT_TRUE(PatcherMeshShaderTruePBR::missingTextures(metal, emissive).empty());
    EXPECT_TRUE(PatcherMeshShaderTruePBR::missingTextures(metal, PatcherMatch { .matchedPath = L"x" }).empty());

    // An editor's last entry is checked in place of the match's own, which stays as it was.
    auto edited = entriesOf(matches[0]).back();
    edited["emissive"] = true;
    EXPECT_EQ(PatcherMeshShaderTruePBR::missingTextures(metal, matches[0], &edited),
              (std::vector<std::wstring> { L"textures\\pbr\\c\\metal_g.dds" }));
    EXPECT_TRUE(PatcherMeshShaderTruePBR::missingTextures(metal, matches[0]).empty());

    // The textures stay missing with path checks off; only shouldApply() keeps the match then.
    EXPECT_TRUE(PatcherMeshShaderTruePBR::checksPaths());
    PatcherMeshShaderTruePBR::loadOptions(false, false);
    EXPECT_FALSE(PatcherMeshShaderTruePBR::checksPaths());
    EXPECT_EQ(PatcherMeshShaderTruePBR::missingTextures(metal, withEntry("emissive", true)).size(), 1U);
}

TEST_F(PatcherMeshShaderTruePBRTest,
       AnEntryTurnsOnTheFirstExclusiveShaderItHas)
{
    const auto shaderOf = [](const char* entryText) {
        return PatcherMeshShaderTruePBR::exclusiveShader(nlohmann::json::parse(entryText));
    };

    // Multilayer before glint before fuzz; glint and fuzz with any object, even an empty one.
    EXPECT_EQ(shaderOf(R"({"multilayer": true, "glint": {}, "fuzz": {}})"), "multilayer");
    EXPECT_EQ(shaderOf(R"({"multilayer": false, "glint": {}, "fuzz": {}})"), "glint");
    EXPECT_EQ(shaderOf(R"({"glint": 5, "fuzz": {"weight": 0.5}})"), "fuzz");
    EXPECT_EQ(shaderOf(R"({"specular_level": 0.04})"), "");
    EXPECT_EQ(shaderOf("[]"), "");

    // A shape takes them from its last entry, and the hair flag with them.
    for (const auto* key : { "multilayer", "glint", "fuzz", "hair" })
        EXPECT_TRUE(PatcherMeshShaderTruePBR::isLastEntryKey(key)) << key;
    EXPECT_FALSE(PatcherMeshShaderTruePBR::isLastEntryKey("emissive"));
    EXPECT_FALSE(PatcherMeshShaderTruePBR::isLastEntryKey("screen_space_scale"));
}
}
