#include "pgutil/PGGamePath.hpp"

#include "util/StringUtil.hpp"

#include <algorithm>
#include <filesystem>
#include <string>
#include <string_view>

namespace {

constexpr std::wstring_view separators = L"\\/";

bool isSeparator(wchar_t ch) { return ch == L'\\' || ch == L'/'; }

} // namespace

namespace PGGamePath {

std::filesystem::path toNative(const std::filesystem::path& gamePath)
{
    std::wstring native = gamePath.wstring();
    std::ranges::replace(native, L'\\', static_cast<wchar_t>(std::filesystem::path::preferred_separator));
    return native;
}

std::wstring parent(std::wstring_view gamePath)
{
    const auto pos = gamePath.find_last_of(separators);
    return pos == std::wstring_view::npos ? std::wstring() : std::wstring(gamePath.substr(0, pos));
}

std::wstring topFolder(std::wstring_view gamePath)
{
    return std::wstring(gamePath.substr(0, gamePath.find_first_of(separators)));
}

std::wstring filename(std::wstring_view gamePath)
{
    const auto pos = gamePath.find_last_of(separators);
    return std::wstring(pos == std::wstring_view::npos ? gamePath : gamePath.substr(pos + 1));
}

bool isBelow(std::wstring_view gamePath,
             std::wstring_view folder)
{
    if (gamePath.size() <= folder.size() || !isSeparator(gamePath[folder.size()]))
        return false;

    const std::wstring lower = StringUtil::toLowerASCIIFast(std::wstring(gamePath.substr(0, folder.size())));
    return std::ranges::equal(
        lower, folder, [](wchar_t a, wchar_t b) { return a == b || (isSeparator(a) && isSeparator(b)); });
}

} // namespace PGGamePath
