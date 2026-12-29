#include "PGTextures.hpp"

#include "BSABuilder.hpp"
#include "DDSBuilder.hpp"
#include "FakeGame.hpp"
#include "PGDirectory.hpp"
#include "PGGlobals.hpp"
#include "PGRunObserver.hpp"
#include "TestUtil.hpp"
#include "common/BethesdaDirectory.hpp"
#include "common/BethesdaGame.hpp"

#include <gtest/gtest.h>

#include <DirectXTex.h>
#include <spdlog/common.h>

#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

namespace TestLog = TestUtil::TestLog;
using TestUtil::DDSBuilder::RGBA;

/**
 * @brief An observer that keeps the texture files PGTextures reports as unreadable.
 */
class ReadFailureObserver final : public PGRunObserver {
public:
    // The test reads the records directly.
    // NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes)
    std::vector<std::filesystem::path> readFailures;
    // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes)

    void recordTextureReadFailure(const std::filesystem::path& path) override { readFailures.push_back(path); }
};

/**
 * @brief Makes a file that is there unreadable while alive: a file that cannot be read this time. On Windows it locks
 * the first bytes exclusively, so every read of the header fails with a lock violation, through a handle that shares
 * everything, so another open handle on the file (an indexer, an antivirus) does not get in the way. Elsewhere it takes
 * the file's permissions away.
 */
#ifdef _WIN32
class HeaderLock {
public:
    explicit HeaderLock(const std::filesystem::path& path)
        : m_handle(CreateFileW(path.c_str(),
                               GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr,
                               OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL,
                               nullptr))
        , m_isLocked(lockHeader(m_handle))
    {
    }

    ~HeaderLock()
    {
        if (m_handle == INVALID_HANDLE_VALUE)
            return;

        if (m_isLocked) {
            OVERLAPPED range { };
            UnlockFileEx(m_handle, 0, lockedBytes, 0, &range);
        }
        CloseHandle(m_handle);
    }

    HeaderLock(const HeaderLock&) = delete;
    HeaderLock& operator=(const HeaderLock&) = delete;
    HeaderLock(HeaderLock&&) = delete;
    HeaderLock& operator=(HeaderLock&&) = delete;

    [[nodiscard]] bool isLocked() const { return m_isLocked; }

private:
    /// @brief More than the DDS header DirectXTex reads.
    static constexpr DWORD lockedBytes = 4096;

    /// @brief Locks the first bytes through an open handle; false for an invalid handle or a range another lock holds.
    static bool lockHeader(HANDLE handle)
    {
        if (handle == INVALID_HANDLE_VALUE)
            return false;

        OVERLAPPED range { };
        return LockFileEx(handle, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, lockedBytes, 0, &range) != 0;
    }

    HANDLE m_handle;
    bool m_isLocked;
};
#else
class HeaderLock {
public:
    explicit HeaderLock(const std::filesystem::path& path)
        : m_path(path)
        , m_permissions(std::filesystem::status(path).permissions())
    {
        std::error_code error;
        std::filesystem::permissions(m_path, std::filesystem::perms::none, error);
        m_isLocked = !error;
    }

    ~HeaderLock()
    {
        if (m_isLocked) {
            std::error_code error;
            std::filesystem::permissions(m_path, m_permissions, error);
        }
    }

    HeaderLock(const HeaderLock&) = delete;
    HeaderLock& operator=(const HeaderLock&) = delete;
    HeaderLock(HeaderLock&&) = delete;
    HeaderLock& operator=(HeaderLock&&) = delete;

    [[nodiscard]] bool isLocked() const { return m_isLocked; }

private:
    std::filesystem::path m_path;
    std::filesystem::perms m_permissions;
    bool m_isLocked = false;
};
#endif

/**
 * @brief A game whose data folder holds a few textures, loose and archived, mapped by a PGDirectory that is the global
 * one while the fixture lives.
 */
class PGTexturesTest : public ::testing::Test {
protected:
    // gtest fixtures share their state with the tests through protected members.
    // NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes)
    TestUtil::FakeGame m_fake;
    std::optional<BethesdaGame> m_game;
    std::unique_ptr<PGDirectory> m_pgd;
    PGTextures m_textures;
    // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes)

