#include "PCH.h"

#include "Menu.hpp"

#include "Editor.hpp"
#include "Environment.hpp"
#include "Icon.h"
#include "ImGuiText.hpp"
#include "Logging.hpp"
#include "PGDirectory.hpp"
#include "PGModManager.hpp"
#include "PGParams.hpp"
#include "PGPlugin.hpp"
#include "PGTranslation.hpp"
#include "RunningGif.h"
#include "Runtime.hpp"
#include "Settings.hpp"
#include "pgutil/PGEnums.hpp"
#include "util/Logger.hpp"
#include "util/StringUtil.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <d3d11.h>
#include <exception>
#include <filesystem>
#include <format>
#include <memory>
#include <objbase.h>
#include <optional>
#include <set>
#include <shared_mutex>
#include <shlobj.h>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>
#include <windows.h>

namespace PGLite {

namespace {

constexpr float referenceHeight = 1080;
/// @brief PGLite's section in SMF's Mod Control Panel, which holds the pages.
constexpr const char* sectionName = "PGLite";
/// @brief The drag and drop payload type of the mod list; the payload is the index of the row the drag started on.
constexpr const char* modPayloadType = "PGLITE_MOD";
/// @brief The most mods the ghost of a drag names; it counts the others.
constexpr std::size_t maxGhostRows = 10;
/// @brief How deep the mod list's autoscroll zones at its top and bottom edges are, in rows.
constexpr float autoscrollZoneRows = 2;
/// @brief How fast the mod list scrolls while a drag holds the cursor at its edge, in rows per second.
constexpr float autoscrollRowsPerSecond = 12;
/// @brief The depth, in zones from a zone's inner border, past which the scrolling stops speeding up.
constexpr float autoscrollMaxDepth = 4;

/// @brief Restore SMF's font when a PGLite callback returns, including on an early return.
class ScopedFont {
public:
    explicit ScopedFont(ImGui::ImFont* font)
        : m_didPush(font != nullptr)
    {
        if (font)
            ImGui::PushFont(font);
    }

    ~ScopedFont()
    {
        if (m_didPush)
            ImGui::PopFont();
    }

    ScopedFont(const ScopedFont&) = delete;
    ScopedFont& operator=(const ScopedFont&) = delete;
    ScopedFont(ScopedFont&&) = delete;
    ScopedFont& operator=(ScopedFont&&) = delete;

private:
    bool m_didPush;
};

ID3D11Device* rendererDevice()
{
    auto* const renderer = RE::BSGraphics::Renderer::GetSingleton();
    if (!renderer)
        return nullptr;
    return reinterpret_cast<ID3D11Device*>( // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
        renderer->GetRuntimeData().forwarder);
}

using ImGuiText::formatCount;
using ImGuiText::formatText;
using ImGuiText::textColored;
using ImGuiText::textDisabled;
using ImGuiText::textWrapped;
using ImGuiText::tr;
using ImGuiText::warningColor;

std::vector<std::string> toUTF8(const std::vector<std::wstring>& strings)
{
    std::vector<std::string> result;
    result.reserve(strings.size());
    for (const auto& str : strings)
        result.push_back(StringUtil::utf16toUTF8(str));
    return result;
}

std::vector<std::wstring> toUTF16(const std::vector<std::string>& strings)
{
    std::vector<std::wstring> result;
    result.reserve(strings.size());
    for (const auto& str : strings)
        if (!str.empty())
            result.push_back(StringUtil::utf8toUTF16(str));
    return result;
}

std::string shaderNames(const std::set<PGEnums::ShapeShader>& shaders)
{
    std::string names;
    for (const auto shader : shaders) {
        // The default shader says nothing about the mod; the offline dialog leaves it out of the column as well.
        if (shader == PGEnums::ShapeShader::None)
            continue;

        if (!names.empty())
            names += ", ";
        names += PGEnums::strFromShader(shader);
    }
    return names;
}

}

Menu::Menu(Runtime& runtime)
    : m_runtime(&runtime)
    , m_mainThread(std::this_thread::get_id())
    , m_editor(runtime)
{
}

bool Menu::install()
{
    if (GetMenuFrameworkModule() && SKSEMenuFramework::GetMenuFrameworkVersion() >= 3.4F)
        m_mainWindow = SKSEMenuFramework::GetMainWindow();
    if (!m_mainWindow) {
        Logger::warn("SKSE Menu Framework 3.4 or later is unavailable");
        return false;
    }

    m_editorWindow = SKSEMenuFramework::AddWindow([] {
        auto& menu = *Runtime::instance().menu();
        try {
            const ScopedFont font(menu.m_languageFont.fallback());
            if (!menu.canEdit() || !menu.m_editor.draw())
                menu.m_editorWindow->IsOpen = false;
        } catch (const std::exception& e) {
            menu.reportDrawError(e);
            menu.m_editorWindow->IsOpen = false;
        }
    });
    if (!m_editorWindow) {
        Logger::warn("SKSE Menu Framework could not register the PGLite editor");
        return false;
    }

    // SMF lists the pages in the order they are added. updatePageNames() translates their names once there is a font.
    SKSEMenuFramework::SetSection(sectionName);
    const auto addPage = [this](const char* key, SKSEMenuFramework::Model::RenderFunction render) {
        m_pages.push_back({ .key = key, .name = PGTranslation::trFallback(key) });
        SKSEMenuFramework::AddSectionItem(m_pages.back().name, render);
    };
    addPage("pglite.tabs.status",
            [] { Runtime::instance().menu()->drawPage("status", [](Menu& menu) { menu.drawStatus(); }); });
    addPage("pglite.tabs.patchers",
            [] { Runtime::instance().menu()->drawPage("patchers", [](Menu& menu) { menu.drawPatchers(); }); });
    addPage("conflictManager.title", [] {
        Runtime::instance().menu()->drawPage("conflictManager", [](Menu& menu) { menu.drawConflictManager(); });
    });
    addPage("launcher.processing.allowedRecordTypes",
            [] { Runtime::instance().menu()->drawPage("recordTypes", [](Menu& menu) { menu.drawRecordTypes(); }); });
    addPage("pglite.tabs.meshRules",
            [] { Runtime::instance().menu()->drawPage("meshRules", [](Menu& menu) { menu.drawMeshRules(); }); });
    addPage("launcher.processing.textureRules",
            [] { Runtime::instance().menu()->drawPage("textureRules", [](Menu& menu) { menu.drawTextureRules(); }); });
    addPage("pglite.tabs.messages",
            [] { Runtime::instance().menu()->drawPage("messages", [](Menu&) { drawMessages(); }); });
    addPage("settings.title",
            [] { Runtime::instance().menu()->drawPage("settings", [](Menu& menu) { menu.drawSettings(); }); });
    m_hud.reset(SKSEMenuFramework::AddHudElement([] {
        auto& menu = *Runtime::instance().menu();
        try {
            menu.drawHUD();
        } catch (const std::exception& e) {
            menu.reportDrawError(e);
        }
    }));
    Logger::info("Registered PGLite with SKSE Menu Framework");
    return true;
}

void Menu::loadImages()
{
    if (m_didLoadImages)
        return;
    auto* const device = rendererDevice();
    if (!device)
        return;

    m_didLoadImages = true;
    m_runningImage.load(std::data(EmbeddedImages::runningGif), EmbeddedImages::runningGifSize, *device);
    m_icon.loadIcon(std::data(EmbeddedImages::icon), EmbeddedImages::iconSize, *device);
}

bool Menu::canEdit() const
{
    if (std::this_thread::get_id() != m_mainThread || !m_runtime->isActive() || !m_runtime->isReady()
        || m_runtime->disableReason())
        return false;
    auto* const ui = RE::UI::GetSingleton();
    return ui != nullptr && !ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME);
}

