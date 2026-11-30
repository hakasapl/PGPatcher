#pragma once

#include "GUI/components/PGCheckedDragListCtrl.hpp"
#include "GUI/components/PGCheckedDragListCtrlEvtItemChecked.hpp"
#include "GUI/components/PGCheckedDragListCtrlEvtItemDragged.hpp"
#include "GUI/components/PGCheckedDragListCtrlEvtMeshesIgnoredChanged.hpp"
#include "PGModManager.hpp"
#include "pgutil/PGEnums.hpp"

#include <wx/string.h>
#include <wx/wx.h>

#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class DialogModConflictView;

/**
 * @brief wxDialog that allows the user to sort the mods in the order they want
 */
class ModSortDialog : public wxDialog {
private:
    PGCheckedDragListCtrl* m_listCtrl = nullptr; /** Main list object that stores all the mods */

    wxButton* m_applyButton = nullptr; /** Apply button to save changes without closing the dialog */
    wxButton* m_discardButton = nullptr; /** Discard changes button to revert to last saved state */
    wxButton* m_restoreButton = nullptr; /** Restore default order button */
    wxButton* m_showAllMeshesButton = nullptr; /** Show all meshes/shapes/matches button */
    wxButton* m_rerunPatchingButton = nullptr; /** Re-run patching button */
    wxCheckBox* m_checkBoxMO2 = nullptr; /** Checkbox to use MO2 loose file order */
    wxCheckBox* m_checkBoxHighlightNewMods = nullptr; /** Checkbox to highlight mods PG is seeing for the first time */
    wxCheckBox* m_checkBoxOnlyEnabledMods = nullptr; /** Checkbox to hide the disabled mods */
    wxTextCtrl* m_searchCtrl = nullptr; /** Search box used to quickly find mods by name */

    struct CachedModRow {
        std::wstring modName;
        wxString shaderString;
        bool isChecked = false;
        bool areMeshesIgnored = false;
    };

    std::vector<CachedModRow> m_cachedRows; /** Cached full mod list state used for filtering */

    /** Mod states as last saved: the mods follow the list live, so unsaved changes are found against this copy */
    std::unordered_map<std::wstring, PGModManager::ModState> m_savedModStates;

    std::unordered_set<DialogModConflictView*> m_openConflictDialogs; /** Modeless conflict windows currently open */

    // Sizes in DIPs (pixels at 100% scaling), scaled to the monitor's DPI with FromDIP() where they are used
    constexpr static int defaultWidth = 600;
    constexpr static int defaultHeight = 600;
    constexpr static int minWidthDIP = 600;
    constexpr static int minHeight = 400;
    constexpr static int defaultPadding = 20;
    constexpr static int defaultBorderDIP = 10;
    constexpr static int helpButtonFontSize = 12;
    constexpr static int helpButtonSize = 30;

    static inline const wxColour s_losingModColor { 255, 102, 102 };
    static inline const wxColour s_winningModColor { 204, 255, 102 };
    static inline const wxColour s_newModColor { 204, 153, 255 };

    static inline wxColour s_baseItemBgColor = *wxWHITE;
    static inline wxColour s_baseItemFgColor = *wxBLACK;

public:
    /**
     * @brief Construct a new Mod Sort Dialog object
     *
     * @param parent Parent window, or nullptr for a top-level dialog
     */
    explicit ModSortDialog(wxWindow* parent = nullptr);

    /**
     * @brief Destroy the Mod Sort Dialog object
     *
     * Closes any conflict viewer windows that are still open, since they hold
     * callbacks into this dialog and must not outlive it.
     */
    ~ModSortDialog() override;

    ModSortDialog(const ModSortDialog&) = delete;
    ModSortDialog& operator=(const ModSortDialog&) = delete;
    ModSortDialog(ModSortDialog&&) = delete;
    ModSortDialog& operator=(ModSortDialog&&) = delete;

private:
    // Event Handlers.

    /**
     * @brief Event handler that triggers when a tracked conflict viewer window is destroyed
     *
     * @param event wxWidgets event object
     */
    void onConflictViewDestroyed(wxWindowDestroyEvent& event);

    /**
     * @brief Event handler that triggers when an item is selected in the list (highlighting)
     *
     * @param event wxWidgets event object
     */
    void onItemSelected(wxListEvent& event);

    /**
     * @brief Event handler that triggers when an item is deselected in the list
     *
     * @param event wxWidgets event object
     */
    void onItemDeselected(wxListEvent& event);

