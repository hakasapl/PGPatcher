#include "PGGlobals.hpp"

#include "PGDirectory.hpp"
#include "PGTextures.hpp"
#include "common/BethesdaGame.hpp"
#include "util/TaskQueue.hpp"
#include <stdexcept>

BethesdaGame* PGGlobals::s_bg = nullptr;
BethesdaGame* PGGlobals::bg()
{
    if (!isBGSet())
        throw std::runtime_error("BG is not set");
    return s_bg;
}
bool PGGlobals::isBGSet() { return s_bg != nullptr; }
void PGGlobals::setBG(BethesdaGame* bg) { s_bg = bg; }

PGDirectory* PGGlobals::s_pgd = nullptr;
PGDirectory* PGGlobals::pgd()
{
    if (!isPGDSet())
        throw std::runtime_error("PGD is not set");
    return s_pgd;
}
bool PGGlobals::isPGDSet() { return s_pgd != nullptr; }
void PGGlobals::setPGD(PGDirectory* pgd) { s_pgd = pgd; }

PGTextures* PGGlobals::s_pgTextures = nullptr;
PGTextures* PGGlobals::pgTextures()
{
    if (!isPGTexturesSet())
        throw std::runtime_error("PGTextures is not set");
    return s_pgTextures;
}
bool PGGlobals::isPGTexturesSet() { return s_pgTextures != nullptr; }
void PGGlobals::setPGTextures(PGTextures* pgTextures) { s_pgTextures = pgTextures; }

PGModManager* PGGlobals::s_pgmm = nullptr;
PGModManager* PGGlobals::pgmm()
{
    if (!isPGMMSet())
        throw std::runtime_error("PGMM is not set");
    return s_pgmm;
}
bool PGGlobals::isPGMMSet() { return s_pgmm != nullptr; }
void PGGlobals::setPGMM(PGModManager* pgmm) { s_pgmm = pgmm; }

TaskQueue& PGGlobals::fileSaver()
{
    static TaskQueue fileSaver;
    return fileSaver;
}