void Menu::updatePageNames()
{
    // Newer than the oldest SMF supported here, and not in its header.
    using RenameFunction = bool (*)(const char* path, const char* newName);
    static const auto rename = GetMenuFrameworkFunction<RenameFunction>("RenameSection");
    if (!rename)
        return;

    auto* const font = ImGui::GetFont();
    const bool canShowNames = std::ranges::all_of(m_pages, [font](const Page& page) {
        return std::ranges::all_of(StringUtil::utf8toUTF16(tr(page.key)), [font](ImGui::ImWchar character) {
            return ImGui::ImFontManger::FindGlyphNoFallback(font, character) != nullptr;
        });
    });
    for (auto& page : m_pages) {
        auto name = canShowNames ? tr(page.key) : PGTranslation::trFallback(page.key);
        if (name != page.name && rename(std::format("{}/{}", sectionName, page.name).c_str(), name.c_str()))
            page.name = std::move(name);
    }
}

void Menu::reportDrawError(const std::exception& error)
{
    // The callbacks run every frame, and so may their error.
    if (m_drawError == error.what())
        return;

    m_drawError = error.what();
    Logger::error("The menu failed to draw: {}", m_drawError);
}

void Menu::drawHUD()
{
    updatePageNames();
    if (!m_runtime->isActive())
        return;

    m_uiScale = std::clamp(ImGui::GetIO()->DisplaySize.y / referenceHeight, 1.0F, 2.0F);
    loadImages();
    if (!m_runtime->isReady()) {
        drawLoadingMessage();
        return;
    }

    // SMF draws the HUD before its pages, including when the user has closed the menu. A click in the previous
    // frame has already presented the applying message. Never edit records on the loading-screen thread.
    if (!canEdit())
        return;
    if (m_pendingApply) {
        const bool isEnabled = *m_pendingApply;
        m_pendingApply.reset();
        try {
            apply(isEnabled);
        } catch (const std::exception& e) {
            Logger::error("Could not apply the settings: {}", e.what());
            m_applyMessage = tr("pglite.apply.failed");
        }
    } else if (m_isAwaitingReloads) {
        if (m_runtime->isReloadPending() && ++m_reloadWaitFrames >= Runtime::maxReloadWaitFrames)
            m_runtime->abandonPendingReloads();
        if (!m_runtime->isReloadPending())
            finishApply();
    }

    // An Apply may have ended after the menu closed; its message is not for the next time the menu opens.
    if (!m_mainWindow->IsOpen && !m_isAwaitingReloads) {
        m_isStateLoaded = false;
        m_applyMessage.clear();
    }
}

bool Menu::openEditor(Editor::Target target)
{
    if (!target.loadPath.empty())
        m_editor.open(std::move(target));
    else if (!m_editor.reopen())
        return false;
    m_editorWindow->IsOpen = true;

    // The editor takes the game's input, the console's key with it: a console left open behind it could not be closed
    // while the editor shows.
    auto* const ui = RE::UI::GetSingleton();
    auto* const messages = RE::UIMessageQueue::GetSingleton();
    if (ui && messages && ui->IsMenuOpen(RE::Console::MENU_NAME))
        messages->AddMessage(RE::Console::MENU_NAME, RE::UI_MESSAGE_TYPE::kHide, nullptr);
    return true;
}

void Menu::loadState()
{
    m_params = m_runtime->params();
    m_allowList = toUTF8(m_params.processing.allowList);
    m_blockList = toUTF8(m_params.processing.blockList);

    m_textureRules.clear();
    const auto typeNames = PGEnums::texTypesStr();
    for (const auto& [path, type] : m_params.processing.textureMaps) {
        const auto name = PGEnums::strFromTexType(type);
        const auto it = std::ranges::find(typeNames, name);
        m_textureRules.push_back({
            .path = StringUtil::utf16toUTF8(path),
            .typeIndex = it == typeNames.end() ? 0 : static_cast<int>(it - typeNames.begin()),
        });
    }

    m_mo2InstanceDir = StringUtil::utf16toUTF8(m_params.modManager.mo2InstanceDir.wstring());

    m_languages = PGTranslation::availableLanguages();
    m_language = PGTranslation::currentLanguage();

    // The mod list follows the applied settings (rebuildModList).
    m_mods.clear();
    m_modListSignature.clear();
    m_modListMessage.clear();
    m_instanceMessage.clear();
    m_isInstanceValid = false;

    m_isStateLoaded = true;
}

void Menu::rebuildModList()
{
    const auto type = m_params.modManager.type;
    const bool isMO2 = type == PGModManager::ModManagerType::ModOrganizer2;
    const auto signature = std::format(
        "{}|{}|{}", static_cast<int>(type), m_mo2InstanceDir, m_params.modManager.shouldUseMO2LooseFileOrder);
    if (signature == m_modListSignature)
        return;

    m_modListSignature = signature;
    m_mods.clear();
    m_selectionAnchor.reset();
    m_modListMessage.clear();
    m_instanceMessage.clear();
    m_isInstanceValid = false;

    // The location's validity as it is typed, with the checks and the messages of the offline launcher. A relative
    // path is the game folder's, as the runtime resolves it.
    if (isMO2) {
        std::filesystem::path dir = StringUtil::utf8toUTF16(m_mo2InstanceDir);
        if (!dir.empty() && dir.is_relative())
            dir = (Settings::gameFolder() / dir).lexically_normal();
        std::error_code ec;
        if (dir.empty()) {
            m_instanceMessage = tr("launcher.validation.mo2InstanceRequired");
        } else if (!std::filesystem::exists(dir, ec)) {
            m_instanceMessage = tr("launcher.validation.mo2InstanceMissing");
        } else if (!PGModManager::isValidMO2InstanceDir(dir)) {
            m_instanceMessage = tr("launcher.validation.mo2InstanceInvalid");
        } else {
            m_instanceMessage = tr("pglite.conflictManager.instanceValid");
            m_isInstanceValid = true;
        }
    }

    if (type == PGModManager::ModManagerType::None) {
        m_modListMessage = tr("pglite.conflictManager.noModManager");
        return;
    }

    // The list is the applied settings' alone: the environment's own mod manager, attributed by the mesh reading
    // pass and costing no walk of the mod folders. Edited settings have no list until they are applied, and applied
    // settings whose mod manager the environment could not read (a wrong location goes through Apply) have none
    // either, their mods being unattributed.
    const auto applied = m_runtime->params().modManager;
    const bool isApplied = type == applied.type
        && std::filesystem::path(StringUtil::utf8toUTF16(m_mo2InstanceDir)) == applied.mo2InstanceDir
        && m_params.modManager.shouldUseMO2LooseFileOrder == applied.shouldUseMO2LooseFileOrder;
    if (!isApplied) {
        m_modListMessage = tr("pglite.conflictManager.applyForList");
        return;
    }

    const auto* const environment = m_runtime->environment();
    if (!environment || !environment->modManager() || environment->modManager()->type() != type) {
        m_modListMessage = tr("pglite.conflictManager.notAttributed");
        return;
    }

    fillModRows(*environment->modManager());
}

