#include "GUI/CompletionDialog.hpp"

#include "GUI/ModSortDialog.hpp"
#include "GUI/components/PGLogMessageListCtrl.hpp"
#include "PGConfig.hpp"
#include "PGLocale.hpp"
#include "PGModManager.hpp"
#include "PGPatcherGlobals.hpp"
#include "PGUI.hpp"
#include "util/FileUtil.hpp"

#include <wx/artprov.h>
#include <wx/collpane.h>
#include <wx/colour.h>
#include <wx/gdicmn.h>
#include <wx/listbase.h>
#include <wx/listctrl.h>
#include <wx/renderer.h>
#include <wx/toplevel.h>
#include <wx/wx.h>

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <unordered_map>

// Disable owning memory checks because wxWidgets will take care of deleting the objects.
// Disable convert member functions to static because these functions need to be non-static for wxWidgets.
// NOLINTBEGIN(cppcoreguidelines-owning-memory,readability-convert-member-functions-to-static)

namespace {

std::unordered_map<wxString,
                   bool>
ignoredMessagesConfig()
{
    std::unordered_map<wxString, bool> ignoredItems;

    if (!std::filesystem::exists(PGConfig::ignoredMessagesConfigFile()))
        return ignoredItems;

    nlohmann::json j;
    if (!FileUtil::getJSON(PGConfig::ignoredMessagesConfigFile(), j))
        throw std::runtime_error("Failed to parse ignored messages config JSON");

    if (!j.contains("ignored_messages") || !j["ignored_messages"].is_object())
        throw std::runtime_error("Invalid ignored messages config JSON format");

    for (const auto& item : j["ignored_messages"].items())
        ignoredItems[wxString::FromUTF8(item.key().c_str())] = item.value().get<bool>();

    return ignoredItems;
}

bool saveIgnoredMessagesConfig(const std::unordered_map<wxString,
                                                        bool>& ignoredItems)
{
    nlohmann::json j;
    j["ignored_messages"] = nlohmann::json::object();

    for (const auto& [key, value] : ignoredItems)
        j["ignored_messages"][std::string(key.ToUTF8().data())] = value;

    // Write to file.
    try {
        std::filesystem::create_directories(PGConfig::ignoredMessagesConfigFile().parent_path());
        FileUtil::saveJSON(PGConfig::ignoredMessagesConfigFile(), j, true);
    } catch (const std::exception& e) {
        spdlog::critical("Failed to save ignored messages config: {}", e.what());
        return false;
    }

    return true;
}

wxString buildCompletionMessage(const long long& timeTaken)
{
    const auto outputPath = PGConfig::resolveExeRelativePath(PGPatcherGlobals::pgc()->params().output.dir);
    return wxString::Format(pgTr("completion.message"), timeTaken, wxString(outputPath.wstring()));
}

// The native renderer draws the pane header's collapse arrow with the light theme regardless of the app appearance,
// so in dark mode repaint the header with the generic renderer, which uses the control's foreground colour.
void fixCollapsiblePaneHeaderDarkMode(wxCollapsiblePane* pane)
{
    if (!PGPatcherGlobals::isDarkMode())
        return;

    auto* header = pane->GetControlWidget();
    if (!header)
        return;

    header->Bind(wxEVT_PAINT, [header, pane](wxPaintEvent&) {
        wxPaintDC dc(header);
        dc.SetBackground(wxBrush(header->GetBackgroundColour()));
        dc.Clear();
        dc.SetFont(header->GetFont());
        dc.SetTextForeground(header->GetForegroundColour());

        const wxRect rect(wxPoint(0, 0), header->GetClientSize());

        const wxSize btnSize = wxRendererNative::Get().GetCollapseButtonSize(header, dc);
        wxRect btnRect(wxPoint(0, 0), btnSize);
        btnRect = btnRect.CenterIn(rect, wxVERTICAL);

        const int flags = pane->IsExpanded() ? wxCONTROL_EXPANDED : 0;
        wxRendererNative::GetGeneric().DrawCollapseButton(header, dc, btnRect, flags);

        wxString text;
        const int indexAccel = wxControl::FindAccelIndex(header->GetLabel(), &text);
        wxRect textRect(wxPoint(btnSize.x + header->FromDIP(2), 0), dc.GetTextExtent(text));
        textRect = textRect.CenterIn(rect, wxVERTICAL);
        dc.DrawLabel(text, textRect, wxALIGN_CENTRE_VERTICAL, indexAccel);

        if (header->HasFocus())
            wxRendererNative::Get().DrawFocusRect(header, dc, textRect.Inflate(1), flags);
    });
}
} // namespace

