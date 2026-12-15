#include "core/localizer.hpp"
#include "core/utf8.hpp"

#include <mutex>
#include <regex>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bili {

namespace {

struct Entry {
    const char* sc;
    const char* tc;
    const char* en;
};

const Entry kTranslations[] = {
#include "core/localizer_data.inc"
};

const std::unordered_map<std::string_view, std::pair<std::string_view, std::string_view>>& Table() {
    static const auto map = [] {
        std::unordered_map<std::string_view, std::pair<std::string_view, std::string_view>> m;
        m.reserve(std::size(kTranslations) * 2);
        for (const auto& e : kTranslations) {
            m.emplace(std::string_view(e.sc), std::make_pair(std::string_view(e.tc), std::string_view(e.en)));
        }
        return m;
    }();
    return map;
}

std::mutex g_mutex;
std::string g_lang = "zh-CN";
int g_nextListenerId = 1;
std::vector<std::pair<int, std::function<void()>>> g_listeners;

} // namespace

std::string Localizer::Language() {
    std::lock_guard lock(g_mutex);
    return g_lang;
}

void Localizer::Apply(std::string_view language) {
    if (language != "zh-CN" && language != "zh-TW" && language != "en") {
        throw std::invalid_argument("Unsupported language.");
    }
    std::vector<std::function<void()>> callbacks;
    {
        std::lock_guard lock(g_mutex);
        g_lang = std::string(language);
        for (const auto& [id, fn] : g_listeners) callbacks.push_back(fn);
    }
    for (const auto& cb : callbacks) {
        if (cb) cb();
    }
}

std::string Localizer::Translate(std::string_view source) {
    std::string lang = Language();
    if (lang == "zh-CN") return std::string(source);
    const auto& tbl = Table();
    auto it = tbl.find(source);
    if (it == tbl.end()) return std::string(source);
    return std::string(lang == "zh-TW" ? it->second.first : it->second.second);
}

std::wstring Localizer::TranslateW(std::string_view source) {
    return ToWide(Translate(source));
}