void Menu::fillModRows(PGModManager& manager)
{
    // The mod that ships the package's cubemap gets the default shader from the meshes that use the cubemap; with
    // nothing else it is not a mod to order, as the offline program's output is not.
    const auto cubemapMod = manager.modByFile(std::filesystem::path(Environment::dynamicCubemapTexture));
    const std::set<PGEnums::ShapeShader> defaultShaderOnly { PGEnums::ShapeShader::None };
    for (const auto& mod : manager.modsByPriority()) {
        const std::shared_lock lock(mod->mutex);
        if (mod->shaders.empty() && !mod->hasMeshes)
            continue;
        if (mod == cubemapMod && !mod->hasMeshes && mod->shaders == defaultShaderOnly)
            continue;

        m_mods.push_back({
            .name = mod->name,
            .displayName = StringUtil::utf16toUTF8(mod->name),
            .shaders = shaderNames(mod->shaders),
            .isEnabled = mod->isEnabled,
            .areMeshesIgnored = mod->areMeshesIgnored,
        });
    }
}

void Menu::apply(bool isEnabled)
{
    // The file holds every parameter with its full lists, as the offline program writes it.
    PGParams params = m_params;
    params.processing.allowList = toUTF16(m_allowList);
    params.processing.blockList = toUTF16(m_blockList);
    params.processing.textureMaps.clear();
    const auto typeNames = PGEnums::texTypesStr();
    for (const auto& rule : m_textureRules) {
        if (rule.path.empty() || rule.typeIndex < 0 || std::cmp_greater_equal(rule.typeIndex, typeNames.size()))
            continue;

        params.processing.textureMaps.emplace_back(StringUtil::utf8toUTF16(rule.path),
                                                   PGEnums::texTypeFromStr(typeNames.at(rule.typeIndex)));
    }
    params.modManager.mo2InstanceDir = StringUtil::utf8toUTF16(m_mo2InstanceDir);

    // The rules as a read of the file spells them, so two spellings of one rule are refused as the duplicate the next
    // start would report, and a rule typed with forward slashes matches from this Apply on.
    params.normalizeRules();

    // What the offline launcher refuses, the menu refuses (empty entries are dropped here): the first problem is
    // shown, every one is logged, and nothing is written. Disabling PGLite is never refused, and the vanilla archive
    // list, which the menu cannot edit, only warns.
    if (isEnabled) {
        std::vector<std::string> messages;
        for (const auto& problem : params.validate()) {
            const auto message = PGTranslation::trFormat(problem.key, StringUtil::utf16toUTF8(problem.item));
            if (problem.key.starts_with("launcher.validation.vanillaBSAList")) {
                Logger::warn("settings.json: {}", message);
                continue;
            }

            Logger::error("The settings cannot be applied: {}", message);
            messages.push_back(message);
        }

        if (!messages.empty()) {
            m_applyMessage = messages.front();
            if (messages.size() > 1)
                m_applyMessage += formatCount(tr("pglite.apply.moreProblems"), messages.size() - 1);
            return;
        }
    }

    // The remaining paths (the instance folder) as the next session reads them from the file, where forward slashes
    // become backslashes.
    {
        nlohmann::json normalized;
        params.writeJSON(normalized);
        PGParams::replaceForwardSlashes(normalized);
        PGParams normalizedParams;
        normalizedParams.readJSON(normalized);
        params = normalizedParams;
    }

    const bool didLanguageChange = m_language != PGTranslation::currentLanguage();
    if (!Settings::writeParams(params) || !Settings::writeIsEnabled(isEnabled)
        || (didLanguageChange && !Settings::writeLanguage(m_language))) {
        m_applyMessage = tr("pglite.apply.settingsNotWritten");
        return;
    }

    if (didLanguageChange)
        PGTranslation::init(Settings::translationsFolder(), m_language);

    // The mod rules: the displayed mods as ordered and set here, every other mod as it was. A disabled mod keeps its
    // place with a priority of its own, as the offline program saves it. Without a list (the mod manager settings as
    // edited are not the applied ones) the rules stay as they are.
    const auto* const environment = m_runtime->environment();
    if (!m_mods.empty() && environment && environment->modManager()) {
        auto rules = environment->modManager()->json();
        auto priority = static_cast<int>(m_mods.size());
        for (const auto& row : m_mods) {
            auto& rule = rules[row.displayName];
            rule["priority"] = priority--;
            rule["enabled"] = row.isEnabled;
            rule["meshesignored"] = row.areMeshesIgnored;
        }

        if (!Settings::writeModRules(rules)) {
            m_applyMessage = tr("pglite.apply.modRulesNotWritten");
            return;
        }
    }

    m_applyMessage.clear();
    m_applyStart = std::chrono::steady_clock::now();
    m_isApplyEnabling = isEnabled;
    // The game pumps no window messages while it waits here; Windows would replace its window with a ghost that does
    // not respond after a few seconds.
    DisableProcessWindowsGhosting();
    m_runtime->prepareApply();
    m_didApplySucceed = m_runtime->apply(params, isEnabled);
    m_reloadWaitFrames = 0;
    m_isAwaitingReloads = m_runtime->isReloadPending();
    if (!m_isAwaitingReloads)
        finishApply();
}

void Menu::finishApply()
{
    m_isAwaitingReloads = false;
    const auto seconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - m_applyStart).count();
    if (!m_didApplySucceed) {
        m_applyMessage = tr("pglite.apply.failed");
    } else if (!m_isApplyEnabling) {
        // The Apply row says so for as long as PGLite is disabled.
        m_applyMessage.clear();
    } else {
        // The string carries a printf placeholder for the seconds, as every translated string does. When the Apply
        // found the loaded references whose meshes changed, those are reloaded; otherwise only the meshes loaded from
        // now on use the new settings.
        const auto text
            = tr(m_runtime->didCheckLoadedMeshes() ? "pglite.apply.appliedReloaded" : "pglite.apply.applied");
        m_applyMessage = formatText(text, seconds);
    }
    m_isStateLoaded = false;
}

void Menu::drawPage(const char* id,
                    void (*drawContent)(Menu&))
{
    try {
        drawPageFrame(id, drawContent);
    } catch (const std::exception& e) {
        reportDrawError(e);
    }
}

void Menu::drawPageFrame(const char* id,
                         void (*drawContent)(Menu&))
{
    const ScopedFont font(m_languageFont.fallback());
    if (const auto reason = m_runtime->disableReason()) {
        textWrapped(*reason);
        return;
    }
    if (!m_runtime->isActive()) {
        textWrapped(tr("pglite.status.waitingForData"));
        return;
    }
    if (!m_runtime->isReady()) {
        const auto* const stage = m_runtime->stage();
        textWrapped(formatText(tr("pglite.status.initializing"),
                               tr(stage ? stage : "pglite.status.initializingDefault").c_str()));
        return;
    }
    if (!canEdit()) {
        textWrapped(tr("pglite.apply.loading"));
        return;
    }
    if (!m_isStateLoaded)
        loadState();

    ImGui::PushID("PGLite");
    if (m_isAwaitingReloads) {
        const auto seconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - m_applyStart).count();
        const auto [done, total] = m_runtime->reloadProgress();
        textColored(warningColor, formatText(tr("pglite.status.reloading"), done, total, seconds));
    }
    ImGui::BeginDisabled(m_isAwaitingReloads);
    // The page fills the window above the Apply row, which every page shares.
    const auto applyRowHeight = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle()->ItemSpacing.y;
    if (ImGui::BeginChild(id, ImVec2(0, -applyRowHeight))) {
        const auto* const window = ImGui::GetCurrentWindowRead();
        try {
            drawContent(*this);
        } catch (const std::exception& e) {
            ImGuiText::recoverWindow(window);
            reportDrawError(e);
        }
    }
    ImGui::EndChild();
    drawApplyRow();
    ImGui::EndDisabled();
    ImGui::PopID();
    if (m_pendingApply)
        drawCornerPanel(tr("pglite.status.applyingShort"));
}

