#pragma once

#include "Editor.hpp"
#include "Gif.hpp"
#include "PGModManager.hpp"
#include "PGParams.hpp"
#include "PGTranslation.hpp"

#include <SKSEMenuFramework.h>

#include <chrono>
#include <cstddef>
#include <d3d11.h>
#include <exception>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>
#include <wrl/client.h>

namespace PGLite {

class Runtime;

class Menu {
public:
    explicit Menu(Runtime& runtime);

    /// @brief Registers the settings pages, HUD and editor with SMF before Skyrim starts rendering.
    bool install();
    /// @brief Called by pgedit on the main thread. An empty target resumes the last edit.
    [[nodiscard]] bool openEditor(Editor::Target target = { });
    [[nodiscard]] bool canEdit() const;

private:
    /// @brief One settings page, an item of PGLite's section in SMF's Mod Control Panel.
    struct Page {
        /// @brief The translation key of the item's name.
        const char* key;
        /// @brief The name SMF lists the item under now.
        std::string name;
    };

    void loadImages();
    void drawHUD();

    /// @brief Logs an exception of a draw callback, which must not reach SMF, once until another one follows.
    void reportDrawError(const std::exception& error);

    /**
     * @brief Names the pages in the active language, or in English while SMF's font, which draws their names, lacks a
     * character of them. An SMF that cannot rename items keeps the English names.
     */
    void updatePageNames();

    /// @brief One row of the mod list.
    struct ModRow {
        std::wstring name;
        std::string displayName;
        std::string shaders;
        bool isEnabled = false;
        bool areMeshesIgnored = false;
        /// @brief Whether the row is selected; the row keeps it, so the selection moves with the mods.
        bool isSelected = false;
    };

    /// @brief One texture rule row, as edited.
    struct TextureRule {
        std::string path;
        int typeIndex = 0;
    };

    /// @brief Copies the parameters and the mod list from the runtime into the working copy.
    void loadState();

    void apply(bool isEnabled);
    void finishApply();

    /**
     * @brief The mod list follows the applied mod manager settings: while the settings as edited are the applied
     * ones and the environment read its mod manager, the rows are that manager's mods, attributed by the mesh
     * reading pass. As soon as the type, the instance location or the order lock is edited the list goes, and it
     * comes back with the next Apply that reads a mod manager. The instance location's validity is told as it is
     * typed. Runs every frame; the work happens when the settings changed.
     */
    void rebuildModList();

    /// @brief The rows of the mod list from a mod manager: the mods with shaders or meshes, in priority order.
    void fillModRows(PGModManager& manager);
    void selectMod(std::size_t index);

    /**
     * @brief Whether a row moves with a drag: the selection moves when the row the drag started on is part of it,
     * that row alone otherwise.
     *
     * @param row The row asked about.
     * @param draggedRow The row the drag started on.
     */
    [[nodiscard]] bool isMovedByDrag(std::size_t row,
                                     std::size_t draggedRow) const;

    /// @brief Draws the mods a drag moves into the drag source's tooltip; called inside BeginDragDropSource().
    void drawDragGhost(std::size_t draggedRow) const;

    /// @brief Whether the list shows a row: every row, or the enabled ones alone when only those are shown.
    [[nodiscard]] bool isModShown(const ModRow& row) const;

    /**
     * @brief Moves the mods of a drag right above or right below the row they were dropped on, in their order; every
     * other row keeps its order, so a hidden row next to that one is pushed along.
     *
     * @param draggedRow The row the drag started on.
     * @param anchorRow The row the mods were dropped on.
     * @param isAfterAnchor Whether the mods go right below that row (its bottom half) rather than right above it.
     * @return The new index of every row, by its index before the move.
     */
    std::vector<std::size_t> moveMods(std::size_t draggedRow,
                                      std::size_t anchorRow,
                                      bool isAfterAnchor);

    /**
     * @brief Scrolls the mod list while a drag holds the cursor near its top or bottom edge or past it, faster the
     * farther in. Called inside the table after its rows, where the current window is the list's scrolling child.
     *
     * @param rowsTop The top of the visible rows, below the frozen header.
     * @param rowsBottom The bottom of the visible rows.
     * @param rowHeight The height of one row.
     */
    void autoscrollModList(float rowsTop,
                           float rowsBottom,
                           float rowHeight);

    /**
     * @brief The callback of a page: draws it and keeps every exception from SMF.
     *
     * @param id The page's ImGui ID, which keeps its scroll position apart from the other pages'.
     * @param drawContent Draws the content.
     */
    void drawPage(const char* id,
                  void (*drawContent)(Menu&));

