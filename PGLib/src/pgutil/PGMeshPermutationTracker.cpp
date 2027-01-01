#include "pgutil/PGMeshPermutationTracker.hpp"

#include "PGGlobals.hpp"
#include "PGRunObserver.hpp"
#include "pgutil/PGMaterialState.hpp"
#include "pgutil/PGNIFUtil.hpp"
#include "pgutil/PGTypes.hpp"
#include "util/Logger.hpp"
#include "util/StringUtil.hpp"

#include "BasicTypes.hpp"
#include "Geometry.hpp"
#include "NifFile.hpp"
#include "Particles.hpp"
#include "Shaders.hpp"

#include <boost/algorithm/string/predicate.hpp>
#include <boost/crc.hpp>
#include <fmt/xchar.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <ios>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

/// @brief The box around the positions seen so far.
struct BoundsAccumulator {
    nifly::Vector3 min;
    nifly::Vector3 max;
    bool hasPositions = false;

    /// @brief Adds a position, a position with a coordinate that is not a finite number is skipped.
    void add(const nifly::Vector3& position)
    {
        if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z))
            return;

        if (!hasPositions) {
            min = position;
            max = position;
            hasPositions = true;
            return;
        }

        min.x = std::min(min.x, position.x);
        min.y = std::min(min.y, position.y);
        min.z = std::min(min.z, position.z);
        max.x = std::max(max.x, position.x);
        max.y = std::max(max.y, position.y);
        max.z = std::max(max.z, position.z);
    }
};

/// @brief The sphere centered on the middle of the box around the vertices, through the farthest one. Nothing when no
/// vertex has a position that is a number.
auto boxCenteredSphere(const std::vector<nifly::Vector3>& vertices) -> std::optional<nifly::BoundingSphere>
{
    BoundsAccumulator box;
    for (const auto& vertex : vertices)
        box.add(vertex);
    if (!box.hasPositions)
        return std::nullopt;

    const nifly::Vector3 center((box.min.x + box.max.x) / 2, (box.min.y + box.max.y) / 2, (box.min.z + box.max.z) / 2);
    float radius = 0;
    for (const auto& vertex : vertices)
        if (std::isfinite(vertex.x) && std::isfinite(vertex.y) && std::isfinite(vertex.z))
            radius = std::max(radius, center.DistanceTo(vertex));
    return nifly::BoundingSphere(center, radius);
}

/// @brief Gives a shape the bounding sphere of its vertices, unless the sphere it already has is a good one.
///
/// A sphere is kept when it holds every vertex and is not much larger than the vertices need: it works, and replacing
/// a working sphere by another one has made a wall disappear in game. Only a sphere that is missing, too small, not a
/// number or far too large is replaced.
///
/// The center of a sphere matters to the engine, not only its size: moving it from the middle of the shape to its edge
/// made that wall disappear even with a larger radius, while a slightly smaller radius around the original center
/// did not. A replacement is therefore centered on the middle of the box around the vertices, as most tools do, rather
/// than on the point nifly's fitting leaves it.
void recalculateBoundingSphere(nifly::NifFile& nif,
                               nifly::NiShape* shape)
{
    constexpr float tolerance = 1e-3F; // of the radius, for the rounding of the stored sphere
    constexpr float maxOversize = 1.25F; // how much larger than a tight sphere a kept sphere may be

    const auto current = shape->GetBounds();
    shape->UpdateBounds(); // a tight sphere, the size a kept one is compared to
    const auto tight = shape->GetBounds();

    const auto* vertices = nif.GetVertsForShape(shape);
    if (vertices == nullptr)
        return;

    const auto replacement = boxCenteredSphere(*vertices);
    if (!replacement)
        return;

    const bool isCurrentUsable = std::isfinite(current.center.x) && std::isfinite(current.center.y)
        && std::isfinite(current.center.z) && std::isfinite(current.radius) && current.radius > 0;
    const float limit = current.radius * (1.0F + tolerance);
    const bool holdsEveryVertex = isCurrentUsable && std::ranges::all_of(*vertices, [&](const nifly::Vector3& vertex) {
                                      return !std::isfinite(vertex.x) || !std::isfinite(vertex.y)
                                          || !std::isfinite(vertex.z) || current.center.DistanceTo(vertex) <= limit;
                                  });

    shape->SetBounds(holdsEveryVertex && current.radius <= tight.radius * maxOversize ? current : *replacement);
}

/// @brief Adds the vertices of every shape below a node, in model space. Each block is visited once.
void accumulateBounds(nifly::NifFile& nif,
                      nifly::NiNode& node,
                      const nifly::MatTransform& nodeToModel,
                      std::unordered_set<const nifly::NiObject*>& visited,
                      BoundsAccumulator& accumulator)
{
    for (auto* child : nif.GetChildren<nifly::NiAVObject>(&node)) {
        if (!visited.insert(child).second)
            continue;

        const auto childToModel = nodeToModel.ComposeTransforms(child->GetTransformToParent());
        if (auto* shape = dynamic_cast<nifly::NiShape*>(child)) {
            const auto* vertices = PGNIFUtil::hasVertexPositions(shape) ? nif.GetVertsForShape(shape) : nullptr;
            if (!vertices)
                continue;

            for (const auto& vertex : *vertices)
                accumulator.add(childToModel.ApplyTransform(vertex));
        } else if (auto* childNode = dynamic_cast<nifly::NiNode*>(child)) {
            accumulateBounds(nif, *childNode, childToModel, visited, accumulator);
        }
    }
}