std::string Localizer::Dynamic(std::string_view sourceView) {
    std::string lang = Language();
    std::string source(sourceView);
    if (lang == "zh-CN") return source;
    const auto& tbl = Table();
    auto it = tbl.find(sourceView);
    if (it != tbl.end()) {
        return std::string(lang == "zh-TW" ? it->second.first : it->second.second);
    }
    bool tw = (lang == "zh-TW");
    std::smatch m;

    static const std::regex reAddedRules(R"(^添加规则 (\d+) 条，已存在 (\d+) 条$)");
    if (std::regex_match(source, m, reAddedRules)) {
        return tw ? ("新增規則 " + m[1].str() + " 條，已存在 " + m[2].str() + " 條")
                  : ("Added " + m[1].str() + " rules, " + m[2].str() + " already existed");
    }

    static const std::regex reToolProg(R"(^正在下载 FFmpeg：(\d+) / (\d+|\?) MiB$)");
    if (std::regex_match(source, m, reToolProg)) {
        return std::string(tw ? "正在下載 FFmpeg：" : "Downloading FFmpeg: ") + m[1].str() + " / " + m[2].str() + " MiB";
    }

    static const std::pair<const char*, std::pair<const char*, const char*>> prefixes[] = {
        {"解析失败：", {"解析失敗：", "Parse failed: "}},
        {"下载失败：", {"下載失敗：", "Download failed: "}},
        {"直播间已添加，自动录制已暂停；刷新失败：", {"直播間已新增，自動錄製已暫停；重新整理失敗：", "Room added with automatic recording paused; refresh failed: "}},
        {"获取直播间信息失败：", {"取得直播間資訊失敗：", "Could not load live room information: "}},
        {"录制启动失败：", {"錄製啟動失敗：", "Recording could not start: "}},
        {"验证失败：", {"驗證失敗：", "Login verification failed: "}},
        {"读取失败：", {"讀取失敗：", "Load failed: "}},
        {"查询失败：", {"查詢失敗：", "Lookup failed: "}},
        {"搜索失败：", {"搜尋失敗：", "Search failed: "}},
        {"详情读取失败：", {"詳情讀取失敗：", "Could not load details: "}},
        {"所选流大小: ", {"所選串流大小: ", "Selected stream size: "}},
        {"添加失败：", {"新增失敗：", "Add failed: "}},
        {"操作失败：", {"操作失敗：", "Action failed: "}},
        {"检查失败：", {"檢查失敗：", "Check failed: "}},
        {"获取画质失败：", {"取得畫質失敗：", "Stream lookup failed: "}},
        {"读取合集失败：", {"讀取合集失敗：", "Collection lookup failed: "}},
        {"直播录制不可用：", {"直播錄製無法使用：", "Live recording unavailable: "}},
        {"合并失败，原始片段已保留：", {"合併失敗，原始片段已保留：", "Merge failed; originals kept: "}},
        {"失败：", {"失敗：", "Failed: "}},
        {"登录失败：", {"登入失敗：", "Login failed: "}},
        {"后台运行不可用：", {"背景執行無法使用：", "Background mode unavailable: "}},
        {"退出失败：", {"結束失敗：", "Exit failed: "}},
        {"开机启动不可用：", {"開機啟動無法使用：", "Startup unavailable: "}},
        {"批量任务失败：", {"批次任務失敗：", "Batch failed: "}},
        {"User-Agent 设置失败：", {"User-Agent 設定失敗：", "User-Agent setting failed: "}},
        {"性能设置失败：", {"效能設定失敗：", "Performance setting failed: "}},
        {"设置失败：", {"設定失敗：", "Settings failed: "}},
        {"无法打开链接：", {"無法開啟連結：", "Could not open link: "}},
        {"删除未完成，请检查规则和文件：", {"刪除未完成，請檢查規則和檔案：", "Deletion incomplete; check the rules and files: "}},
    };
    for (const auto& [pfx, tr] : prefixes) {
        std::string_view p(pfx);
        if (StartsWith(source, p)) {
            return std::string(tw ? tr.first : tr.second) + Dynamic(source.substr(p.size()));
        }
    }

    static const std::regex reLoginUnknown(R"(^(.*) · 已登录 · 有效期未知$)");
    if (std::regex_match(source, m, reLoginUnknown)) {
        return m[1].str() + (tw ? " · 已登入 · 有效期限未知" : " · signed in · expiry unknown");
    }
    static const std::regex reLoginExpiry(R"(^(.*) · 已登录 · Cookie 到期时间 (\d{4}-\d{2}-\d{2} \d{2}:\d{2})$)");
    if (std::regex_match(source, m, reLoginExpiry)) {
        return m[1].str() + (tw ? " · 已登入 · Cookie 到期時間 " : " · signed in · Cookie expires ") + m[2].str();
    }
    static const std::regex reDownloading(R"(^下载(视频|音频|封面)：(.*)$)");
    if (std::regex_match(source, m, reDownloading)) {
        std::string kind = m[1].str();
        if (tw) {
            std::string k = (kind == "视频") ? "影片" : (kind == "音频" ? "音訊" : "封面");
            return "下載" + k + "：" + m[2].str();
        }
        std::string k = (kind == "视频") ? "video: " : (kind == "音频" ? "audio: " : "cover: ");
        return "Downloading " + k + m[2].str();
    }
    static const std::regex rePage(R"(^第 (\d+) / (\d+) 页$)");
    if (std::regex_match(source, m, rePage)) {
        return tw ? ("第 " + m[1].str() + " / " + m[2].str() + " 頁") : ("Page " + m[1].str() + " / " + m[2].str());
    }
    static const std::regex reRead(R"(^已读取 (\d+) (个合集视频|个视频|条)…$)");
    if (std::regex_match(source, m, reRead)) {
        return tw ? ("已讀取 " + m[1].str() + " 個項目…") : ("Loaded " + m[1].str() + " items…");
    }
    static const std::regex reSearch(R"(^正在搜索第 (\d+) 页…$)");
    if (std::regex_match(source, m, reSearch)) {
        return tw ? ("正在搜尋第 " + m[1].str() + " 頁…") : ("Searching page " + m[1].str() + "…");
    }
    static const std::regex reRunning(R"(^正在(下载|备份) (BV\w+) P(\d+)$)");
    if (std::regex_match(source, m, reRunning)) {
        bool dl = (m[1].str() == "下载");
        return tw ? (std::string("正在") + (dl ? "下載 " : "備份 ") + m[2].str() + " P" + m[3].str())
                  : (std::string(dl ? "Downloading " : "Backing up ") + m[2].str() + " part " + m[3].str());
    }
    static const std::regex rePart(R"(^(\d+)/(\d+) · (.*)$)");
    if (std::regex_match(source, m, rePart)) {
        return m[1].str() + "/" + m[2].str() + " · " + Dynamic(m[3].str());
    }
    static const std::regex rePartLookup(R"(^正在获取分 P (\d+)/(\d+) 的流…$)");
    if (std::regex_match(source, m, rePartLookup)) {
        return tw ? ("正在取得分 P " + m[1].str() + "/" + m[2].str() + " 的串流…")
                  : ("Loading streams for part " + m[1].str() + "/" + m[2].str() + "…");
    }
    static const std::regex reTotals(R"(^新增 (\d+)，失败 (\d+)，已有完整 (\d+)，失效 (\d+)，其他类型 (\d+)(.*)$)");
    if (std::regex_match(source, m, reTotals)) {
        return tw ? ("新增 " + m[1].str() + "，失敗 " + m[2].str() + "，已有完整 " + m[3].str() + "，失效 " + m[4].str() + "，其他類型 " + m[5].str() + m[6].str())
                  : ("Added " + m[1].str() + ", failed " + m[2].str() + ", complete existing " + m[3].str() + ", invalid " + m[4].str() + ", other types " + m[5].str() + m[6].str());
    }
    static const std::regex reMatches(R"(^匹配 (\d+)，新增 (\d+)，失败 (\d+)，已有但未登记 (\d+)(.*)$)");
    if (std::regex_match(source, m, reMatches)) {
        return tw ? ("符合 " + m[1].str() + "，新增 " + m[2].str() + "，失敗 " + m[3].str() + "，已有但未登記 " + m[4].str() + m[5].str())
                  : ("Matched " + m[1].str() + ", added " + m[2].str() + ", failed " + m[3].str() + ", existing untracked " + m[4].str() + m[5].str());
    }
    static const std::regex reTotal(R"(^(共|共读取|合集共|本页) (\d+) (个任务|个收藏夹|个视频|条)$)");
    if (std::regex_match(source, m, reTotal)) {
        return tw ? ("共 " + m[2].str() + " 個項目") : (m[2].str() + " items");
    }
    static const std::regex reVideoCount(R"(^视频 (\d+)，失效 (\d+)，暂不支持的类型 (\d+)$)");
    if (std::regex_match(source, m, reVideoCount)) {
        return tw ? ("影片 " + m[1].str() + "，失效 " + m[2].str() + "，暫不支援的類型 " + m[3].str())
                  : ("Videos " + m[1].str() + ", invalid " + m[2].str() + ", unsupported " + m[3].str());
    }
    static const std::regex reApiError(R"(^接口错误 (-?\d+)：(.*)$)");
    if (std::regex_match(source, m, reApiError)) {
        return std::string(tw ? ("介面錯誤 " + m[1].str() + "：") : ("API error " + m[1].str() + ": ")) + Dynamic(m[2].str());
    }
    static const std::regex rePartDone(R"(^完成 (\d+)，跳过 (\d+)$)");
    if (std::regex_match(source, m, rePartDone)) {
        return tw ? ("完成 " + m[1].str() + "，略過 " + m[2].str()) : ("Completed " + m[1].str() + ", skipped " + m[2].str());
    }
    return source;
}

std::wstring Localizer::DynamicW(std::string_view source) {
    return ToWide(Dynamic(source));
}

std::string Localizer::Format(std::string_view patternKey, const std::vector<std::string>& args) {
    std::string out = Translate(patternKey);
    for (size_t i = 0; i < args.size(); ++i) {
        out = ReplaceAll(std::move(out), "{" + std::to_string(i) + "}", args[i]);
    }
    return out;
}

std::wstring Localizer::FormatW(std::string_view patternKey, const std::vector<std::string>& args) {
    return ToWide(Format(patternKey, args));
}

int Localizer::AddListener(std::function<void()> cb) {
    std::lock_guard lock(g_mutex);
    int id = g_nextListenerId++;
    g_listeners.emplace_back(id, std::move(cb));
    return id;
}

void Localizer::RemoveListener(int id) {
    std::lock_guard lock(g_mutex);
    std::erase_if(g_listeners, [id](const auto& pair) { return pair.first == id; });
}

} // namespace bili
