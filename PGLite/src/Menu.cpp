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

#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_internal.h>
#include <imgui_stdlib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <d3d11.h>
#include <exception>
#include <filesystem>
#include <format>
#include <mutex>
#include <optional>
#include <set>
#include <shared_mutex>
#include <shlobj.h>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>
#include <windows.h>

namespace PGLite {

namespace {

constexpr std::uint32_t escapeScanCode = 0x01;
constexpr std::uint32_t mouseWheelUp = 8;
constexpr std::uint32_t mouseWheelDown = 9;
constexpr unsigned mouseButtonCount = 5;
constexpr float minDeltaTime = 1.0F / 1000;
constexpr float referenceHeight = 1080;
constexpr float fontSize = 18;
/// @brief The first code point the Latin and Cyrillic font does not cover.
constexpr ImWchar firstCJKCodePoint = 0x2E80;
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

/// @brief A font of the Windows installation (Segoe UI, and Microsoft YaHei merged for the Chinese translation).
std::string fontPath(const wchar_t* fileName)
{
    std::filesystem::path folder = L"C:\\Windows\\Fonts";
    wchar_t* buffer = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Fonts, 0, nullptr, &buffer)) && buffer) {
        folder = buffer;
        CoTaskMemFree(buffer);
    }

    return StringUtil::utf16toUTF8((folder / fileName).wstring());
}

/// @brief Whether the current font has a glyph for every character of a UTF-8 text.
bool canDrawText(const std::string& text)
{
    auto* const font = ImGui::GetFont();
    // Dear ImGui's UTF-8 decoder walks the characters of the text.
    // NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    const char* it = text.data();
    const char* const end = text.data() + text.size();
    while (it < end) {
        unsigned codePoint = 0;
        it += ImTextCharFromUtf8(&codePoint, it, end);
        // NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)
        if (codePoint && !font->FindGlyphNoFallback(static_cast<ImWchar>(codePoint)))
            return false;
    }

    return true;
}

using ImGuiText::formatCount;
using ImGuiText::formatText;
using ImGuiText::textColored;
using ImGuiText::textDisabled;
using ImGuiText::textWrapped;
using ImGuiText::tr;
using ImGuiText::warningColor;

/// @brief The ImGui key of a DirectInput scan code, ImGuiKey_None for keys the menu does not use.
ImGuiKey imguiKeyOf(std::uint32_t scanCode)
{
    switch (scanCode) {
    case 0x01:
        return ImGuiKey_Escape;
    case 0x02:
        return ImGuiKey_1;
    case 0x03:
        return ImGuiKey_2;
    case 0x04:
        return ImGuiKey_3;
    case 0x05:
        return ImGuiKey_4;
    case 0x06:
        return ImGuiKey_5;
    case 0x07:
        return ImGuiKey_6;
    case 0x08:
        return ImGuiKey_7;
    case 0x09:
        return ImGuiKey_8;
    case 0x0A:
        return ImGuiKey_9;
    case 0x0B:
        return ImGuiKey_0;
    case 0x0C:
        return ImGuiKey_Minus;
    case 0x0D:
        return ImGuiKey_Equal;
    case 0x0E:
        return ImGuiKey_Backspace;
    case 0x0F:
        return ImGuiKey_Tab;
    case 0x10:
        return ImGuiKey_Q;
    case 0x11:
        return ImGuiKey_W;
    case 0x12:
        return ImGuiKey_E;
    case 0x13:
        return ImGuiKey_R;
    case 0x14:
        return ImGuiKey_T;
    case 0x15:
        return ImGuiKey_Y;
    case 0x16:
        return ImGuiKey_U;
    case 0x17:
        return ImGuiKey_I;
    case 0x18:
        return ImGuiKey_O;
    case 0x19:
        return ImGuiKey_P;
    case 0x1A:
        return ImGuiKey_LeftBracket;
    case 0x1B:
        return ImGuiKey_RightBracket;
    case 0x1C:
        return ImGuiKey_Enter;
    case 0x1D:
        return ImGuiKey_LeftCtrl;
    case 0x1E:
        return ImGuiKey_A;
    case 0x1F:
        return ImGuiKey_S;
    case 0x20:
        return ImGuiKey_D;
    case 0x21:
        return ImGuiKey_F;
    case 0x22:
        return ImGuiKey_G;
    case 0x23:
        return ImGuiKey_H;
    case 0x24:
        return ImGuiKey_J;
    case 0x25:
        return ImGuiKey_K;
    case 0x26:
        return ImGuiKey_L;
    case 0x27:
        return ImGuiKey_Semicolon;
    case 0x28:
        return ImGuiKey_Apostrophe;
    case 0x29:
        return ImGuiKey_GraveAccent;
    case 0x2A:
        return ImGuiKey_LeftShift;
    case 0x2B:
        return ImGuiKey_Backslash;
    case 0x2C:
        return ImGuiKey_Z;
    case 0x2D:
        return ImGuiKey_X;
    case 0x2E:
        return ImGuiKey_C;
    case 0x2F:
        return ImGuiKey_V;
    case 0x30:
        return ImGuiKey_B;
    case 0x31:
        return ImGuiKey_N;
    case 0x32:
        return ImGuiKey_M;
    case 0x33:
        return ImGuiKey_Comma;
    case 0x34:
        return ImGuiKey_Period;
    case 0x35:
        return ImGuiKey_Slash;
    case 0x36:
        return ImGuiKey_RightShift;
    case 0x37:
        return ImGuiKey_KeypadMultiply;
    case 0x38:
        return ImGuiKey_LeftAlt;
    case 0x39:
        return ImGuiKey_Space;
    case 0x3A:
        return ImGuiKey_CapsLock;
    case 0x47:
        return ImGuiKey_Keypad7;
    case 0x48:
        return ImGuiKey_Keypad8;
    case 0x49:
        return ImGuiKey_Keypad9;
    case 0x4A:
        return ImGuiKey_KeypadSubtract;
    case 0x4B:
        return ImGuiKey_Keypad4;
    case 0x4C:
        return ImGuiKey_Keypad5;
    case 0x4D:
        return ImGuiKey_Keypad6;
    case 0x4E:
        return ImGuiKey_KeypadAdd;
    case 0x4F:
        return ImGuiKey_Keypad1;
    case 0x50:
        return ImGuiKey_Keypad2;
    case 0x51:
        return ImGuiKey_Keypad3;
    case 0x52:
        return ImGuiKey_Keypad0;
    case 0x53:
        return ImGuiKey_KeypadDecimal;
    case 0x9C:
        return ImGuiKey_KeypadEnter;
    case 0x9D:
        return ImGuiKey_RightCtrl;
    case 0xB5:
        return ImGuiKey_KeypadDivide;
    case 0xB8:
        return ImGuiKey_RightAlt;
    case 0xC7:
        return ImGuiKey_Home;
    case 0xC8:
        return ImGuiKey_UpArrow;
    case 0xC9:
        return ImGuiKey_PageUp;
    case 0xCB:
        return ImGuiKey_LeftArrow;
    case 0xCD:
        return ImGuiKey_RightArrow;
    case 0xCF:
        return ImGuiKey_End;
    case 0xD0:
        return ImGuiKey_DownArrow;
    case 0xD1:
        return ImGuiKey_PageDown;
    case 0xD2:
        return ImGuiKey_Insert;
    case 0xD3:
        return ImGuiKey_Delete;
    default:
        return ImGuiKey_None;
    }
}

