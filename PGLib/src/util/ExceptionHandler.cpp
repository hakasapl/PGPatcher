#include "util/ExceptionHandler.hpp"

#include "util/Logger.hpp"

#include <atomic>
#include <cpptrace/utils.hpp>
#include <exception>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <typeinfo>

// Statics.
std::thread::id ExceptionHandler::s_mainThreadId;
std::atomic<bool> ExceptionHandler::s_exceptionThrown { false };
std::mutex ExceptionHandler::s_exceptionMutex;
std::string ExceptionHandler::s_exceptionType;
std::string ExceptionHandler::s_exceptionMessage;
std::string ExceptionHandler::s_exceptionStackTrace;
std::atomic<ExceptionHandler::TaskGuard> ExceptionHandler::s_taskGuard { nullptr };

void ExceptionHandler::setMainThread() { s_mainThreadId = std::this_thread::get_id(); }

void ExceptionHandler::throwExceptionOnMainThread()
{
    if (s_mainThreadId != std::this_thread::get_id())
        throw std::runtime_error("throwExceptionOnMainThread called from non-main thread");

    if (s_exceptionThrown.load()) {
        // Only log critical message if an exception has been thrown.
        const std::scoped_lock lock(s_exceptionMutex);
        Logger::critical(
            "An unhandled exception occurred. Please provide your full log in the bug report.\nException type: "
            "\"{}\" / Message: \"{}\"\n{}",
            s_exceptionType,
            s_exceptionMessage,
            s_exceptionStackTrace);
    }
}

void ExceptionHandler::setException(const std::exception& e,
                                    const std::string& stackTrace)
{
    const std::scoped_lock lock(s_exceptionMutex);
    if (!s_exceptionThrown.load()) {
        s_exceptionType = cpptrace::demangle(typeid(e).name());
        s_exceptionMessage = e.what();
        s_exceptionStackTrace = stackTrace;
        s_exceptionThrown.store(true);
    }
}

bool ExceptionHandler::hasException() { return s_exceptionThrown.load(); }

void ExceptionHandler::reset()
{
    const std::scoped_lock lock(s_exceptionMutex);
    s_exceptionType.clear();
    s_exceptionMessage.clear();
    s_exceptionStackTrace.clear();
    s_exceptionThrown.store(false);
}

bool ExceptionHandler::runGuarded(const std::function<void()>& task)
{
    if (auto* const guard = s_taskGuard.load())
        return guard(task);

    try {
        task();
    } catch (const std::exception& e) {
        setException(e, "");
        return false;
    }

    return true;
}

void ExceptionHandler::setTaskGuard(TaskGuard guard) { s_taskGuard.store(guard); }
