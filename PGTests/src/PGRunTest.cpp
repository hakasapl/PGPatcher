#include "PGRun.hpp"

#include "DDSBuilder.hpp"
#include "FakeGame.hpp"
#include "FakeMO2.hpp"
#include "NIFBuilder.hpp"
#include "PGD3D.hpp"
#include "PGDirectory.hpp"
#include "PGGlobals.hpp"
#include "PGModManager.hpp"
#include "PGParams.hpp"
#include "PGPatcher.hpp"
#include "PGPlugin.hpp"
#include "PGRunCache.hpp"
#include "PluginBuilder.hpp"
#include "TestUtil.hpp"
#include "patchers/PatcherMeshShaderDefault.hpp"
#include "patchers/PatcherMeshShaderVanillaParallax.hpp"
#include "patchers/base/PatcherUtil.hpp"
#include "pgutil/PGTypes.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <spdlog/common.h>
#include <spdlog/spdlog.h>

#include <cstdlib>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <windows.h>

namespace {

namespace TestLog = TestUtil::TestLog;

constexpr const wchar_t* meshPath = L"meshes\\pgtest\\wood.nif";

class SilentProgress : public PGRunProgress {
public:
    void setMainLabel(const std::string& /*key*/) override { }
    void setStepLabel(const std::string& /*key*/) override { }
    void setMainProgress(int /*done*/,
                         int /*total*/) override
    {
    }
    void setStepProgress(int /*done*/,
                         int /*total*/,
                         bool /*shouldAddToLabel*/) override
    {
    }
};

/// @brief A game with one mesh that vanilla parallax patches, and an output folder outside it.
class PGRunTest : public ::testing::Test {
protected:
    // gtest fixtures share their state with the tests through protected members.
    // NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes)
    TestUtil::TempDir m_dir;
    TestUtil::FakeGame m_fake;
    // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes)

    [[nodiscard]] std::filesystem::path outDir() const { return m_dir / L"Output"; }

    void SetUp() override
    {
        m_fake.writeDataFile(L"Skyrim.esm", TestUtil::PluginBuilder("Skyrim.esm", true).bytes());
        for (const auto* texture : { L"wood.dds", L"wood_n.dds", L"wood_p.dds" })
            TestUtil::DDSBuilder::writeDDS(m_fake.dataDir() / L"textures\\pgtest" / texture, 16, 16);

        PGTypes::TextureSet textures;
        textures[0] = L"textures\\pgtest\\wood.dds";
        textures[1] = L"textures\\pgtest\\wood_n.dds";
        TestUtil::NIFBuilder builder;
        builder.addShape("Shape", textures);
        builder.save(m_fake.dataDir() / meshPath);

        std::filesystem::create_directories(outDir());
    }
};

/// @brief Patching after the state a successful PGRun::prepare() leaves, which itself needs a GPU.
class PGRunPatchTest : public PGRunTest {
protected:
    // gtest fixtures share their state with the tests through protected members.
    // NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes)
    PGParams m_params;
    std::optional<PGRun::Session> m_session;
    // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes)

    void prepare()
    {
        m_params.game.dir = m_fake.gameDir();
        m_params.game.type = m_fake.type();
        m_params.modManager.type = PGModManager::ModManagerType::None;
        m_params.output.dir = outDir();
        m_params.processing.multithread = false;
        m_params.shaderPatcher.isComplexMaterialEnabled = false;
        m_session.emplace(m_params, m_fake.appDataDir(), m_fake.documentsDir());

        PGPlugin::initialize(*PGGlobals::bg(), TestUtil::executableDir(), m_params.output.pluginLang);
        PGPlugin::populateObjs(outDir() / L"PGPatcher.esp");
        auto* const pgd = PGGlobals::pgd();
        pgd->populateFileMap(false, false);
        pgd->mapFiles({ }, { }, { }, { }, false);
        pgd->waitForMeshMapping();
        PGRunCache::initialize(outDir() / PGRunCache::s_cacheFilename, false);

        PatcherUtil::PatcherMeshSet patchers;
        patchers.shaderPatchers.emplace(PatcherMeshShaderDefault::shaderType(), PatcherMeshShaderDefault::factory());
        patchers.shaderPatchers.emplace(PatcherMeshShaderVanillaParallax::shaderType(),
                                        PatcherMeshShaderVanillaParallax::factory());
        PGPatcher::loadPatchers(patchers, { });
    }

    [[nodiscard]] bool patch() const
    {
        SilentProgress progress;
        const PGRun::Options options { .considerAllMeshes = true };
        return PGRun::patch(options, m_params, TestUtil::executableDir(), progress);
    }