    /// @brief Draws what every page shares around the page's own content.
    void drawPageFrame(const char* id,
                       void (*drawContent)(Menu&));
    void drawStatus();
    void drawPatchers();
    void drawRecordTypes();
    void drawMeshRules();
    void drawTextureRules();
    void drawConflictManager();
    static void drawMessages();
    void drawSettings();

    /// @brief A private font for translations or language names that SMF's current font cannot display.
    struct LanguageFont {
        ImGuiMCP::ImFont* fallback(bool isSelector = false);
        ImGuiMCP::ImFont* build(ID3D11Device& device);

        std::string language;
        ImGuiMCP::ImFont* source = nullptr;
        ImGuiMCP::ImTextureID sourceTexture = nullptr;
        int lastFrame = -1;
        bool isTranslationFontNeeded = false;
        bool isSelectorFontNeeded = false;
        std::vector<ImGuiMCP::ImWchar> ranges;
        float size = 0;
        std::unique_ptr<ImGuiMCP::ImFontAtlas, decltype(&ImGuiMCP::ImFontAtlasManager::Destroy)> atlas {
            nullptr,
            ImGuiMCP::ImFontAtlasManager::Destroy
        };
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> texture;
        ImGuiMCP::ImFont* font = nullptr;
    };

    /// @brief Apply and Discard Changes, under every page.
    void drawApplyRow();

    /// @brief "Loading PGLite" in the top right corner while the runtime initializes (PGLite.ini bShowLoadingMessage).
    void drawLoadingMessage();

    /**
     * @brief A panel in the top right corner: an image at the left, a line of text centered on it. It is drawn from
     * the sizes of this frame's text and image, so it never lags a frame behind a text that just changed, as an
     * auto-resized window does.
     *
     * @param text The formatted line.
     */
    void drawCornerPanel(const std::string& text) const;

    /// @brief Draws an editable list of strings with remove buttons and an add row.
    static void drawStringList(const char* id,
                               std::vector<std::string>& items,
                               std::string& newItem);

    /// @brief The width of a button with this label, so text fields can leave room for it.
    static float buttonWidth(const char* label);

    Runtime* m_runtime;
    const std::thread::id m_mainThread;
    SKSEMenuFramework::Model::WindowInterface* m_mainWindow = nullptr;
    SKSEMenuFramework::Model::WindowInterface* m_editorWindow = nullptr;
    std::unique_ptr<SKSEMenuFramework::Model::HudElement> m_hud;
    std::vector<Page> m_pages;
    bool m_didLoadImages = false;
    bool m_isStateLoaded = false;
    float m_uiScale = 1;
    AnimatedImage m_runningImage;
    AnimatedImage m_icon;
    std::vector<PGTranslation::Language> m_languages;
    LanguageFont m_languageFont;
    /// @brief The language code as edited; applied with Apply, like every other setting.
    std::string m_language;

    // Apply in progress.
    /// @brief The requested enabled state. The next HUD frame runs Apply after the message was presented.
    std::optional<bool> m_pendingApply;
    bool m_isAwaitingReloads = false;
    /// @brief The frames the reload wait has held the Apply for so far. Render thread.
    unsigned m_reloadWaitFrames = 0;
    bool m_didApplySucceed = false;
    /// @brief Whether the running Apply enables PGLite.
    bool m_isApplyEnabling = true;
    std::chrono::steady_clock::time_point m_applyStart;

    // The working copy.
    PGParams m_params;
    std::vector<std::string> m_allowList;
    std::vector<std::string> m_blockList;
    std::vector<TextureRule> m_textureRules;
    std::vector<ModRow> m_mods;
    std::optional<std::size_t> m_selectionAnchor;
    /// @brief Whether the mod list hides the disabled mods, a view of the list that Apply and Discard leave as it is.
    bool m_shouldShowOnlyEnabledMods = false;
    /// @brief The part of a pixel the mod list's autoscroll has not scrolled yet; scrolling moves whole pixels.
    float m_autoscrollCarry = 0;
    std::string m_modListSignature;
    std::string m_modListMessage;
    std::string m_mo2InstanceDir;
    /// @brief The validity of the instance location as typed, told under it.
    std::string m_instanceMessage;
    bool m_isInstanceValid = false;
    std::string m_newAllowEntry;
    std::string m_newBlockEntry;
    std::string m_newTexturePath;
    int m_newTextureType = 0;
    std::string m_applyMessage;
    std::string m_drawError;

    Editor m_editor;
};

}
