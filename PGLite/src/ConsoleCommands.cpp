#include "PCH.h"

#include "ConsoleCommands.hpp"

#include "Editor.hpp"
#include "Menu.hpp"
#include "PGTranslation.hpp"
#include "Runtime.hpp"
#include "Uses.hpp"
#include "util/Logger.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>
#include <windows.h>

namespace PGLite {

namespace {

/// @brief The callback of the console menu's Scaleform delegate that the menu calls with the line typed.
constexpr std::string_view executeCommandCallback = "ExecuteCommand";

/// @brief One command: the first word of a console line, and what it runs with the selected reference and the words
/// after the command.
struct Command {
    std::string_view name;
    const char* helpKey = nullptr;
    /// @brief The words the command takes after its name; more, or "help", get its help.
    std::size_t maxArguments = 0;
    void (*run)(RE::TESObjectREFR* selected,
                const std::vector<std::string>& arguments) = nullptr;
};

// The console menu lives for the session (kAlwaysOpen), and its delegate with it, so the callback is wrapped once per
// delegate: wrapping again over a plugin that wrapped it after PGLite would make the two call each other.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables)
RE::FxDelegateHandler::CallbackFn* s_original = nullptr;
/// @brief The game's own callback when PGLite found it in the slot, for a line that comes back to PGLite.
RE::FxDelegateHandler::CallbackFn* s_gameCallback = nullptr;
const RE::FxDelegate* s_wrappedDelegate = nullptr;
thread_local bool s_isInCallback = false;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

void print(const std::string& text)
{
    if (auto* const console = RE::ConsoleLog::GetSingleton())
        console->Print("%s", text.c_str()); // NOLINT(cppcoreguidelines-pro-type-vararg)
}

void printHelp(const Command& command) { print(std::string(command.name) + ": " + PGTranslation::tr(command.helpKey)); }

/// @brief Changes the block list for the mesh of the selected reference and says in the console what happened.
void setBlocked(RE::TESObjectREFR* reference,
                bool isBlocked)
{
    auto& runtime = Runtime::instance();
    const auto* const model = reference ? Uses::referenceModel(*reference) : nullptr;
    const auto meshPath = model ? runtime.originalMeshPath(*model) : std::filesystem::path();
    if (meshPath.empty()) {
        print(PGTranslation::tr("pglite.console.noMesh"));
        return;
    }

    const auto mesh = StringUtil::utf16toUTF8(meshPath.wstring());
    switch (runtime.setMeshBlocked(meshPath, isBlocked)) {
    case Runtime::BlockListChange::Added:
        Logger::info(L"Console: {} added to the mesh block list", meshPath.wstring());
        print(PGTranslation::trFormat("pglite.console.blocked", mesh));
        break;
    case Runtime::BlockListChange::Removed:
        Logger::info(L"Console: {} removed from the mesh block list", meshPath.wstring());
        print(PGTranslation::trFormat("pglite.console.allowed", mesh));
        break;
    case Runtime::BlockListChange::Unchanged:
        print(PGTranslation::trFormat(isBlocked ? "pglite.console.alreadyBlocked" : "pglite.console.notBlocked", mesh));
        break;
    case Runtime::BlockListChange::NotWritten:
        print(PGTranslation::tr("pglite.console.notWritten"));
        break;
    }
}

/// @brief The form an argument names by its form ID in hexadecimal, with or without 0x; nullptr for anything else.
RE::TESForm* formOf(std::string_view argument)
{
    if (argument.starts_with("0x") || argument.starts_with("0X"))
        argument.remove_prefix(2);
    const bool isFormID = !argument.empty() && argument.size() <= 8
        && std::ranges::all_of(argument, [](char ch) { return std::isxdigit(static_cast<unsigned char>(ch)) != 0; });
    if (!isFormID)
        return nullptr;

    return RE::TESForm::LookupByID(static_cast<RE::FormID>(std::stoul(std::string(argument), nullptr, 16)));
}

/// @brief The record model pgedit edits for a form: what a reference loads, a base's own model or an armor's male
/// world model. nullptr for an actor and a form without a model.
const RE::TESModel* editedModel(RE::TESForm& form)
{
    if (auto* const reference = form.As<RE::TESObjectREFR>())
        return Uses::referenceModel(*reference);

    return Uses::baseModel(form, false);
}

/// @brief The editor ID powerofthree's Tweaks keeps for a form the game dropped it of (bLoadEditorIDs): its export
/// GetFormEditorID, nullptr without the plugin.
using TweaksEditorIDFn = const char* (*)(std::uint32_t formID);

TweaksEditorIDFn tweaksEditorID()
{
    static const auto function = [] {
        auto* const module = GetModuleHandleW(L"po3_Tweaks.dll");
        return module ? reinterpret_cast<TweaksEditorIDFn>( // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
                            GetProcAddress(module, "GetFormEditorID"))
                      : nullptr;
    }();
    return function;
}

/// @brief The editor ID of a form: the game keeps those of a few record types, powerofthree's Tweaks the others when it
/// loads them. nullptr or empty without one.
const char* formEditorID(const RE::TESForm& form)
{
    if (const auto* const editorID = form.GetFormEditorID(); editorID && *editorID)
        return editorID;

    const auto function = tweaksEditorID();
    return function ? function(form.GetFormID()) : nullptr;
}

/// @brief The editor ID of a form, or of a reference's base when the reference has none; empty without one.
std::string editorIDOf(RE::TESForm& form)
{
    const char* editorID = formEditorID(form);
    if (!editorID || !*editorID) {
        auto* const reference = form.As<RE::TESObjectREFR>();
        const auto* const base = reference ? reference->GetBaseObject() : nullptr;
        editorID = base ? formEditorID(*base) : nullptr;
    }

    return editorID ? std::string(editorID) : std::string();
}

/// @brief Edits the named form or selected reference, or resumes the last edit when neither is given.
void edit(RE::TESObjectREFR* selected,
          const std::vector<std::string>& arguments)
{
    // The editor shows what it changes by reloading the meshes, which only MeshReloadFramework can.
    if (!Runtime::canReloadMeshes()) {
        print(PGTranslation::tr("pglite.console.editNeedsFramework"));
        return;
    }

    RE::TESForm* form = selected;
    if (!arguments.empty()) {
        form = formOf(arguments.front());
        if (!form) {
            print(PGTranslation::trFormat("pglite.console.editNotFound", arguments.front()));
            return;
        }
    }

    auto* const menu = Runtime::instance().menu();
    if (!menu || !menu->canEdit()) {
        print(PGTranslation::tr("pglite.console.editUnavailable"));
        return;
    }

    if (!form) {
        if (!menu->openEditor())
            print(PGTranslation::tr("pglite.console.editNoMesh"));
        return;
    }

    const auto* const model = editedModel(*form);
    auto loadPath = model ? Runtime::loadPath(*model) : std::string();
    if (loadPath.empty()) {
        print(PGTranslation::tr("pglite.console.editNoMesh"));
        return;
    }

    // The name with the form ID and the editor ID: "Barrel (0001A2B3) (BarrelEmpty01)".
    const auto* const name = form->GetName();
    const auto formID = std::format("{:08X}", form->GetFormID());
    auto label = name && *name ? std::format("{} ({})", name, formID) : formID;
    if (const auto editorID = editorIDOf(*form); !editorID.empty())
        label += std::format(" ({})", editorID);
    Logger::info("Console: editing the mesh of {}", label);
    print(PGTranslation::trFormat("pglite.console.editing", label));
    std::ignore = menu->openEditor({ .loadPath = std::move(loadPath), .label = std::move(label) });
}

constexpr std::array<Command, 3> commands = {
    Command {
        .name = "pgblock",
        .helpKey = "pglite.console.blockHelp",
        .run = [](RE::TESObjectREFR* selected, const std::vector<std::string>&) { setBlocked(selected, true); },
    },
    Command {
        .name = "pgallow",
        .helpKey = "pglite.console.allowHelp",
        .run = [](RE::TESObjectREFR* selected, const std::vector<std::string>&) { setBlocked(selected, false); },
    },
    Command {
        .name = "pgedit",
        .helpKey = "pglite.console.editHelp",
        .maxArguments = 1,
        .run = &edit,
    },
};

bool isSameWord(std::string_view a,
                std::string_view b)
{
    return std::ranges::equal(a, b, [](char left, char right) {
        return std::tolower(static_cast<unsigned char>(left)) == std::tolower(static_cast<unsigned char>(right));
    });
}

/// @brief The words of a console line, split at white space.
std::vector<std::string> wordsOf(std::string_view line)
{
    std::vector<std::string> words;
    std::string word;
    for (const char ch : line) {
        if (std::isspace(static_cast<unsigned char>(ch))) {
            if (!word.empty())
                words.push_back(std::exchange(word, { }));
        } else {
            word.push_back(ch);
        }
    }
    if (!word.empty())
        words.push_back(std::move(word));

    return words;
}

/// @brief The console menu's ExecuteCommand callback, wrapped: a line of a PGLite command runs on the main thread, any
/// other goes on to the callback that was in the slot.
void executeCommand(const RE::FxDelegateArgs& params)
{
    const char* const line = params.GetArgCount() && params[0].IsString() ? params[0].GetString() : nullptr;
    auto words = line ? wordsOf(line) : std::vector<std::string>();
    const Command* command = nullptr;
    for (const auto& entry : commands)
        if (!words.empty() && isSameWord(words.front(), entry.name))
            command = &entry;
    if (command) {
        // More words than the command takes, or help, get the command's help. The game's callback reads the selected
        // reference here too.
        words.erase(words.begin());
        const bool isHelp
            = (!words.empty() && isSameWord(words.front(), "help")) || words.size() > command->maxArguments;
        SKSE::GetTaskInterface()->AddTask(
            [command, isHelp, arguments = std::move(words), selected = RE::Console::GetSelectedRef()] {
                if (isHelp)
                    printHelp(*command);
                else
                    command->run(selected.get(), arguments);
            });
        return;
    }

    // A plugin that wrapped the callback again after PGLite and calls PGLite from there brings the line back here: the
    // game's own callback ends the loop when PGLite knows it, the line is dropped otherwise.
    if (s_isInCallback) {
        if (s_gameCallback) {
            s_gameCallback(params);
        } else {
            Logger::error("The console's {} callback loops through PGLite and another plugin, a console line is "
                          "dropped",
                          executeCommandCallback);
        }
        return;
    }

    if (s_original) {
        s_isInCallback = true;
        s_original(params);
        s_isInCallback = false;
    }
}

/// @brief Whether a callback is the game's own, in its executable, rather than another plugin's.
bool isInGame(RE::FxDelegateHandler::CallbackFn* callback)
{
    HMODULE module = nullptr;
    const auto flags = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the module a function is in.
    return GetModuleHandleExW(flags, reinterpret_cast<LPCWSTR>(callback), &module) != 0
        && module == GetModuleHandleW(nullptr);
}

/// @brief Puts PGLite's callback in the console menu's slot, once per delegate.
void wrapCallback()
{
    auto* const ui = RE::UI::GetSingleton();
    const auto menu = ui ? ui->GetMenu(RE::Console::MENU_NAME) : nullptr;
    if (!menu || !menu->fxDelegate || menu->fxDelegate.get() == s_wrappedDelegate)
        return;

    for (auto& entry : menu->fxDelegate->callbacks) {
        if (std::string_view(entry.first.c_str()) != executeCommandCallback)
            continue;

        auto& callback = entry.second.callback;
        if (callback != &executeCommand) {
            s_original = callback;
            if (isInGame(callback))
                s_gameCallback = callback;
            callback = &executeCommand;
        }
        s_wrappedDelegate = menu->fxDelegate.get();
        Logger::debug("The console's {} callback goes through PGLite", executeCommandCallback);
        return;
    }

    Logger::warn("The console menu has no {} callback: the PGLite console commands are not available",
                 executeCommandCallback);
}

class ConsoleMenuSink final : public RE::BSTEventSink<RE::MenuOpenCloseEvent> {
public:
    RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* event,
                                          RE::BSTEventSource<RE::MenuOpenCloseEvent>* /*source*/) override
    {
        if (event && event->opening && event->menuName == RE::Console::MENU_NAME)
            wrapCallback();

        return RE::BSEventNotifyControl::kContinue;
    }
};

}

void ConsoleCommands::install()
{
    static ConsoleMenuSink sink;
    if (auto* const ui = RE::UI::GetSingleton())
        ui->AddEventSink<RE::MenuOpenCloseEvent>(&sink);

    wrapCallback();
}

}