/// @brief The CRC32 of a file's bytes, as the trackers record it for the original mesh.
unsigned long long crc32Of(const std::vector<std::byte>& bytes)
{
    boost::crc_32_type crc;
    crc.process_bytes(bytes.data(), bytes.size());
    return crc.checksum();
}

}

PGMeshPermutationTracker::PGMeshPermutationTracker(const std::filesystem::path& origMeshPath)
    : m_origMeshPath(origMeshPath)
{
    // Check if file exists.
    auto* pgd = PGGlobals::pgd();
    if (!pgd->isFile(origMeshPath))
        throw std::runtime_error("Original mesh path does not exist: " + origMeshPath.string());
}

PGMeshPermutationTracker::PGMeshPermutationTracker(std::filesystem::path origMeshPath,
                                                   const std::vector<std::byte>& nifBytes)
    : m_origMeshPath(std::move(origMeshPath))
    , m_origNifFile(PGNIFUtil::loadNIFFromBytes(nifBytes,
                                                false))
    , m_origShapeIndices(get3dIndicesSet(&m_origNifFile))
    , m_origCrc32(crc32Of(nifBytes))
{
}

void PGMeshPermutationTracker::load()
{
    // Load original NIF file.
    const std::vector<std::byte> nifFileData = PGGlobals::pgd()->file(m_origMeshPath);

    // Calculate original CRC32.
    boost::crc_32_type crcBeforeResult { };
    crcBeforeResult.process_bytes(nifFileData.data(), nifFileData.size());
    m_origCrc32 = crcBeforeResult.checksum();

    // Load original NIF.
    m_origNifFile = PGNIFUtil::loadNIFFromBytes(nifFileData, false);

    // Store original shape indices.
    m_origShapeIndices = get3dIndicesSet(&m_origNifFile);
}

void PGMeshPermutationTracker::load(const std::shared_ptr<nifly::NifFile>& origNifFile,
                                    const unsigned long long& origCrc32)
{
    if (!origNifFile)
        throw std::runtime_error("Original NIF file pointer is null");

    m_origNifFile = *origNifFile;
    m_origCrc32 = origCrc32;

    // Store original shape indices.
    m_origShapeIndices = get3dIndicesSet(&m_origNifFile);
}

nifly::NifFile* PGMeshPermutationTracker::stageMesh()
{
    // Clear any existing staged mesh.
    m_stagedMeshPtr = nullptr;

    // Copy original NIF to staged mesh.
    m_stagedMesh.CopyFrom(m_origNifFile);
    m_stagedMeshPtr = &m_stagedMesh;

    // Store original 3D indices for the staged mesh.
    m_stagedMeshOriginal3DIdx = get3dIndices(m_stagedMeshPtr);

    return m_stagedMeshPtr;
}

void PGMeshPermutationTracker::ignoreBaseMesh() { m_ignoreBaseMesh = true; }

std::optional<PGTypes::ObjectBounds> PGMeshPermutationTracker::originalObjectBounds()
{
    return computeObjectBounds(m_origNifFile);
}