    void TearDown() override
    {
        PGGlobals::fileSaver().waitForCompletion();
        PGRunCache::discard();
        PGPatcher::resetRunState();
        PGPatcher::loadPatchers(PatcherUtil::PatcherMeshSet(), PatcherUtil::PatcherTextureSet());
        PGGlobals::setBG(nullptr);
        PGGlobals::setPGMM(nullptr);
        PGGlobals::setPGD3D(nullptr);
        PGGlobals::setPGD(nullptr);
    }
};

TEST_F(PGRunPatchTest,
       ARejectedOutputFolderIsNotWrittenTo)
{
    prepare();
    TestUtil::writeFile(outDir() / L"readme.txt", "mine");
    TestUtil::writeFile(outDir() / L"meshes\\old.nif", "old");

    EXPECT_FALSE(patch());
    EXPECT_TRUE(TestLog::contains(spdlog::level::critical, "Output directory has non-PGPatcher related files"));
    EXPECT_EQ(TestUtil::readFile(outDir() / L"readme.txt"), "mine");
    EXPECT_EQ(TestUtil::readFile(outDir() / L"meshes\\old.nif"), "old");
    EXPECT_FALSE(std::filesystem::exists(outDir() / meshPath));
    EXPECT_FALSE(std::filesystem::exists(outDir() / L"ParallaxGen_Diff.json"));
}

TEST_F(PGRunPatchTest,
       AFolderThatCannotBeCleanedIsNotPatchedInto)
{
    prepare();
    const auto locked = outDir() / L"meshes\\old.nif";
    TestUtil::writeFile(locked, "old");
    auto* const handle = CreateFileW(locked.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    ASSERT_NE(handle, INVALID_HANDLE_VALUE);

    EXPECT_FALSE(patch());
    EXPECT_TRUE(TestLog::contains(spdlog::level::critical, "Failed to delete old output files"));
    EXPECT_FALSE(std::filesystem::exists(outDir() / meshPath));

    CloseHandle(handle);
    EXPECT_TRUE(patch());
    EXPECT_TRUE(std::filesystem::exists(outDir() / meshPath));
}

TEST_F(PGRunPatchTest,
       AnIncompleteZipKeepsTheLooseFiles)
{
    m_params.output.zip = true;
    prepare();

    // Every file of the folder goes into the archive, and nothing else can read this one.
    const auto locked = outDir() / L"meta.ini";
    TestUtil::writeFile(locked, "[General]");
    auto* const handle = CreateFileW(locked.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    ASSERT_NE(handle, INVALID_HANDLE_VALUE);

    const auto zip = outDir() / L"PGPatcher_Output.zip";
    EXPECT_FALSE(patch());
    EXPECT_TRUE(TestLog::contains(spdlog::level::critical, "Error reading file for output zip"));
    EXPECT_TRUE(std::filesystem::exists(outDir() / meshPath));
    EXPECT_FALSE(std::filesystem::exists(zip));

    CloseHandle(handle);
    EXPECT_TRUE(patch());
    EXPECT_TRUE(std::filesystem::exists(zip));
    EXPECT_FALSE(std::filesystem::exists(outDir() / meshPath));
}

TEST_F(PGRunPatchTest,
       NothingToPatchIsASuccess)
{
    std::filesystem::remove(m_fake.dataDir() / meshPath);
    prepare();

    EXPECT_TRUE(patch());
    EXPECT_TRUE(TestLog::contains(spdlog::level::warn, "No files were generated"));
}

TEST(PGRunLoggerTest,
     OnlyTheLogsOfEarlierRunsAreDeleted)
{
    const TestUtil::TempDir dir;
    for (const auto* name : { L"PGPatcher.log",
                              L"PGPatcher.1.log",
                              L"PGPatcher.12.log",
                              L"PGPatcher-backup.log",
                              L"PGPatcher.old.log",
                              L"other.log" })
        TestUtil::writeFile(dir / name, "old");

    PGRun::initLogger(dir / L"PGPatcher.log", false, false);
    // Closes the log file.
    TestLog::install();
    spdlog::drop("PG");

    EXPECT_EQ(TestUtil::readFile(dir / L"PGPatcher.log").find("old"), std::string::npos);
    EXPECT_FALSE(std::filesystem::exists(dir / L"PGPatcher.1.log"));
    EXPECT_FALSE(std::filesystem::exists(dir / L"PGPatcher.12.log"));
    EXPECT_TRUE(std::filesystem::exists(dir / L"PGPatcher-backup.log"));
    EXPECT_TRUE(std::filesystem::exists(dir / L"PGPatcher.old.log"));
    EXPECT_TRUE(std::filesystem::exists(dir / L"other.log"));
}

/// @brief pgtools run as a process, for its exit code.
class PGToolsRunTest : public PGRunTest {
protected:
    struct Result {
        int exitCode = -1;
        std::string output;
    };

    [[nodiscard]] std::filesystem::path cfgDir() const { return m_dir / L"cfg"; }

    [[nodiscard]] Result run(const std::wstring& extraArgs = L"") const
    {
        const auto outputFile = m_dir / L"console.txt";
        const std::wstring command = L"\"\"" + (TestUtil::executableDir() / L"pgtools.exe").wstring()
            + L"\" run --cfg \"" + cfgDir().wstring() + L"\" --log \"" + (m_dir / L"log").wstring() + L"\" --appdata \""
            + m_fake.appDataDir().wstring() + L"\" --documents \"" + m_fake.documentsDir().wstring()
            + L"\" --consider-allmeshes " + extraArgs + L" > \"" + outputFile.wstring() + L"\" 2>&1\"";
        const int exitCode = _wsystem(command.c_str());
        return { .exitCode = exitCode, .output = TestUtil::readFile(outputFile) };
    }

    [[nodiscard]] nlohmann::json settings() const
    {
        return { { "game", { { "dir", TestUtil::pathToUTF8(m_fake.gameDir()) }, { "type", 0 } } },
                 { "modmanager", { { "type", 0 } } },
                 { "output", { { "dir", TestUtil::pathToUTF8(outDir()) }, { "zip", false } } },
                 { "shaderpatcher", { { "parallax", true }, { "complexmaterial", false }, { "truepbr", false } } } };
    }

    void writeSettings(const nlohmann::json& params) const
    {
        TestUtil::writeFile(cfgDir() / L"settings.json", nlohmann::json { { "params", params } }.dump());
    }

    static bool hasGPU()
    {
        PGD3D d3d;
        return d3d.initGPU() && d3d.initShaders();
    }
};

TEST_F(PGToolsRunTest,
       SettingsThatCannotBeLoadedFailTheRun)
{
    const auto expectFailure = [this](const std::string& cause) {
        const auto result = run();
        EXPECT_EQ(result.exitCode, 1);
        EXPECT_NE(result.output.find(TestUtil::pathToUTF8(cfgDir() / L"settings.json") + ": " + cause),
                  std::string::npos)
            << result.output;
    };

    expectFailure("the file does not exist");
    TestUtil::writeFile(cfgDir() / L"settings.json", "{");
    expectFailure("[json.exception.parse_error");
    auto params = settings();
    params["output"]["zip"] = "yes";
    writeSettings(params);
    expectFailure("[json.exception.type_error");

    params = settings();
    params["game"]["dir"] = "";
    writeSettings(params);
    const auto result = run();
    EXPECT_EQ(result.exitCode, 1);
    EXPECT_NE(result.output.find("Configuration is invalid"), std::string::npos) << result.output;
}

TEST_F(PGToolsRunTest,
       ARunWithoutAGPUFails)
{
    if (hasGPU())
        GTEST_SKIP() << "has a Direct3D 11 hardware device";

    writeSettings(settings());
    TestUtil::writeFile(outDir() / L"meshes\\old.nif", "old");
    const auto result = run();
    EXPECT_EQ(result.exitCode, 1) << result.output;
    EXPECT_NE(result.output.find("Failed to initialize GPU"), std::string::npos) << result.output;
    EXPECT_TRUE(std::filesystem::exists(outDir() / L"meshes\\old.nif"));
}

TEST_F(PGToolsRunTest,
       TheExitCodeTellsWhetherTheOutputIsComplete)
{
    if (!hasGPU())
        GTEST_SKIP() << "no Direct3D 11 hardware device";

    writeSettings(settings());
    auto result = run();
    EXPECT_EQ(result.exitCode, 0) << result.output;
    EXPECT_TRUE(std::filesystem::exists(outDir() / meshPath));

    result = run(L"--update");
    EXPECT_EQ(result.exitCode, 0) << result.output;
    EXPECT_TRUE(std::filesystem::exists(outDir() / meshPath));

    TestUtil::writeFile(outDir() / L"readme.txt", "mine");
    for (const auto* args : { L"", L"--update" }) {
        result = run(args);
        EXPECT_EQ(result.exitCode, 1) << result.output;
        EXPECT_TRUE(std::filesystem::exists(outDir() / L"readme.txt"));
        EXPECT_TRUE(std::filesystem::exists(outDir() / meshPath));
    }
}

TEST_F(PGToolsRunTest,
       AnEnabledOutputModFailsTheRunAndKeepsItsFiles)
{
    if (!hasGPU())
        GTEST_SKIP() << "no Direct3D 11 hardware device";

    const TestUtil::FakeMO2 mo2;
    mo2.writeModlist("+Output\n");
    mo2.addModFile(L"Output", L"meshes\\old.nif", "old");
    for (const bool shouldMultithread : { false, true }) {
        auto params = settings();
        params["modmanager"] = { { "type", 2 }, { "mo2instancedir", TestUtil::pathToUTF8(mo2.instanceDir()) } };
        params["output"]["dir"] = TestUtil::pathToUTF8(mo2.modsDir() / L"Output");
        params["processing"]["multithread"] = shouldMultithread;
        writeSettings(params);

        const auto result = run(L"--ignore-mo2vfscheck");
        EXPECT_EQ(result.exitCode, 1) << result.output;
        EXPECT_NE(result.output.find("you must disable the mod Output first"), std::string::npos) << result.output;
        EXPECT_EQ(TestUtil::readFile(mo2.modsDir() / L"Output\\meshes\\old.nif"), "old");
        EXPECT_FALSE(std::filesystem::exists(mo2.modsDir() / L"Output" / meshPath));
    }
}

}