void Menu::drawApplyRow()
{
    ImGui::Separator();
    if (ImGui::Button(tr("conflictManager.buttons.apply").c_str()))
        m_pendingApply = m_runtime->isEnabled();
    ImGui::SameLine();
    if (ImGui::Button(tr("conflictManager.buttons.discardChanges").c_str())) {
        m_isStateLoaded = false;
        m_applyMessage.clear();
    }
    // A failure shows whatever the state; the disabled note fills the row otherwise.
    const auto message
        = !m_applyMessage.empty() || m_runtime->isEnabled() ? m_applyMessage : tr("pglite.apply.disabled");
    if (!message.empty()) {
        ImGui::SameLine();
        textWrapped(message);
    }
}

void Menu::drawLoadingMessage()
{
    if (!m_runtime->ini().shouldShowLoadingMessage || m_runtime->disableReason())
        return;

    const ScopedFont font(m_languageFont.fallback());
    const auto* const stage = m_runtime->stage();
    const auto [done, total] = m_runtime->progress();
    const auto stageText = tr(stage ? stage : "pglite.status.starting");
    const auto text = total ? formatText(tr("pglite.status.loadingProgress"), stageText.c_str(), done, total)
                            : formatText(tr("pglite.status.loading"), stageText.c_str());
    drawCornerPanel(text);
}

void Menu::drawCornerPanel(const std::string& text) const
{
    const auto& io = *ImGui::GetIO();
    const auto& style = *ImGui::GetStyle();
    const auto margin = 16 * m_uiScale;
    const bool hasImage = m_runningImage.isLoaded();
    const auto imageSize
        = ImVec2(m_runningImage.size().x * m_uiScale * 0.5F, m_runningImage.size().y * m_uiScale * 0.5F);
    const auto spacing = hasImage ? style.ItemSpacing.x * 2 : 0;
    const auto wrapWidth = std::max(ImGui::GetFontSize(),
                                    io.DisplaySize.x - (2 * (margin + style.WindowPadding.x)) - imageSize.x - spacing);
    const auto textSize = ImGui::CalcTextSize(text.c_str(), nullptr, false, wrapWidth);
    const auto contentHeight = std::max(imageSize.y, textSize.y);
    const auto panelSize = ImVec2((style.WindowPadding.x * 2) + imageSize.x + spacing + textSize.x,
                                  (style.WindowPadding.y * 2) + contentHeight);
    const auto panelMin = ImVec2(io.DisplaySize.x - margin - panelSize.x, margin);
    const auto panelMax = ImVec2(panelMin.x + panelSize.x, panelMin.y + panelSize.y);

    auto* const drawList = ImGui::GetForegroundDrawList();
    // PushFont changes the current window's texture stack only. The HUD has its own draw list.
    ImGui::ImDrawListManager::PushTextureID(drawList, ImGui::GetFont()->ContainerAtlas->TexID);
    auto background = style.Colors[ImGui::ImGuiCol_WindowBg];
    background.w = 0.6F;
    ImGui::ImDrawListManager::AddRectFilled(
        drawList, panelMin, panelMax, ImGui::GetColorU32(background), style.WindowRounding, 0);
    if (style.WindowBorderSize > 0) {
        ImGui::ImDrawListManager::AddRect(drawList,
                                          panelMin,
                                          panelMax,
                                          ImGui::GetColorU32(ImGui::ImGuiCol_Border),
                                          style.WindowRounding,
                                          0,
                                          style.WindowBorderSize);
    }

    // The image at the left, the text centered on it.
    auto cursor = ImVec2(panelMin.x + style.WindowPadding.x, panelMin.y + style.WindowPadding.y);
    if (hasImage) {
        ImGui::ImDrawListManager::AddImage(
            drawList,
            m_runningImage.frame(),
            ImVec2(cursor.x, cursor.y + ((contentHeight - imageSize.y) / 2)),
            ImVec2(cursor.x + imageSize.x, cursor.y + ((contentHeight + imageSize.y) / 2)),
            ImVec2(0, 0),
            ImVec2(1, 1),
            IM_COL32_WHITE);
        cursor.x += imageSize.x + spacing;
    }
    ImGui::ImDrawListManager::AddText(drawList,
                                      ImGui::GetFont(),
                                      ImGui::GetFontSize(),
                                      ImVec2(cursor.x, cursor.y + ((contentHeight - textSize.y) / 2)),
                                      ImGui::GetColorU32(ImGui::ImGuiCol_Text),
                                      text.c_str(),
                                      nullptr,
                                      wrapWidth);
    ImGui::ImDrawListManager::PopTextureID(drawList);
}

void Menu::drawStatus()
{
    const auto status = m_runtime->status();
    const auto color = status.isEnabled ? ImVec4(0.5F, 1, 0.5F, 1) : ImVec4(1, 0.5F, 0.3F, 1);
    const auto text = tr(status.isEnabled ? "pglite.status.active" : "pglite.status.disabled");
    if (m_runningImage.isLoaded()) {
        // The running animation of the offline launcher at half size at the left of the status, frozen while
        // PGLite is disabled, the text centered on it and the block padded all around.
        const auto& style = *ImGui::GetStyle();
        const auto padding = style.ItemSpacing.y * 2;
        const auto imageSize
            = ImVec2(m_runningImage.size().x * m_uiScale * 0.5F, m_runningImage.size().y * m_uiScale * 0.5F);
        ImGui::Dummy(ImVec2(0, padding));
        ImGui::Indent(padding);
        const auto lineStart = ImGui::GetCursorPosY();
        ImGui::Image(m_runningImage.frame(status.isEnabled), imageSize);
        ImGui::SameLine(0, style.ItemSpacing.x * 2);
        ImGui::SetCursorPosY(lineStart + ((imageSize.y - ImGui::GetTextLineHeight()) / 2));
        textColored(color, text);
        ImGui::Unindent(padding);
        ImGui::Dummy(ImVec2(0, padding));
    } else {
        textColored(color, text);
    }

    if (ImGui::Button(tr(status.isEnabled ? "pglite.status.disable" : "pglite.status.enable").c_str()))
        m_pendingApply = !status.isEnabled;

    ImGui::Separator();
    if (m_icon.isLoaded()) {
        const auto size = ImGui::GetFontSize();
        ImGui::Image(m_icon.frame(), ImVec2(size, size));
        ImGui::SameLine();
    }
    ImGui::TextUnformatted("PGLite " PG_FULL_VERSION);
    ImGui::TextUnformatted(formatText(tr("pglite.status.uses"), status.uses, status.usedMeshes).c_str());
    ImGui::TextUnformatted(
        formatText(tr("pglite.status.families"), status.families, status.facegenFamilies, status.patchedFamilies)
            .c_str());
    ImGui::TextUnformatted(formatText(tr("pglite.status.variants"), status.variants).c_str());
    ImGui::TextUnformatted(formatText(tr("pglite.status.streams"), status.streams).c_str());
    ImGui::TextUnformatted(formatText(tr("pglite.status.textureSets"), status.textureSets).c_str());
    ImGui::TextUnformatted(
        formatText(
            tr("pglite.status.textures"), status.texturesFromCache, status.texturesGenerated, status.texturesFailed)
            .c_str());
    const auto& frameworks = m_runtime->shaderFrameworks();
    const auto frameworkName = [&frameworks] {
        if (frameworks.hasCommunityShaders && frameworks.hasENB)
            return tr("pglite.status.frameworkBoth");
        if (frameworks.hasCommunityShaders)
            return tr("pglite.status.frameworkCommunityShaders");
        if (frameworks.hasENB)
            return tr("pglite.status.frameworkENB");
        return tr("pglite.status.frameworkNone");
    }();
    ImGui::TextUnformatted(formatText(tr("pglite.status.shaderFramework"), frameworkName.c_str()).c_str());
    if (!status.mo2Instance.empty())
        ImGui::TextUnformatted(
            formatText(tr("pglite.status.mo2Instance"), StringUtil::utf16toUTF8(status.mo2Instance.wstring()).c_str())
                .c_str());
    if (status.offlineOutput) {
        ImGui::TextUnformatted(formatText(tr("pglite.status.offlineOutput"),
                                          status.offlineOutput->restored,
                                          status.offlineOutput->kept,
                                          status.offlineOutput->mapped)
                                   .c_str());
    }
}

