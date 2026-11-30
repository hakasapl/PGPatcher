#include "GUI/ModSortDialog.hpp"

#include "GUI/DialogModConflictView.hpp"
#include "GUI/PGMessageBox.hpp"
#include "GUI/components/PGCheckedDragListCtrl.hpp"
#include "GUI/components/PGCheckedDragListCtrlEvtItemChecked.hpp"
#include "GUI/components/PGCheckedDragListCtrlEvtItemDragged.hpp"
#include "GUI/components/PGCheckedDragListCtrlEvtMeshesIgnoredChanged.hpp"
#include "PGConfig.hpp"
#include "PGGlobals.hpp"
#include "PGLocale.hpp"
#include "PGModManager.hpp"
#include "PGPatcher.hpp"
#include "PGPatcherGlobals.hpp"
#include "PGUI.hpp"
#include "pgutil/PGEnums.hpp"

#include <wx/gdicmn.h>
#include <wx/settings.h>
#include <wx/toplevel.h>
#include <wx/wx.h>

#include <algorithm>
#include <cstddef>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// Disable owning memory checks because wxWidgets will take care of deleting the objects.
// Disable convert member functions to static because these functions need to be non-static for wxWidgets.
// NOLINTBEGIN(cppcoreguidelines-owning-memory,readability-convert-member-functions-to-static)