auto PGMeshPermutationTracker::commitMesh(const FormKey& formKey,
                                          bool isWeighted,
                                          const std::unordered_map<unsigned,
                                                                   PGTypes::TextureSet>& altTexResults,
                                          const std::unordered_set<unsigned>& nonAltTexShapes,
                                          bool shouldCompareWithOriginal) -> CommitResult
{
    if (!m_stagedMeshPtr) {
        // No staged mesh to commit.
        throw std::runtime_error("No staged mesh to commit");
    }

    // Check if this form key already exists.
    if (m_processedFormKeys.contains(formKey)) {
        // Already exists.
        return CommitResult::AlreadyProcessed;
    }

    // Add to processed form keys.
    m_processedFormKeys.insert(formKey);

    // Build current->original 3D index map for the staged mesh so comparisons remain stable if
    // patchers deleted shapes and shifted current indices.
    const auto stagedCurrent3DIndices = get3dIndices(m_stagedMeshPtr);
    const auto stagedInverseIdxCorrectionsPatching
        = buildInverseIdxCorrections(stagedCurrent3DIndices, m_stagedMeshOriginal3DIdx);

    // Check if staged mesh is different from all existing output meshes.
    for (size_t outputIdx = 0; outputIdx < m_outputMeshes.size(); outputIdx++) {
        auto& outputMesh = m_outputMeshes.at(outputIdx);
        if (compareMesh(
                m_stagedMesh, outputMesh.second, nonAltTexShapes, false, false, &stagedInverseIdxCorrectionsPatching)) {
            // Mesh is identical to an existing output mesh, do not add.
            outputMesh.first.altTexResults.emplace_back(formKey, altTexResults);

            if (isWeighted && !m_weightProcessedOutputs.contains(outputIdx)) {
                // A weighted plugin use resolved to an output mesh that was created by a non-weighted use, so the
                // output still needs its _0/_1 counterpart validated.
                processWeightVariant(outputMesh.second, outputIdx);
                m_weightProcessedOutputs.insert(outputIdx);
            }

            // Clear staged mesh.
            m_stagedMeshPtr = nullptr;
            m_stagedMesh.Clear();

            // No need to continue.
            return CommitResult::MergedIntoOutput;
        }
    }

    if (shouldCompareWithOriginal && m_outputMeshes.empty()
        && compareMesh(m_stagedMesh, m_origNifFile, nonAltTexShapes)) {
        // Compare with base mesh to make sure we actually made changes.
        // If we are here there is a case where a record requires an unpatched base mesh. To avoid breaking this in the
        // future, we ignore base mesh which enforces that the base mesh is not patched.
        ignoreBaseMesh();
        m_stagedMeshPtr = nullptr;
        m_stagedMesh.Clear();

        return CommitResult::UnchangedFromOriginal;
    }

    if (isWeighted) {
        // Process weighted variant.
        processWeightVariant(m_stagedMesh, m_outputMeshes.size());
        m_weightProcessedOutputs.insert(m_outputMeshes.size());
    }

    // Add new mesh.
    nifly::NifFile newMesh;
    newMesh.CopyFrom(*m_stagedMeshPtr);

    const MeshResult meshResult = {
        .meshPath = { },
        .altTexResults = { { formKey, altTexResults } },
        .idxCorrections = { },
        .inverseIdxCorrectionsPatching = stagedInverseIdxCorrectionsPatching,
    };

    m_outputMeshes.emplace_back(meshResult, newMesh);

    // Clear staged mesh.
    m_stagedMeshPtr = nullptr;
    m_stagedMesh.Clear();
    m_stagedMeshOriginal3DIdx.clear();

    return CommitResult::Added;
}

auto PGMeshPermutationTracker::serializeMeshes(const bool& shouldUpdateBounds,
                                               const bool& shouldComputeObjectBounds) -> std::vector<SerializedOutput>
{
    std::vector<SerializedOutput> outputs;
    outputs.reserve(m_outputMeshes.size());

    // Loop through output meshes.
    for (size_t i = 0; i < m_outputMeshes.size(); i++) {
        size_t curIndex = i;
        if (m_ignoreBaseMesh)
            curIndex++;

        // Get mesh object.
        auto& meshResult = m_outputMeshes.at(i).first;
        auto& mesh = m_outputMeshes.at(i).second;

        // Find new shape indices.
        const auto blocks = get3dIndices(&mesh);
        mesh.PrettySortBlocks();
        const auto newBlocks = get3dIndices(&mesh);

        auto originalShapesFoundTracker = m_origShapeIndices;

        for (const auto& [nifObject, oldIndex3D] : blocks) {
            if (!newBlocks.contains(nifObject)) {
                throw std::runtime_error(
                    "Sorted blocks mesh does not contain an object that was in the unsorted version. "
                    "This should not happen.");
            }

            // Exists after patching, set new index 3d.
            const auto newIndex3D = newBlocks.at(nifObject);

            auto correctedOldIndex3D = oldIndex3D;
            if (meshResult.inverseIdxCorrectionsPatching.contains(oldIndex3D)) {
                correctedOldIndex3D = meshResult.inverseIdxCorrectionsPatching.at(oldIndex3D);
            } else {
                throw std::runtime_error("Staged mesh does not contain an object that was in the ephemeral mesh. "
                                         "This should not happen.");
            }

            if (originalShapesFoundTracker.contains(correctedOldIndex3D)) {
                originalShapesFoundTracker.erase(correctedOldIndex3D);
            } else {
                throw std::runtime_error("Staged mesh does not contain an object that was in the ephemeral mesh. "
                                         "This should not happen.");
            }

            meshResult.idxCorrections[correctedOldIndex3D] = newIndex3D;
        }

        for (const auto& missingShape : originalShapesFoundTracker)
            meshResult.idxCorrections[missingShape] = -1; // shape was removed

        // Get filename of mesh.
        meshResult.meshPath = meshPath(m_origMeshPath, curIndex);

        // Recompute the bounding sphere of every shape that has a bad one, like NifSkope's "Update Bounds" does for
        // all. Nothing after the patchers moves vertices, so doing it here once per output gives what doing it for
        // every staged copy would.
        if (shouldUpdateBounds) {
            for (auto* shape : mesh.GetShapes())
                if (PGNIFUtil::hasVertexPositions(shape) && !PGNIFUtil::isUntouchableShape(mesh, *shape))
                    recalculateBoundingSphere(mesh, shape);
        }

        // Compute the mesh's bounding box for a later OBND update, before the buffer below is written.
        if (shouldComputeObjectBounds)
            meshResult.objectBounds = computeObjectBounds(mesh);

        // Write to memory buffer.
        std::ostringstream buffer(std::ios::binary);
        if (mesh.Save(buffer, { .optimize = false, .sortBlocks = false })) {
            // A mesh that we were able to open but cannot save will cause issues in-game because it might have
            // partially saved.
            Logger::critical(L"Unable to save NIF file {}", meshResult.meshPath.wstring());
            return { };
        }

        SerializedOutput output { .result = meshResult, .bytes = buffer.str(), .blockKinds = blockTypeSignature(mesh) };
        boost::crc_32_type crc;
        crc.process_bytes(output.bytes.data(), output.bytes.size());
        output.crc32 = crc.checksum();
        outputs.push_back(std::move(output));
    }

    return outputs;
}