/// @brief Whether a virtual key is down right now, from any thread.
bool isVirtualKeyDown(int virtualKey) { return (static_cast<unsigned>(GetAsyncKeyState(virtualKey)) & 0x8000U) != 0U; }

/// @brief The game's window, or nullptr before the renderer has one.
HWND gameWindow()
{
    auto* const renderer = RE::BSGraphics::Renderer::GetSingleton();
    return renderer ? reinterpret_cast<HWND>( // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
                          renderer->GetRuntimeData().renderWindows[0].hWnd)
                    : nullptr;
}

/// @brief Whether a window has the focus: it is the foreground window or a child of it, as Dear ImGui's Win32 backend
/// tests it.
bool isWindowFocused(HWND window)
{
    auto* const foreground = GetForegroundWindow();
    return foreground != nullptr && (foreground == window || IsChild(foreground, window) != FALSE);
}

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
    , m_didOpenMenu(Settings::readDidOpenMenu())
    , m_lastFrame(std::chrono::steady_clock::now())
    , m_editor(std::make_unique<Editor>(runtime))
{
}

Menu::~Menu()
{
    if (m_applyThread.joinable())
        m_applyThread.join();

    if (m_isInitialized) {
        ImGui_ImplDX11_Shutdown();
        ImGui::DestroyContext();
    }
}

bool Menu::initialize()
{
    // The game's device and immediate context, as the renderer holds them; the swap chain is not needed.
    auto* const renderer = RE::BSGraphics::Renderer::GetSingleton();
    if (!renderer)
        return false;

    const auto& data = renderer->GetRuntimeData();
    m_device = reinterpret_cast<ID3D11Device*>(data.forwarder); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
    m_context = reinterpret_cast<ID3D11DeviceContext*>( // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
        data.context);
    if (!m_device || !m_context)
        return false;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.MouseDrawCursor = true;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;

    // Scaled for the screen the interface is drawn at.
    const auto screen = RE::BSGraphics::Renderer::GetScreenSize();
    float scale = 1;
    if (screen.height)
        scale = std::clamp(static_cast<float>(screen.height) / referenceHeight, 1.0F, 2.0F);
    m_uiScale = scale;

    rebuildFonts();
    ImGui::GetStyle().ScaleAllSizes(scale);
    ImGui::StyleColorsDark();

    // Ctrl+C and Ctrl+V in the text fields; the DX11 backend brings no clipboard of its own.
    auto& platformIO = ImGui::GetPlatformIO();
    platformIO.Platform_GetClipboardTextFn = &clipboardText;
    platformIO.Platform_SetClipboardTextFn = &setClipboardText;
    m_runningImage.load(std::data(EmbeddedImages::runningGif), EmbeddedImages::runningGifSize, *m_device.Get());
    m_icon.loadIcon(std::data(EmbeddedImages::icon), EmbeddedImages::iconSize, *m_device.Get());

    if (!ImGui_ImplDX11_Init(m_device.Get(), m_context.Get())) {
        ImGui::DestroyContext();
        return false;
    }

    Logger::debug("Menu initialized Dear ImGui for a {} x {} screen", screen.width, screen.height);
    m_isInitialized = true;
    return true;
}

void Menu::render()
{
    // Apply holds until MeshReloadFramework reported the reloads it asked for, which these frames run (endApplyWorker),
    // with the menu open or closed, for Runtime::maxReloadWaitFrames of them at most.
    if (m_isAwaitingReloads) {
        if (m_runtime->isReloadPending() && ++m_reloadWaitFrames >= Runtime::maxReloadWaitFrames)
            m_runtime->abandonPendingReloads();
        if (!m_runtime->isReloadPending()) {
            m_isAwaitingReloads = false;
            finishApply();
        }
    }

    if (m_didFailInitialization)
        return;

    // The loading screen state the hotkey is refused in, per change, so a log explains a refused key.
    if (auto* const ui = RE::UI::GetSingleton()) {
        static bool wasLoadingMenuOpen = false;
        const bool isLoadingMenuOpen = ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME);
        if (isLoadingMenuOpen != wasLoadingMenuOpen) {
            wasLoadingMenuOpen = isLoadingMenuOpen;
            Logger::debug("Loading menu {} (main menu {})",
                          isLoadingMenuOpen ? "open" : "closed",
                          ui->IsMenuOpen(RE::MainMenu::MENU_NAME) ? "open" : "closed");
        }
    }

    // The loading and welcome messages need a frame while the menu is closed.
    const auto& ini = m_runtime->ini();
    const bool shouldShowOverlay = !isOpen() && m_runtime->isActive() && !m_runtime->disableReason()
        && ((ini.shouldShowLoadingMessage && !m_runtime->isReady())
            || (ini.shouldShowWelcomeMessage && !m_didOpenMenu && m_runtime->isReady()
                && m_runtime->isMenuKeyEnabled()));

    try {
        if (!m_isInitialized && (isOpen() || shouldShowOverlay) && !initialize()) {
            m_didFailInitialization = true;
            Logger::error("The menu could not initialize Dear ImGui on the game's device");
            close();
            return;
        }

        // The hotkey, pgedit and, while open, the mouse and keys queued by the input threads.
        drainInput();
        if (!isOpen() && !shouldShowOverlay)
            return;
        if (!m_isInitialized && !initialize()) {
            m_didFailInitialization = true;
            Logger::error("The menu could not initialize Dear ImGui on the game's device");
            close();
            return;
        }

        // Apply started before this interface draw: its progress frames draw the interface into the same targets.
        if (m_isApplying && !m_areInterfaceTargetsKept)
            keepInterfaceTargets();

        drawFrame();
    } catch (const std::exception& e) {
        Logger::error("The menu failed to draw: {}", e.what());
        endOpenFrame();
        if (!m_isApplying)
            close();
    }
}

void Menu::endOpenFrame()
{
    if (!m_isFrameOpen)
        return;

    ImGui::EndFrame();
    m_isFrameOpen = false;
}