// Class ModSortDialog.
ModSortDialog::ModSortDialog(wxWindow* parent)
    : wxDialog(parent,
               wxID_ANY,
               pgTr("conflictManager.title"),
               wxDefaultPosition,
               wxDefaultSize,
               wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER | wxMINIMIZE_BOX)
    , m_savedModStates(PGGlobals::pgmm()->modStates())
{
    const auto* pgc = PGPatcherGlobals::pgc();
    if (!pgc)
        throw std::runtime_error("PGConfig is null");

    SetIcons(PGUI::appIcons());

    // Pixel sizes are defined for 100% scaling, so scale them to the DPI of the monitor showing the dialog.
    const int defaultBorder = FromDIP(defaultBorderDIP);

    // Main sizer for the window.
    auto* mainSizer = new wxBoxSizer(wxVERTICAL);

    // Create the m_listCtrl.
    m_listCtrl = new PGCheckedDragListCtrl(
        this, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(defaultWidth, defaultHeight)), wxLC_REPORT);
    m_listCtrl->InsertColumn(0, pgTr("conflictManager.columns.mod"));
    m_listCtrl->InsertColumn(1, pgTr("conflictManager.columns.shader"));

    // Listctrl events.
    m_listCtrl->Bind(wxEVT_LIST_ITEM_SELECTED, &ModSortDialog::onItemSelected, this);
    m_listCtrl->Bind(wxEVT_LIST_ITEM_DESELECTED, &ModSortDialog::onItemDeselected, this);
    m_listCtrl->Bind(wxEVT_LIST_ITEM_ACTIVATED, &ModSortDialog::onItemActivated, this);

    m_listCtrl->Bind(pgEVT_CDLC_ITEM_DRAGGED, &ModSortDialog::onItemDragged, this);
    m_listCtrl->Bind(pgEVT_CDLC_ITEM_CHECKED, &ModSortDialog::onItemChecked, this);
    m_listCtrl->Bind(pgEVT_CDLC_MESHES_IGNORED_CHANGED, &ModSortDialog::onMeshesIgnoredChanged, this);

    m_listCtrl->Bind(wxEVT_SIZE, &ModSortDialog::onListCtrlResize, this);

    // Extend the list's own context menu with conflict/match actions.
    m_listCtrl->setContextMenuExtension([this](wxMenu& menu, const std::vector<long>& selectedIndices) {
        // Collect selected mod names.
        std::unordered_set<std::wstring> selectedMods;
        for (const long idx : selectedIndices)
            selectedMods.insert(m_listCtrl->GetItemText(idx).ToStdWstring());

        std::wstring selectedModName;
        if (selectedIndices.size() == 1)
            selectedModName = m_listCtrl->GetItemText(selectedIndices.front()).ToStdWstring();

        auto* showConflictsItem = menu.Append(wxID_ANY, pgTr("conflictManager.contextMenu.showConflicts"));
        auto* showMatchesItem = menu.Append(wxID_ANY, pgTr("conflictManager.contextMenu.showMatches"));
        menu.AppendSeparator();
        auto* openModFolderItem = menu.Append(wxID_ANY, pgTr("conflictManager.contextMenu.openModFolder"));
        if (!PGPatcher::hasConflictData()) {
            showConflictsItem->Enable(false);
            showMatchesItem->Enable(false);
        }
        if (selectedIndices.size() != 1)
            openModFolderItem->Enable(false);

        menu.Bind(
            wxEVT_MENU,
            [this, selectedMods](wxCommandEvent& /*evt*/) { openConflictView(selectedMods); },
            showConflictsItem->GetId());
        menu.Bind(
            wxEVT_MENU,
            [this, selectedMods](wxCommandEvent& /*evt*/) { openConflictView(selectedMods, true); },
            showMatchesItem->GetId());
        menu.Bind(
            wxEVT_MENU,
            [this, selectedModName](wxCommandEvent& /*evt*/) {
                if (selectedModName.empty())
                    return;

                try {
                    const auto* pgmm = PGGlobals::pgmm();
                    if (!pgmm)
                        return;

                    const auto mod = pgmm->mod(selectedModName);
                    if (mod && !mod->folder.empty())
                        wxLaunchDefaultApplication(wxString(mod->folder.wstring()));
                } catch (...) {
                    // Ignore lookup failures.
                }
            },
            openModFolderItem->GetId());
    });

    // Define base item BG color, which should always be the background color of the listbox (theme agnostic).
    s_baseItemBgColor = m_listCtrl->GetBackgroundColour();
    s_baseItemFgColor = m_listCtrl->GetForegroundColour();

    // Global events.
    Bind(wxEVT_CLOSE_WINDOW, &ModSortDialog::onClose, this);

    wxSizer* helpSizer = new wxBoxSizer(wxHORIZONTAL);

    // Add message at the top.
    const wxString message = pgTr("conflictManager.help");
    auto* messageText = new wxStaticText(this, wxID_ANY, message, wxDefaultPosition, wxDefaultSize, wxALIGN_LEFT);
    messageText->Wrap(FromDIP(defaultWidth - (2 * defaultPadding) - helpButtonSize
                              - defaultPadding)); // Wrap text based on dialog width with some padding
    helpSizer->Add(messageText, 0, wxALL, defaultBorder);

    // Add help ? button to the bottom right of the whole window that opens the wiki URL on click.
    auto* helpButton = new wxButton(this, wxID_ANY, "?");
    wxFont helpButtonFont = helpButton->GetFont();
    helpButtonFont.SetPointSize(helpButtonFontSize); // Set font size to 12
    helpButtonFont.SetWeight(wxFONTWEIGHT_BOLD);
    helpButton->SetFont(helpButtonFont);

    helpButton->SetToolTip(pgTr("conflictManager.helpButton.tooltip"));

    const wxSize helpBtnSize = FromDIP(wxSize(helpButtonSize, helpButtonSize));
    helpButton->SetMinSize(helpBtnSize);
    helpButton->SetMaxSize(helpBtnSize);

    helpButton->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        wxLaunchDefaultBrowser("https://github.com/hakasapl/PGPatcher/wiki/Conflict-Manager");
    });

    helpSizer->Add(helpButton, 0, wxLEFT | wxTOP | wxBOTTOM, defaultBorder);

    mainSizer->Add(helpSizer, 0, wxEXPAND | wxALL, 0);

    // Add "Show All Meshes" button below top help text and span dialog width.
    m_showAllMeshesButton = new wxButton(this, wxID_ANY, pgTr("conflictManager.showAllMeshes.label"));
    m_showAllMeshesButton->SetToolTip(pgTr("conflictManager.showAllMeshes.tooltip"));
    m_showAllMeshesButton->Bind(wxEVT_BUTTON, &ModSortDialog::onShowAllMeshes, this);
    mainSizer->Add(m_showAllMeshesButton, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, defaultBorder);

    // Add "Use MO2 Loose File Order" checkbox.
    if (pgc->params().modManager.type == PGModManager::ModManagerType::ModOrganizer2) {
        // Only show checkbox for MO2 users.
        m_checkBoxMO2 = new wxCheckBox(this, wxID_ANY, pgTr("conflictManager.lockMO2Order.label"), wxDefaultPosition);
        m_checkBoxMO2->SetToolTip(pgTr("conflictManager.lockMO2Order.tooltip"));
        m_checkBoxMO2->Bind(wxEVT_CHECKBOX, &ModSortDialog::onUseMO2LooseFileOrderChange, this);

        // Add to main sizer.
        mainSizer->Add(m_checkBoxMO2, 0, wxALL, defaultBorder);
    }

    // Add search box for quick contains-match filtering/selection.
    auto* searchSizer = new wxBoxSizer(wxHORIZONTAL);
    auto* searchLabel = new wxStaticText(this, wxID_ANY, pgTr("conflictManager.search.label"));
    searchSizer->Add(searchLabel, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, defaultBorder);

    m_searchCtrl = new wxTextCtrl(this, wxID_ANY);
    m_searchCtrl->SetHint(pgTr("conflictManager.search.hint"));
    m_searchCtrl->Bind(wxEVT_TEXT, &ModSortDialog::onSearchTextChanged, this);
    searchSizer->Add(m_searchCtrl, 1, wxEXPAND, 0);
    mainSizer->Add(searchSizer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, defaultBorder);

    // Add "Highlight New Mods" and "Only Show Enabled Mods" checkboxes below the search bar.
    auto* viewOptionsSizer = new wxBoxSizer(wxHORIZONTAL);
    m_checkBoxHighlightNewMods = new wxCheckBox(this, wxID_ANY, pgTr("conflictManager.highlightNewMods.label"));
    m_checkBoxHighlightNewMods->SetToolTip(pgTr("conflictManager.highlightNewMods.tooltip"));
    m_checkBoxHighlightNewMods->Bind(wxEVT_CHECKBOX, &ModSortDialog::onHighlightNewModsChange, this);
    viewOptionsSizer->Add(m_checkBoxHighlightNewMods, 0, wxRIGHT, defaultBorder);

    m_checkBoxOnlyEnabledMods = new wxCheckBox(this, wxID_ANY, pgTr("conflictManager.onlyShowEnabledMods.label"));
    m_checkBoxOnlyEnabledMods->SetToolTip(pgTr("conflictManager.onlyShowEnabledMods.tooltip"));
    m_checkBoxOnlyEnabledMods->Bind(wxEVT_CHECKBOX, &ModSortDialog::onOnlyShowEnabledModsChange, this);
    viewOptionsSizer->Add(m_checkBoxOnlyEnabledMods, 0, 0, 0);
    mainSizer->Add(viewOptionsSizer, 0, wxLEFT | wxRIGHT | wxBOTTOM, defaultBorder);

    // FONT for rects.
    wxFont rectFont = GetFont(); // start with current font
    static constexpr int rectLabelFontSize = 20;
    rectFont.SetPointSize(rectLabelFontSize); // increase by 4 points
    rectFont.SetWeight(wxFONTWEIGHT_BOLD);

    // TOP RECTANGLE.
    auto* topPanel = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize);
    topPanel->SetForegroundColour(*wxBLACK);
    topPanel->SetBackgroundColour(s_winningModColor);
    auto* topLabel = new wxStaticText(
        topPanel, wxID_ANY, pgTr("conflictManager.winningModsOnTop"), wxDefaultPosition, wxDefaultSize, wxALIGN_CENTER);
    topLabel->SetFont(rectFont);

    // Use a box sizer to center the text in the panel.
    auto* topSizer = new wxBoxSizer(wxHORIZONTAL);
    topSizer->Add(topLabel, 1, wxALIGN_CENTER | wxALL, FromDIP(2));
    topPanel->SetSizer(topSizer);

    // Add top rectangle to main sizer.
    mainSizer->Add(topPanel, 0, wxEXPAND | wxBOTTOM, 0); // No bottom border so it touches the list

    // Add List control.
    mainSizer->Add(m_listCtrl, 1, wxEXPAND | wxALL, 0);

    // BOTTOM RECTANGLE.
    auto* bottomPanel = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize);
    bottomPanel->SetForegroundColour(*wxBLACK);
    bottomPanel->SetBackgroundColour(s_losingModColor);
    auto* bottomLabel = new wxStaticText(bottomPanel,
                                         wxID_ANY,
                                         pgTr("conflictManager.losingModsOnBottom"),
                                         wxDefaultPosition,
                                         wxDefaultSize,
                                         wxALIGN_CENTER);

    bottomLabel->SetFont(rectFont);

    // Center the text in the panel.
    auto* bottomSizer = new wxBoxSizer(wxHORIZONTAL);
    bottomSizer->Add(bottomLabel, 1, wxALIGN_CENTER | wxALL, FromDIP(2));
    bottomPanel->SetSizer(bottomSizer);

    // Add bottom rectangle to main sizer.
    mainSizer->Add(bottomPanel, 0, wxEXPAND | wxTOP, 0); // No top border so it touches the list

    // Add re-run patching button above bottom action buttons.
    m_rerunPatchingButton = new wxButton(this, wxID_ANY, pgTr("conflictManager.buttons.saveAndUpdateOutput"));
    wxFont rerunButtonFont = m_rerunPatchingButton->GetFont();
    rerunButtonFont.SetPointSize(12);
    rerunButtonFont.SetWeight(wxFONTWEIGHT_BOLD);
    m_rerunPatchingButton->SetFont(rerunButtonFont);
    m_rerunPatchingButton->Bind(wxEVT_BUTTON, &ModSortDialog::onRerunPatching, this);
    mainSizer->Add(m_rerunPatchingButton, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, defaultBorder);

    // Create button sizer for horizontal layout.
    auto* buttonSizer = new wxBoxSizer(wxHORIZONTAL);

    static constexpr int bottomButtonSpacingDIP = 8;
    const int bottomButtonSpacing = FromDIP(bottomButtonSpacingDIP);

    // Add "Restore to Default Order" button.
    m_restoreButton = new wxButton(this, wxID_ANY, pgTr("conflictManager.restoreDefaultOrder.label"));
    buttonSizer->Add(m_restoreButton, 0, wxALL, bottomButtonSpacing);
    m_restoreButton->Bind(wxEVT_BUTTON, &ModSortDialog::onRestoreDefault, this);
    m_restoreButton->SetToolTip(pgTr("conflictManager.restoreDefaultOrder.tooltip"));

    // Add stretchable space.
    buttonSizer->AddStretchSpacer(1);

    // Add discard changes button.
    m_discardButton = new wxButton(this, wxID_ANY, pgTr("conflictManager.buttons.discardChanges"));
    buttonSizer->Add(m_discardButton, 0, wxALL, bottomButtonSpacing);
    m_discardButton->Bind(wxEVT_BUTTON, &ModSortDialog::onDiscardChanges, this);

    m_discardButton->Enable(false);

    // Add cancel button.
    auto* cancelButton = new wxButton(this, wxID_CANCEL, pgTr("common.cancel"));
    buttonSizer->Add(cancelButton, 0, wxALL, bottomButtonSpacing);
    cancelButton->Bind(wxEVT_BUTTON, &ModSortDialog::onBtnClose, this);

    // Add apply button.
    m_applyButton = new wxButton(this, wxID_APPLY, pgTr("conflictManager.buttons.apply"));
    buttonSizer->Add(m_applyButton, 0, wxALL, bottomButtonSpacing);
    m_applyButton->Bind(wxEVT_BUTTON, &ModSortDialog::onApply, this);

    // Disable apply button by default.
    m_applyButton->Enable(false);

    // Add OK button.
    auto* okButton = new wxButton(this, wxID_OK, pgTr("conflictManager.buttons.okay"));
    buttonSizer->Add(okButton, 0, wxALL, bottomButtonSpacing);
    okButton->Bind(wxEVT_BUTTON, &ModSortDialog::onOkay, this);

    // Add to main sizer.
    mainSizer->Add(buttonSizer, 0, wxEXPAND | wxALL, 0);

    // Fill contents.
    const auto* pgmm = PGGlobals::pgmm();
    fillListCtrl(pgmm->modsByPriority(), false);

    // Set checkbox state based on current config.
    if (m_checkBoxMO2)
        m_checkBoxMO2->SetValue(pgc->params().modManager.shouldUseMO2LooseFileOrder);
    setMO2LooseFileOrderCheckboxState();
    rebuildCacheFromListCtrl();
    rebuildListCtrlFromCache();

    // Calculate minimum width for each column.
    const int col1Width = calculateColumnWidth(1);
    m_listCtrl->SetColumnWidth(1, col1Width);
    const int scrollBarWidth = wxSystemSettings::GetMetric(wxSYS_VSCROLL_X, this);
    const int totalWidth
        = calculateColumnWidth(0) + col1Width + FromDIP(defaultPadding * 2) + scrollBarWidth; // Extra padding

    // Adjust dialog width to match the total width of columns and padding.
    SetSizeHints(FromDIP(minWidthDIP), FromDIP(minHeight), wxDefaultCoord, wxDefaultCoord); // Minimum width and height
    SetSize(totalWidth, FromDIP(defaultHeight)); // Set dialog size

    SetSizer(mainSizer);
}