    void SetUp() override
    {
        TestUtil::DDSBuilder::writeDDS(
            m_fake.dataDir() / L"textures/square.dds", 64, 64, RGBA { .r = 255, .g = 0, .b = 0, .a = 255 });
        TestUtil::DDSBuilder::writeDDS(m_fake.dataDir() / L"textures/square2.dds", 32, 32);
        TestUtil::DDSBuilder::writeDDS(m_fake.dataDir() / L"textures/wide.dds", 128, 64);
        TestUtil::DDSBuilder::writeDDS(m_fake.dataDir() / L"textures/wide2.dds", 256, 128);
        TestUtil::DDSBuilder::writeDDS(m_fake.dataDir() / L"textures/tall.dds", 64, 128);
        TestUtil::writeFile(m_fake.dataDir() / L"textures/bad.dds", "this is not a dds file");

        m_fake.addPlugin(L"Tex.esp");
        TestUtil::BSABuilder archive;
        archive.addFile("textures\\archived.dds",
                        TestUtil::DDSBuilder::ddsBytes(TestUtil::DDSBuilder::rgbaImage(16, 8)));
        archive.addFile("textures\\archived_bad.dds", "not a dds");
        archive.write(m_fake.dataDir() / L"Tex.bsa");

        m_game.emplace(m_fake.game());
        m_pgd = std::make_unique<PGDirectory>(&*m_game, m_fake.gameDir() / L"out");
        m_pgd->populateFileMap(true, false);
        PGGlobals::setPGD(m_pgd.get());
    }

    void TearDown() override
    {
        PGRunObserver::install(nullptr);
        PGGlobals::setPGD(nullptr);
    }
};

TEST(PGTexturesStaticTest,
     DxgiFormatFromString)
{
    EXPECT_EQ(PGTextures::dxgiFormatFromString("rgba16f"), DXGI_FORMAT_R16G16B16A16_FLOAT);
    EXPECT_EQ(PGTextures::dxgiFormatFromString("rgba32f"), DXGI_FORMAT_R32G32B32A32_FLOAT);
    EXPECT_EQ(PGTextures::dxgiFormatFromString("RGBA16F"), DXGI_FORMAT_UNKNOWN);
    EXPECT_EQ(PGTextures::dxgiFormatFromString("rgba8"), DXGI_FORMAT_UNKNOWN);
    EXPECT_EQ(PGTextures::dxgiFormatFromString(""), DXGI_FORMAT_UNKNOWN);
}

TEST(PGTexturesStaticTest,
     HresultErrorMessageDescribesTheError)
{
    EXPECT_FALSE(PGTextures::hresultErrorMessage(E_FAIL).empty());
    EXPECT_FALSE(PGTextures::hresultErrorMessage(E_INVALIDARG).empty());
    EXPECT_NE(PGTextures::hresultErrorMessage(E_FAIL), PGTextures::hresultErrorMessage(E_INVALIDARG));
}

TEST_F(PGTexturesTest,
       GetDdsReadsLooseAndArchivedTextures)
{
    DirectX::ScratchImage image;
    ASSERT_TRUE(m_textures.getDDS(L"textures\\square.dds", image));
    EXPECT_EQ(image.GetMetadata().width, 64U);
    EXPECT_EQ(image.GetMetadata().height, 64U);
    EXPECT_EQ(image.GetMetadata().format, DXGI_FORMAT_R8G8B8A8_UNORM);
    const std::span<const uint8_t> pixels(image.GetImage(0, 0, 0)->pixels, image.GetImage(0, 0, 0)->slicePitch);
    EXPECT_EQ(pixels[0], 255);
    EXPECT_EQ(pixels[1], 0);

    DirectX::ScratchImage archived;
    ASSERT_TRUE(m_textures.getDDS(L"textures\\archived.dds", archived));
    EXPECT_EQ(archived.GetMetadata().width, 16U);
    EXPECT_EQ(archived.GetMetadata().height, 8U);

    DirectX::ScratchImage none;
    EXPECT_FALSE(m_textures.getDDS(L"textures\\missing.dds", none));
    EXPECT_FALSE(m_textures.getDDS(L"textures\\bad.dds", none));
    EXPECT_FALSE(m_textures.getDDS(L"textures\\archived_bad.dds", none));

    // Without the global directory nothing can be read.
    PGGlobals::setPGD(nullptr);
    EXPECT_THROW(m_textures.getDDS(L"textures\\square.dds", none), std::runtime_error);
}

TEST_F(PGTexturesTest,
       GetDdsMetadataCachesEveryTextureItRead)
{
    DirectX::TexMetadata meta { };
    ASSERT_TRUE(m_textures.getDDSMetadata(L"textures\\wide.dds", meta));
    EXPECT_EQ(meta.width, 128U);
    EXPECT_EQ(meta.height, 64U);
    EXPECT_EQ(meta.format, DXGI_FORMAT_R8G8B8A8_UNORM);

    DirectX::TexMetadata archivedMeta { };
    ASSERT_TRUE(m_textures.getDDSMetadata(L"textures\\archived.dds", archivedMeta));
    EXPECT_EQ(archivedMeta.width, 16U);

    // The file is not read again once it is cached.
    std::filesystem::remove(m_fake.dataDir() / L"textures/wide.dds");
    DirectX::TexMetadata cached { };
    ASSERT_TRUE(m_textures.getDDSMetadata(L"textures\\wide.dds", cached));
    EXPECT_EQ(cached.width, 128U);

    DirectX::TexMetadata none { };
    EXPECT_FALSE(m_textures.getDDSMetadata(L"textures\\missing.dds", none));
    EXPECT_FALSE(m_textures.getDDSMetadata(L"textures\\bad.dds", none));

    const auto snapshot = m_textures.ddsMetadataCacheSnapshot();
    EXPECT_EQ(snapshot.size(), 2U);
    EXPECT_TRUE(snapshot.contains(L"textures\\wide.dds"));
    EXPECT_TRUE(snapshot.contains(L"textures\\archived.dds"));
    EXPECT_FALSE(snapshot.contains(L"textures\\bad.dds"));
}