    /**
     * @brief Event handler that triggers when an item is activated (double-clicked) in the list
     *
     * @param event wxWidgets event object
     */
    void onItemActivated(wxListEvent& event);

    /**
     * @brief Event handler that triggers when an item is dragged in the list
     *
     * @param event wxWidgets event object
     */
    void onItemDragged(PGCheckedDragListCtrlEvtItemDragged& event);

    /**
     * @brief Event handler that triggers when an item is checked/unchecked in the list
     *
     * @param event wxWidgets event object
     */
    void onItemChecked(PGCheckedDragListCtrlEvtItemChecked& event);

    /**
     * @brief Event handler that triggers when one or more items are toggled for mesh ignore state
     *
     * @param event wxWidgets event object
     */
    void onMeshesIgnoredChanged(PGCheckedDragListCtrlEvtMeshesIgnoredChanged& event);

    /**
     * @brief Event handler that triggers when the list control is resized
     *
     * @param event wxWidgets event object
     */
    void onListCtrlResize(wxSizeEvent& event);

    /**
     * @brief Close event handler
     *
     * @param event wxWidgets event object
     */
    void onClose(wxCloseEvent& event);

    /**
     * @brief Event handler that triggers when the Close button is pressed
     *
     * @param event wxWidgets event object
     */
    void onBtnClose(wxCommandEvent& event);

    /**
     * @brief Event handler that triggers when the OK button is pressed
     *
     * @param event wxWidgets event object
     */
    void onOkay(wxCommandEvent& event);

    /**
     * @brief Event handler that triggers when the Apply button is pressed
     *
     * @param event wxWidgets event object
     */
    void onApply(wxCommandEvent& event);

    /**
     * @brief Event handler that triggers when the Restore Default button is pressed
     *
     * @param event wxWidgets event object
     */
    void onRestoreDefault(wxCommandEvent& event);

    /**
     * @brief Event handler that triggers when the "Show All Meshes" button is pressed
     *
     * @param event wxWidgets event object
     */
    void onShowAllMeshes(wxCommandEvent& event);

    /**
     * @brief Event handler that triggers when the "Re-run Patching" button is pressed
     *
     * @param event wxWidgets event object
     */
    void onRerunPatching(wxCommandEvent& event);

    /**
     * @brief Event handler that triggers when the Discard Changes button is pressed
     *
     * @param event wxWidgets event object
     */
    void onDiscardChanges(wxCommandEvent& event);

    /**
     * @brief Event handler that triggers when the "Use MO2 Loose File Order" checkbox is changed
     *
     * @param event wxWidgets event object
     */
    void onUseMO2LooseFileOrderChange(wxCommandEvent& event);

    /**
     * @brief Event handler that triggers when the search text is changed
     *
     * @param event wxWidgets event object
     */
    void onSearchTextChanged(wxCommandEvent& event);

    /**
     * @brief Event handler that triggers when the "Highlight New Mods" checkbox is changed
     *
     * @param event wxWidgets event object
     */
    void onHighlightNewModsChange(wxCommandEvent& event);

    /**
     * @brief Event handler that triggers when the "Only Show Enabled Mods" checkbox is changed
     *
     * @param event wxWidgets event object
     */
    void onOnlyShowEnabledModsChange(wxCommandEvent& event);

    /**
     * @brief Open a modeless conflict view dialog and track it for live updates.
     */
    void openConflictView(const std::unordered_set<std::wstring>& selectedMods,
                          bool showAllMeshes = false);

    /**
     * @brief Refresh all open conflict dialogs to reflect in-memory mod state changes.
     */
    void refreshConflictViews();

    /**
     * @brief Build a mod priority list from the current live (unsaved) list state: every mod in visual order, enabled
     * or not.
     */
    [[nodiscard]] std::vector<std::shared_ptr<PGModManager::Mod>> liveModPriorityList() const;

    // Helpers.

    /**
     * @brief Sets the state of the "Use MO2 Loose File Order" checkbox based on whether MO2 is being used
     */
    void setMO2LooseFileOrderCheckboxState();

    /**
     * @brief Calculates the width of a column in the list
     *
     * @param colIndex Index of column to calculate
     * @return int Width of column
     */
    int calculateColumnWidth(int colIndex);

    /**
     * @brief Highlights the conflicting items for a selected mod
     */
    void highlightConflictingItems();

    /**
     * @brief Resets every row to the base colors, then re-applies the new-mod highlights
     */
    void clearAllHighlights();