ModSortDialog::~ModSortDialog()
{
    // Conflict viewers are modeless and parentless, so they are not destroyed with this
    // dialog automatically. They hold callbacks that capture "this" (the mod order
    // provider and the destroy-event handler), so they must be neutralized and closed
    // here to prevent use-after-free once this dialog is gone.
    for (auto* dlg : m_openConflictDialogs) {
        if (!dlg)
            continue;

        dlg->Unbind(wxEVT_DESTROY, &ModSortDialog::onConflictViewDestroyed, this);
        dlg->setModOrderProvider({ });
        if (!dlg->IsBeingDeleted())
            dlg->Destroy();
    }

    m_openConflictDialogs.clear();
}

// EVENT HANDLERS.

void ModSortDialog::onConflictViewDestroyed(wxWindowDestroyEvent& event)
{
    // Compare as wxWindow*: by the time this fires the viewer may already be partway through
    // destruction, so a downcast back to DialogModConflictView* is not guaranteed to succeed.
    const auto* const window = event.GetWindow();
    std::erase_if(m_openConflictDialogs, [window](const DialogModConflictView* dlg) { return dlg == window; });
    event.Skip();
}

void ModSortDialog::onItemSelected(wxListEvent& event)
{
    highlightConflictingItems(); // Highlight conflicts for the selected mod
    event.Skip();
}