auto PGMeshPermutationTracker::saveMeshes(const bool& shouldUpdateBounds,
                                          const bool& shouldComputeObjectBounds)
    -> std::pair<std::vector<MeshResult>,
                 std::pair<unsigned long long,
                           unsigned long long>>
{
    auto* pgd = PGGlobals::pgd();

    // Nothing is written over an existing output.
    for (size_t i = 0; i < m_outputMeshes.size(); i++) {
        const auto meshFilename = pgd->generatedPath() / meshPath(m_origMeshPath, m_ignoreBaseMesh ? i + 1 : i);
        if (std::filesystem::exists(meshFilename))
            throw std::runtime_error("Output mesh file already exists: " + meshFilename.string());
    }

    const auto serialized = serializeMeshes(shouldUpdateBounds, shouldComputeObjectBounds);
    if (serialized.size() != m_outputMeshes.size()) {
        // The log names the mesh.
        throw std::runtime_error("Unable to serialize the output of mesh: "
                                 + StringUtil::utf16toUTF8(m_origMeshPath.wstring()));
    }

    std::vector<MeshResult> output;
    unsigned long long baseCrc32 = 0;

    for (size_t i = 0; i < serialized.size(); i++) {
        const auto& curOutput = serialized.at(i);
        const size_t curIndex = m_ignoreBaseMesh ? i + 1 : i;
        const auto meshFilename = pgd->generatedPath() / curOutput.result.meshPath;

        // Create directories if required.
        std::filesystem::create_directories(meshFilename.parent_path());

        if (!curIndex)
            baseCrc32 = curOutput.crc32;

        // Queue save to file saver.
        PGGlobals::fileSaver().queueTask([data = curOutput.bytes, meshFilename] {
            std::ofstream file(meshFilename, std::ios::binary);
            if (file.is_open()) {
                file.write(data.data(), static_cast<std::streamsize>(data.size()));
                file.close();
            }
        });

        if (!curIndex)
            Logger::debug("Saved patched base mesh");
        else
            Logger::debug("Saved patched duplicate mesh {}", std::to_string(curIndex));

        // Tell PGD that this is a generated file.
        pgd->addGeneratedFile(curOutput.result.meshPath);

        // Record the output for incremental runs.
        PGRunObserver::current().recordOutputFile(curOutput.result.meshPath, curOutput.bytes.size());

        output.push_back(curOutput.result);
    }

    if (m_ignoreBaseMesh)
        return { output, { m_origCrc32, 0 } };

    return { output, { m_origCrc32, baseCrc32 } };
}

auto PGMeshPermutationTracker::blockTypeSignature(const nifly::NifFile& mesh) -> std::vector<BlockKind>
{
    std::vector<BlockKind> kinds;
    for (auto* const block : comparableBlocks(&mesh))
        if (dynamic_cast<nifly::NiParticleSystem*>(block))
            kinds.push_back(BlockKind::ParticleSystem);
        else if (dynamic_cast<nifly::BSTriShape*>(block))
            kinds.push_back(BlockKind::TriShape);
        else
            kinds.push_back(BlockKind::Shape);

    return kinds;
}

std::vector<std::pair<std::filesystem::path,
                      std::wstring>>
PGMeshPermutationTracker::validateWeightedVariants()
{
    std::vector<std::pair<std::filesystem::path, std::wstring>> errors;

    const std::scoped_lock lock(s_otherWeightVariantsMutex);
    for (const auto& [key, nifFile] : s_otherWeightVariants) {
        // A mesh being used weighted in one place while its counterpart is never patched as weighted (not used
        // weighted in plugins, no changes needed, or file absent) is a valid state. Only error when the counterpart
        // was also patched as weighted, meaning the _0/_1 outputs actually diverged.
        const auto otherVariantPath = otherWeightVariant(key.first);
        if (!s_weightVariantProcessedPaths.contains(otherVariantPath.wstring())) {
            Logger::debug(L"Skipping weight variant check for '{}': counterpart '{}' was not patched as weighted",
                          key.first.wstring(),
                          otherVariantPath.wstring());
            continue;
        }

        const auto message
            = fmt::format(L"Weighted mesh variant for '{}' not created. Weight variants (_0 and _1) do not match.",
                          key.first.wstring());
        Logger::error(L"{}", message);
        errors.emplace_back(key.first, message);
    }
    s_otherWeightVariants.clear();
    s_weightVariantProcessedPaths.clear();

    return errors;
}