TEST_F(PGTexturesTest,
       GetDdsMetadataRemembersAFailedReadForTheRetryIntervalAndReportsUnreadableFiles)
{
    ReadFailureObserver observer;
    PGRunObserver::install(&observer);
    m_textures.setDDSMetadataRetryInterval(std::chrono::hours(1));

    // A file that is no DDS file is remembered but not reported: nothing about it is transient.
    DirectX::TexMetadata meta { };
    EXPECT_FALSE(m_textures.getDDSMetadata(L"textures\\bad.dds", meta));
    EXPECT_FALSE(m_textures.getDDSMetadata(L"textures\\archived_bad.dds", meta));
    EXPECT_TRUE(observer.readFailures.empty());

    // A mapped loose file that is gone from the disk is not there, like a path the engine cannot resolve: remembered,
    // not reported. The file is read again once the interval passed; the interval is checked at the lookup, so a
    // zero interval is one that passed.
    std::filesystem::remove(m_fake.dataDir() / L"textures/tall.dds");
    EXPECT_FALSE(m_textures.getDDSMetadata(L"textures\\tall.dds", meta));
    EXPECT_TRUE(observer.readFailures.empty());
    TestUtil::DDSBuilder::writeDDS(m_fake.dataDir() / L"textures/tall.dds", 64, 128);
    EXPECT_FALSE(m_textures.getDDSMetadata(L"textures\\tall.dds", meta));
    m_textures.setDDSMetadataRetryInterval(std::chrono::seconds(0));
    ASSERT_TRUE(m_textures.getDDSMetadata(L"textures\\tall.dds", meta));
    EXPECT_EQ(meta.height, 128U);
    EXPECT_TRUE(observer.readFailures.empty());

    // A loose file that is there but cannot be read could not be read this time: reported, and remembered for the
    // interval, so a file that can be read again meanwhile is not read before the interval passed.
    m_textures.setDDSMetadataRetryInterval(std::chrono::hours(1));
    {
        const HeaderLock locked(m_fake.dataDir() / L"textures/square2.dds");
        ASSERT_TRUE(locked.isLocked());
        EXPECT_FALSE(m_textures.getDDSMetadata(L"textures\\square2.dds", meta));
    }
    ASSERT_EQ(observer.readFailures.size(), 1U);
    EXPECT_EQ(observer.readFailures[0], L"textures\\square2.dds");
    EXPECT_FALSE(m_textures.getDDSMetadata(L"textures\\square2.dds", meta));
    EXPECT_EQ(observer.readFailures.size(), 2U);
    m_textures.setDDSMetadataRetryInterval(std::chrono::seconds(0));
    ASSERT_TRUE(m_textures.getDDSMetadata(L"textures\\square2.dds", meta));
    EXPECT_EQ(meta.width, 32U);
    EXPECT_EQ(observer.readFailures.size(), 2U);

    // Cached from now on, like every texture that was read.
    std::filesystem::remove(m_fake.dataDir() / L"textures/square2.dds");
    ASSERT_TRUE(m_textures.getDDSMetadata(L"textures\\square2.dds", meta));
    EXPECT_EQ(meta.width, 32U);

    // An archived file whose reader says it could not be read this time is a read failure too, remembered the same
    // way.
    m_textures.setDDSMetadataRetryInterval(std::chrono::hours(1));
    m_pgd->setFileReader([](const std::filesystem::path& relPath) -> std::vector<std::byte> {
        throw BethesdaDirectory::ReadFailure("The engine cannot read " + TestUtil::pathToUTF8(relPath));
    });
    EXPECT_FALSE(m_textures.getDDSMetadata(L"textures\\archived.dds", meta));
    ASSERT_EQ(observer.readFailures.size(), 3U);
    EXPECT_EQ(observer.readFailures[2], L"textures\\archived.dds");
    m_pgd->setFileReader(BethesdaDirectory::FileReader());
    EXPECT_FALSE(m_textures.getDDSMetadata(L"textures\\archived.dds", meta));
    EXPECT_EQ(observer.readFailures.size(), 4U);

    m_textures.setDDSMetadataRetryInterval(std::chrono::seconds(0));
    ASSERT_TRUE(m_textures.getDDSMetadata(L"textures\\archived.dds", meta));
    EXPECT_EQ(meta.width, 16U);
    EXPECT_EQ(observer.readFailures.size(), 4U);

    // A reader that cannot read the file at all is a failure like a file that is no DDS: remembered, not reported.
    m_pgd->setFileReader([](const std::filesystem::path& relPath) -> std::vector<std::byte> {
        throw std::runtime_error("The engine cannot resolve " + TestUtil::pathToUTF8(relPath));
    });
    EXPECT_FALSE(m_textures.getDDSMetadata(L"textures\\archived_bad.dds", meta));
    EXPECT_EQ(observer.readFailures.size(), 4U);
    m_pgd->setFileReader(BethesdaDirectory::FileReader());

    // The aspect ratio check reports through the same lookup.
    m_textures.setDDSMetadataRetryInterval(std::chrono::hours(1));
    {
        const HeaderLock locked(m_fake.dataDir() / L"textures/wide2.dds");
        ASSERT_TRUE(locked.isLocked());
        EXPECT_FALSE(m_textures.checkIfAspectRatioMatches(L"textures\\wide.dds", L"textures\\wide2.dds"));
    }
    ASSERT_EQ(observer.readFailures.size(), 5U);
    EXPECT_EQ(observer.readFailures[4], L"textures\\wide2.dds");
}