void ModSortDialog::onItemDeselected(wxListEvent& event)
{
    highlightConflictingItems();
    event.Skip();
}

void ModSortDialog::onItemActivated(wxListEvent& event)
{
    const long idx = event.GetIndex();
    if (idx != wxNOT_FOUND) {
        std::unordered_set<std::wstring> selectedMod;
        selectedMod.insert(m_listCtrl->GetItemText(idx, 0).ToStdWstring());
        openConflictView(selectedMod, true);
    }
    event.Skip();
}

void ModSortDialog::onItemDragged(PGCheckedDragListCtrlEvtItemDragged& event)
{
    // A list that shows every row is the full order as moved. A filtered one is a part of it: the moved mods go right
    // above or right below the mod they were dropped on, the hidden rows staying where they are, and a move to the top
    // or the bottom goes to the top or the bottom of the full list.
    syncCacheFromListCtrl();

    if (isListFiltered()) {
        const auto movedModNames = selectedModNames();
        if (!movedModNames.empty()) {
            if (event.anchorText().IsEmpty()) {
                const bool shouldMoveToTop = event.newPosition() == 0;
                reorderCachedRowsFromFilteredMove(movedModNames, shouldMoveToTop);
            } else {
                moveCachedRowsNextTo(movedModNames, event.anchorText().ToStdWstring(), event.isAfterAnchor());
            }

            rebuildListCtrlFromCache();
            selectMods(movedModNames);
        }
    }

    updateModStatesLive();
    event.Skip();
}

void ModSortDialog::onItemChecked(PGCheckedDragListCtrlEvtItemChecked& event)
{
    // A checked or unchecked mod stays where it is, so the order (the MO2 order when it is locked) is kept as it is.
    syncCacheFromListCtrl();

    // A mod disabled while only the enabled mods are shown leaves the list.
    if (shouldShowOnlyEnabledMods()) {
        bool isAnyShownModDisabled = false;
        for (long i = 0; i < m_listCtrl->GetItemCount(); ++i) {
            if (!m_listCtrl->isChecked(i)) {
                isAnyShownModDisabled = true;
                break;
            }
        }

        if (isAnyShownModDisabled)
            rebuildListCtrlFromCache();
    }

    updateModStatesLive();
    event.Skip();
}

void ModSortDialog::onMeshesIgnoredChanged(PGCheckedDragListCtrlEvtMeshesIgnoredChanged& event)
{
    syncCacheFromListCtrl();
    updateModStatesLive();
    event.Skip();
}

void ModSortDialog::onListCtrlResize(wxSizeEvent& event)
{
    static constexpr int minColWidth = 50;

    const int totalWidth = m_listCtrl->GetClientSize().GetWidth();

    // Get the widths of the fixed columns.
    const int col1Width = m_listCtrl->GetColumnWidth(1);

    // Calculate remaining width for first column.
    int col0Width = totalWidth - col1Width - 2; // optional small padding for borders

    col0Width = std::max(col0Width, FromDIP(minColWidth)); // minimum width to avoid clipping

    m_listCtrl->SetColumnWidth(0, col0Width);

    event.Skip(); // allow default processing
}

void ModSortDialog::onClose(wxCloseEvent& event)
{
    if (event.CanVeto() && !confirmDiscardUnsavedChanges()) {
        event.Veto();
        return;
    }

    restoreSavedModStates();
    EndModal(wxID_CANCEL);
}

void ModSortDialog::onOkay([[maybe_unused]] wxCommandEvent& event)
{
    updateMods();
    EndModal(wxID_OK);
}

void ModSortDialog::onBtnClose([[maybe_unused]] wxCommandEvent& event)
{
    if (!confirmDiscardUnsavedChanges())
        return;

    restoreSavedModStates();
    EndModal(wxID_CANCEL);
}

bool ModSortDialog::confirmDiscardUnsavedChanges()
{
    if (!hasUnsavedChanges())
        return true;

    const int response = pgMessageBox(pgTr("conflictManager.confirmUnsavedChanges.message"),
                                      pgTr("conflictManager.confirmUnsavedChanges.title"),
                                      wxYES_NO | wxICON_QUESTION,
                                      this);
    return response == wxYES;
}

void ModSortDialog::onApply([[maybe_unused]] wxCommandEvent& event) { updateMods(); }

void ModSortDialog::onRestoreDefault([[maybe_unused]] wxCommandEvent& event)
{
    // Confirm with modal.
    const int response = pgMessageBox(pgTr("conflictManager.confirmRestoreDefaultOrder.message"),
                                      pgTr("conflictManager.confirmRestoreDefaultOrder.title"),
                                      wxYES_NO | wxICON_QUESTION,
                                      this);

    if (response == wxYES) {
        const auto* pgmm = PGGlobals::pgmm();
        fillListCtrl(pgmm->modsByDefaultOrder(), true);
        rebuildCacheFromListCtrl();
        rebuildListCtrlFromCache();
    }
}

void ModSortDialog::onShowAllMeshes([[maybe_unused]] wxCommandEvent& event)
{
    // Open conflict viewer in "show all meshes" mode.
    openConflictView({ }, true);
}

void ModSortDialog::openConflictView(const std::unordered_set<std::wstring>& selectedMods,
                                     bool showAllMeshes)
{
    auto* dlg = new DialogModConflictView(selectedMods, showAllMeshes);
    dlg->setModOrderProvider([this] { return liveModPriorityList(); });
    m_openConflictDialogs.insert(dlg);

    // Member-function handler (not a lambda) so the destructor can Unbind it when this
    // dialog is destroyed before the viewer.
    dlg->Bind(wxEVT_DESTROY, &ModSortDialog::onConflictViewDestroyed, this);

    dlg->Show();
    dlg->Raise();
}

void ModSortDialog::refreshConflictViews()
{
    std::vector<DialogModConflictView*> staleDialogs;
    staleDialogs.reserve(m_openConflictDialogs.size());

    for (auto* dlg : m_openConflictDialogs) {
        if (!dlg || dlg->IsBeingDeleted()) {
            staleDialogs.push_back(dlg);
            continue;
        }
        dlg->refreshDisplay();
    }

    for (auto* staleDialog : staleDialogs)
        m_openConflictDialogs.erase(staleDialog);
}