void PGMeshPermutationTracker::processWeightVariant(const nifly::NifFile& mesh,
                                                    const std::size_t dupIdx)
{
    // Check other weight variant cache.
    const std::scoped_lock lock(s_otherWeightVariantsMutex);
    s_weightVariantProcessedPaths.insert(m_origMeshPath.wstring());

    // Check if other variant exists.
    const auto otherVariantPath = otherWeightVariant(m_origMeshPath);
    if (s_otherWeightVariants.contains({ otherVariantPath, dupIdx })) {
        if (!compareMesh(mesh, s_otherWeightVariants[{ otherVariantPath, dupIdx }], { }, true, true)) {
            // Different from each other, post error.
            Logger::error(L"Weighted mesh variants '{}' and '{}' do not match.",
                          m_origMeshPath.wstring(),
                          otherVariantPath.wstring());
        }

        // Delete from cache to free memory.
        s_otherWeightVariants.erase({ otherVariantPath, dupIdx });
    } else {
        // Add to cache.
        s_otherWeightVariants[{ m_origMeshPath, dupIdx }] = nifly::NifFile();
        s_otherWeightVariants[{ m_origMeshPath, dupIdx }].CopyFrom(mesh);
    }
}

//
// Lighting shaders, texture sets and alpha properties are compared through PGMaterialState, which lists every field of
// the SSE mesh format. ANY changes in patchers that involve WRITING other properties (effect shaders, geometry) must be
// included in the equality operators below.
//