TEST_F(PGTexturesTest,
       SeededMetadataIsUsedWithoutReadingAndNeverOverwrites)
{
    DirectX::TexMetadata seeded { };
    seeded.width = 1024;
    seeded.height = 512;
    seeded.format = DXGI_FORMAT_BC3_UNORM;
    m_textures.seedDDSMetadata(L"textures\\seeded.dds", seeded); // no such file

    DirectX::TexMetadata meta { };
    ASSERT_TRUE(m_textures.getDDSMetadata(L"textures\\seeded.dds", meta));
    EXPECT_EQ(meta.width, 1024U);
    EXPECT_EQ(meta.format, DXGI_FORMAT_BC3_UNORM);

    // An entry that exists is kept.
    ASSERT_TRUE(m_textures.getDDSMetadata(L"textures\\square.dds", meta));
    m_textures.seedDDSMetadata(L"textures\\square.dds", seeded);
    ASSERT_TRUE(m_textures.getDDSMetadata(L"textures\\square.dds", meta));
    EXPECT_EQ(meta.width, 64U);
}

TEST_F(PGTexturesTest,
       CheckIfAspectRatioMatchesComparesHeaders)
{
    EXPECT_TRUE(m_textures.checkIfAspectRatioMatches(L"textures\\square.dds", L"textures\\square2.dds"));
    EXPECT_TRUE(m_textures.checkIfAspectRatioMatches(L"textures\\wide.dds", L"textures\\wide2.dds"));
    EXPECT_TRUE(m_textures.checkIfAspectRatioMatches(L"textures\\archived.dds", L"textures\\wide.dds"));
    EXPECT_FALSE(m_textures.checkIfAspectRatioMatches(L"textures\\wide.dds", L"textures\\tall.dds"));
    EXPECT_FALSE(m_textures.checkIfAspectRatioMatches(L"textures\\square.dds", L"textures\\wide.dds"));

    EXPECT_FALSE(m_textures.checkIfAspectRatioMatches(L"textures\\square.dds", L"textures\\missing.dds"));
    EXPECT_TRUE(TestLog::contains(spdlog::level::err, "Unable to process texture: textures\\missing.dds"));
    EXPECT_FALSE(m_textures.checkIfAspectRatioMatches(L"textures\\bad.dds", L"textures\\square.dds"));
    EXPECT_TRUE(TestLog::contains(spdlog::level::err, "Unable to process texture: textures\\bad.dds"));
}

TEST_F(PGTexturesTest,
       ScanMaskFindsTheChannelsInUse)
{
    // Red in the left half, green in the top half, blue too faint to count, opaque in the left quarter.
    const auto image = TestUtil::DDSBuilder::rgbaImage(16, 16, [](size_t x, size_t y) {
        return RGBA {
            .r = static_cast<uint8_t>(x < 8 ? 200 : 0),
            .g = static_cast<uint8_t>(y < 8 ? 10 : 0),
            .b = 3,
            .a = static_cast<uint8_t>(x < 4 ? 255 : 0),
        };
    });

    bool isMostlyOpaque = true;
    std::array<bool, 3> hasValue { };
    ASSERT_TRUE(PGTextures::scanMask(image, isMostlyOpaque, hasValue));
    EXPECT_FALSE(isMostlyOpaque);
    EXPECT_EQ(hasValue, (std::array { true, true, false }));

    // Textures that are not powers of two are not scanned.
    const auto odd = TestUtil::DDSBuilder::rgbaImage(48, 48);
    EXPECT_FALSE(PGTextures::scanMask(odd, isMostlyOpaque, hasValue));
}