std::vector<std::shared_ptr<PGModManager::Mod>> ModSortDialog::liveModPriorityList() const
{
    const auto* pgmm = PGGlobals::pgmm();
    std::vector<std::shared_ptr<PGModManager::Mod>> result;
    result.reserve(m_cachedRows.size());

    // Every mod in visual order, enabled or not.
    for (const auto& row : m_cachedRows) {
        auto mod = pgmm->mod(row.modName);
        if (mod)
            result.push_back(std::move(mod));
    }
    return result;
}

void ModSortDialog::onRerunPatching([[maybe_unused]] wxCommandEvent& event)
{
    const int response = pgMessageBox(pgTr("conflictManager.confirmRerunPatching.message"),
                                      pgTr("conflictManager.confirmRerunPatching.title"),
                                      wxYES_NO | wxICON_QUESTION,
                                      this);
    if (response != wxYES)
        return;

    // Persist current mod state before re-running.
    updateMods();

    // Signal to the parent completion dialog that rerun was requested.
    EndModal(wxID_RETRY);
}

void ModSortDialog::onDiscardChanges([[maybe_unused]] wxCommandEvent& event)
{
    const int response = pgMessageBox(pgTr("conflictManager.confirmDiscardChanges.message"),
                                      pgTr("conflictManager.confirmDiscardChanges.title"),
                                      wxYES_NO | wxICON_QUESTION,
                                      this);

    if (response == wxYES) {
        // The mods follow the list live, so they are set back first and the list is filled from them.
        restoreSavedModStates();

        // Restore checkbox state.
        const auto* pgc = PGPatcherGlobals::pgc();
        if (!pgc)
            throw std::runtime_error("PGConfig is null");

        const auto currentParams = pgc->params();
        if (m_checkBoxMO2)
            m_checkBoxMO2->SetValue(currentParams.modManager.shouldUseMO2LooseFileOrder);

        const auto* pgmm = PGGlobals::pgmm();

        if (m_checkBoxMO2 && m_checkBoxMO2->IsChecked()) {
            // If MO2 loose file order is checked, reset to that.
            fillListCtrl(pgmm->modsByDefaultOrder(), false);
        } else {
            // Otherwise reset to current priority order.
            fillListCtrl(pgmm->modsByPriority(), false);
        }

        rebuildCacheFromListCtrl();
        rebuildListCtrlFromCache();
        refreshConflictViews();
    }
}

void ModSortDialog::onUseMO2LooseFileOrderChange(wxCommandEvent& event)
{
    syncCacheFromListCtrl();

    const bool mo2Locked = (m_checkBoxMO2 != nullptr && m_checkBoxMO2->IsChecked());

    setMO2LooseFileOrderCheckboxState();

    // Only rebuild cache directly from the list when the list is full/unfiltered (locking fills it with every mod).
    // Rebuilding from a filtered view would drop hidden rows and corrupt states.
    if (!isListFiltered() || mo2Locked)
        rebuildCacheFromListCtrl();

    rebuildListCtrlFromCache();
    updateApplyButtonState();

    event.Skip();
}

void ModSortDialog::onSearchTextChanged(wxCommandEvent& event)
{
    rebuildListCtrlFromCache();

    event.Skip();
}

void ModSortDialog::onHighlightNewModsChange(wxCommandEvent& event)
{
    // Reapplies base colors, new-mod highlights, and conflict highlights for the current selection.
    highlightConflictingItems();

    event.Skip();
}

void ModSortDialog::onOnlyShowEnabledModsChange(wxCommandEvent& event)
{
    // The cache holds every mod, so the list is rebuilt from it with or without the disabled ones.
    syncCacheFromListCtrl();
    rebuildListCtrlFromCache();

    event.Skip();
}

// HELPERS.

void ModSortDialog::setMO2LooseFileOrderCheckboxState()
{
    if (!m_checkBoxMO2)
        return;

    const bool isChecked = m_checkBoxMO2->IsChecked();
    if (isChecked) {
        const auto* pgmm = PGGlobals::pgmm();
        const auto modListByLooseOrder = pgmm->modsByDefaultOrder();
        fillListCtrl(modListByLooseOrder, false, true);

        // Disable restore order button.
        m_restoreButton->Enable(false);
    } else {
        // Enable restore order button.
        m_restoreButton->Enable(true);
    }

    const bool isSearchActive = !activeSearchTerm().IsEmpty();
    m_listCtrl->setDraggingEnabled(!isChecked && !isSearchActive);
    m_listCtrl->setContextMoveEnabled(!isChecked);
}

int ModSortDialog::calculateColumnWidth(int colIndex)
{
    int maxWidth = 0;
    wxClientDC dc(m_listCtrl);
    dc.SetFont(m_listCtrl->GetFont());

    for (int i = 0; i < m_listCtrl->GetItemCount(); ++i) {
        const wxString itemText = m_listCtrl->GetItemText(i, colIndex);
        int width = 0;
        int height = 0;
        dc.GetTextExtent(itemText, &width, &height);
        maxWidth = std::max(width, maxWidth);
    }
    return maxWidth + FromDIP(defaultPadding); // Add some padding
}

void ModSortDialog::highlightConflictingItems()
{
    // Clear previous highlights.
    clearAllHighlights();

    // Find all selected items.
    std::vector<std::wstring> selectedMods;
    long selIdx = -1;
    long selectionIdx = -1;
    while ((selIdx = m_listCtrl->GetNextItem(selIdx, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED)) != wxNOT_FOUND) {
        selectedMods.push_back(m_listCtrl->GetItemText(selIdx).ToStdWstring());

        if (selectionIdx == -1)
            selectionIdx = selIdx;
    }

    if (selectedMods.empty()) {
        clearAllHighlights();
        return;
    }

    const auto* pgmm = PGGlobals::pgmm();
    for (const auto& selectedMod : selectedMods) {
        // Highlight selected item and its conflicts.
        const auto mod = pgmm->mod(selectedMod);
        if (!mod)
            continue;

        const auto conflictSet = mod->conflicts;

        // Convert conflictSet to unordered set of strings.
        std::unordered_set<std::wstring> conflictSetStr;
        for (const auto& conflict : conflictSet)
            conflictSetStr.insert(conflict->name);

        // Apply highlights.
        for (long i = 0; i < m_listCtrl->GetItemCount(); ++i) {
            const std::wstring itemText = m_listCtrl->GetItemText(i).ToStdWstring();
            if (!conflictSetStr.contains(itemText))
                continue; // Skip non-conflicting items

            if (std::ranges::find(selectedMods, itemText) == selectedMods.end()) {
                m_listCtrl->SetItemTextColour(i, *wxBLACK);
                if (i < selectionIdx)
                    m_listCtrl->SetItemBackgroundColour(i, s_losingModColor); // Red-ish for conflicts above
                else
                    m_listCtrl->SetItemBackgroundColour(i, s_winningModColor); // Yellow-ish for conflicts below
            }
        }
    }
}

