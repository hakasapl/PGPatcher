#include "GUI/CompletionDialog.hpp"
#include "GUI/ProgressWindow.hpp"
#include "GUI/WXLoggerSink.hpp"
#include "PGConfig.hpp"
#include "PGDirectory.hpp"
#include "PGGlobals.hpp"
#include "PGHandlers.hpp"
#include "PGLocale.hpp"
#include "PGModManager.hpp"
#include "PGPatcherGlobals.hpp"
#include "PGRun.hpp"
#include "PGTextures.hpp"
#include "PGUI.hpp"
#include "common/BethesdaGame.hpp"
#include "util/ExceptionHandler.hpp"
#include "util/Logger.hpp"
#include "util/TaskPoolRunner.hpp"
#include "util/TaskQueue.hpp"

#include <CLI/CLI.hpp>
#include <consoleapi.h>
#include <cpptrace/from_current.hpp>
#include <spdlog/common.h>
#include <spdlog/logger.h>
#include <spdlog/pattern_formatter.h>
#include <spdlog/spdlog.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <windows.h>

namespace {

struct ParallaxGenCLIArgs {
    bool autostart = false;
    bool autostartUpdate = false;
    bool console = false;
    PGRun::Options run;
};

// Labels are set on the GUI thread
class ProgressWindowRunProgress : public PGRunProgress {
    ProgressWindow* m_window;

public:
    explicit ProgressWindowRunProgress(ProgressWindow* window)
        : m_window(window)
    {
    }

    void setMainLabel(const std::string& key) override
    {
        m_window->CallAfter([window = m_window, key] { window->setMainLabel(label(key)); });
    }

    void setStepLabel(const std::string& key) override
    {
        m_window->CallAfter([window = m_window, key] { window->setStepLabel(label(key)); });
    }

    void setMainProgress(int done,
                         int total) override
    {
        m_window->CallAfter([window = m_window, done, total] { window->setMainProgress(done, total, true); });
    }

    void setStepProgress(int done,
                         int total,
                         bool shouldAddToLabel) override
    {
        m_window->CallAfter([window = m_window, done, total, shouldAddToLabel] {
            window->setStepProgress(done, total, shouldAddToLabel);
        });
    }

private:
    static wxString label(const std::string& key) { return key.empty() ? wxString() : pgTr(key); }
};

void configureDotNetLibDirectory(const std::filesystem::path& exeDir)
{
    const auto libDir = exeDir / "dotnetlib";
    if (!std::filesystem::exists(libDir))
        return;

    if (!SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS | LOAD_LIBRARY_SEARCH_USER_DIRS)) {
        std::cerr << "Failed to configure DLL search directories.\n";
        exit(1);
    }

    if (!AddDllDirectory(libDir.c_str())) {
        std::cerr << "Failed to add dotnetlib directory to DLL search path.\n";
        exit(1);
    }
}