TEST_F(PGTexturesTest,
       ScanMaskReadsOnUntilTheAnswerIsCertain)
{
    bool isMostlyOpaque = true;
    std::array<bool, 3> hasValue { };

    // Transparent, with blue only in the last row.
    const auto lateBlue = TestUtil::DDSBuilder::rgbaImage(256, 256, [](size_t, size_t y) {
        return RGBA { .r = 200, .g = 200, .b = static_cast<uint8_t>(y == 255 ? 200 : 0), .a = 0 };
    });
    ASSERT_TRUE(PGTextures::scanMask(lateBlue, isMostlyOpaque, hasValue));
    EXPECT_FALSE(isMostlyOpaque);
    EXPECT_EQ(hasValue, (std::array { true, true, true }));

    // Exactly half opaque, then one pixel more, in the last row.
    for (const bool isOver : { false, true }) {
        const auto mask = TestUtil::DDSBuilder::rgbaImage(256, 256, [isOver](size_t x, size_t y) {
            const bool isOpaque = y < 128 || (isOver && y == 255 && x == 255);
            return RGBA { .r = 200, .g = 200, .b = 200, .a = static_cast<uint8_t>(isOpaque ? 255 : 0) };
        });
        ASSERT_TRUE(PGTextures::scanMask(mask, isMostlyOpaque, hasValue));
        EXPECT_EQ(isMostlyOpaque, isOver);
    }
}

TEST_F(PGTexturesTest,
       ScanMaskReadsBC7)
{
    bool isMostlyOpaque = false;
    std::array<bool, 3> hasValue { };

    const auto opaque = TestUtil::DDSBuilder::compress(
        TestUtil::DDSBuilder::rgbaImage(
            8,
            8,
            [](size_t x, size_t y) {
                return RGBA { .r = static_cast<uint8_t>(x * 30), .g = static_cast<uint8_t>(y * 30), .b = 90, .a = 255 };
            }),
        DXGI_FORMAT_BC7_UNORM);
    ASSERT_TRUE(PGTextures::scanMask(opaque, isMostlyOpaque, hasValue));
    EXPECT_TRUE(isMostlyOpaque);

    const auto transparent = TestUtil::DDSBuilder::compress(
        TestUtil::DDSBuilder::rgbaImage(
            8, 8, [](size_t, size_t) { return RGBA { .r = 200, .g = 0, .b = 200, .a = 0 }; }),
        DXGI_FORMAT_BC7_UNORM);
    ASSERT_TRUE(PGTextures::scanMask(transparent, isMostlyOpaque, hasValue));
    EXPECT_FALSE(isMostlyOpaque);
    EXPECT_EQ(hasValue, (std::array { true, false, true }));
}

TEST_F(PGTexturesTest,
       CheckIfCmClassifiesEnvironmentMasks)
{
    // Opaque alpha everywhere: a plain environment mask.
    TestUtil::DDSBuilder::writeDDS(
        m_fake.dataDir() / L"textures/opaque_m.dds", 16, 16, RGBA { .r = 200, .g = 200, .b = 200, .a = 255 });
    // No alpha channel at all.
    TestUtil::DDSBuilder::writeDDS(
        m_fake.dataDir() / L"textures/bc1_m.dds",
        TestUtil::DDSBuilder::compress(TestUtil::DDSBuilder::rgbaImage(16, 16), DXGI_FORMAT_BC1_UNORM));
    // Transparent, with only the red and blue channels in use.
    TestUtil::DDSBuilder::writeDDS(
        m_fake.dataDir() / L"textures/cm_rb_m.dds", 16, 16, RGBA { .r = 255, .g = 0, .b = 100, .a = 0 });
    // Transparent with every channel empty.
    TestUtil::DDSBuilder::writeDDS(
        m_fake.dataDir() / L"textures/cm_empty_m.dds", 16, 16, RGBA { .r = 0, .g = 0, .b = 0, .a = 0 });
    // Exactly half the pixels opaque is still a complex material texture, more than half is not.
    TestUtil::DDSBuilder::writeDDS(m_fake.dataDir() / L"textures/cm_half_m.dds", 16, 16, [](size_t x, size_t) {
        return RGBA { .r = 0, .g = 50, .b = 0, .a = static_cast<uint8_t>(x < 8 ? 255 : 0) };
    });
    TestUtil::DDSBuilder::writeDDS(m_fake.dataDir() / L"textures/cm_most_m.dds", 16, 16, [](size_t x, size_t) {
        return RGBA { .r = 0, .g = 50, .b = 0, .a = static_cast<uint8_t>(x < 9 ? 255 : 0) };
    });
    m_pgd->populateFileMap(true, false);

    const auto classify = [this](const std::wstring& path, bool& isCM, bool& envMask, bool& gloss, bool& metal) {
        isCM = false;
        envMask = false;
        gloss = false;
        metal = false;
        return m_textures.checkIfCM(path, isCM, envMask, gloss, metal);
    };

    bool isCM = false;
    bool envMask = false;
    bool gloss = false;
    bool metal = false;

    EXPECT_TRUE(classify(L"textures\\opaque_m.dds", isCM, envMask, gloss, metal));
    EXPECT_FALSE(isCM);

    EXPECT_TRUE(classify(L"textures\\bc1_m.dds", isCM, envMask, gloss, metal));
    EXPECT_FALSE(isCM);

    EXPECT_TRUE(classify(L"textures\\cm_rb_m.dds", isCM, envMask, gloss, metal));
    EXPECT_TRUE(isCM);
    EXPECT_TRUE(envMask);
    EXPECT_FALSE(gloss);
    EXPECT_TRUE(metal);

    EXPECT_TRUE(classify(L"textures\\cm_empty_m.dds", isCM, envMask, gloss, metal));
    EXPECT_TRUE(isCM);
    EXPECT_FALSE(envMask);
    EXPECT_FALSE(gloss);
    EXPECT_FALSE(metal);

    EXPECT_TRUE(classify(L"textures\\cm_half_m.dds", isCM, envMask, gloss, metal));
    EXPECT_TRUE(isCM);
    EXPECT_TRUE(gloss);

    EXPECT_TRUE(classify(L"textures\\cm_most_m.dds", isCM, envMask, gloss, metal));
    EXPECT_FALSE(isCM);

    EXPECT_FALSE(classify(L"textures\\missing.dds", isCM, envMask, gloss, metal));
    EXPECT_FALSE(isCM);
    EXPECT_FALSE(classify(L"textures\\bad.dds", isCM, envMask, gloss, metal));
    EXPECT_FALSE(isCM);
}

