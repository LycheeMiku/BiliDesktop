#pragma once

#include <functional>
#include <string>
#include <string_view>

namespace bili {

class Localizer {
public:
    static std::string Language();
    static void Apply(std::string_view language);
    static std::string Translate(std::string_view source);
    static std::wstring TranslateW(std::string_view source);
    static std::string Dynamic(std::string_view source);
    static std::wstring DynamicW(std::string_view source);
    static std::string Format(std::string_view patternKey, const std::vector<std::string>& args);
    static std::wstring FormatW(std::string_view patternKey, const std::vector<std::string>& args);

    static int AddListener(std::function<void()> cb);
    static void RemoveListener(int id);
};

} // namespace bili