CompletionDialog::CompletionDialog(const long long& timeTaken)
    : wxDialog(nullptr,
               wxID_ANY,
               pgTr("completion.title"),
               wxDefaultPosition,
               wxDefaultSize,
               wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER | wxMINIMIZE_BOX)
{
    SetIcons(PGUI::appIcons());

    // Get config.
    const auto outputPath = PGConfig::resolveExeRelativePath(PGPatcherGlobals::pgc()->params().output.dir);

    // Pixel sizes are defined for 100% scaling, so scale them to the DPI of the monitor showing the dialog.
    const int borderSize = FromDIP(borderSizeDIP);

    // Calculate required width based on path length.
    const wxClientDC dc(this);
    const wxSize pathSize = dc.GetTextExtent(outputPath.wstring());
    const int requiredWidth
        = std::max(FromDIP(minWidthDIP), pathSize.GetWidth() + FromDIP(60)); // +60 for icon and padding

    // Main sizer.
    auto* mainSizer = new wxBoxSizer(wxVERTICAL);

    // Horizontal sizer for icon and text.
    auto* contentSizer = new wxBoxSizer(wxHORIZONTAL);

    // Add information icon (a bitmap bundle, so that it is rendered at the size matching the monitor's DPI).
    auto* icon
        = new wxStaticBitmap(this, wxID_ANY, wxArtProvider::GetBitmapBundle(wxART_INFORMATION, wxART_MESSAGE_BOX));
    contentSizer->Add(icon, 0, wxTOP | wxLEFT | wxBOTTOM | wxALIGN_CENTER_VERTICAL, borderSize);

    // Text.
    m_completionText = new wxStaticText(this, wxID_ANY, buildCompletionMessage(timeTaken));
    m_completionText->Wrap(requiredWidth
                           - FromDIP(80 + helpButtonSize + (borderSizeDIP * 2))); // Wrap based on calculated width
    contentSizer->Add(m_completionText, 1, wxALL | wxALIGN_CENTER_VERTICAL, FromDIP(15));

    mainSizer->Add(contentSizer, 0, wxEXPAND);

    // WARNINGS.
    auto* warningsCtrl = new wxCollapsiblePane(this,
                                               wxID_ANY,
                                               pgTr("completion.showWarnings"),
                                               wxDefaultPosition,
                                               wxDefaultSize,
                                               wxCP_DEFAULT_STYLE | wxCP_NO_TLW_RESIZE);
    fixCollapsiblePaneHeaderDarkMode(warningsCtrl);

    m_warnListCtrl = new PGLogMessageListCtrl(warningsCtrl->GetPane(), wxID_ANY);
    m_warnListCtrl->Bind(s_evtPGLogIgnoreChanged, [this, warningsCtrl](wxCommandEvent&) {
        const auto numWarnings = m_warnListCtrl->numUnignoredMessages();
        warningsCtrl->SetLabel(wxString::Format(pgTr("completion.showWarningsCount"), static_cast<int>(numWarnings)));

        warningsCtrl->Refresh();
        warningsCtrl->Update();
    });

    // Get existing ignore messages.
    const auto ignoreMap = ignoredMessagesConfig();
    m_warnListCtrl->setIgnoreMap(ignoreMap);
    m_warnListCtrl->setLogMessages(PGPatcherGlobals::wxLoggerSink()->warningMessages());
    setupLogMessagePane(warningsCtrl, m_warnListCtrl);

    mainSizer->Add(warningsCtrl, 1, wxEXPAND, 0);

    // ERRORS.
    auto* errorsCtrl = new wxCollapsiblePane(this,
                                             wxID_ANY,
                                             pgTr("completion.showErrors"),
                                             wxDefaultPosition,
                                             wxDefaultSize,
                                             wxCP_DEFAULT_STYLE | wxCP_NO_TLW_RESIZE);
    fixCollapsiblePaneHeaderDarkMode(errorsCtrl);
    m_errListCtrl = new PGLogMessageListCtrl(errorsCtrl->GetPane(), wxID_ANY, false);
    m_errListCtrl->Bind(s_evtPGLogIgnoreChanged, [this, errorsCtrl](wxCommandEvent&) {
        const auto numErrors = m_errListCtrl->numUnignoredMessages();
        errorsCtrl->SetLabel(wxString::Format(pgTr("completion.showErrorsCount"), static_cast<int>(numErrors)));

        errorsCtrl->Refresh();
        errorsCtrl->Update();
    });

    m_errListCtrl->setLogMessages(PGPatcherGlobals::wxLoggerSink()->errorMessages());
    setupLogMessagePane(errorsCtrl, m_errListCtrl, false);

    mainSizer->Add(errorsCtrl, 1, wxEXPAND, 0);

    // Show mod conflicts / order button (hidden when no conflict manager is configured).
    const auto& modManagerType = PGPatcherGlobals::pgc()->params().modManager.type;
    if (modManagerType != PGModManager::ModManagerType::None) {
        auto* showModConflictsButton = new wxButton(this, wxID_ANY, pgTr("completion.conflictManager"));
        showModConflictsButton->Bind(wxEVT_BUTTON, &CompletionDialog::onShowModConflicts, this);
        mainSizer->Add(showModConflictsButton, 0, wxLEFT | wxRIGHT | wxTOP | wxEXPAND, borderSize);
    }

    // Buttons sizer.
    auto* buttonSizer = new wxBoxSizer(wxHORIZONTAL);

    // Add help ? button to the bottom right of the whole window that opens the wiki URL on click.
    auto* helpButton = new wxButton(this, wxID_ANY, "?");
    wxFont helpButtonFont = helpButton->GetFont();
    helpButtonFont.SetWeight(wxFONTWEIGHT_BOLD);
    helpButton->SetFont(helpButtonFont);

    helpButton->SetToolTip(pgTr("completion.helpButton.tooltip"));

    const wxSize helpBtnSize = wxSize(FromDIP(helpButtonSize), helpButton->GetSize().GetHeight());
    helpButton->SetMinSize(helpBtnSize);
    helpButton->SetMaxSize(helpBtnSize);

    helpButton->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        wxLaunchDefaultBrowser("https://github.com/hakasapl/PGPatcher/wiki/Error-Message-Guide");
    });

    buttonSizer->Add(helpButton, 0, wxALL, borderSize);

    // OK button.
    auto* okButton = new wxButton(this, wxID_ANY, pgTr("common.ok"));
    okButton->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        saveIgnoredMessagesToConfig();
        EndModal(wxID_OK); // then close
    });
    buttonSizer->Add(okButton, 0, wxALL, borderSize);

    // Open File Location button.
    auto* openFileLocationButton = new wxButton(this, wxID_ANY, pgTr("completion.openOutputLocation"));
    openFileLocationButton->Bind(wxEVT_BUTTON, &CompletionDialog::onOpenOutputLocation, this);
    buttonSizer->Add(openFileLocationButton, 0, wxALL, borderSize);

    // Open Log file button.
    auto* openLogFileButton = new wxButton(this, wxID_ANY, pgTr("completion.openLogFile"));
    openLogFileButton->Bind(wxEVT_BUTTON, &CompletionDialog::onOpenLogFile, this);
    buttonSizer->Add(openLogFileButton, 0, wxALL, borderSize);

    mainSizer->Add(buttonSizer, 0, wxALIGN_CENTER_HORIZONTAL);

    SetSizerAndFit(mainSizer); // This automatically sizes the dialog to fit content

    Bind(wxEVT_CHAR_HOOK, [this](wxKeyEvent& evt) {
        if (evt.GetKeyCode() == WXK_ESCAPE)
            Close(); // acts like the X button
        else
            evt.Skip(); // allow other keys to behave normally
    });
    Bind(wxEVT_CLOSE_WINDOW, [](wxCloseEvent& evt) {
        evt.Skip(); // allow normal close without running pre-close logic
    });

    // Set min/max size based on fitted size.
    m_collapsedSize = GetSize();
    SetSizeHints(m_collapsedSize, wxSize(-1, m_collapsedSize.GetHeight()));

    Centre(); // Center the dialog on screen
}