void Menu::drawFrame()
{
    // A language change rebuilds the atlas between frames, never inside one.
    if (m_shouldRebuildFonts) {
        m_shouldRebuildFonts = false;
        rebuildFonts();
    }

    const auto now = std::chrono::steady_clock::now();
    const auto delta = std::chrono::duration<float>(now - m_lastFrame).count();
    m_lastFrame = now;

    // The canvas is the screen the interface is drawn at, which is not the window's size when the game renders at
    // another resolution than the one it presents.
    const auto screen = RE::BSGraphics::Renderer::GetScreenSize();
    auto& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(screen.width), static_cast<float>(screen.height));
    io.DeltaTime = std::max(delta, minDeltaTime);

    ImGui_ImplDX11_NewFrame();
    ImGui::NewFrame();
    m_isFrameOpen = true;
    draw();
    ImGui::Render();
    m_isFrameOpen = false;

    // Into the render targets the interface was drawn into, which stay bound: the engine's framebuffer, or the buffer
    // Community Shaders composes the interface from for its HDR output and its frame generation. The backend restores
    // the rest of the pipeline state it changes.
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
}

bool Menu::keepGameFrame()
{
    auto* const renderer = RE::BSGraphics::Renderer::GetSingleton();
    if (!renderer || !m_isInitialized)
        return false;

    auto* const framebuffer = reinterpret_cast<ID3D11Texture2D*>( // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
        renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGET::kFRAMEBUFFER].texture);
    if (!framebuffer)
        return false;

    D3D11_TEXTURE2D_DESC desc = { };
    framebuffer->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = 0;
    desc.MiscFlags = 0;
    if (FAILED(m_device->CreateTexture2D(&desc, nullptr, &m_gameFrame)) || !m_gameFrame)
        return false;

    m_gameFrameTarget = framebuffer;
    m_context->CopyResource(m_gameFrame.Get(), framebuffer);
    return true;
}

void Menu::keepInterfaceTargets()
{
    std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> targets = { };
    ID3D11DepthStencilView* depth = nullptr;
    m_context->OMGetRenderTargets(static_cast<UINT>(targets.size()), targets.data(), &depth);
    for (std::size_t i = 0; i < targets.size(); i++)
        m_interfaceTargets.at(i).Attach(targets.at(i));
    m_interfaceDepth.Attach(depth);
    m_areInterfaceTargetsKept = true;
}

void Menu::restoreGameFrame()
{
    if (!m_isInitialized)
        return;

    // The interface is drawn over the framebuffer as the game rendered it, not over the previous progress frame. Where
    // Community Shaders redirects the interface into its own buffer, the framebuffer was not drawn into, and putting it
    // back changes nothing.
    if (m_gameFrame && m_gameFrameTarget)
        m_context->CopyResource(m_gameFrameTarget.Get(), m_gameFrame.Get());

    if (!m_areInterfaceTargetsKept)
        return;

    std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> targets = { };
    for (std::size_t i = 0; i < targets.size(); i++)
        targets.at(i) = m_interfaceTargets.at(i).Get();
    m_context->OMSetRenderTargets(static_cast<UINT>(targets.size()), targets.data(), m_interfaceDepth.Get());
}

void Menu::releaseApplyFrames()
{
    m_gameFrame.Reset();
    m_gameFrameTarget.Reset();
    for (auto& target : m_interfaceTargets)
        target.Reset();
    m_interfaceDepth.Reset();
    m_areInterfaceTargetsKept = false;
}

void Menu::renderApplyFrame()
{
    const bool isDone = m_isApplyDone;
    if (isDone)
        endApplyWorker();

    try {
        if (m_isInitialized) {
            drainInput();
            drawFrame();
        }
    } catch (const std::exception& e) {
        Logger::error("The menu failed to draw a progress frame: {}", e.what());
        endOpenFrame();
    }

    if (isDone) {
        releaseApplyFrames();
        m_isApplying = false;
    }
}

void Menu::handleInput(const RE::InputEvent& event)
{
    const auto* const button = event.AsButtonEvent();
    const bool isKeyboard = event.GetDevice() == RE::INPUT_DEVICE::kKeyboard;

    // The hotkey, open or closed, unless another plugin opens and closes the menu with its own keys.
    if (button && isKeyboard && button->GetIDCode() == m_runtime->ini().menuKey && button->IsDown()
        && m_runtime->isMenuKeyEnabled()) {
        const std::scoped_lock lock(m_inputMutex);
        m_pendingInput.push_back({ .kind = InputRecord::Kind::Hotkey });
        return;
    }

    // The editor's key, open or closed; the editor exists with MeshReloadFramework only.
    if (const auto editorKey = m_runtime->ini().editorKey; button && isKeyboard && editorKey
        && button->GetIDCode() == editorKey && button->IsDown() && Runtime::canReloadMeshes()) {
        const std::scoped_lock lock(m_inputMutex);
        m_pendingInput.push_back({ .kind = InputRecord::Kind::EditorHotkey });
        return;
    }

    if (!isOpen())
        return;

    // The engine's mouse moves are not needed: the cursor is the Windows cursor (syncMousePosition).
    InputRecord record;
    switch (event.GetEventType()) {
    case RE::INPUT_EVENT_TYPE::kChar: {
        const auto* const character = event.AsCharEvent();
        record.kind = InputRecord::Kind::Character;
        record.code = character->keyCode;
        break;
    }
    case RE::INPUT_EVENT_TYPE::kButton: {
        if (!button || (!button->IsDown() && !button->IsUp()))
            return;

        record.isDown = button->IsDown();
        record.code = button->GetIDCode();
        if (event.GetDevice() == RE::INPUT_DEVICE::kMouse) {
            if (record.code == mouseWheelUp || record.code == mouseWheelDown) {
                if (!record.isDown)
                    return;

                record.kind = InputRecord::Kind::MouseWheel;
            } else if (record.code < mouseButtonCount) {
                record.kind = InputRecord::Kind::MouseButton;
            } else {
                return;
            }
            break;
        }

        if (!isKeyboard)
            return;

        record.kind = InputRecord::Kind::Key;
        break;
    }
    default:
        return;
    }

    const std::scoped_lock lock(m_inputMutex);
    m_pendingInput.push_back(record);
}

bool Menu::requestOpen()
{
    if (openRefusal())
        return false;

    const std::scoped_lock lock(m_inputMutex);
    m_pendingInput.push_back({ .kind = InputRecord::Kind::Open });
    return true;
}

void Menu::requestClose()
{
    // Queued even while the menu is closed: it closes an open request of the same frame.
    const std::scoped_lock lock(m_inputMutex);
    m_pendingInput.push_back({ .kind = InputRecord::Kind::Close });
}

void Menu::drainInput()
{
    std::vector<InputRecord> records;
    std::optional<Editor::Target> edit;
    {
        const std::scoped_lock lock(m_inputMutex);
        records.swap(m_pendingInput);
        edit = std::exchange(m_pendingEdit, std::nullopt);
    }

    if (edit)
        showEditor(std::move(edit));

    // Before the frame's keys, characters and clicks, so that a Ctrl+V arrives with its Ctrl and a click lands where
    // the cursor is.
    if (isOpen() && m_isInitialized) {
        syncModifiers();
        syncMousePosition();
    }

    for (const auto& record : records)
        applyInput(record);
}

