#include "PGConfig.hpp"

#include "TestUtil.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <string>
#include <vector>

namespace {

TEST(PGConfigTest,
     LoadingReportsWhyTheDefaultsAreUsed)
{
    const TestUtil::TempDir dir;
    PGConfig::loadStatics(dir.path(), dir / L"my cfg");
    const auto settings = dir / L"my cfg\\settings.json";

    std::string error;
    EXPECT_FALSE(PGConfig().loadConfig(&error));
    EXPECT_EQ(error, "the file does not exist");

    TestUtil::writeFile(settings, "");
    EXPECT_FALSE(PGConfig().loadConfig(&error));
    EXPECT_EQ(error, "the file is empty or cannot be read");

    TestUtil::writeFile(settings, R"({"params": )");
    EXPECT_FALSE(PGConfig().loadConfig(&error));
    EXPECT_NE(error.find("parse error at line 1"), std::string::npos) << error;
    EXPECT_FALSE(PGConfig().loadConfig());

    TestUtil::writeFile(settings, R"({"params": {"output": {"zip": "yes"}}})");
    EXPECT_THROW(PGConfig().loadConfig(&error), nlohmann::json::exception);

    TestUtil::writeFile(settings, R"({"params": {"output": {"dir": "out", "zip": true}}})");
    PGConfig config;
    error.clear();
    EXPECT_TRUE(config.loadConfig(&error));
    EXPECT_TRUE(error.empty());
    EXPECT_TRUE(config.params().output.zip);
}

TEST(PGConfigTest,
     RunParamsAreResolvedAgainstTheProgramAndNotTheConfigFolder)
{
    const TestUtil::TempDir dir;
    PGConfig::loadStatics(dir.path(), dir / L"elsewhere\\cfg");

    PGConfig::PGParams params;
    params.output.dir = L"out";
    params.processing.isPGLiteMode = true;
    params.shaderPatcher.isTruePBREnabled = false;

    std::vector<std::string> errors;
    EXPECT_FALSE(PGConfig::prepareRunParams(params, errors)); // no game
    EXPECT_FALSE(errors.empty());
    EXPECT_EQ(params.output.dir, dir / L"out");
    EXPECT_FALSE(params.processing.isPGLiteMode);
}

}
