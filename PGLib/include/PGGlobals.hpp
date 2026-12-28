#pragma once

#include "PGDirectory.hpp"
#include "PGModManager.hpp"
#include "PGTextures.hpp"
#include "common/BethesdaGame.hpp"

#include <filesystem>
#include <unordered_set>

class TaskQueue;

/**
 * @brief Provides global singleton accessors for the core PGPatcher subsystem objects.
 *
 * Each subsystem (BethesdaGame, PGDirectory, PGTextures, PGModManager) is stored as a static
 * pointer and accessed via typed get/set/isSet methods. Throws std::runtime_error if a
 * getter is called before the corresponding pointer has been set.
 */
class PGGlobals {
private:
    static BethesdaGame* s_bg;
    static PGDirectory* s_pgd;
    static PGTextures* s_pgTextures;
    static PGModManager* s_pgmm;

public:
    /// @brief Top level folders of the data folder that PGDirectory maps (lower case).
    const static inline std::unordered_set<std::filesystem::path> s_foldersToMap
        = { "meshes", "textures", "pbrnifpatcher", "lightplacer", "calientetools" };

    /**
     * @brief Returns the global BethesdaGame instance.
     *
     * @return Pointer to the BethesdaGame object.
     * @throws std::runtime_error if the BethesdaGame has not been set.
     */
    static BethesdaGame* bg();

    /**
     * @brief Returns whether the global BethesdaGame pointer has been set.
     *
     * @return true if set, false otherwise.
     */
    static bool isBGSet();

    /**
     * @brief Sets the global BethesdaGame pointer.
     *
     * @param bg Pointer to the BethesdaGame instance to store.
     */
    static void setBG(BethesdaGame* bg);

    /**
     * @brief Returns the global PGDirectory instance.
     *
     * @return Pointer to the PGDirectory object.
     * @throws std::runtime_error if the PGDirectory has not been set.
     */
    static PGDirectory* pgd();

    /**
     * @brief Returns whether the global PGDirectory pointer has been set.
     *
     * @return true if set, false otherwise.
     */
    static bool isPGDSet();

    /**
     * @brief Sets the global PGDirectory pointer.
     *
     * @param pgd Pointer to the PGDirectory instance to store.
     */
    static void setPGD(PGDirectory* pgd);

    /**
     * @brief Returns the global PGTextures instance.
     *
     * @return Pointer to the PGTextures object.
     * @throws std::runtime_error if PGTextures has not been set.
     */
    static PGTextures* pgTextures();

    /**
     * @brief Returns whether the global PGTextures pointer has been set.
     *
     * @return true if set, false otherwise.
     */
    static bool isPGTexturesSet();

    /**
     * @brief Sets the global PGTextures pointer.
     *
     * @param pgTextures Pointer to the PGTextures instance to store.
     */
    static void setPGTextures(PGTextures* pgTextures);

    /**
     * @brief Returns the global PGModManager instance.
     *
     * @return Pointer to the PGModManager object.
     * @throws std::runtime_error if PGModManager has not been set.
     */
    static PGModManager* pgmm();

    /**
     * @brief Returns whether the global PGModManager pointer has been set.
     *
     * @return true if set, false otherwise.
     */
    static bool isPGMMSet();

    /**
     * @brief Sets the global PGModManager pointer.
     *
     * @param pgmm Pointer to the PGModManager instance to store.
     */
    static void setPGMM(PGModManager* pgmm);

    /**
     * @brief Returns the TaskQueue that writes output meshes on a background thread. Drain it with waitForCompletion()
     * before the output directory is read.
     *
     * @return Reference to the global file-saver TaskQueue.
     */
    static TaskQueue& fileSaver();
};