void Menu::syncMousePosition()
{
    // The Windows cursor, as SKSE Menu Framework reads it through Dear ImGui's Win32 backend: it moves at the speed and
    // with the acceleration Windows gives the pointer, whatever the mouse's resolution, where the engine's moves are
    // the mouse's raw counts. Read while the game has the focus only, as the backend does.
    auto* const window = gameWindow();
    POINT position = { };
    RECT client = { };
    if (!window || !isWindowFocused(window) || !GetCursorPos(&position) || !ScreenToClient(window, &position)
        || !GetClientRect(window, &client) || client.right <= 0 || client.bottom <= 0)
        return;

    // From the window's pixels to the canvas, the screen the interface is drawn at; the two are the same size unless
    // the game renders at another resolution than its window has.
    const auto screen = RE::BSGraphics::Renderer::GetScreenSize();
    const auto width = static_cast<float>(screen.width);
    const auto height = static_cast<float>(screen.height);
    const auto x = static_cast<float>(position.x) * width / static_cast<float>(client.right);
    const auto y = static_cast<float>(position.y) * height / static_cast<float>(client.bottom);
    ImGui::GetIO().AddMousePosEvent(std::clamp(x, 0.0F, width), std::clamp(y, 0.0F, height));
}

void Menu::centerCursor()
{
    // As SKSE Menu Framework does when one of its menus opens, and only while the game has the focus.
    auto* const window = gameWindow();
    RECT client = { };
    if (!window || !isWindowFocused(window) || !GetClientRect(window, &client))
        return;

    POINT center = { .x = client.right / 2, .y = client.bottom / 2 };
    if (ClientToScreen(window, &center))
        SetCursorPos(center.x, center.y);
}

void Menu::syncModifiers()
{
    // The engine reports a key only while the game has the focus, so the Alt of an Alt+Tab out of the game never gets
    // its release: it would stay down for Dear ImGui, where the character of the next Ctrl+V is then typed (the
    // engine makes the characters with a key state that knows only Shift) and the paste shortcut, which wants Ctrl
    // alone, does nothing. The keyboard's state is the truth; Dear ImGui drops the events that change nothing.
    auto& io = ImGui::GetIO();
    io.AddKeyEvent(ImGuiMod_Ctrl, isVirtualKeyDown(VK_CONTROL));
    io.AddKeyEvent(ImGuiMod_Shift, isVirtualKeyDown(VK_SHIFT));
    io.AddKeyEvent(ImGuiMod_Alt, isVirtualKeyDown(VK_MENU));
}

void Menu::applyInput(const InputRecord& record)
{
    // While Apply's worker runs the menu stays open and takes no input; the cursor still follows the mouse
    // (syncMousePosition). The reload wait that follows lets it close: the game takes input again then, and the menus
    // that keep MeshReloadFramework from reloading (the pause menu, the map) can be closed.
    if (m_isApplying)
        return;

    if (record.kind == InputRecord::Kind::Hotkey) {
        // Info, like the refusals of open(): a user's log then shows what became of the key.
        Logger::info("Menu key pressed, the menu is {}", isOpen() ? "closing" : "opening");
        if (isOpen())
            close();
        else
            open();
        return;
    }
    if (record.kind == InputRecord::Kind::EditorHotkey) {
        Logger::info("Editor key pressed, the editor is {}", m_editor->isShown() ? "closing" : "opening");
        if (m_editor->isShown())
            m_editor->close();
        else
            showEditor(std::nullopt);
        return;
    }

    // The requests of another plugin are logged when they change something only: a plugin may close the menu whenever
    // it opens one of its own.
    if (record.kind == InputRecord::Kind::Open) {
        if (!m_isOpen) {
            Logger::info("Another plugin asked the menu to open");
            open();
        }
        return;
    }
    if (record.kind == InputRecord::Kind::Close) {
        if (isOpen()) {
            Logger::info("Another plugin asked the menu to close");
            close();
        }
        return;
    }

    if (!isOpen() || !m_isInitialized)
        return;

    auto& io = ImGui::GetIO();
    switch (record.kind) {
    case InputRecord::Kind::Character:
        io.AddInputCharacter(record.code);
        break;
    case InputRecord::Kind::MouseWheel:
        io.AddMouseWheelEvent(0, record.code == mouseWheelUp ? 1 : -1);
        break;
    case InputRecord::Kind::MouseButton:
        io.AddMouseButtonEvent(static_cast<int>(record.code), record.isDown);
        break;
    case InputRecord::Kind::Key: {
        if (record.isDown && record.code == escapeScanCode) {
            close();
            break;
        }

        const auto key = imguiKeyOf(record.code);
        if (key == ImGuiKey_None)
            break;

        io.AddKeyEvent(key, record.isDown);
        break;
    }
    default:
        break;
    }
}

const char* Menu::openRefusal() const
{
    // A disabled PGLite has no menu; the notice at data load said why. Before the initialization is done the plan and
    // the environment are still being built, and the status page reads both.
    if (m_runtime->disableReason())
        return "PGLite is disabled";
    if (!m_runtime->isReady())
        return "PGLite is still loading";

    // Before the main menu the game is still loading, with the loading screen presenting the frames, and a load in
    // the game reads the records the menu would edit: the menu is for a running game and for its main menu.
    if (auto* const ui = RE::UI::GetSingleton(); ui && ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME))
        return "a loading screen is shown";

    return nullptr;
}

void Menu::open()
{
    if (const auto* const refusal = openRefusal()) {
        Logger::info("The menu does not open: {}", refusal);
        return;
    }

    m_isOpen = true;
    m_isStateLoaded = false;
    m_applyMessage.clear();
    Logger::info("Menu opened");
    if (!m_didOpenMenu) {
        // The welcome message has done its job.
        m_didOpenMenu = true;
        std::ignore = Settings::writeDidOpenMenu(m_runtime->params());
    }
    if (!m_editor->isShown())
        takeInput();
}

void Menu::takeInput()
{
    m_lastFrame = std::chrono::steady_clock::now();
    centerCursor();
    if (m_isInitialized) {
        // A drag cut short by closing the menu ends here, or the button the reopened menu sees released would drop it.
        ImGui::ClearDragDrop();
        auto& io = ImGui::GetIO();
        io.ClearInputKeys();
        io.ClearInputMouse();
        io.AddMousePosEvent(io.DisplaySize.x / 2, io.DisplaySize.y / 2);
    }
}

void Menu::close()
{
    m_isOpen = false;
    m_editor->close();
}