void ModSortDialog::clearAllHighlights()
{
    for (long i = 0; i < m_listCtrl->GetItemCount(); ++i) {
        m_listCtrl->SetItemBackgroundColour(i, s_baseItemBgColor);
        m_listCtrl->SetItemTextColour(i, s_baseItemFgColor);
    }

    // New-mod highlights are the base layer; conflict highlights are applied over them afterwards
    applyNewModHighlights();
}

void ModSortDialog::applyNewModHighlights()
{
    if (!m_checkBoxHighlightNewMods || !m_checkBoxHighlightNewMods->IsChecked())
        return;

    const auto* pgmm = PGGlobals::pgmm();
    if (!pgmm || !pgmm->hasLoadedModRules()) {
        // modrules.json did not exist when PG started, so every mod would be "new"; highlight nothing
        return;
    }

    for (long i = 0; i < m_listCtrl->GetItemCount(); ++i) {
        const auto mod = pgmm->mod(m_listCtrl->GetItemText(i).ToStdWstring());
        if (!mod || !mod->isNew)
            continue;

        m_listCtrl->SetItemBackgroundColour(i, s_newModColor);
        m_listCtrl->SetItemTextColour(i, *wxBLACK);
    }
}

void ModSortDialog::updateMods()
{
    syncCacheFromListCtrl();

    // Loop through each cached element and update the mod manager directory. Every mod gets the priority of its row,
    // a disabled one too, so it keeps its place.
    const auto* pgmm = PGGlobals::pgmm();
    const int itemCount = static_cast<int>(m_cachedRows.size());
    for (int i = 0; i < itemCount; ++i) {
        const auto& row = m_cachedRows.at(static_cast<size_t>(i));
        const auto mod = pgmm->mod(row.modName);
        if (!mod)
            continue;

        // Acquire lock to prevent data race with conflict viewer reading these fields.
        const std::unique_lock lock(mod->mutex);
        mod->isEnabled = row.isChecked;
        mod->priority = itemCount - i;
        mod->areMeshesIgnored = row.areMeshesIgnored;
    }

    // Save configs.
    auto* pgc = PGPatcherGlobals::pgc();
    if (!pgc)
        throw std::runtime_error("PGConfig is null");

    if (PGConfig::saveModConfig()) {
        m_savedModStates = pgmm->modStates();
    } else {
        // Critical dialog. The changes stay unsaved, so Apply can try again.
        pgMessageBox(pgTr("conflictManager.errors.saveModConfig"), pgTr("common.error"), wxOK | wxICON_ERROR, this);
    }

    auto currentParams = pgc->params();
    currentParams.modManager.shouldUseMO2LooseFileOrder = (m_checkBoxMO2 != nullptr && m_checkBoxMO2->IsChecked());
    pgc->setParams(currentParams);
    if (!pgc->saveUserConfig()) {
        // Critical dialog.
        pgMessageBox(pgTr("conflictManager.errors.saveUserConfig"), pgTr("common.error"), wxOK | wxICON_ERROR, this);
    }

    updateApplyButtonState();
}

void ModSortDialog::updateModStatesLive()
{
    // Update mod states in memory WITHOUT saving to disk.
    // This allows real-time reflection of changes in the conflict viewer without requiring Apply.
    syncCacheFromListCtrl();

    // Loop through each cached element and update the mod manager directory, as updateMods() does.
    const auto* pgmm = PGGlobals::pgmm();
    const int itemCount = static_cast<int>(m_cachedRows.size());
    for (int i = 0; i < itemCount; ++i) {
        const auto& row = m_cachedRows.at(static_cast<size_t>(i));
        const auto mod = pgmm->mod(row.modName);
        if (!mod)
            continue;

        // Aquire lock.
        const std::unique_lock lock(mod->mutex);
        mod->isEnabled = row.isChecked;
        mod->priority = itemCount - i;
        mod->areMeshesIgnored = row.areMeshesIgnored;
    }

    refreshConflictViews();

    updateApplyButtonState();
}

void ModSortDialog::restoreSavedModStates() { PGGlobals::pgmm()->setModStates(m_savedModStates); }

void ModSortDialog::fillListCtrl(const std::vector<std::shared_ptr<PGModManager::Mod>>& modList,
                                 bool autoEnable,
                                 bool shouldPreserveChecks)
{
    // Get unordered set of currently checked mods if preserveChecks is true from existing list ctrl.
    std::unordered_set<std::wstring> currentlyCheckedMods;
    std::unordered_set<std::wstring> currentlyIgnoredMeshMods;
    if (shouldPreserveChecks) {
        if (!m_cachedRows.empty()) {
            for (const auto& row : m_cachedRows) {
                if (row.isChecked)
                    currentlyCheckedMods.insert(row.modName);
                if (row.areMeshesIgnored)
                    currentlyIgnoredMeshMods.insert(row.modName);
            }
        } else {
            for (long i = 0; i < m_listCtrl->GetItemCount(); ++i) {
                if (m_listCtrl->isChecked(i))
                    currentlyCheckedMods.insert(m_listCtrl->GetItemText(i).ToStdWstring());
                if (m_listCtrl->areMeshesIgnored(i))
                    currentlyIgnoredMeshMods.insert(m_listCtrl->GetItemText(i).ToStdWstring());
            }
        }
    }

    m_listCtrl->Freeze();
    m_listCtrl->DeleteAllItems();

    long listIdx = 0;

    for (const auto& mod : modList) {
        const auto shaders = mod->shaders;
        if (shaders.empty() && !mod->hasMeshes) {
            // No shaders or meshes, so no need to include in list.
            continue;
        }

        bool modEnabled = mod->isEnabled;
        if (mod->isEnabled) {
            // Mod is enabled, check if it is currently checked.
            if (shouldPreserveChecks && !currentlyCheckedMods.contains(mod->name)) {
                // Mod was previously unchecked, so disable it.
                modEnabled = false;
            }
        } else {
            // See if we need to autoenable (max variant is greater than 1 which is NONE shader).
            if (autoEnable) {
                const bool hasNonNone = std::ranges::any_of(
                    shaders, [](PGEnums::ShapeShader s) { return s != PGEnums::ShapeShader::None; });
                if (hasNonNone)
                    modEnabled = true;
            }

            // See if we need to preserve checks and if this mod was previously checked.
            if (shouldPreserveChecks && currentlyCheckedMods.contains(mod->name))
                modEnabled = true;
        }

        // A disabled mod stays at its place in the list, unchecked.
        const long index = m_listCtrl->InsertItem(listIdx, mod->name);

        // Shader Column.
        m_listCtrl->SetItem(index, 1, constructShaderString(shaders));

        // Enable checkbox.
        m_listCtrl->check(index, modEnabled);

        // Set ignore meshes checkbox.
        if ((shouldPreserveChecks && currentlyIgnoredMeshMods.contains(mod->name))
            || (!shouldPreserveChecks && mod->areMeshesIgnored)) {
            // If preserving checks and the mod was previously ignoring meshes, keep it ignoring meshes.
            m_listCtrl->ignoreMeshes(index, true);
        }

        // Iterate listIdx.
        listIdx++;
    }

    m_listCtrl->Thaw();

    updateApplyButtonState();
}