int CompletionDialog::ShowModal()
{
    // Reset size and collapse everything.
    for (auto* child : GetChildren())
        if (auto* pane = wxDynamicCast(child, wxCollapsiblePane))
            pane->Collapse();

    if (auto* topSizer = GetSizer(); topSizer) {
        for (size_t i = 0; i < topSizer->GetItemCount(); ++i) {
            auto* item = topSizer->GetItem(i);
            const auto* collPane = wxDynamicCast(item->GetWindow(), wxCollapsiblePane);
            if (collPane)
                item->SetProportion(0);
        }
    }

    SetSizeHints(m_collapsedSize, wxSize(-1, m_collapsedSize.GetHeight()));
    Layout();
    SetSize(m_collapsedSize);

    wxBell();
    return wxDialog::ShowModal();
}

void CompletionDialog::updateTimingInfo(const long long& timeTaken)
{
    // Update the text with the new timing info.
    m_completionText->SetLabel(buildCompletionMessage(timeTaken));
    Layout(); // Re-layout to accommodate new text size
}

void CompletionDialog::refreshLogMessages()
{
    // Repopulating the lists also fires s_evtPGLogIgnoreChanged, which updates the
    // "Show Warnings (N)" / "Show Errors (N)" pane labels bound in the constructor.
    m_warnListCtrl->setLogMessages(PGPatcherGlobals::wxLoggerSink()->warningMessages());
    m_errListCtrl->setLogMessages(PGPatcherGlobals::wxLoggerSink()->errorMessages());
}