void Menu::showEditor(std::optional<Editor::Target> target)
{
    if (const auto* const refusal = openRefusal()) {
        Logger::info("The editor does not open: {}", refusal);
        return;
    }

    const bool wasOpen = isOpen();
    if (target)
        m_editor->open(std::move(*target));
    else
        m_editor->show();

    // The editor takes the game's input, the console's key with it: a console left open behind it could not be closed
    // while the editor shows.
    auto* const ui = RE::UI::GetSingleton();
    auto* const messages = RE::UIMessageQueue::GetSingleton();
    if (ui && messages && ui->IsMenuOpen(RE::Console::MENU_NAME))
        messages->AddMessage(RE::Console::MENU_NAME, RE::UI_MESSAGE_TYPE::kHide, nullptr);

    if (!wasOpen)
        takeInput();
}

void Menu::requestEdit(Editor::Target target)
{
    // The editor exists with MeshReloadFramework only (pgedit refuses without it).
    if (!Runtime::canReloadMeshes())
        return;

    const std::scoped_lock lock(m_inputMutex);
    m_pendingEdit = std::move(target);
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

void Menu::startApply(bool isEnabled)
{
    // The loading-screen thread presents during a load, and an Apply started from its frame would park that thread
    // while the main thread goes on loading records PGLite is about to edit.
    if (auto* const ui = RE::UI::GetSingleton(); ui && ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME)) {
        m_applyMessage = tr("pglite.apply.loading");
        return;
    }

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

    if (didLanguageChange) {
        // The strings switch now, the font atlas between frames (drawFrame).
        PGTranslation::init(Settings::translationsFolder(), m_language);
        m_shouldRebuildFonts = true;
    }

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

    // The next interface draw starts it, before the interface is drawn over the game's frame (startPendingApply).
    m_applyMessage.clear();
    m_pendingApply = PendingApply { .params = params, .isEnabled = isEnabled };
}

void Menu::startPendingApply()
{
    if (!m_pendingApply)
        return;

    auto pending = std::move(*m_pendingApply);
    m_pendingApply.reset();

    // The progress frames put the framebuffer back as it is now and draw the interface and the menu over it again.
    if (!keepGameFrame())
        Logger::warn("The game image could not be kept for the progress frames of Apply");

    // What the loaded references show is read here, on the main thread, before the worker changes the records.
    m_runtime->prepareApply();

    // The runtime's apply runs on a worker thread; the interface draw shows the progress until it is done
    // (renderApplyFrame).
    m_isApplyEnabling = pending.isEnabled;
    m_isApplyDone = false;
    m_didApplySucceed = false;
    m_applyStart = std::chrono::steady_clock::now();
    m_isApplying = true;
    m_applyThread = std::thread([this, params = std::move(pending.params), isEnabled = pending.isEnabled] {
        m_didApplySucceed = m_runtime->apply(params, isEnabled);
        m_isApplyDone = true;
    });
}

void Menu::endApplyWorker()
{
    if (m_applyThread.joinable())
        m_applyThread.join();

    // The game's frames run again once the progress frames end, and the framework's reload passes run in them.
    if (m_runtime->isReloadPending()) {
        m_reloadWaitFrames = 0;
        m_isAwaitingReloads = true;
        return;
    }

    finishApply();
}

void Menu::finishApply()
{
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

void Menu::draw()
{
    drawLoadingMessage();
    drawWelcomeMessage();
    if (m_editor->isShown())
        m_editor->draw();
    if (!m_isOpen)
        return;

    if (!m_isStateLoaded)
        loadState();
    const auto& io = ImGui::GetIO();
    ImGui::SetNextWindowSize(ImVec2(io.DisplaySize.x * 0.4F, io.DisplaySize.y * 0.5F), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.3F, io.DisplaySize.y * 0.25F), ImGuiCond_FirstUseEver);

    // No close button while Apply's worker runs; the hotkey and Escape are ignored then too (applyInput).
    // The version in the title, as the offline launcher window, and its icon drawn into the title bar over the room
    // leading spaces leave it; the part after ### keeps the window's identity.
    const auto iconSize = ImGui::GetFontSize();
    const auto& style = ImGui::GetStyle();
    const auto spaceCount = m_icon.isLoaded()
        ? static_cast<std::size_t>(std::ceil((iconSize + style.ItemInnerSpacing.x) / ImGui::CalcTextSize(" ").x))
        : 0;
    const auto title = std::format("{}PGLite {}###PGLite", std::string(spaceCount, ' '), PG_FULL_VERSION);
    bool isOpen = true;
    if (!ImGui::Begin(title.c_str(), m_isApplying ? nullptr : &isOpen, ImGuiWindowFlags_NoCollapse)) {
        ImGui::End();
        return;
    }

    if (m_icon.isLoaded()) {
        const auto position = ImGui::GetWindowPos();
        const ImVec2 iconMin(position.x + style.FramePadding.x, position.y + style.FramePadding.y);
        const ImVec2 iconMax(iconMin.x + iconSize, iconMin.y + iconSize);
        auto* const drawList = ImGui::GetWindowDrawList();
        drawList->PushClipRect(
            position, ImVec2(position.x + ImGui::GetWindowWidth(), position.y + ImGui::GetFrameHeight()), false);
        drawList->AddImage(m_icon.frame(), iconMin, iconMax);
        drawList->PopClipRect();
    }

    if (isApplyInProgress()) {
        const auto seconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - m_applyStart).count();
        std::string text;
        if (m_isApplying) {
            const auto* const stage = m_runtime->stage();
            text = formatText(
                tr("pglite.status.applying"), tr(stage ? stage : "pglite.status.working").c_str(), seconds);
        } else {
            // The worker is done and the game runs again: the framework reloads the changed meshes in its frames.
            const auto [done, total] = m_runtime->reloadProgress();
            text = formatText(tr("pglite.status.reloading"), done, total, seconds);
        }
        textColored(warningColor, text);
        ImGui::Separator();
    }

    ImGui::BeginDisabled(isApplyInProgress());
    // The pages fill the window above the Apply row, which every page shares.
    const auto applyRowHeight = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
    if (ImGui::BeginChild("pages", ImVec2(0, -applyRowHeight)) && ImGui::BeginTabBar("pages")) {
        // The part after ### is a tab's identity, so the selected tab stays selected when its label changes with
        // the language.
        const auto page = [](const char* key, auto&& draw) {
            if (ImGui::BeginTabItem(std::format("{}###{}", tr(key), key).c_str())) {
                draw();
                ImGui::EndTabItem();
            }
        };
        page("pglite.tabs.status", [this] { drawStatus(); });
        page("pglite.tabs.patchers", [this] { drawPatchers(); });
        page("conflictManager.title", [this] { drawConflictManager(); });
        page("launcher.processing.allowedRecordTypes", [this] { drawRecordTypes(); });
        page("pglite.tabs.meshRules", [this] { drawMeshRules(); });
        page("launcher.processing.textureRules", [this] { drawTextureRules(); });
        page("pglite.tabs.messages", [this] { drawMessages(); });
        page("settings.title", [this] { drawSettings(); });
        ImGui::EndTabBar();
    }
    ImGui::EndChild();
    drawApplyRow();
    ImGui::EndDisabled();
    ImGui::End();

    if (!isOpen)
        m_isOpen = false;
}