void ModSortDialog::rebuildCacheFromListCtrl()
{
    m_cachedRows.clear();
    m_cachedRows.reserve(static_cast<size_t>(m_listCtrl->GetItemCount()));

    for (long i = 0; i < m_listCtrl->GetItemCount(); ++i) {
        const std::wstring modName = m_listCtrl->GetItemText(i, 0).ToStdWstring();
        m_cachedRows.push_back({
            .modName = modName,
            .shaderString = m_listCtrl->GetItemText(i, 1),
            .isChecked = m_listCtrl->isChecked(i),
            .areMeshesIgnored = m_listCtrl->areMeshesIgnored(i),
        });
    }
}

void ModSortDialog::syncCacheFromListCtrl()
{
    if (m_cachedRows.empty()) {
        rebuildCacheFromListCtrl();
        return;
    }

    std::vector<std::wstring> visibleOrder;
    visibleOrder.reserve(m_listCtrl->GetItemCount());

    std::unordered_map<std::wstring, CachedModRow> visibleState;
    visibleState.reserve(m_listCtrl->GetItemCount());

    for (long i = 0; i < m_listCtrl->GetItemCount(); ++i) {
        const std::wstring modName = m_listCtrl->GetItemText(i, 0).ToStdWstring();
        visibleOrder.push_back(modName);

        visibleState[modName] = {
            .modName = modName,
            .shaderString = m_listCtrl->GetItemText(i, 1),
            .isChecked = m_listCtrl->isChecked(i),
            .areMeshesIgnored = m_listCtrl->areMeshesIgnored(i),
        };
    }

    // First, merge visible row state.
    for (auto& row : m_cachedRows) {
        if (!visibleState.contains(row.modName))
            continue;

        const auto& visibleRow = visibleState.at(row.modName);
        row.shaderString = visibleRow.shaderString;
        row.isChecked = visibleRow.isChecked;
        row.areMeshesIgnored = visibleRow.areMeshesIgnored;
    }

    if (visibleOrder.size() == m_cachedRows.size()) {
        // Unfiltered mode: list control is authoritative for full order.
        std::unordered_map<std::wstring, CachedModRow> rowMap;
        rowMap.reserve(m_cachedRows.size());
        for (const auto& row : m_cachedRows)
            rowMap[row.modName] = row;

        std::vector<CachedModRow> newOrder;
        newOrder.reserve(m_cachedRows.size());
        for (const auto& modName : visibleOrder)
            if (rowMap.contains(modName))
                newOrder.push_back(rowMap.at(modName));

        m_cachedRows = std::move(newOrder);
        return;
    }

    // Filtered mode: the visible rows are a part of the list, which says nothing of where the hidden rows go. A move
    // in it is applied to the cache by onItemDragged(), so only the state is merged here.
}

void ModSortDialog::rebuildListCtrlFromCache()
{
    const wxString searchTerm = activeSearchTerm();
    const bool isOnlyShowingEnabledMods = shouldShowOnlyEnabledMods();
    std::vector<const CachedModRow*> matchingRows;
    matchingRows.reserve(m_cachedRows.size());

    for (const auto& row : m_cachedRows) {
        if (isOnlyShowingEnabledMods && !row.isChecked)
            continue;

        if (searchTerm.IsEmpty()) {
            matchingRows.push_back(&row);
            continue;
        }

        const wxString modName = wxString(row.modName).Lower();
        if (modName.Contains(searchTerm))
            matchingRows.push_back(&row);
    }

    const long savedTopItem = m_listCtrl->GetTopItem();
    m_listCtrl->Freeze();
    m_listCtrl->DeleteAllItems();

    long index = 0;
    for (const auto* row : matchingRows) {
        const long insertedIndex = m_listCtrl->InsertItem(index, row->modName);
        m_listCtrl->SetItem(insertedIndex, 1, row->shaderString);
        m_listCtrl->check(insertedIndex, row->isChecked);
        m_listCtrl->ignoreMeshes(insertedIndex, row->areMeshesIgnored);

        ++index;
    }

    m_listCtrl->Thaw();

    // Rebuilding drops all item colors, so reapply the new-mod highlights.
    applyNewModHighlights();

    if (savedTopItem > 0 && savedTopItem < m_listCtrl->GetItemCount()) {
        m_listCtrl->EnsureVisible(m_listCtrl->GetItemCount() - 1);
        m_listCtrl->EnsureVisible(savedTopItem);
    }

    const bool mo2Locked = m_checkBoxMO2 != nullptr && m_checkBoxMO2->IsChecked();
    if (m_restoreButton)
        m_restoreButton->Enable(!mo2Locked);

    m_listCtrl->setDraggingEnabled(!mo2Locked && searchTerm.IsEmpty());
    m_listCtrl->setContextMoveEnabled(!mo2Locked);
}

wxString ModSortDialog::activeSearchTerm() const
{
    if (!m_searchCtrl)
        return { };

    wxString term = m_searchCtrl->GetValue();
    term.Trim(true);
    term.Trim(false);
    return term.Lower();
}