void CompletionDialog::setupLogMessagePane(wxCollapsiblePane* pane,
                                           PGLogMessageListCtrl* listCtrl,
                                           bool ignoreCheckbox)
{
    if (!pane || !listCtrl)
        throw std::invalid_argument("pane and listCtrl cannot be null");

    // Limit number of visible items before scrolling (sizes in DIPs, scaled to the monitor's DPI).
    static constexpr int listSizeDIP = 150;
    static constexpr int checkboxBorderDIP = 5;
    const int listSize = FromDIP(listSizeDIP);
    const int checkboxBorder = FromDIP(checkboxBorderDIP);
    listCtrl->SetMinSize(wxSize(-1, listSize));

    // Sizer for collapsible pane.
    auto* parentSizer = new wxBoxSizer(wxVERTICAL);

    // Checkbox for showing ignored warnings.
    int checkboxHeight = 0;
    if (ignoreCheckbox) {
        auto* checkboxShowIgnored = new wxCheckBox(pane->GetPane(), wxID_ANY, pgTr("completion.showIgnoredWarnings"));
        checkboxShowIgnored->SetValue(false);

        // Bind checkbox event.
        checkboxShowIgnored->Bind(wxEVT_CHECKBOX,
                                  [listCtrl](wxCommandEvent& evt) { listCtrl->setShowIgnored(evt.IsChecked()); });

        // Add checkbox to the sizer first, so it appears above the list.
        parentSizer->Add(checkboxShowIgnored, 0, wxALL | wxEXPAND, checkboxBorder);

        // Get height for later size calculations.
        checkboxHeight = checkboxShowIgnored->GetSize().GetHeight() + (2 * checkboxBorder);
    }

    const int expandDelta = listSize + checkboxBorder + checkboxHeight;

    // Add the list control below.
    parentSizer->Add(listCtrl, 1, wxEXPAND);

    pane->GetPane()->SetSizer(parentSizer);

    // Collapsible pane expand/shrink handling.
    pane->Bind(wxEVT_COLLAPSIBLEPANE_CHANGED, [this, pane, expandDelta](wxCollapsiblePaneEvent&) {
        wxSize dlgSize = this->GetSize();
        wxSize dlgMinSize = this->GetMinSize();
        if (pane->IsExpanded()) {
            dlgSize.SetHeight(dlgSize.GetHeight() + expandDelta);
            dlgMinSize.SetHeight(dlgMinSize.GetHeight() + expandDelta);
        } else {
            dlgSize.SetHeight(dlgSize.GetHeight() - expandDelta);
            dlgMinSize.SetHeight(dlgMinSize.GetHeight() - expandDelta);
        }

        // Give resize growth only to expanded collapsible panes.
        bool hasExpandedPane = false;
        if (auto* topSizer = this->GetSizer(); topSizer) {
            for (size_t i = 0; i < topSizer->GetItemCount(); ++i) {
                auto* itemWindow = topSizer->GetItem(i)->GetWindow();
                const auto* collPane = wxDynamicCast(itemWindow, wxCollapsiblePane);
                if (collPane && collPane->IsExpanded()) {
                    hasExpandedPane = true;
                    break;
                }
            }

            for (size_t i = 0; i < topSizer->GetItemCount(); ++i) {
                auto* item = topSizer->GetItem(i);
                const auto* collPane = wxDynamicCast(item->GetWindow(), wxCollapsiblePane);
                if (collPane)
                    item->SetProportion((hasExpandedPane && collPane->IsExpanded()) ? 1 : 0);
            }
        }

        if (hasExpandedPane) {
            // Keep minimum height in sync with expanded pane state so users can't resize below visible content.
            const int expandedMinHeight = std::max(m_collapsedSize.GetHeight(), dlgMinSize.GetHeight());
            this->SetSizeHints(wxSize(m_collapsedSize.GetWidth(), expandedMinHeight), wxSize(-1, -1));
        } else {
            // If no panes are expanded, reset to original size to prevent weird resizing behavior.
            dlgSize.SetHeight(m_collapsedSize.GetHeight());
            this->SetSizeHints(m_collapsedSize, wxSize(-1, m_collapsedSize.GetHeight()));
        }

        this->SetSize(dlgSize);
        this->Layout();
    });
}

