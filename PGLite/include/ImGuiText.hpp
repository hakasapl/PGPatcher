#pragma once

#include "PGTranslation.hpp"

#include <SKSEMenuFramework.h>

#include <cstddef>
#include <cstdio>
#include <string>
#include <vector>

namespace PGLite {
namespace ImGui = ImGuiMCP;
using ImGui::ImVec2;
using ImGui::ImVec4;
}

/// @brief Text helpers of the Dear ImGui windows of PGLite (Menu, Editor): translated strings with their printf
/// placeholders filled in, and Dear ImGui's text calls for a string drawn as it is.
namespace PGLite::ImGuiText {

/// @brief SMF exposes the buffer form of InputText. Resize the string before ImGui writes the edited UTF-8 text.
inline bool inputText(const char* label,
                      std::string& value)
{
    const auto resize = [](ImGui::ImGuiInputTextCallbackData* data) {
        auto& text = *static_cast<std::string*>(data->UserData);
        text.resize(static_cast<std::size_t>(data->BufTextLen));
        data->Buf = text.data();
        return 0;
    };
    return ImGui::InputText(
        label, value.data(), value.capacity() + 1, ImGui::ImGuiInputTextFlags_CallbackResize, resize, &value);
}

/**
 * @brief Ends what an exception left open in a window of PGLite, so that the drawing goes on after the window. SMF's
 * own windows are around it, and an unbalanced stack would break the pages of every other mod.
 *
 * @param window The window that was current when the drawing that threw started, begun by PGLite.
 */
inline void recoverWindow(const ImGui::ImGuiWindow* window)
{
    while (true) {
        // This ends a table, whose scrolling child is a window of its own.
        ImGui::ErrorCheckEndWindowRecover(nullptr, nullptr);
        const auto* const current = ImGui::GetCurrentWindowRead();
        if (current == window)
            return;

        if (current->Flags & ImGui::ImGuiWindowFlags_ChildWindow)
            ImGui::EndChild();
        else
            ImGui::End();
    }
}

/// @brief A string of the translation files (translations at the repository root), which both programs share.
inline std::string tr(const char* key) { return PGTranslation::tr(key); }

/// @brief A translated string with its one %s replaced by the argument.
inline std::string trFormat(const char* key,
                            const std::string& argument)
{
    return PGTranslation::trFormat(key, argument);
}

/// @brief The color of a note that wants attention, such as unsaved changes.
constexpr ImVec4 warningColor(1,
                              0.85F,
                              0.4F,
                              1);

/// @brief A translated string with its printf placeholders filled in, measured first so any length fits.
template<typename... Args>
std::string formatText(const std::string& text,
                       Args... args)
{
    // NOLINTBEGIN(cppcoreguidelines-pro-type-vararg)
    const int needed = std::snprintf(nullptr, 0, text.c_str(), args...);
    if (needed < 0)
        return text;

    std::vector<char> buffer(static_cast<std::size_t>(needed) + 1);
    std::snprintf(buffer.data(), buffer.size(), text.c_str(), args...);
    // NOLINTEND(cppcoreguidelines-pro-type-vararg)
    return buffer.data();
}

/// @brief A translated text with one printf count placeholder, as every translated string carries its placeholders.
inline std::string formatCount(const std::string& text,
                               std::size_t count)
{
    return formatText(text, count);
}

inline void textWrapped(const std::string& text)
{
    ImGui::TextWrapped("%s", text.c_str()); // NOLINT(cppcoreguidelines-pro-type-vararg)
}

inline void textColored(const ImVec4& color,
                        const std::string& text)
{
    ImGui::TextColored(color, "%s", text.c_str()); // NOLINT(cppcoreguidelines-pro-type-vararg)
}

inline void textDisabled(const std::string& text)
{
    ImGui::TextDisabled("%s", text.c_str()); // NOLINT(cppcoreguidelines-pro-type-vararg)
}

/// @brief A tooltip that shows the text as it is.
inline void tooltip(const std::string& text)
{
    ImGui::SetTooltip("%s", text.c_str()); // NOLINT(cppcoreguidelines-pro-type-vararg)
}

/// @brief textColored() that wraps at the edge of the window, as textWrapped() does.
inline void textColoredWrapped(const ImVec4& color,
                               const std::string& text)
{
    ImGui::PushTextWrapPos(0);
    textColored(color, text);
    ImGui::PopTextWrapPos();
}

/// @brief textDisabled() that wraps at the edge of the window, as textWrapped() does.
inline void textDisabledWrapped(const std::string& text)
{
    ImGui::PushTextWrapPos(0);
    textDisabled(text);
    ImGui::PopTextWrapPos();
}

}