bool PGMeshPermutationTracker::compareMesh(const nifly::NifFile& meshA,
                                           const nifly::NifFile& meshB,
                                           const std::unordered_set<unsigned>& enforceCheckShapeTXSTA,
                                           bool compareAllTXST,
                                           bool checkOnlyWeighted,
                                           const std::unordered_map<int,
                                                                    int>* meshAInverseIdxCorrectionsPatching)
{
    // This should be compared before sorting blocks (sorting blocks should happen last).
    const auto blocksA = comparableBlocks(&meshA);
    const auto blocksB = comparableBlocks(&meshB);

    if (blocksA.size() != blocksB.size()) {
        // Different number of shapes.
        return false;
    }

    const size_t numBlocks = blocksA.size();
    for (size_t i = 0; i < numBlocks; i++) {
        // Check ifthis is a NiParticleSystem.
        const auto* const particleA = dynamic_cast<nifly::NiParticleSystem*>(blocksA.at(i));
        const auto* const particleB = dynamic_cast<nifly::NiParticleSystem*>(blocksB.at(i));
        if ((!particleA && particleB) || (particleA && !particleB))
            return false;

        auto* const shapeA = dynamic_cast<nifly::NiShape*>(blocksA.at(i));
        auto* const shapeB = dynamic_cast<nifly::NiShape*>(blocksB.at(i));
        if ((!shapeA && shapeB) || (shapeA && !shapeB))
            return false;

        if (particleA && particleB) {
            if (checkOnlyWeighted) {
                // Skip non-weighted checks.
                continue;
            }

            if ((particleA->shaderPropertyRef.IsEmpty() && !particleB->shaderPropertyRef.IsEmpty())
                || (!particleA->shaderPropertyRef.IsEmpty() && particleB->shaderPropertyRef.IsEmpty())) {
                // One has a shader property, the other doesn't.
                return false;
            }
            if (particleA->shaderPropertyRef.IsEmpty() && particleB->shaderPropertyRef.IsEmpty()) {
                // Both don't have a shader property, continue.
                continue;
            }

            // Both are particle systems, get effect shader property if it exists.
            auto* const shaderPropA = meshA.GetHeader().GetBlock(particleA->shaderPropertyRef);
            auto* const shaderPropB = meshB.GetHeader().GetBlock(particleB->shaderPropertyRef);

            const auto* const lightingShaderA = dynamic_cast<nifly::BSLightingShaderProperty*>(shaderPropA);
            const auto* const lightingShaderB = dynamic_cast<nifly::BSLightingShaderProperty*>(shaderPropB);
            if ((!lightingShaderA && lightingShaderB) || (lightingShaderA && !lightingShaderB)) {
                // One is an effect shader, the other is not (block mismatch).
                return false;
            }
            // Compare bslightingshader helper.
            if ((lightingShaderA && lightingShaderB)
                && (!compareBSLightingShaderProperty(meshA, *lightingShaderA, meshB, *lightingShaderB))) {
                return false;
            }

            const auto* const effectShaderA = dynamic_cast<nifly::BSEffectShaderProperty*>(shaderPropA);
            const auto* const effectShaderB = dynamic_cast<nifly::BSEffectShaderProperty*>(shaderPropB);
            if ((!effectShaderA && effectShaderB) || (effectShaderA && !effectShaderB)) {
                // One is an effect shader, the other is not (block mismatch).
                return false;
            }
            // Compare bseffectshader helper.
            if ((effectShaderA && effectShaderB) && (!compareBSEffectShaderProperty(*effectShaderA, *effectShaderB)))
                return false;

            const auto* const shaderA = dynamic_cast<nifly::BSShaderProperty*>(shaderPropA);
            const auto* const shaderB = dynamic_cast<nifly::BSShaderProperty*>(shaderPropB);
            if ((!shaderA && shaderB) || (shaderA && !shaderB)) {
                // One is a shader, the other is not (block mismatch).
                return false;
            }
            // Compare nishader helper.
            if ((shaderA && shaderB) && (!compareBSShaderProperty(*shaderA, *shaderB)))
                return false;

        } else if (shapeA && shapeB) {
            // BSTriShape.
            const auto* const bstrishapeA = dynamic_cast<nifly::BSTriShape*>(shapeA);
            const auto* const bstrishapeB = dynamic_cast<nifly::BSTriShape*>(shapeB);
            if ((!bstrishapeA && bstrishapeB) || (bstrishapeA && !bstrishapeB)) {
                // One is a trishape, the other is not (block mismatch).
                return false;
            }

            if (checkOnlyWeighted) {
                // Skip non-weighted checks.
                continue;
            }

            // Compare trishape helper.
            if ((bstrishapeA && bstrishapeB) && (!compareBSTriShape(*bstrishapeA, *bstrishapeB)))
                return false;

            // NiShape.
            // Compare nishape helper.
            if (!compareNiShape(*shapeA, *shapeB))
                return false;

            // NiAlphaProperty.
            if (!PGMaterialState::isAlphaPropertyEqual(meshA.GetAlphaProperty(shapeA), meshB.GetAlphaProperty(shapeB)))
                return false;

            // Get shader properties.
            auto* const shaderA = meshA.GetShader(shapeA);
            auto* const shaderB = meshB.GetShader(shapeB);

            // BSLightingShaderProperty.
            const auto* const bslightingA = dynamic_cast<nifly::BSLightingShaderProperty*>(shaderA);
            const auto* const bslightingB = dynamic_cast<nifly::BSLightingShaderProperty*>(shaderB);
            if ((!bslightingA && bslightingB) || (bslightingA && !bslightingB)) {
                // One is a lighting shader, the other is not (block mismatch).
                return false;
            }
            // Compare bslightingshader helper.
            if ((bslightingA && bslightingB)
                && (!compareBSLightingShaderProperty(meshA, *bslightingA, meshB, *bslightingB)))
                return false;

            // BSEffectShaderProperty.
            const auto* const bseffectA = dynamic_cast<nifly::BSEffectShaderProperty*>(shaderA);
            const auto* const bseffectB = dynamic_cast<nifly::BSEffectShaderProperty*>(shaderB);
            if ((!bseffectA && bseffectB) || (bseffectA && !bseffectB)) {
                // One is an effect shader, the other is not (block mismatch).
                return false;
            }
            // Compare bseffectshader helper.
            if ((bseffectA && bseffectB) && (!compareBSEffectShaderProperty(*bseffectA, *bseffectB)))
                return false;

            // NiShader.
            auto* const nishaderA = dynamic_cast<nifly::BSShaderProperty*>(shaderA);
            auto* const nishaderB = dynamic_cast<nifly::BSShaderProperty*>(shaderB);
            if ((!nishaderA && nishaderB) || (nishaderA && !nishaderB)) {
                // One is a shader, the other is not (block mismatch).
                return false;
            }
            // Compare nishader helper.
            if ((nishaderA && nishaderB) && (!compareBSShaderProperty(*nishaderA, *nishaderB)))
                return false;

            if (!nishaderA || !nishaderB)
                continue;

            // BSShaderTextureSet.
            auto* const texSetA = meshA.GetHeader().GetBlock(nishaderA->TextureSetRef());
            auto* const texSetB = meshB.GetHeader().GetBlock(nishaderB->TextureSetRef());
            auto* const bsshsTexSetA = dynamic_cast<nifly::BSShaderTextureSet*>(texSetA);
            auto* const bsshsTexSetB = dynamic_cast<nifly::BSShaderTextureSet*>(texSetB);
            if ((!bsshsTexSetA && bsshsTexSetB) || (bsshsTexSetA && !bsshsTexSetB)) {
                // One is a texture set, the other is not (block mismatch).
                return false;
            }

            // Resolve the original 3D index (before patch-time deletions/reordering) for stable
            // alternate-texture enforcement.
            auto enforceIdxA = static_cast<unsigned>(i);
            if (meshAInverseIdxCorrectionsPatching) {
                const auto foundA = meshAInverseIdxCorrectionsPatching->find(static_cast<int>(i));
                if (foundA != meshAInverseIdxCorrectionsPatching->end() && foundA->second >= 0)
                    enforceIdxA = static_cast<unsigned>(foundA->second);
            }

            const bool enforceTxstCheck = enforceCheckShapeTXSTA.contains(enforceIdxA);
            if (!enforceTxstCheck && !compareAllTXST)
                continue;

            // Compare bsshadertextureset helper.
            if ((bsshsTexSetA && bsshsTexSetB) && (!compareBSShaderTextureSet(*bsshsTexSetA, *bsshsTexSetB)))
                return false;
        }
    }

    return true;
}