void CompletionDialog::onOpenOutputLocation([[maybe_unused]] wxCommandEvent& event)
{
    saveIgnoredMessagesToConfig();

    const auto outputPath = PGConfig::resolveExeRelativePath(PGPatcherGlobals::pgc()->params().output.dir);
    wxLaunchDefaultApplication(outputPath.wstring());

    // Close dialog.
    EndModal(wxID_OK);
}

void CompletionDialog::onOpenLogFile([[maybe_unused]] wxCommandEvent& event)
{
    saveIgnoredMessagesToConfig();

    const auto logFilePath = PGPatcherGlobals::exePath() / "log" / "PGPatcher.log";
    wxLaunchDefaultApplication(logFilePath.wstring());

    // Close dialog.
    EndModal(wxID_OK);
}

void CompletionDialog::onShowModConflicts([[maybe_unused]] wxCommandEvent& event)
{
    saveIgnoredMessagesToConfig();

    ModSortDialog dialog(this);
    const int result = dialog.ShowModal();
    if (result == wxID_RETRY)
        EndModal(wxID_RETRY);
}

void CompletionDialog::saveIgnoredMessagesToConfig()
{
    // Combine ignore maps from both lists.
    const auto ignoreMap = m_warnListCtrl->ignoreMap();
    // Save to config.
    saveIgnoredMessagesConfig(ignoreMap);
}

// NOLINTEND(cppcoreguidelines-owning-memory,readability-convert-member-functions-to-static)