void Menu::drawPatchers()
{
    // The options only the other framework renders stay visible but cannot be set (ShaderFrameworks).
    const auto& frameworks = m_runtime->shaderFrameworks();
    ImGui::SeparatorText(tr("launcher.prePatchers.title").c_str());
    ImGui::BeginDisabled(!frameworks.hasENB);
    ImGui::Checkbox(tr("launcher.prePatchers.fixMeshLighting.label").c_str(),
                    &m_params.prePatcher.isFixMeshLightingEnabled);
    ImGui::EndDisabled();

    ImGui::SeparatorText(tr("launcher.shaderPatchers.title").c_str());
    ImGui::Checkbox(tr("launcher.shaderPatchers.parallax.label").c_str(), &m_params.shaderPatcher.isParallaxEnabled);
    ImGui::Checkbox(tr("launcher.shaderPatchers.complexMaterial.label").c_str(),
                    &m_params.shaderPatcher.isComplexMaterialEnabled);
    ImGui::BeginDisabled(!frameworks.hasCommunityShaders);
    ImGui::Checkbox(tr("launcher.shaderPatchers.truePBR.label").c_str(), &m_params.shaderPatcher.isTruePBREnabled);
    ImGui::EndDisabled();

    ImGui::SeparatorText(tr("launcher.shaderTransforms.title").c_str());
    ImGui::Checkbox(tr("launcher.shaderTransforms.parallaxToCM.label").c_str(),
                    &m_params.shaderTransforms.isParallaxToCMEnabled);

    ImGui::SeparatorText(tr("launcher.postPatchers.title").c_str());
    ImGui::Checkbox(tr("launcher.postPatchers.disablePrePatchedMaterials.label").c_str(),
                    &m_params.postPatcher.disablePrePatchedMaterials);
    ImGui::Checkbox(tr("launcher.postPatchers.fixSSS.label").c_str(), &m_params.postPatcher.isFixSSSEnabled);
    ImGui::BeginDisabled(!frameworks.hasCommunityShaders);
    ImGui::Checkbox(tr("launcher.postPatchers.hairFlowMap.label").c_str(), &m_params.postPatcher.isHairFlowMapEnabled);
    ImGui::EndDisabled();
}

void Menu::drawRecordTypes()
{
    textWrapped(tr("dialogs.recTypeSelector.description"));

    const auto names = PGPlugin::availableRecTypeStrs();
    if (ImGui::BeginTable("recordtypes", 5)) {
        for (const auto& name : names) {
            const auto type = PGPlugin::recTypeFromString(name);
            ImGui::TableNextColumn();
            bool isAllowed = m_params.processing.allowedModelRecordTypes.contains(type);
            if (ImGui::Checkbox(name.c_str(), &isAllowed)) {
                if (isAllowed)
                    m_params.processing.allowedModelRecordTypes.insert(type);
                else
                    m_params.processing.allowedModelRecordTypes.erase(type);
            }
        }
        ImGui::EndTable();
    }
}

float Menu::buttonWidth(const char* label)
{
    return ImGui::CalcTextSize(label).x + (ImGui::GetStyle()->FramePadding.x * 2);
}

void Menu::drawStringList(const char* id,
                          std::vector<std::string>& items,
                          std::string& newItem)
{
    // The text fields leave the room of the wider button, so the two columns line up.
    const auto addLabel = tr("components.modifiableList.add");
    const auto removeLabel = tr("components.modifiableList.remove");
    const auto spacing = ImGui::GetStyle()->ItemSpacing.x;
    const auto buttonSize = ImVec2(std::max(buttonWidth(removeLabel.c_str()), buttonWidth(addLabel.c_str())), 0);
    ImGui::PushID(id);
    for (std::size_t i = 0; i < items.size();) {
        ImGui::PushID(static_cast<int>(i));
        ImGui::SetNextItemWidth(-(buttonSize.x + spacing));
        ImGuiText::inputText("##entry", items.at(i));
        ImGui::SameLine();
        const bool shouldRemove = ImGui::Button(removeLabel.c_str(), buttonSize);
        ImGui::PopID();
        if (shouldRemove)
            items.erase(items.begin() + static_cast<std::ptrdiff_t>(i));
        else
            i++;
    }

    ImGui::SetNextItemWidth(-(buttonSize.x + spacing));
    ImGuiText::inputText("##new", newItem);
    ImGui::SameLine();
    if (ImGui::Button(addLabel.c_str(), buttonSize) && !newItem.empty()) {
        items.push_back(newItem);
        newItem.clear();
    }
    ImGui::PopID();
}

void Menu::drawMeshRules()
{
    ImGui::SeparatorText(tr("launcher.processing.meshAllowlist").c_str());
    textWrapped(tr("pglite.meshRules.allowlist"));
    drawStringList("allow", m_allowList, m_newAllowEntry);

    ImGui::SeparatorText(tr("launcher.processing.meshBlocklist").c_str());
    textWrapped(tr("pglite.meshRules.blocklist"));
    drawStringList("block", m_blockList, m_newBlockEntry);
}

void Menu::drawTextureRules()
{
    textWrapped(tr("pglite.textureRules.description"));
    const auto typeNames = PGEnums::texTypesStr();
    std::vector<const char*> typeLabels;
    typeLabels.reserve(typeNames.size());
    float comboWidth = 0;
    for (const auto& name : typeNames) {
        typeLabels.push_back(name.c_str());
        comboWidth = std::max(comboWidth, ImGui::CalcTextSize(name.c_str()).x);
    }

    // The path field leaves the room of the type combo and of the wider button.
    const auto addLabel = tr("components.modifiableList.add");
    const auto removeLabel = tr("components.modifiableList.remove");
    const auto& style = *ImGui::GetStyle();
    comboWidth += (style.FramePadding.x * 2) + ImGui::GetFrameHeight();
    const auto buttonSize = ImVec2(std::max(buttonWidth(removeLabel.c_str()), buttonWidth(addLabel.c_str())), 0);
    const auto pathWidth = -(comboWidth + buttonSize.x + (style.ItemSpacing.x * 2));

    for (std::size_t i = 0; i < m_textureRules.size();) {
        auto& rule = m_textureRules.at(i);
        ImGui::PushID(static_cast<int>(i));
        ImGui::SetNextItemWidth(pathWidth);
        ImGuiText::inputText("##path", rule.path);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(comboWidth);
        ImGui::Combo("##type", &rule.typeIndex, typeLabels.data(), static_cast<int>(typeLabels.size()));
        ImGui::SameLine();
        const bool shouldRemove = ImGui::Button(removeLabel.c_str(), buttonSize);
        ImGui::PopID();
        if (shouldRemove)
            m_textureRules.erase(m_textureRules.begin() + static_cast<std::ptrdiff_t>(i));
        else
            i++;
    }

    ImGui::SetNextItemWidth(pathWidth);
    ImGuiText::inputText("##newpath", m_newTexturePath);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(comboWidth);
    ImGui::Combo("##newtype", &m_newTextureType, typeLabels.data(), static_cast<int>(typeLabels.size()));
    ImGui::SameLine();
    if (ImGui::Button(addLabel.c_str(), buttonSize) && !m_newTexturePath.empty()) {
        m_textureRules.push_back({ .path = m_newTexturePath, .typeIndex = m_newTextureType });
        m_newTexturePath.clear();
    }
}