bool PGMeshPermutationTracker::compareBSTriShape(const nifly::BSTriShape& shapeA,
                                                 const nifly::BSTriShape& shapeB)
{
    if (!shapeA.HasVertexColors() && !shapeB.HasVertexColors()) {
        // Nothing to check.
        return true;
    }

    if (shapeA.HasVertexColors() != shapeB.HasVertexColors()) {
        // Only one shape has vertex colors.
        return false;
    }

    const auto vertdataA = shapeA.vertData;
    const auto vertdataB = shapeB.vertData;
    if (vertdataA.size() != vertdataB.size())
        return false;

    const auto numVerts = vertdataA.size();

    for (size_t i = 0; i < numVerts; i++) {
        const auto& vertA = vertdataA.at(i);
        const auto& vertB = vertdataB.at(i);

        if (!std::ranges::equal(vertA.colorData, vertB.colorData))
            return false;
    }

    return true;
}

bool PGMeshPermutationTracker::compareNiShape(const nifly::NiShape& shapeA,
                                              const nifly::NiShape& shapeB)
{
    return shapeA.HasVertexColors() == shapeB.HasVertexColors();
}

bool PGMeshPermutationTracker::compareBSLightingShaderProperty(const nifly::NifFile& meshA,
                                                               const nifly::BSLightingShaderProperty& shaderA,
                                                               const nifly::NifFile& meshB,
                                                               const nifly::BSLightingShaderProperty& shaderB)
{
    return PGMaterialState::isShaderEqual(shaderA, shaderB)
        && PGMaterialState::isExtraDataEqual(meshA, shaderA, meshB, shaderB);
}

bool PGMeshPermutationTracker::compareBSEffectShaderProperty(const nifly::BSEffectShaderProperty& shaderA,
                                                             const nifly::BSEffectShaderProperty& shaderB)
{
    return shaderA.textureClampMode == shaderB.textureClampMode;
}

bool PGMeshPermutationTracker::compareBSShaderProperty(const nifly::BSShaderProperty& shaderA,
                                                       const nifly::BSShaderProperty& shaderB)
{
    if (shaderA.shaderType != shaderB.shaderType)
        return false;

    if (shaderA.shaderFlags1 != shaderB.shaderFlags1)
        return false;

    if (shaderA.shaderFlags2 != shaderB.shaderFlags2)
        return false;

    if (shaderA.environmentMapScale != shaderB.environmentMapScale)
        return false;

    if (shaderA.uvOffset.u != shaderB.uvOffset.u || shaderA.uvOffset.v != shaderB.uvOffset.v)
        return false;

    if (shaderA.uvScale.u != shaderB.uvScale.u || shaderA.uvScale.v != shaderB.uvScale.v)
        return false;

    return true;
}

bool PGMeshPermutationTracker::compareBSShaderTextureSet(nifly::BSShaderTextureSet& texSetA,
                                                         nifly::BSShaderTextureSet& texSetB)
{
    return PGMaterialState::isTextureSetEqual(texSetA, texSetB);
}

std::filesystem::path PGMeshPermutationTracker::meshPath(const std::filesystem::path& nifPath,
                                                         const size_t& index)
{
    if (!index)
        return nifPath;

    // Different from mesh which means duplicate is needed.
    std::filesystem::path newNIFPath;
    auto it = nifPath.begin();
    newNIFPath /= *it++ / "_pgpatcher_dups" / std::to_wstring(index);
    while (it != nifPath.end())
        newNIFPath /= *it++;

    return newNIFPath;
}