void mainRunner(ParallaxGenCLIArgs& args,
                const std::filesystem::path& exePath)
{
    ExceptionHandler::setMainThread();
    ExceptionHandler::setTaskGuard(ExceptionHandler::cppTraceGuard);

    // Define paths.
    PGPatcherGlobals::setEXEPath(exePath);
    const std::filesystem::path cfgDir = exePath / "cfg";

    // Create cfg directory if it does not exist.
    if (!std::filesystem::exists(cfgDir))
        std::filesystem::create_directories(cfgDir);

    // Initialize PGConfig.
    PGConfig::loadStatics(exePath);
    auto pgc = PGConfig();
    pgc.loadConfig();

    PGPatcherGlobals::setPGC(&pgc);

    // Initialize localization (GUI strings).
    PGLocale::init(exePath / "translations", pgc.uiLanguage());

    // Initialize UI.
    PGUI::init();

    auto params = pgc.params();

    // Show launcher UI. "Update Output" (or --autostart-update) updates the previous output in the output location in
    // place, "Start Patching" (or --autostart) regenerates it from scratch.
    const bool autostart = args.autostart || args.autostartUpdate;
    bool updateOutput = args.autostartUpdate;
    if (!autostart)
        updateOutput = PGUI::showLauncher(pgc, params);

    // The DynDOLOD files are only generated for PBR. The launcher turns the option off without the TruePBR patcher;
    // an autostart reads the config as it is.
    if (!params.shaderPatcher.isTruePBREnabled)
        params.processing.isPGLiteMode = false;

    // Paths in the config may be relative to the PGPatcher.exe folder: the config keeps them as typed, the run uses
    // the resolved paths.
    PGConfig::resolveRelativePaths(params);

    // Validate config.
    std::vector<std::string> errors;
    if (!PGConfig::validateParams(params, errors)) {
        // This should never happen because there is a frontend validation that would have to be bypassed.
        std::string errorList;
        for (const auto& error : errors)
            errorList += "- " + error + "\n";
        std::cerr << "Configuration is invalid:\n" << errorList << "\n";
        return;
    }

    // LOGGING SHOULD ONLY HAPPEN PAST THIS POINT.
    const std::filesystem::path logPath = exePath / "log" / "PGPatcher.log";
    const auto wxSink = std::make_shared<WXLoggerSink<std::mutex>>();
    PGPatcherGlobals::setWXLoggerSink(wxSink);
    PGRun::initLogger(logPath, params.processing.enableDebugLogging, params.processing.enableTraceLogging, { wxSink });
    wxSink->set_formatter(std::make_unique<spdlog::pattern_formatter>("%v"));

    // Welcome Message.
    Logger::info("Welcome to PGPatcher version {}!", PG_FULL_VERSION);

#if defined(PG_PRERELEASE) && (PG_PRERELEASE > 0)
    // Post test message for test builds.
    Logger::warn("This is an EXPERIMENTAL pre-release build of PGPatcher");
#endif

    // Create relevant objects.
    // FIXME: Control the lifetime of these in PGLib.
    auto bg = BethesdaGame(params.game.type, params.game.dir);
    PGGlobals::setBG(&bg);
    auto pgmm = PGModManager(params.modManager.type);
    PGGlobals::setPGMM(&pgmm);
    auto pgd = PGDirectory(&bg, params.output.dir);
    PGGlobals::setPGD(&pgd);
    auto pgTextures = PGTextures();
    PGGlobals::setPGTextures(&pgTextures);

    // Create progress dialog object.
    auto* progressWindow = new ProgressWindow(); // NOLINT(cppcoreguidelines-owning-memory)

    ProgressWindowRunProgress progress(progressWindow);

    const std::function<void()>& exceptionCallback
        = [&progressWindow] { progressWindow->CallAfter([=] { progressWindow->EndModal(wxID_OK); }); };

    TaskPoolRunner::setExceptionCallback(exceptionCallback);
    TaskQueue::setExceptionCallback(exceptionCallback);

    // Get current time to compare later.
    const auto startTime = std::chrono::high_resolution_clock::now();
    long long timeTaken = 0;

    // Dispatch the pre-generation task. isPrepared is declared before the queue so that it outlives the worker thread
    // that sets it.
    std::atomic<bool> isPrepared = false;
    TaskQueue backgroundRunners;
    backgroundRunners.queueTask([&args, &params, &updateOutput, &exePath, &progressWindow, &progress, &isPrepared] {
        isPrepared = PGRun::prepare(args.run, params, updateOutput, exePath, progress);
        if (!isPrepared) {
            // The preparation has reported why it stopped. Nothing is patched, and the output is left alone.
            auto* const progressWindowPtr = progressWindow;
            progressWindow->CallAfter([progressWindowPtr] { progressWindowPtr->EndModal(wxID_OK); });
            return;
        }

        // Snapshot message counts after prep so re-runs of the patching step can discard
        // messages from a previous patch run while keeping preparation-phase messages.
        PGPatcherGlobals::wxLoggerSink()->markRunStart();

        PGRun::patch(args.run, params, exePath, progress);
        auto* const progressWindowPtr = progressWindow;
        progressWindow->CallAfter([progressWindowPtr] { progressWindowPtr->EndModal(wxID_OK); });
    });

    // Show progress dialog (this will block until closed by one of the callafters).
    progressWindow->ShowModal();

    // Verify tasks are finished.
    ExceptionHandler::throwExceptionOnMainThread();
    backgroundRunners.waitForCompletion();

    if (!isPrepared) {
        // There is no finished run to show.
        return;
    }

    // Confirmation UI.
    const auto endTime = std::chrono::high_resolution_clock::now();
    timeTaken += std::chrono::duration_cast<std::chrono::seconds>(endTime - startTime).count();

    Logger::info("PGPatcher took {} seconds to complete (does not include time in user interface)", timeTaken);

    // Show completion dialog.
    CompletionDialog dlg(timeTaken);
    while (dlg.ShowModal() == wxID_RETRY) {
        // Restart time.
        const auto startTime = std::chrono::high_resolution_clock::now();

        // Return code RETRY means we redo the patching process.
        backgroundRunners.queueTask([&args, &params, &exePath, &progressWindow, &progress] {
            PGPatcherGlobals::wxLoggerSink()->resetToRunStart();
            PGRun::patch(args.run, params, exePath, progress);
            auto* const progressWindowPtr = progressWindow;
            progressWindow->CallAfter([progressWindowPtr] { progressWindowPtr->EndModal(wxID_OK); });
        });

        // Show progress dialog (this will block until closed by one of the callafters).
        progressWindow->ShowModal();

        // Verify tasks are finished.
        ExceptionHandler::throwExceptionOnMainThread();
        backgroundRunners.waitForCompletion();

        const auto endTime = std::chrono::high_resolution_clock::now();
        timeTaken = std::chrono::duration_cast<std::chrono::seconds>(endTime - startTime).count();
        dlg.updateTimingInfo(timeTaken);
        dlg.refreshLogMessages();

        Logger::info("PGPatcher took {} seconds to complete (does not include time in user interface)", timeTaken);
    }
}