PGTextures::TextureKernel identityKernel()
{
    return { .scale = 1,
             .run = [](std::span<const DirectX::XMFLOAT4A* const> inRows, std::span<DirectX::XMFLOAT4A> outRow) {
                 std::copy_n(inRows[0], outRow.size(), outRow.begin());
             } };
}

PGTextures::TextureKernel halfKernel()
{
    return { .scale = 1,
             .run = [](std::span<const DirectX::XMFLOAT4A* const> inRows, std::span<DirectX::XMFLOAT4A> outRow) {
                 for (size_t x = 0; x < outRow.size(); ++x)
                     DirectX::XMStoreFloat4A(&outRow[x],
                                             DirectX::XMVectorScale(DirectX::XMLoadFloat4A(&inRows[0][x]), 0.5F));
             } };
}

PGTextures::TextureKernel blockAverageKernel()
{
    return { .scale = 2,
             .run = [](std::span<const DirectX::XMFLOAT4A* const> inRows, std::span<DirectX::XMFLOAT4A> outRow) {
                 for (size_t x = 0; x < outRow.size(); ++x) {
                     const auto& a = inRows[0][2 * x];
                     const auto& b = inRows[0][(2 * x) + 1];
                     const auto& c = inRows[1][2 * x];
                     const auto& d = inRows[1][(2 * x) + 1];
                     outRow[x] = { (a.x + b.x + c.x + d.x) / 4,
                                   (a.y + b.y + c.y + d.y) / 4,
                                   (a.z + b.z + c.z + d.z) / 4,
                                   (a.w + b.w + c.w + d.w) / 4 };
                 }
             } };
}

TEST(PGTexturesStaticTest,
     TransformTextureRunsAKernelAndBuildsMips)
{
    const auto input = TestUtil::DDSBuilder::rgbaImage(32, 32, RGBA { .r = 200, .g = 100, .b = 50, .a = 255 });
    DirectX::ScratchImage output;
    ASSERT_TRUE(PGTextures::transformTexture(input, output, halfKernel(), DXGI_FORMAT_R8G8B8A8_UNORM));
    const auto meta = output.GetMetadata();
    EXPECT_EQ(meta.width, 32U);
    EXPECT_EQ(meta.height, 32U);
    EXPECT_EQ(meta.format, DXGI_FORMAT_R8G8B8A8_UNORM);
    EXPECT_EQ(meta.mipLevels, 6U); // 32, 16, 8, 4, 2, 1

    const std::span<const uint8_t> pixels(output.GetImage(0, 0, 0)->pixels, output.GetImage(0, 0, 0)->slicePitch);
    EXPECT_EQ(pixels[0], 100);
    EXPECT_EQ(pixels[1], 50);
    EXPECT_EQ(pixels[2], 25);
    EXPECT_NEAR(pixels[3], 128, 1);

    // The last mip is the average of a uniform image, so it has the same color.
    const std::span<const uint8_t> lastMip(output.GetImage(meta.mipLevels - 1, 0, 0)->pixels,
                                           output.GetImage(meta.mipLevels - 1, 0, 0)->slicePitch);
    EXPECT_EQ(lastMip[0], 100);
}

