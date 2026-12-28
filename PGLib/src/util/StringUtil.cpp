#include "util/StringUtil.hpp"

#include "util/Platform.hpp"

#include <boost/algorithm/string.hpp>
#include <boost/algorithm/string/case_conv.hpp>
#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>

#include <algorithm>
#include <locale>
#include <string>
#include <vector>

namespace StringUtil {

namespace {

constexpr unsigned asciiUpperBound = 127;

} // namespace

std::wstring windows1252toUTF16(const std::string& str) { return Platform::toWide(Platform::codePageWindows1252, str); }

std::string utf16toWindows1252(const std::wstring& str)
{
    return Platform::fromWide(Platform::codePageWindows1252, str);
}

std::wstring asciitoUTF16(const std::string& str) { return Platform::toWide(Platform::codePageUSASCII, str); }

std::string utf16toASCII(const std::wstring& str) { return Platform::fromWide(Platform::codePageUSASCII, str); }

std::vector<std::wstring> utf8VectorToUTF16(const std::vector<std::string>& vec)
{
    std::vector<std::wstring> out;
    out.reserve(vec.size());
    for (const auto& item : vec)
        out.push_back(utf8toUTF16(item));

    return out;
}

std::vector<std::string> utf16VectorToUTF8(const std::vector<std::wstring>& vec)
{
    std::vector<std::string> out;
    out.reserve(vec.size());
    for (const auto& item : vec)
        out.push_back(utf16toUTF8(item));

    return out;
}

std::vector<std::wstring> windows1252VectorToUTF16(const std::vector<std::string>& vec)
{
    std::vector<std::wstring> out;
    out.reserve(vec.size());
    for (const auto& item : vec)
        out.push_back(windows1252toUTF16(item));

    return out;
}

std::vector<std::string> utf16VectorToWindows1252(const std::vector<std::wstring>& vec)
{
    std::vector<std::string> out;
    out.reserve(vec.size());
    for (const auto& item : vec)
        out.push_back(utf16toWindows1252(item));

    return out;
}

std::vector<std::wstring> asciiVectorToUTF16(const std::vector<std::string>& vec)
{
    std::vector<std::wstring> out;
    out.reserve(vec.size());
    for (const auto& item : vec)
        out.push_back(asciitoUTF16(item));

    return out;
}

std::vector<std::string> utf16VectorToASCII(const std::vector<std::wstring>& vec)
{
    std::vector<std::string> out;
    out.reserve(vec.size());
    for (const auto& item : vec)
        out.push_back(utf16toASCII(item));

    return out;
}

std::wstring toLowerASCII(const std::wstring& str) { return boost::to_lower_copy(str, std::locale::classic()); }

std::wstring utf8toUTF16(const std::string& str) { return Platform::toWide(Platform::codePageUTF8, str); }

std::string utf16toUTF8(const std::wstring& wStr) { return Platform::fromWide(Platform::codePageUTF8, wStr); }

bool containsOnlyAscii(const std::string& str)
{
    // Compared as byte values, so every byte above 0x7F is rejected.
    return std::ranges::all_of(str, [](unsigned char ch) { return ch <= asciiUpperBound; });
}

bool containsOnlyAscii(const std::wstring& str)
{
    return std::ranges::all_of(str, [](wchar_t wc) { return wc <= asciiUpperBound; });
}

bool checkIfStringInJSONArray(const nlohmann::json& json,
                              const std::string& str)
{
    if (json.is_array()) {
        for (const auto& item : json)
            if (item.is_string() && item.get<std::string>() == str)
                return true;
    }
    return false;
}

std::string toLowerASCIIFast(const std::string& str)
{
    std::string lowerStr = str;
    for (char& ch : lowerStr)
        if (ch >= 'A' && ch <= 'Z')
            ch += ('a' - 'A');
    return lowerStr;
}

std::wstring toLowerASCIIFast(const std::wstring& str)
{
    std::wstring lowerStr = str;
    for (wchar_t& ch : lowerStr)
        if (ch >= L'A' && ch <= L'Z')
            ch += (L'a' - L'A');
    return lowerStr;
}

void toLowerASCIIFastInPlace(std::string& str)
{
    for (char& ch : str)
        if (ch >= 'A' && ch <= 'Z')
            ch += ('a' - 'A');
}

void toLowerASCIIFastInPlace(std::wstring& str)
{
    for (wchar_t& ch : str)
        if (ch >= L'A' && ch <= L'Z')
            ch += (L'a' - L'A');
}

} // namespace StringUtil