void Menu::drawApplyRow()
{
    ImGui::Separator();
    const bool canApply = m_runtime->isActive() && m_runtime->isReady() && !m_runtime->disableReason();
    ImGui::BeginDisabled(!canApply);
    if (ImGui::Button(tr("conflictManager.buttons.apply").c_str()))
        startApply(m_runtime->isEnabled());
    ImGui::EndDisabled();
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
    if (!m_runtime->ini().shouldShowLoadingMessage || !m_runtime->isActive() || m_runtime->isReady()
        || m_runtime->disableReason())
        return;

    const auto* const stage = m_runtime->stage();
    const auto [done, total] = m_runtime->progress();
    const auto stageText = tr(stage ? stage : "pglite.status.starting");
    const auto text = total ? formatText(tr("pglite.status.loadingProgress"), stageText.c_str(), done, total)
                            : formatText(tr("pglite.status.loading"), stageText.c_str());
    drawCornerPanel(m_runningImage, m_runningImage.size().y * m_uiScale * 0.5F, text);
}

void Menu::drawCornerPanel(const AnimatedImage& image,
                           float imageHeight,
                           const std::string& text) const
{
    const auto& io = ImGui::GetIO();
    const auto& style = ImGui::GetStyle();
    const auto margin = 16 * m_uiScale;
    const bool hasImage = image.isLoaded();
    const auto imageSize = hasImage ? ImVec2(imageHeight * image.size().x / image.size().y, imageHeight) : ImVec2(0, 0);
    const auto spacing = hasImage ? style.ItemSpacing.x * 2 : 0;
    const auto textSize = ImGui::CalcTextSize(text.c_str());
    const auto contentHeight = std::max(imageSize.y, textSize.y);
    const auto panelSize = ImVec2((style.WindowPadding.x * 2) + imageSize.x + spacing + textSize.x,
                                  (style.WindowPadding.y * 2) + contentHeight);
    const auto panelMin = ImVec2(io.DisplaySize.x - margin - panelSize.x, margin);
    const auto panelMax = ImVec2(panelMin.x + panelSize.x, panelMin.y + panelSize.y);

    // The look of a window with a 0.6 background alpha, which the two messages had before.
    auto* const drawList = ImGui::GetForegroundDrawList();
    auto background = style.Colors[ImGuiCol_WindowBg];
    background.w = 0.6F;
    drawList->AddRectFilled(panelMin, panelMax, ImGui::GetColorU32(background), style.WindowRounding);
    if (style.WindowBorderSize > 0) {
        drawList->AddRect(
            panelMin, panelMax, ImGui::GetColorU32(ImGuiCol_Border), style.WindowRounding, 0, style.WindowBorderSize);
    }

    // The image at the left, the text centered on it.
    auto cursor = ImVec2(panelMin.x + style.WindowPadding.x, panelMin.y + style.WindowPadding.y);
    if (hasImage) {
        drawList->AddImage(image.frame(),
                           ImVec2(cursor.x, cursor.y + ((contentHeight - imageSize.y) / 2)),
                           ImVec2(cursor.x + imageSize.x, cursor.y + ((contentHeight + imageSize.y) / 2)));
        cursor.x += imageSize.x + spacing;
    }
    drawList->AddText(ImVec2(cursor.x, cursor.y + ((contentHeight - textSize.y) / 2)),
                      ImGui::GetColorU32(ImGuiCol_Text),
                      text.c_str());
}

void Menu::drawWelcomeMessage()
{
    if (!m_runtime->ini().shouldShowWelcomeMessage || m_didOpenMenu || !m_runtime->isActive() || !m_runtime->isReady()
        || m_runtime->disableReason() || !m_runtime->isMenuKeyEnabled())
        return;

    drawCornerPanel(m_icon,
                    ImGui::GetFontSize() * 2,
                    formatText(tr("pglite.status.welcome"), keyName(m_runtime->ini().menuKey).c_str()));
}

std::string Menu::keyName(unsigned scanCode)
{
    // DirectInput scan codes are the keyboard's, bit 7 marking an extended key, which GetKeyNameText takes in bit 24.
    const auto parameter = static_cast<LONG>(((scanCode & 0x7FU) << 16U) | ((scanCode & 0x80U) ? (1U << 24U) : 0U));
    std::array<wchar_t, 64> name = { };
    if (GetKeyNameTextW(parameter, name.data(), static_cast<int>(name.size())) > 0)
        return StringUtil::utf16toUTF8(name.data());

    return std::format("{}", scanCode);
}