bool ModSortDialog::shouldShowOnlyEnabledMods() const
{
    return m_checkBoxOnlyEnabledMods != nullptr && m_checkBoxOnlyEnabledMods->IsChecked();
}

bool ModSortDialog::isListFiltered() const { return !activeSearchTerm().IsEmpty() || shouldShowOnlyEnabledMods(); }

std::vector<std::wstring> ModSortDialog::selectedModNames() const
{
    std::vector<std::wstring> modNames;
    long selectedIdx = -1;
    while ((selectedIdx = m_listCtrl->GetNextItem(selectedIdx, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED)) != wxNOT_FOUND)
        modNames.push_back(m_listCtrl->GetItemText(selectedIdx, 0).ToStdWstring());

    return modNames;
}

void ModSortDialog::selectMods(const std::vector<std::wstring>& modNames)
{
    const std::unordered_set<std::wstring> modsToSelect(modNames.begin(), modNames.end());
    for (long i = 0; i < m_listCtrl->GetItemCount(); ++i) {
        const bool shouldSelect = modsToSelect.contains(m_listCtrl->GetItemText(i, 0).ToStdWstring());
        m_listCtrl->SetItemState(i, shouldSelect ? wxLIST_STATE_SELECTED : 0, wxLIST_STATE_SELECTED);
    }
}

void ModSortDialog::moveCachedRowsNextTo(const std::vector<std::wstring>& movedModNames,
                                         const std::wstring& anchorModName,
                                         bool isAfterAnchor)
{
    const std::unordered_set<std::wstring> movedMods(movedModNames.begin(), movedModNames.end());
    const bool isAnchorKnown = std::ranges::any_of(
        m_cachedRows, [&anchorModName](const CachedModRow& row) { return row.modName == anchorModName; });
    if (movedMods.empty() || !isAnchorKnown)
        return;

    // The moved rows keep the order they have in the list.
    std::vector<CachedModRow> movedRows;
    movedRows.reserve(movedMods.size());
    for (const auto& row : m_cachedRows)
        if (movedMods.contains(row.modName))
            movedRows.push_back(row);

    // Every other row keeps its place; the moved ones go in at the anchor, which is one of them when the mods were
    // dropped on themselves.
    std::vector<CachedModRow> reorderedRows;
    reorderedRows.reserve(m_cachedRows.size());
    for (const auto& row : m_cachedRows) {
        const bool isMoved = movedMods.contains(row.modName);
        if (row.modName != anchorModName) {
            if (!isMoved)
                reorderedRows.push_back(row);
            continue;
        }

        if (!isAfterAnchor)
            reorderedRows.insert(reorderedRows.end(), movedRows.begin(), movedRows.end());
        if (!isMoved)
            reorderedRows.push_back(row);
        if (isAfterAnchor)
            reorderedRows.insert(reorderedRows.end(), movedRows.begin(), movedRows.end());
    }

    m_cachedRows = std::move(reorderedRows);
}

void ModSortDialog::reorderCachedRowsFromFilteredMove(const std::vector<std::wstring>& selectedModNames,
                                                      bool moveToTop)
{
    if (selectedModNames.empty() || m_cachedRows.empty())
        return;

    const std::unordered_set<std::wstring> selectedMods(selectedModNames.begin(), selectedModNames.end());

    // The selected rows go to the top or the bottom of the whole list, enabled or not, and keep their order.
    std::vector<CachedModRow> selectedRows;
    std::vector<CachedModRow> unselectedRows;
    selectedRows.reserve(selectedMods.size());
    unselectedRows.reserve(m_cachedRows.size());

    for (const auto& row : m_cachedRows)
        if (selectedMods.contains(row.modName))
            selectedRows.push_back(row);
        else
            unselectedRows.push_back(row);

    std::vector<CachedModRow> reorderedRows;
    reorderedRows.reserve(m_cachedRows.size());

    if (moveToTop) {
        reorderedRows.insert(reorderedRows.end(), selectedRows.begin(), selectedRows.end());
        reorderedRows.insert(reorderedRows.end(), unselectedRows.begin(), unselectedRows.end());
    } else {
        reorderedRows.insert(reorderedRows.end(), unselectedRows.begin(), unselectedRows.end());
        reorderedRows.insert(reorderedRows.end(), selectedRows.begin(), selectedRows.end());
    }

    m_cachedRows = std::move(reorderedRows);
}

bool ModSortDialog::hasUnsavedChanges()
{
    syncCacheFromListCtrl();

    // Compare cached UI state against the saved state. The mods themselves follow the list live (for the conflict
    // viewer), so they cannot tell what changed.
    const int itemCount = static_cast<int>(m_cachedRows.size());
    for (int i = 0; i < itemCount; ++i) {
        const auto& row = m_cachedRows.at(static_cast<size_t>(i));
        const auto savedIt = m_savedModStates.find(row.modName);
        if (savedIt == m_savedModStates.end())
            return true;

        const auto& saved = savedIt->second;
        if (saved.isEnabled != row.isChecked)
            return true;

        if (saved.priority != itemCount - i)
            return true;

        if (saved.areMeshesIgnored != row.areMeshesIgnored)
            return true;
    }

    // Check any pgc settings.
    const auto* pgc = PGPatcherGlobals::pgc();
    if (!pgc)
        throw std::runtime_error("PGConfig is null");

    const auto currentParams = pgc->params();
    return m_checkBoxMO2 != nullptr
        && currentParams.modManager.shouldUseMO2LooseFileOrder != m_checkBoxMO2->IsChecked();
}

void ModSortDialog::updateApplyButtonState()
{
    const bool btnState = hasUnsavedChanges();

    m_applyButton->Enable(btnState);
    m_discardButton->Enable(btnState);
}

wxString ModSortDialog::constructShaderString(const std::set<PGEnums::ShapeShader>& shaders)
{
    wxString shaderStr;
    for (const auto& shader : shaders) {
        if (shader == PGEnums::ShapeShader::None)
            continue;

        if (!shaderStr.empty())
            shaderStr += ", ";
        shaderStr += PGEnums::strFromShader(shader);
    }
    return shaderStr;
}

// NOLINTEND(cppcoreguidelines-owning-memory,readability-convert-member-functions-to-static)