    /**
     * @brief Highlights mods PG is seeing for the first time (not in modrules.json) in purple.
     *        No-op when the "Highlight New Mods" checkbox is unchecked or modrules.json did not exist at startup.
     */
    void applyNewModHighlights();

    /**
     * @brief Updates the mods in the PGModManager based on the current state of the list control
     */
    void updateMods();

    /**
     * @brief Updates mod states in memory only (without saving to disk).
     *        Called when mod order changes to reflect updates in real-time without requiring Apply.
     */
    void updateModStatesLive();

    /**
     * @brief Sets the mods back to the state they were last saved with, undoing the live updates of unsaved changes
     */
    void restoreSavedModStates();

    /**
     * @brief Fills the list control with the given mod list in its order, enabled and disabled mods alike. Mods without
     * shaders and without meshes are left out
     *
     * @param modList List of mods to fill the list control with
     * @param autoEnable If true, will autoenable any disabled mods that have shaders other than ShapeShader::None
     * @param shouldPreserveChecks If true, the checked and meshes-ignored state is taken from the rows currently in
     * the list (or the row cache) instead of from the mods
     */
    void fillListCtrl(const std::vector<std::shared_ptr<PGModManager::Mod>>& modList,
                      bool autoEnable = false,
                      bool shouldPreserveChecks = false);

    /**
     * @brief Rebuilds the cached rows from the currently visible list control state.
     */
    void rebuildCacheFromListCtrl();

    /**
     * @brief Merges currently visible list state into cache and updates visible-subset ordering.
     */
    void syncCacheFromListCtrl();

    /**
     * @brief Rebuilds the visible list control from cached rows and current search term.
     */
    void rebuildListCtrlFromCache();

    /**
     * @brief Returns trimmed lowercase search text.
     */
    [[nodiscard]] wxString activeSearchTerm() const;

    /**
     * @brief Returns whether the "Only Show Enabled Mods" checkbox hides the disabled mods.
     */
    [[nodiscard]] bool shouldShowOnlyEnabledMods() const;

    /**
     * @brief Returns whether the list control can leave cached rows out: a search term is typed or only the enabled
     * mods are shown.
     */
    [[nodiscard]] bool isListFiltered() const;

    /**
     * @brief Returns the names of the selected rows of the list control, in display order.
     */
    [[nodiscard]] std::vector<std::wstring> selectedModNames() const;

    /**
     * @brief Selects the rows of the list control with the given names and no others.
     *
     * @param modNames Names of the mods to select
     */
    void selectMods(const std::vector<std::wstring>& modNames);

    /**
     * @brief Moves the given mods of the full cached list right above or right below the mod they were dropped on,
     * in their order; every other row keeps its order. The rows the list control leaves out stay where they are, next
     * to the mods they were next to. Mods dropped on one of themselves gather where that one is.
     *
     * @param movedModNames Names of the mods that move
     * @param anchorModName Name of the mod they were dropped on
     * @param isAfterAnchor true to place them right below that mod, false for right above it
     */
    void moveCachedRowsNextTo(const std::vector<std::wstring>& movedModNames,
                              const std::wstring& anchorModName,
                              bool isAfterAnchor);

    /**
     * @brief Reorders the full cached list for a move-top or move-bottom action while search is active.
     *
     * @param selectedModNames Selected visible mod names in display order
     * @param moveToTop true to move to the top of the list, false to move to the bottom
     */
    void reorderCachedRowsFromFilteredMove(const std::vector<std::wstring>& selectedModNames,
                                           bool moveToTop);

    /**
     * @brief Checks whether the current list/checkbox state differs from the saved state (m_savedModStates and the
     * saved config)
     *
     * @return true if there are unsaved changes
     */
    [[nodiscard]] bool hasUnsavedChanges();

    /**
     * @brief Prompts the user to confirm closing when there are unsaved changes
     *
     * @return true if it is okay to close (no unsaved changes or user confirmed)
     */
    [[nodiscard]] bool confirmDiscardUnsavedChanges();

    /**
     * @brief Enables or disables the apply button based on whether there are unsaved changes
     */
    void updateApplyButtonState();

    /**
     * @brief Constructs a comma-separated string of shader names from a set of ShapeShader enums
     *
     * @param shaders Set of ShapeShader enums
     * @return wxString Comma-separated string of shader names
     */
    static wxString constructShaderString(const std::set<PGEnums::ShapeShader>& shaders);
};