void Menu::drawStatus()
{
    if (m_isApplying) {
        // The runtime's plan and environment are being replaced; the counters return with the result.
        ImGui::TextUnformatted(tr("pglite.status.applyingShort").c_str());
        return;
    }

    const auto status = m_runtime->status();
    if (!status.isActive) {
        ImGui::TextUnformatted(tr("pglite.status.waitingForData").c_str());
    } else if (!status.isReady) {
        ImGui::TextUnformatted(formatText(tr("pglite.status.initializing"),
                                          tr(status.stage ? status.stage : "pglite.status.initializingDefault").c_str())
                                   .c_str());
    } else {
        const auto color = status.isEnabled ? ImVec4(0.5F, 1, 0.5F, 1) : ImVec4(1, 0.5F, 0.3F, 1);
        const auto text = tr(status.isEnabled ? "pglite.status.active" : "pglite.status.disabled");
        if (m_runningImage.isLoaded()) {
            // The running animation of the offline launcher at half size at the left of the status, frozen while
            // PGLite is disabled, the text centered on it and the block padded all around.
            const auto& style = ImGui::GetStyle();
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
    }

    if (status.isActive && status.isReady && !status.disableReason) {
        if (ImGui::Button(tr(status.isEnabled ? "pglite.status.disable" : "pglite.status.enable").c_str()))
            startApply(!status.isEnabled);
    }

    ImGui::Separator();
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
    return ImGui::CalcTextSize(label).x + (ImGui::GetStyle().FramePadding.x * 2);
}

void Menu::drawStringList(const char* id,
                          std::vector<std::string>& items,
                          std::string& newItem)
{
    // The text fields leave the room of the wider button, so the two columns line up.
    const auto addLabel = tr("components.modifiableList.add");
    const auto removeLabel = tr("components.modifiableList.remove");
    const auto spacing = ImGui::GetStyle().ItemSpacing.x;
    const auto buttonSize = ImVec2(std::max(buttonWidth(removeLabel.c_str()), buttonWidth(addLabel.c_str())), 0);
    ImGui::PushID(id);
    for (std::size_t i = 0; i < items.size();) {
        ImGui::PushID(static_cast<int>(i));
        ImGui::SetNextItemWidth(-(buttonSize.x + spacing));
        ImGui::InputText("##entry", &items.at(i));
        ImGui::SameLine();
        const bool shouldRemove = ImGui::Button(removeLabel.c_str(), buttonSize);
        ImGui::PopID();
        if (shouldRemove)
            items.erase(items.begin() + static_cast<std::ptrdiff_t>(i));
        else
            i++;
    }

    ImGui::SetNextItemWidth(-(buttonSize.x + spacing));
    ImGui::InputText("##new", &newItem);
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
    const auto& style = ImGui::GetStyle();
    comboWidth += (style.FramePadding.x * 2) + ImGui::GetFrameHeight();
    const auto buttonSize = ImVec2(std::max(buttonWidth(removeLabel.c_str()), buttonWidth(addLabel.c_str())), 0);
    const auto pathWidth = -(comboWidth + buttonSize.x + (style.ItemSpacing.x * 2));

    for (std::size_t i = 0; i < m_textureRules.size();) {
        auto& rule = m_textureRules.at(i);
        ImGui::PushID(static_cast<int>(i));
        ImGui::SetNextItemWidth(pathWidth);
        ImGui::InputText("##path", &rule.path);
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
    ImGui::InputText("##newpath", &m_newTexturePath);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(comboWidth);
    ImGui::Combo("##newtype", &m_newTextureType, typeLabels.data(), static_cast<int>(typeLabels.size()));
    ImGui::SameLine();
    if (ImGui::Button(addLabel.c_str(), buttonSize) && !m_newTexturePath.empty()) {
        m_textureRules.push_back({ .path = m_newTexturePath, .typeIndex = m_newTextureType });
        m_newTexturePath.clear();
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
    comboWidth += (ImGui::GetStyle().FramePadding.x * 2) + ImGui::GetFrameHeight();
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
        ImGui::InputText("##instance", &m_mo2InstanceDir);
    }

    // The messages follow the settings above as they are edited: the location's validity is told as it is typed,
    // the list itself waits for Apply.
    rebuildModList();
    if (isMO2) {
        ImGui::PushStyleColor(ImGuiCol_Text, m_isInstanceValid ? ImVec4(0.6F, 1, 0.6F, 1) : warningColor);
        textWrapped(m_instanceMessage);
        ImGui::PopStyleColor();
        ImGui::Checkbox(tr("conflictManager.lockMO2Order.label").c_str(),
                        &m_params.modManager.shouldUseMO2LooseFileOrder);
    } else if (m_params.modManager.type == PGModManager::ModManagerType::Vortex) {
        textWrapped(tr("pglite.conflictManager.vortex"));
    }
    ImGui::Separator();

    // Without an environment (PGLite disabled since the start) nothing attributes the mods until the first Apply.
    if (!m_runtime->isReady() || !m_runtime->environment()) {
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

    if (!ImGui::BeginTable("mods", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY))
        return;

    ImGui::TableSetupScrollFreeze(0, 1);
    // TableHeadersRow pushes the column index before the header's label, as each row pushes its own index before its
    // checkbox: the header of the first column must not be named like the checkbox of the first row.
    ImGui::TableSetupColumn("##enabledColumn", ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn(tr("conflictManager.columns.mod").c_str(), ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn(tr("conflictManager.columns.shader").c_str(), ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn(tr("components.checkedDragList.ignoreMeshes").c_str(), ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableHeadersRow();

    // Where the list can be reordered, a click selects a mod, Ctrl+click adds one or takes it out, Shift+click selects
    // a range and Ctrl+A every mod. Clicking a selected mod keeps the selection until the button is released, so the
    // selection can be dragged. The selection knows a row by its place among the shown rows, so a range never takes in
    // the hidden mods between its ends.
    struct ShownMods {
        std::vector<ModRow>* rows;
        const std::vector<std::size_t>* shownRows;
    };
    ShownMods shownMods { .rows = &m_mods, .shownRows = &shownRows };
    ImGuiSelectionExternalStorage selection;
    selection.UserData = &shownMods;
    selection.AdapterSetItemSelected = [](ImGuiSelectionExternalStorage* self, int index, bool isSelected) {
        // A Shift+click range starts at the row clicked before, which can be past the end once mods were hidden.
        const auto* const shown = static_cast<ShownMods*>(self->UserData);
        if (index < 0 || std::cmp_greater_equal(index, shown->shownRows->size()))
            return;

        shown->rows->at(shown->shownRows->at(static_cast<std::size_t>(index))).isSelected = isSelected;
    };
    ImGuiID selectionScope = 0;
    if (canReorder) {
        const auto selectedCount = std::ranges::count_if(m_mods, [](const ModRow& row) { return row.isSelected; });
        selection.ApplyRequests(ImGui::BeginMultiSelect(ImGuiMultiSelectFlags_ClearOnClickVoid,
                                                        static_cast<int>(selectedCount),
                                                        static_cast<int>(shownRows.size())));
        selectionScope = ImGui::GetCurrentFocusScope();
    }

    // A drop goes into the gap between the shown rows that is closest to the cursor: before the first row whose middle
    // is below it. The line that shows the gap is drawn at gapY.
    const auto rowPadding = ImGui::GetStyle().CellPadding.y;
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
        if (canReorder)
            ImGui::SetNextItemSelectionUserData(static_cast<ImGuiSelectionUserData>(shownIndex));
        ImGui::Selectable(row.displayName.c_str(),
                          row.isSelected,
                          ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap,
                          ImVec2(0, ImGui::GetFrameHeight()));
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
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 0.85F);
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
    if (canReorder)
        selection.ApplyRequests(ImGui::EndMultiSelect());

    // While mods are dragged, the visible rows below the frozen header are one drop target with a line at the gap the
    // mods would go to, and the list scrolls when the cursor nears its top or bottom edge. The row the drag started on
    // stays submitted when it scrolls out of view, so the drag goes on.
    std::optional<std::size_t> dropAnchor;
    bool isDropAfterAnchor = false;
    std::size_t draggedRow = 0;
    const auto* const dragged = ImGui::GetDragDropPayload();
    if (canReorder && !shownRows.empty() && dragged && dragged->IsDataType(modPayloadType)) {
        // The rows as far as the list shows them, below the header row, which a list scrolled to its top has not
        // frozen yet.
        ImRect rowsRect = ImGui::GetCurrentTable()->BgClipRect;
        rowsRect.Min.y = std::max(rowsRect.Min.y, ImGui::GetWindowPos().y + ImGui::TableGetHeaderRowHeight());
        autoscrollModList(rowsRect.Min.y, rowsRect.Max.y, ImGui::GetFrameHeight() + (2 * rowPadding));

        // The target and the line span every column, which the cell's own clip rectangle would cut to one.
        ImGui::PushClipRect(rowsRect.Min, rowsRect.Max, false);
        if (ImGui::BeginDragDropTargetCustom(rowsRect, ImGui::GetID("drop"))) {
            const auto* const payload = ImGui::AcceptDragDropPayload(
                modPayloadType, ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect);
            if (payload) {
                // A gap above the first visible row is shown at the top edge, where the header does not hide it.
                const auto thickness = 2 * m_uiScale;
                const auto lineTop = rowsRect.Min.y + (thickness / 2);
                const auto lineBottom = rowsRect.Max.y - (thickness / 2);
                const auto lineY = std::max(lineTop, std::min(gapY, lineBottom));
                ImGui::GetWindowDrawList()->AddLine(ImVec2(rowsRect.Min.x, lineY),
                                                    ImVec2(rowsRect.Max.x, lineY),
                                                    ImGui::GetColorU32(ImGuiCol_DragDropTarget),
                                                    thickness);
                if (payload->IsDelivery()) {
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
    }
    ImGui::EndTable();

    if (!dropAnchor || draggedRow >= m_mods.size())
        return;

    const auto newIndices = moveMods(draggedRow, *dropAnchor, isDropAfterAnchor);

    // Shift+click selects from the row clicked last, which goes wherever the move took it: its place among the shown
    // rows, which a move does not hide or show.
    auto* const selectionState = ImGui::GetMultiSelectState(selectionScope);
    if (selectionState && selectionState->RangeSrcItem >= 0
        && std::cmp_less(selectionState->RangeSrcItem, shownRows.size())) {
        const auto newIndex = newIndices.at(shownRows.at(static_cast<std::size_t>(selectionState->RangeSrcItem)));
        ImGuiSelectionUserData newShownIndex = 0;
        for (std::size_t i = 0; i < newIndex; i++)
            if (isModShown(m_mods.at(i)))
                newShownIndex++;
        selectionState->RangeSrcItem = newShownIndex;
    }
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
    if (zone > 0 && isOverList && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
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
    m_autoscrollCarry += depth * autoscrollRowsPerSecond * rowHeight * ImGui::GetIO().DeltaTime;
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
    if (ImGui::BeginChild("messages", ImVec2(0, 0), ImGuiChildFlags_Borders)) {
        for (const auto& message : messages) {
            const auto color = message.level >= spdlog::level::err ? ImVec4(1, 0.45F, 0.45F, 1) : warningColor;
            ImGui::PushStyleColor(ImGuiCol_Text, color);
            textWrapped(message.text);
            ImGui::PopStyleColor();
        }
    }
    ImGui::EndChild();
}

void Menu::drawSettings()
{
    if (m_languages.empty()) {
        textWrapped(tr("pglite.settings.noTranslations"));
        return;
    }

    // The languages of the translations folder by their own names, or by their codes where the font cannot draw the
    // name (rebuildFonts). The choice is a working copy like every other setting: Apply switches the language and
    // keeps it, Discard drops it.
    std::vector<const char*> names;
    names.reserve(m_languages.size());
    int current = 0;
    for (std::size_t i = 0; i < m_languages.size(); i++) {
        const auto& language = m_languages.at(i);
        const bool hasName = !language.displayName.empty() && canDrawText(language.displayName);
        names.push_back(hasName ? language.displayName.c_str() : language.code.c_str());
        if (language.code == m_language)
            current = static_cast<int>(i);
    }

    if (ImGui::Combo(tr("settings.language.label").c_str(), &current, names.data(), static_cast<int>(names.size())))
        m_language = m_languages.at(static_cast<std::size_t>(current)).code;
}

void Menu::rebuildFonts()
{
    auto& io = ImGui::GetIO();
    io.Fonts->Clear();

    // The Latin and Cyrillic ranges plus every glyph of the loaded translation and of the language names below the
    // CJK range; the CJK font is merged only when the translation itself needs it.
    ImFontGlyphRangesBuilder builder;
    builder.AddRanges(io.Fonts->GetGlyphRangesDefault());
    builder.AddRanges(io.Fonts->GetGlyphRangesCyrillic());
    for (const auto& text : PGTranslation::allStrings())
        builder.AddText(text.c_str());
    for (const auto& language : PGTranslation::availableLanguages()) {
        // A name in a script the Latin and Cyrillic font does not cover would merge the large CJK font for a few
        // glyphs; the settings page shows the code of such a language instead (drawSettings).
        const auto wide = StringUtil::utf8toUTF16(language.displayName);
        if (std::ranges::all_of(wide, [](wchar_t ch) { return ch < firstCJKCodePoint; }))
            builder.AddText(language.displayName.c_str());
    }
    m_glyphRanges.clear();
    builder.BuildRanges(&m_glyphRanges);
    bool isCJKNeeded = false;
    for (int i = 0; i + 1 < m_glyphRanges.Size; i += 2)
        isCJKNeeded = isCJKNeeded || m_glyphRanges[i + 1] >= firstCJKCodePoint;

    const auto size = fontSize * m_uiScale;
    const auto font = fontPath(L"segoeui.ttf");
    if (!io.Fonts->AddFontFromFileTTF(font.c_str(), size, nullptr, m_glyphRanges.Data)) {
        io.Fonts->AddFontDefault();
        io.FontGlobalScale = m_uiScale;
    } else if (isCJKNeeded) {
        const auto cjkFont = fontPath(L"msyh.ttc");
        ImFontConfig merge;
        merge.MergeMode = true;
        if (!io.Fonts->AddFontFromFileTTF(cjkFont.c_str(), size, &merge, m_glyphRanges.Data))
            Logger::warn("The CJK font {} is unavailable, the translation shows placeholders for its glyphs", cjkFont);
    }
    io.Fonts->Build();

    // The backend uploads the new atlas on its next frame.
    if (m_isInitialized)
        ImGui_ImplDX11_InvalidateDeviceObjects();
}

const char* Menu::clipboardText([[maybe_unused]] ImGuiContext* context)
{
    s_clipboard.clear();
    if (!OpenClipboard(nullptr))
        return nullptr;

    if (auto* const handle = GetClipboardData(CF_UNICODETEXT)) {
        if (const auto* const text = static_cast<const wchar_t*>(GlobalLock(handle))) {
            s_clipboard = StringUtil::utf16toUTF8(text);
            GlobalUnlock(handle);
        }
    }
    CloseClipboard();
    return s_clipboard.c_str();
}

void Menu::setClipboardText([[maybe_unused]] ImGuiContext* context,
                            const char* text)
{
    if (!text || !OpenClipboard(nullptr))
        return;

    const auto wide = StringUtil::utf8toUTF16(text);
    const auto bytes = (wide.size() + 1) * sizeof(wchar_t);
    if (auto* const handle = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        if (auto* const buffer = GlobalLock(handle)) {
            std::memcpy(buffer, wide.c_str(), bytes);
            GlobalUnlock(handle);
            EmptyClipboard();
            if (!SetClipboardData(CF_UNICODETEXT, handle))
                GlobalFree(handle);
        } else {
            GlobalFree(handle);
        }
    }
    CloseClipboard();
}

}