void addArguments(CLI::App& app,
                  ParallaxGenCLIArgs& args)
{
    // Logging.
    auto* const autostartFlag = app.add_flag(
        "--autostart", args.autostart, "Start generation without user input (regenerates the output from scratch)");
    auto* const autostartUpdateFlag
        = app.add_flag("--autostart-update",
                       args.autostartUpdate,
                       "Start updating the previous output in the output location without user input, like the "
                       "\"Update Output\" button (generates from scratch if there is no previous output)");
    autostartFlag->excludes(autostartUpdateFlag);
    autostartUpdateFlag->excludes(autostartFlag);
    app.add_flag("--console", args.console, "Show console in the background");
    app.add_flag("--consider-allmeshes",
                 args.run.considerAllMeshes,
                 "Consider all meshes, even those not in plugins, for patching");
    app.add_flag(
        "--ignore-mo2vfscheck", args.run.ignoreMO2Check, "Ignore MO2 VFS check - might be useful for Linux users");
    app.add_flag(
        "--disable-dyncubemap", args.run.disableDynCubemap, "Do not apply dynamic cubemap to any Complex Material");
    app.add_flag(
        "--force-always-cm",
        args.run.forceAlwaysCM,
        "If upgrade to CM patcher is enabled, everything will be upgraded to CM no matter what (no parallax will be "
        "used)");
    app.add_flag("--exclude-facegens", args.run.excludeFacegens, "Do not patch facegen meshes");
    auto* const esmAllFlag
        = app.add_flag("--esm-all", args.run.esmAll, "ESM flag all output plugins, not just PGPatcher.esp");
    auto* const noEsmFlag = app.add_flag("--no-esm", args.run.noEsm, "Do not ESM flag PGPatcher.esp");
    esmAllFlag->excludes(noEsmFlag);
    noEsmFlag->excludes(esmAllFlag);
}
}

int WINAPI WinMain(HINSTANCE /*hInstance*/,
                   HINSTANCE /*hPrevInstance*/,
                   LPSTR /*lpCmdLine*/,
                   int /*nCmdShow*/)
{
// Block until enter only in debug mode.
#ifdef _DEBUG
    std::cout << "Press ENTER to start (DEBUG mode)...";
    std::cin.get();
#endif

    SetUnhandledExceptionFilter(PGHandlers::customExceptionHandler);

    SetConsoleOutputCP(CP_UTF8);

    // Find location of ParallaxGen.exe.
    const std::filesystem::path exePath = PGHandlers::exePath().parent_path();
    configureDotNetLibDirectory(exePath);

    // CLI Arguments.
    ParallaxGenCLIArgs args;
    CLI::App app { "PGPatcher" };
    addArguments(app, args);

    // Parse CLI Arguments (this is what exits on any validation issues).
    CLI11_PARSE(app, __argc, __argv);

    if (args.console) {
        // Allocate a console.
        AllocConsole();
        SetConsoleOutputCP(CP_UTF8);
    }

    // Main Runner (Catches all exceptions).
    CPPTRACE_TRY { mainRunner(args, exePath); }
    CPPTRACE_CATCH(const std::exception& e)
    {
        ExceptionHandler::setException(e, cpptrace::from_current_exception().to_string());
    }

    int returnCode = 0;
    if (ExceptionHandler::hasException()) {
        ExceptionHandler::throwExceptionOnMainThread();
        returnCode = 1;
    }

    return returnCode;
}