TEST(PGTexturesStaticTest,
     TransformTextureKeepsEveryPixelAcrossStrips)
{
    // Taller than one strip of rows, and every pixel different from its neighbors.
    const auto input = TestUtil::DDSBuilder::rgbaImage(64, 128, [](size_t x, size_t y) {
        return RGBA { .r = static_cast<uint8_t>(x * 4),
                      .g = static_cast<uint8_t>(y * 2),
                      .b = static_cast<uint8_t>((x + y) % 256),
                      .a = static_cast<uint8_t>(255 - y) };
    });
    DirectX::ScratchImage output;
    ASSERT_TRUE(PGTextures::transformTexture(input, output, identityKernel(), DXGI_FORMAT_R8G8B8A8_UNORM));

    const auto* in = input.GetImage(0, 0, 0);
    const auto* out = output.GetImage(0, 0, 0);
    ASSERT_EQ(out->slicePitch, in->slicePitch);
    EXPECT_EQ(std::memcmp(out->pixels, in->pixels, in->slicePitch), 0);
}

TEST(PGTexturesStaticTest,
     TransformTextureReadsTexturesAsTheGPUWould)
{
    DirectX::ScratchImage output;

    // sRGB values are linearized: 188 is about half the linear intensity.
    auto srgb = TestUtil::DDSBuilder::rgbaImage(8, 8, RGBA { .r = 188, .g = 188, .b = 188, .a = 188 });
    ASSERT_TRUE(srgb.OverrideFormat(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB));
    ASSERT_TRUE(PGTextures::transformTexture(srgb, output, identityKernel(), DXGI_FORMAT_R32G32B32A32_FLOAT));
    const auto* linear = reinterpret_cast<const float*>(output.GetImage(0, 0, 0)->pixels);
    EXPECT_NEAR(linear[0], 0.503F, 0.002F);
    EXPECT_NEAR(linear[3], 188.0F / 255.0F, 0.0001F); // alpha is never sRGB

    // Block compressed textures are decoded, here across more than one strip.
    const auto bc3 = TestUtil::DDSBuilder::compress(
        TestUtil::DDSBuilder::rgbaImage(64, 64, RGBA { .r = 255, .g = 0, .b = 0, .a = 255 }), DXGI_FORMAT_BC3_UNORM);
    ASSERT_TRUE(PGTextures::transformTexture(bc3, output, identityKernel(), DXGI_FORMAT_R8G8B8A8_UNORM));
    const auto* lastRow = output.GetImage(0, 0, 0)->pixels + (63 * output.GetImage(0, 0, 0)->rowPitch);
    EXPECT_EQ(lastRow[0], 255);
    EXPECT_EQ(lastRow[1], 0);
    EXPECT_EQ(lastRow[3], 255);
}

TEST(PGTexturesStaticTest,
     TransformTextureScalesAndConvertsTheOutput)
{
    const auto input = TestUtil::DDSBuilder::rgbaImage(32, 32, [](size_t x, size_t) {
        return RGBA { .r = static_cast<uint8_t>(x % 2 == 0 ? 255 : 0), .g = 0, .b = 0, .a = 255 };
    });
    DirectX::ScratchImage smaller;
    ASSERT_TRUE(PGTextures::transformTexture(input, smaller, blockAverageKernel(), DXGI_FORMAT_R32G32B32A32_FLOAT));
    EXPECT_EQ(smaller.GetMetadata().width, 16U);
    EXPECT_EQ(smaller.GetMetadata().height, 16U);
    EXPECT_EQ(smaller.GetMetadata().format, DXGI_FORMAT_R32G32B32A32_FLOAT);
    EXPECT_EQ(smaller.GetMetadata().mipLevels, 5U);
    EXPECT_FLOAT_EQ(reinterpret_cast<const float*>(smaller.GetImage(0, 0, 0)->pixels)[0], 0.5F);

    DirectX::ScratchImage half;
    ASSERT_TRUE(PGTextures::transformTexture(input, half, identityKernel(), DXGI_FORMAT_R16G16B16A16_FLOAT));
    EXPECT_EQ(half.GetMetadata().format, DXGI_FORMAT_R16G16B16A16_FLOAT);
    EXPECT_EQ(half.GetMetadata().mipLevels, 6U);

    // A 2x2 input scaled by 2 is a single pixel without further mips.
    DirectX::ScratchImage single;
    ASSERT_TRUE(PGTextures::transformTexture(
        TestUtil::DDSBuilder::rgbaImage(2, 2), single, blockAverageKernel(), DXGI_FORMAT_R8G8B8A8_UNORM));
    EXPECT_EQ(single.GetMetadata().width, 1U);
    EXPECT_EQ(single.GetMetadata().mipLevels, 1U);
}