std::optional<PGTypes::ObjectBounds> PGMeshPermutationTracker::computeObjectBounds(nifly::NifFile& nif)
{
    constexpr auto int16Min = static_cast<float>(std::numeric_limits<int16_t>::min());
    constexpr auto int16Max = static_cast<float>(std::numeric_limits<int16_t>::max());

    auto* root = nif.GetRootNode();
    if (!root)
        return std::nullopt;

    // Walk down from the root, like the game places the shapes: only what hangs below the root counts, each block is
    // visited once so a mesh whose blocks list each other cannot loop, and the transforms compose from the top.
    BoundsAccumulator accumulator;
    std::unordered_set<const nifly::NiObject*> visited { root };
    accumulateBounds(nif, *root, root->GetTransformToParent(), visited, accumulator);

    if (!accumulator.hasPositions)
        return std::nullopt;

    // OBND stores each corner as a signed 16-bit integer. The Creation Kit truncates toward zero (verified against
    // vanilla records, e.g. -380.78 -> -380 and 313.70 -> 313), so do the same to match it. Clamp in the (extremely
    // unlikely) case a mesh exceeds the representable range.
    const auto toInt16 = [int16Min, int16Max](const float value) {
        return static_cast<int16_t>(std::clamp(std::trunc(value), int16Min, int16Max));
    };

    PGTypes::ObjectBounds bounds;
    bounds.min = { toInt16(accumulator.min.x), toInt16(accumulator.min.y), toInt16(accumulator.min.z) };
    bounds.max = { toInt16(accumulator.max.x), toInt16(accumulator.max.y), toInt16(accumulator.max.z) };
    return bounds;
}

std::vector<nifly::NiObject*> PGMeshPermutationTracker::comparableBlocks(const nifly::NifFile* nif)
{
    if (!nif)
        throw std::runtime_error("NIF is null");

    // Get 3d indices.
    const auto blocks = get3dIndices(nif);
    std::vector<std::pair<nifly::NiObject*, int>> out;
    out.reserve(blocks.size());
    for (const auto& [nifObject, idx] : blocks)
        out.emplace_back(nifObject, idx);

    // Sort by index3d.
    std::ranges::sort(out, [](const auto& a, const auto& b) { return a.second < b.second; });

    // Drop index3d.
    std::vector<nifly::NiObject*> outBlocks;
    outBlocks.reserve(out.size());
    for (const auto& [nifObject, idx] : out)
        outBlocks.push_back(nifObject);

    return outBlocks;
}

std::unordered_map<nifly::NiObject*,
                   int>
PGMeshPermutationTracker::get3dIndices(const nifly::NifFile* nif)
{
    if (!nif)
        throw std::runtime_error("NIF is null");

    std::vector<nifly::NiObject*> tree;
    nif->GetTree(tree);
    std::unordered_map<nifly::NiObject*, int> blocks;
    int oldIndex3D = 0;
    for (auto& obj : tree) {
        if (dynamic_cast<nifly::NiShape*>(obj)) {
            blocks[obj] = oldIndex3D++;
            continue;
        }

        // Other stuff that should increment oldIndex3D.
        if (dynamic_cast<nifly::NiParticleSystem*>(obj)) {
            // Particle system, increment index3d.
            blocks[obj] = oldIndex3D;
            oldIndex3D++;
        }
    }

    return blocks;
}

std::unordered_set<int> PGMeshPermutationTracker::get3dIndicesSet(const nifly::NifFile* nif)
{
    if (!nif)
        throw std::runtime_error("NIF is null");

    std::vector<nifly::NiObject*> tree;
    nif->GetTree(tree);
    std::unordered_set<int> blocks;
    int oldIndex3D = 0;
    for (auto& obj : tree) {
        if (dynamic_cast<nifly::NiShape*>(obj)) {
            blocks.insert(oldIndex3D++);
            continue;
        }

        // Other stuff that should increment oldIndex3D.
        if (dynamic_cast<nifly::NiParticleSystem*>(obj)) {
            // Particle system, increment index3d.
            blocks.insert(oldIndex3D);
            oldIndex3D++;
        }
    }

    return blocks;
}

std::unordered_map<int,
                   int>
PGMeshPermutationTracker::buildInverseIdxCorrections(const std::unordered_map<nifly::NiObject*,
                                                                              int>& current3DIndices,
                                                     const std::unordered_map<nifly::NiObject*,
                                                                              int>& original3DIndices)
{
    std::unordered_map<int, int> inverseIdxCorrections;
    for (const auto& [nifObject, oldIndex3D] : original3DIndices) {
        if (!current3DIndices.contains(nifObject))
            continue;

        const auto newIndex3D = current3DIndices.at(nifObject);
        inverseIdxCorrections[newIndex3D] = oldIndex3D;
    }

    return inverseIdxCorrections;
}

std::filesystem::path PGMeshPermutationTracker::otherWeightVariant(const std::filesystem::path& nifPath)
{
    // Convert m_origMeshPath to weight slider variant.
    std::filesystem::path weightVariant = nifPath;

    const static std::wstring oneWeightVariant = L"_1.nif";
    const static std::wstring zeroWeightVariant = L"_0.nif";

    const std::wstring nifPathStr = nifPath.wstring();
    if (nifPathStr.ends_with(oneWeightVariant))
        weightVariant = nifPathStr.substr(0, nifPathStr.size() - oneWeightVariant.size()) + zeroWeightVariant;
    else if (nifPathStr.ends_with(zeroWeightVariant))
        weightVariant = nifPathStr.substr(0, nifPathStr.size() - zeroWeightVariant.size()) + oneWeightVariant;

    return weightVariant;
}