void Menu::selectMod(std::size_t index)
{
    // SMF's ImGui predates BeginMultiSelect. A selectable reports the click on release, so dragging a selected
    // row keeps the group intact. The range anchor follows the mod through reorders.
    const auto& io = *ImGui::GetIO();
    if (!io.KeyCtrl)
        for (auto& row : m_mods)
            row.isSelected = false;
    if (io.KeyShift && m_selectionAnchor && isModShown(m_mods.at(*m_selectionAnchor))) {
        const auto [first, last] = std::minmax(index, *m_selectionAnchor);
        for (auto i = first; i <= last; i++)
            m_mods.at(i).isSelected = isModShown(m_mods.at(i));
    } else {
        auto& row = m_mods.at(index);
        row.isSelected = !row.isSelected;
        m_selectionAnchor = index;
    }
}

void Menu::drawConflictManager()
{
    // The choices of the offline launcher: the type names of PGModManager, "None" with its suffix.
    const auto types = PGModManager::modManagerTypes();
    std::vector<std::string> labels;
    std::vector<const char*> labelPointers;
    int current = 0;
    for (std::size_t i = 0; i < types.size(); i++) {
        auto label = PGModManager::strFromModManagerType(types.at(i));
        if (types.at(i) == PGModManager::ModManagerType::None)
            label += tr("launcher.modManager.noneSuffix");
        labels.push_back(std::move(label));
        if (types.at(i) == m_params.modManager.type)
            current = static_cast<int>(i);
    }
    labelPointers.reserve(labels.size());
    for (const auto& label : labels)
        labelPointers.push_back(label.c_str());

    // The label at the left of the dropdown, as the rows below have it; the dropdown is as wide as its longest choice.
    float comboWidth = 0;
    for (const auto& label : labels)
        comboWidth = std::max(comboWidth, ImGui::CalcTextSize(label.c_str()).x);
    comboWidth += (ImGui::GetStyle()->FramePadding.x * 2) + ImGui::GetFrameHeight();
    ImGui::TextUnformatted(tr("launcher.modManager.title").c_str());
    ImGui::SameLine();
    ImGui::SetNextItemWidth(comboWidth);
    if (ImGui::Combo("##modmanager", &current, labelPointers.data(), static_cast<int>(labelPointers.size())))
        m_params.modManager.type = types.at(static_cast<std::size_t>(current));

    const bool isMO2 = m_params.modManager.type == PGModManager::ModManagerType::ModOrganizer2;
    if (isMO2) {
        // Typed: a folder dialog of the shell would open outside the game.
        ImGui::TextUnformatted(tr("launcher.mo2Options.instanceLocation.label").c_str());
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
        ImGuiText::inputText("##instance", m_mo2InstanceDir);
    }

    // The messages follow the settings above as they are edited: the location's validity is told as it is typed,
    // the list itself waits for Apply.
    rebuildModList();
    if (isMO2) {
        ImGui::PushStyleColor(ImGui::ImGuiCol_Text, m_isInstanceValid ? ImVec4(0.6F, 1, 0.6F, 1) : warningColor);
        textWrapped(m_instanceMessage);
        ImGui::PopStyleColor();
        ImGui::Checkbox(tr("conflictManager.lockMO2Order.label").c_str(),
                        &m_params.modManager.shouldUseMO2LooseFileOrder);
    } else if (m_params.modManager.type == PGModManager::ModManagerType::Vortex) {
        textWrapped(tr("pglite.conflictManager.vortex"));
    }
    ImGui::Separator();

    // Without an environment (PGLite disabled since the start) nothing attributes the mods until the first Apply.
    if (!m_runtime->environment()) {
        ImGui::TextUnformatted(tr("pglite.conflictManager.notReady").c_str());
        return;
    }

    if (!m_modListMessage.empty()) {
        textWrapped(m_modListMessage);
        return;
    }

    textWrapped(tr("pglite.conflictManager.help"));
    const bool canReorder = !(isMO2 && m_params.modManager.shouldUseMO2LooseFileOrder);
    if (canReorder)
        textWrapped(tr("pglite.conflictManager.dragHint"));
    ImGui::Checkbox(tr("conflictManager.onlyShowEnabledMods.label").c_str(), &m_shouldShowOnlyEnabledMods);

    // The rows the list shows, by their index in m_mods. A hidden mod is never selected, so no drag moves it.
    std::vector<std::size_t> shownRows;
    shownRows.reserve(m_mods.size());
    for (std::size_t i = 0; i < m_mods.size(); i++) {
        auto& row = m_mods.at(i);
        if (isModShown(row))
            shownRows.push_back(i);
        else
            row.isSelected = false;
    }

    if (!ImGui::BeginTable("mods",
                           4,
                           ImGui::ImGuiTableFlags_RowBg | ImGui::ImGuiTableFlags_BordersInnerH
                               | ImGui::ImGuiTableFlags_ScrollY))
        return;

    ImGui::TableSetupScrollFreeze(0, 1);
    // TableHeadersRow pushes the column index before the header's label, as each row pushes its own index before its
    // checkbox: the header of the first column must not be named like the checkbox of the first row.
    ImGui::TableSetupColumn("##enabledColumn", ImGui::ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn(tr("conflictManager.columns.mod").c_str(), ImGui::ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn(tr("conflictManager.columns.shader").c_str(), ImGui::ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn(tr("components.checkedDragList.ignoreMeshes").c_str(),
                            ImGui::ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableHeadersRow();

    if (canReorder && ImGui::IsWindowFocused() && ImGui::GetIO()->KeyCtrl
        && ImGui::IsKeyPressed(ImGui::ImGuiKey_A, false)) {
        for (const auto index : shownRows)
            m_mods.at(index).isSelected = true;
    }

    // A drop goes into the gap between the shown rows that is closest to the cursor: before the first row whose middle
    // is below it. The line that shows the gap is drawn at gapY.
    const auto rowPadding = ImGui::GetStyle()->CellPadding.y;
    const auto mouseY = ImGui::GetMousePos().y;
    std::size_t gap = 0;
    float gapY = 0;
    for (std::size_t shownIndex = 0; shownIndex < shownRows.size(); shownIndex++) {
        const auto i = shownRows.at(shownIndex);
        auto& row = m_mods.at(i);
        ImGui::PushID(static_cast<int>(i));
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::Checkbox("##enabled", &row.isEnabled);

        ImGui::TableNextColumn();
        // The selectable is as tall as the checkbox next to it; with the cell padding it covers the row.
        if (ImGui::Selectable(row.displayName.c_str(),
                              row.isSelected,
                              ImGui::ImGuiSelectableFlags_SpanAllColumns | ImGui::ImGuiSelectableFlags_AllowOverlap,
                              ImVec2(0, ImGui::GetFrameHeight()))
            && canReorder)
            selectMod(i);
        // Read before the drag source, whose tooltip becomes the last item.
        const auto rowTop = ImGui::GetItemRectMin().y - rowPadding;
        const auto rowBottom = ImGui::GetItemRectMax().y + rowPadding;
        if (!shownIndex)
            gapY = rowTop;
        if ((rowTop + rowBottom) / 2 < mouseY) {
            gap = shownIndex + 1;
            gapY = rowBottom;
        }

        if (canReorder) {
            // The ghost that follows the cursor shows the mods that move as the list shows them, a little translucent.
            ImGui::PushStyleVar(ImGui::ImGuiStyleVar_Alpha, 0.85F);
            if (ImGui::BeginDragDropSource()) {
                const int index = static_cast<int>(i);
                ImGui::SetDragDropPayload(modPayloadType, &index, sizeof(index));
                drawDragGhost(i);
                ImGui::EndDragDropSource();
            }
            ImGui::PopStyleVar();
        }

        // The column shows the shaders alone, empty for a mod without one, as the offline dialog's column does.
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(row.shaders.c_str());

        ImGui::TableNextColumn();
        ImGui::Checkbox("##ignored", &row.areMeshesIgnored);
        ImGui::PopID();
    }

    // While mods are dragged, the visible rows below the frozen header are one drop target with a line at the gap the
    // mods would go to, and the list scrolls when the cursor nears its top or bottom edge. The row the drag started on
    // stays submitted when it scrolls out of view, so the drag goes on.
    std::optional<std::size_t> dropAnchor;
    bool isDropAfterAnchor = false;
    std::size_t draggedRow = 0;
    const auto* const dragged = ImGui::GetDragDropPayload();
    if (canReorder && !shownRows.empty() && dragged && dragged->DataSize == sizeof(int)
        && std::string_view(std::data(dragged->DataType)) == modPayloadType) {
        // The rows as far as the list shows them, below the header row, which a list scrolled to its top has not
        // frozen yet.
        ImGui::ImRect rowsRect = ImGui::GetCurrentTable()->BgClipRect;
        rowsRect.Min.y = std::max(rowsRect.Min.y, ImGui::GetWindowPos().y + ImGui::TableGetHeaderRowHeight());
        autoscrollModList(rowsRect.Min.y, rowsRect.Max.y, ImGui::GetFrameHeight() + (2 * rowPadding));

        // The target and the line span every column, which the cell's own clip rectangle would cut to one.
        ImGui::PushClipRect(rowsRect.Min, rowsRect.Max, false);
        if (ImGui::BeginDragDropTargetCustom(rowsRect, ImGui::GetID("drop"))) {
            const auto* const payload = ImGui::AcceptDragDropPayload(
                modPayloadType,
                ImGui::ImGuiDragDropFlags_AcceptBeforeDelivery | ImGui::ImGuiDragDropFlags_AcceptNoDrawDefaultRect);
            if (payload) {
                // A gap above the first visible row is shown at the top edge, where the header does not hide it.
                const auto thickness = 2 * m_uiScale;
                const auto lineTop = rowsRect.Min.y + (thickness / 2);
                const auto lineBottom = rowsRect.Max.y - (thickness / 2);
                const auto lineY = std::max(lineTop, std::min(gapY, lineBottom));
                ImGui::ImDrawListManager::AddLine(ImGui::GetWindowDrawList(),
                                                  ImVec2(rowsRect.Min.x, lineY),
                                                  ImVec2(rowsRect.Max.x, lineY),
                                                  ImGui::GetColorU32(ImGui::ImGuiCol_DragDropTarget),
                                                  thickness);
                if (payload->Delivery) {
                    // The mods go right below the row whose bottom half the cursor is on, right above the row whose
                    // top half it is on: a hidden mod next to that row is pushed along, never passed over.
                    isDropAfterAnchor = gap > 0 && (gap == shownRows.size() || mouseY < gapY);
                    dropAnchor = shownRows.at(isDropAfterAnchor ? gap - 1 : gap);
                    draggedRow = static_cast<std::size_t>(*static_cast<const int*>(payload->Data));
                }
            }
            ImGui::EndDragDropTarget();
        }
        ImGui::PopClipRect();
    } else {
        m_autoscrollCarry = 0;
        if (canReorder && ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered()
            && ImGui::IsMouseClicked(ImGui::ImGuiMouseButton_Left)) {
            for (auto& row : m_mods)
                row.isSelected = false;
            m_selectionAnchor.reset();
        }
    }
    ImGui::EndTable();

    if (!dropAnchor || draggedRow >= m_mods.size())
        return;

    const auto newIndices = moveMods(draggedRow, *dropAnchor, isDropAfterAnchor);
    if (m_selectionAnchor)
        m_selectionAnchor = newIndices.at(*m_selectionAnchor);
}

bool Menu::isMovedByDrag(std::size_t row,
                         std::size_t draggedRow) const
{
    return m_mods.at(draggedRow).isSelected ? m_mods.at(row).isSelected : row == draggedRow;
}

void Menu::drawDragGhost(std::size_t draggedRow) const
{
    // Each mod shows its shaders greyed, as the drag of a single mod always did; a long selection is named in part and
    // counted.
    std::size_t count = 0;
    for (std::size_t i = 0; i < m_mods.size(); i++) {
        if (!isMovedByDrag(i, draggedRow))
            continue;

        count++;
        if (count > maxGhostRows)
            continue;

        const auto& row = m_mods.at(i);
        ImGui::TextUnformatted(row.displayName.c_str());
        if (!row.shaders.empty()) {
            ImGui::SameLine();
            textDisabled(row.shaders);
        }
    }

    if (count > maxGhostRows)
        textDisabled(formatCount(tr("pglite.conflictManager.dragMore"), count - maxGhostRows));
}

bool Menu::isModShown(const ModRow& row) const { return !m_shouldShowOnlyEnabledMods || row.isEnabled; }

std::vector<std::size_t> Menu::moveMods(std::size_t draggedRow,
                                        std::size_t anchorRow,
                                        bool isAfterAnchor)
{
    // An anchor past the end is the last row, the mods going below it, so that no row is lost.
    if (m_mods.empty())
        return { };
    if (anchorRow >= m_mods.size()) {
        anchorRow = m_mods.size() - 1;
        isAfterAnchor = true;
    }

    // The new order is every row that stays in its order, with the moved ones in their order right above or right
    // below the anchor. An anchor that moves itself puts them where it is.
    std::vector<std::size_t> movedRows;
    movedRows.reserve(m_mods.size());
    for (std::size_t i = 0; i < m_mods.size(); i++)
        if (isMovedByDrag(i, draggedRow))
            movedRows.push_back(i);

    std::vector<std::size_t> order;
    order.reserve(m_mods.size());
    for (std::size_t i = 0; i < m_mods.size(); i++) {
        const bool isMoved = isMovedByDrag(i, draggedRow);
        if (i != anchorRow) {
            if (!isMoved)
                order.push_back(i);
            continue;
        }

        if (!isAfterAnchor)
            order.insert(order.end(), movedRows.begin(), movedRows.end());
        if (!isMoved)
            order.push_back(i);
        if (isAfterAnchor)
            order.insert(order.end(), movedRows.begin(), movedRows.end());
    }

    std::vector<ModRow> rows;
    rows.reserve(m_mods.size());
    std::vector<std::size_t> newIndices(m_mods.size());
    for (std::size_t i = 0; i < order.size(); i++) {
        rows.push_back(std::move(m_mods.at(order.at(i))));
        newIndices.at(order.at(i)) = i;
    }
    m_mods = std::move(rows);
    return newIndices;
}

void Menu::autoscrollModList(float rowsTop,
                             float rowsBottom,
                             float rowHeight)
{
    // The zones are two rows deep, less in a short list, whose middle never scrolls. The depth is the cursor's
    // distance from the inner border of its zone in zone depths: one at the edge of the list, more past it, negative
    // at the top. The window is the list's, scrollbar included.
    const auto zone = std::min(autoscrollZoneRows * rowHeight, (rowsBottom - rowsTop) / 4);
    const auto mouse = ImGui::GetMousePos();
    const auto left = ImGui::GetWindowPos().x;
    const bool isOverList = mouse.x >= left && mouse.x < left + ImGui::GetWindowWidth();
    float depth = 0;
    if (zone > 0 && isOverList && ImGui::IsMouseDown(ImGui::ImGuiMouseButton_Left)) {
        if (mouse.y < rowsTop + zone)
            depth = std::max(((mouse.y - rowsTop) / zone) - 1, -autoscrollMaxDepth);
        else if (mouse.y > rowsBottom - zone)
            depth = std::min(((mouse.y - rowsBottom) / zone) + 1, autoscrollMaxDepth);
    }

    const auto scroll = ImGui::GetScrollY();
    const bool canScroll = depth < 0 ? scroll > 0 : (depth > 0 && scroll < ImGui::GetScrollMaxY());
    if (!canScroll) {
        m_autoscrollCarry = 0;
        return;
    }

    // The speed grows with the depth; a frame scrolls whole pixels and leaves the rest to the next one.
    m_autoscrollCarry += depth * autoscrollRowsPerSecond * rowHeight * ImGui::GetIO()->DeltaTime;
    const auto step = static_cast<int>(m_autoscrollCarry);
    if (!step)
        return;

    m_autoscrollCarry -= static_cast<float>(step);
    ImGui::SetScrollY(scroll + static_cast<float>(step));
}

void Menu::drawMessages()
{
    const auto messages = Logging::messages();
    ImGui::TextUnformatted(formatText(tr("pglite.messages.count"), messages.size()).c_str());
    ImGui::SameLine();
    if (ImGui::Button(tr("pglite.messages.clear").c_str()))
        Logging::clearMessages();

    // EndChild is called whatever BeginChild returned, as Dear ImGui requires.
    if (ImGui::BeginChild("messages", ImVec2(0, 0), ImGui::ImGuiChildFlags_Border)) {
        for (const auto& message : messages) {
            const auto color = message.level >= spdlog::level::err ? ImVec4(1, 0.45F, 0.45F, 1) : warningColor;
            ImGui::PushStyleColor(ImGui::ImGuiCol_Text, color);
            textWrapped(message.text);
            ImGui::PopStyleColor();
        }
    }
    ImGui::EndChild();
}

ImGui::ImFont* Menu::LanguageFont::fallback(bool isSelector)
{
    auto* const current = ImGui::GetFont();
    if (current == font)
        return nullptr;

    const auto code = PGTranslation::currentLanguage();
    const auto pixels = current->FontSize * current->Scale;
    // The editor and settings page can both render in one frame. Keep the texture alive until SMF has drawn both.
    const auto frame = ImGui::GetFrameCount();
    if (lastFrame != frame
        && (language != code || source != current || sourceTexture != current->ContainerAtlas->TexID
            || size != pixels)) {
        language = code;
        source = current;
        sourceTexture = current->ContainerAtlas->TexID;
        size = pixels;
        font = nullptr;
        atlas.reset();
        texture.Reset();

        // Keep SMF's font on the rest of the page when only another language's name needs a fallback.
        std::set<ImGui::ImWchar> characters;
        const auto collect = [&characters](const std::string& text) {
            for (const auto character : StringUtil::utf8toUTF16(text))
                if (character >= 0x20)
                    characters.insert(character);
        };
        const auto isMissing = [current](ImGui::ImWchar character) {
            return !ImGui::ImFontManger::FindGlyphNoFallback(current, character);
        };
        for (const auto& text : PGTranslation::allStrings())
            collect(text);
        isTranslationFontNeeded = std::ranges::any_of(characters, isMissing);
        for (const auto& entry : PGTranslation::availableLanguages())
            collect(entry.displayName);
        isSelectorFontNeeded = isTranslationFontNeeded || std::ranges::any_of(characters, isMissing);

        // Include letters, punctuation and digits for file paths, input fields and formatted values. Only
        // rasterize the ideographs used in the translation and language names.
        ranges = { 0x20, 0x17F, 0x400, 0x52F, 0x2026, 0x2026 };
        for (const auto character : characters)
            if (character > 0x17F && (character < 0x400 || character > 0x52F) && character != 0x2026)
                ranges.insert(ranges.end(), { character, character });
        ranges.push_back(0);
    }

    lastFrame = frame;
    if (!(isSelector ? isSelectorFontNeeded : isTranslationFontNeeded))
        return nullptr;
    if (atlas)
        return font;
    auto* const device = rendererDevice();
    if (!device)
        return nullptr;
    atlas.reset(ImGui::ImFontAtlasManager::Create());
    font = build(*device);
    if (!font)
        Logger::warn("Could not load the fallback font for {}", language);
    return font;
}

ImGui::ImFont* Menu::LanguageFont::build(ID3D11Device& device)
{
    namespace Atlas = ImGui::ImFontAtlasManager;
    namespace Config = ImGui::ImFontConfigManager;

    wchar_t* buffer = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Fonts, 0, nullptr, &buffer)) || !buffer)
        return nullptr;
    const std::filesystem::path folder(buffer);
    CoTaskMemFree(buffer);

    const std::unique_ptr<ImGui::ImFontConfig, decltype(&Config::Destroy)> config(Config::Create(), Config::Destroy);
    ImGui::ImFont* result = nullptr;
    for (const auto* file : { L"segoeui.ttf", L"msyh.ttc", L"simsun.ttc", L"msjh.ttc" }) {
        const auto path = folder / file;
        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec))
            continue;
        const auto name = StringUtil::utf16toUTF8(path.wstring());
        if (auto* const loaded
            = Atlas::AddFontFromFileTTF(atlas.get(), name.c_str(), size, config.get(), ranges.data())) {
            result = loaded;
            if (config->MergeMode)
                break;
            config->MergeMode = true;
        }
    }
    if (!result || !Atlas::Build(atlas.get()))
        return nullptr;

    unsigned char* pixels = nullptr;
    int width = 0;
    int height = 0;
    Atlas::GetTexDataAsRGBA32(atlas.get(), &pixels, &width, &height, nullptr);
    Atlas::ClearInputData(atlas.get());
    D3D11_TEXTURE2D_DESC desc = { };
    desc.Width = static_cast<UINT>(width);
    desc.Height = static_cast<UINT>(height);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA data { .pSysMem = pixels, .SysMemPitch = desc.Width * 4 };
    Microsoft::WRL::ComPtr<ID3D11Texture2D> image;
    if (FAILED(device.CreateTexture2D(&desc, &data, &image))
        || FAILED(device.CreateShaderResourceView(image.Get(), nullptr, &texture)))
        return nullptr;
    Atlas::SetTexID(atlas.get(), texture.Get());
    Atlas::ClearTexData(atlas.get());
    return result;
}

void Menu::drawSettings()
{
    if (m_languages.empty()) {
        textWrapped(tr("pglite.settings.noTranslations"));
        return;
    }

    const ScopedFont font(m_languageFont.fallback(true));
    std::vector<const char*> names;
    names.reserve(m_languages.size());
    int current = 0;
    for (std::size_t i = 0; i < m_languages.size(); i++) {
        const auto& language = m_languages.at(i);
        const auto& name = language.displayName.empty() ? language.code : language.displayName;
        names.push_back(name.c_str());
        if (language.code == m_language)
            current = static_cast<int>(i);
    }

    if (ImGui::Combo(tr("settings.language.label").c_str(), &current, names.data(), static_cast<int>(names.size())))
        m_language = m_languages.at(static_cast<std::size_t>(current)).code;
}

}