TEST(PGTexturesStaticTest,
     TransformTextureRejectsWhatTheGPUCouldNotTake)
{
    DirectX::ScratchImage none;

    // Not powers of two, empty, or nothing left after scaling.
    EXPECT_FALSE(PGTextures::transformTexture(
        TestUtil::DDSBuilder::rgbaImage(48, 32), none, identityKernel(), DXGI_FORMAT_R8G8B8A8_UNORM));
    EXPECT_FALSE(
        PGTextures::transformTexture(DirectX::ScratchImage(), none, identityKernel(), DXGI_FORMAT_R8G8B8A8_UNORM));
    EXPECT_FALSE(PGTextures::transformTexture(
        TestUtil::DDSBuilder::rgbaImage(1, 1), none, blockAverageKernel(), DXGI_FORMAT_R8G8B8A8_UNORM));

    // Arrays and cube maps.
    DirectX::ScratchImage array;
    ASSERT_TRUE(SUCCEEDED(array.Initialize2D(DXGI_FORMAT_R8G8B8A8_UNORM, 8, 8, 2, 1)));
    EXPECT_FALSE(PGTextures::transformTexture(array, none, identityKernel(), DXGI_FORMAT_R8G8B8A8_UNORM));

    // Compressed or unknown output formats, and a kernel without a function.
    const auto input = TestUtil::DDSBuilder::rgbaImage(8, 8);
    EXPECT_FALSE(PGTextures::transformTexture(input, none, identityKernel(), DXGI_FORMAT_BC3_UNORM));
    EXPECT_FALSE(PGTextures::transformTexture(input, none, identityKernel(), DXGI_FORMAT_UNKNOWN));
    EXPECT_FALSE(PGTextures::transformTexture(input, none, PGTextures::TextureKernel(), DXGI_FORMAT_R8G8B8A8_UNORM));
}
}

TEST(PGTexturesStaticTest,
     TransformTextureReadsMissingChannelsAsDirect3DDoes)
{
    struct Case {
        DXGI_FORMAT format;
        DirectX::XMFLOAT4 expected;
    };
    constexpr float r = 200.0F / 255;
    constexpr float g = 100.0F / 255;
    constexpr float a = 128.0F / 255;
    const std::array cases {
        Case { .format = DXGI_FORMAT_R8_UNORM, .expected = { r, 0, 0, 1 } },
        Case { .format = DXGI_FORMAT_R16_UNORM, .expected = { r, 0, 0, 1 } },
        Case { .format = DXGI_FORMAT_R16_FLOAT, .expected = { r, 0, 0, 1 } },
        Case { .format = DXGI_FORMAT_R32_FLOAT, .expected = { r, 0, 0, 1 } },
        Case { .format = DXGI_FORMAT_BC4_UNORM, .expected = { r, 0, 0, 1 } },
        Case { .format = DXGI_FORMAT_R8G8_UNORM, .expected = { r, g, 0, 1 } },
        Case { .format = DXGI_FORMAT_R16G16_FLOAT, .expected = { r, g, 0, 1 } },
        Case { .format = DXGI_FORMAT_BC5_UNORM, .expected = { r, g, 0, 1 } },
        Case { .format = DXGI_FORMAT_A8_UNORM, .expected = { 0, 0, 0, a } },
    };
    const auto rgba = TestUtil::DDSBuilder::rgbaImage(4, 4, RGBA { .r = 200, .g = 100, .b = 50, .a = 128 });

    for (const auto& testCase : cases) {
        SCOPED_TRACE(testCase.format);
        DirectX::ScratchImage input;
        ASSERT_TRUE(
            SUCCEEDED(DirectX::IsCompressed(testCase.format)
                          ? DirectX::Compress(*rgba.GetImage(0, 0, 0),
                                              testCase.format,
                                              DirectX::TEX_COMPRESS_DEFAULT,
                                              DirectX::TEX_THRESHOLD_DEFAULT,
                                              input)
                          : DirectX::Convert(*rgba.GetImage(0, 0, 0),
                                             testCase.format,
                                             DirectX::TEX_FILTER_RGB_COPY_RED | DirectX::TEX_FILTER_FORCE_NON_WIC,
                                             DirectX::TEX_THRESHOLD_DEFAULT,
                                             input)));

        DirectX::ScratchImage output;
        ASSERT_TRUE(PGTextures::transformTexture(input, output, identityKernel(), DXGI_FORMAT_R32G32B32A32_FLOAT));
        const auto* pixel = reinterpret_cast<const DirectX::XMFLOAT4*>(output.GetImage(0, 0, 0)->pixels);
        constexpr float tolerance = 1.5F / 255;
        EXPECT_NEAR(pixel->x, testCase.expected.x, tolerance);
        EXPECT_NEAR(pixel->y, testCase.expected.y, tolerance);
        EXPECT_NEAR(pixel->z, testCase.expected.z, tolerance);
        EXPECT_NEAR(pixel->w, testCase.expected.w, tolerance);
    }
}
