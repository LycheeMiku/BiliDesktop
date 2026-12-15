#include "core/download_naming.hpp"
#include "core/utf8.hpp"

#include <algorithm>
#include <cstdio>
#include <regex>
#include <stdexcept>

namespace bili {

namespace {
bool IsInvalidFileChar(wchar_t c) {
    if (c < 32) return true;
    switch (c) {
        case L'<': case L'>': case L':': case L'"': case L'/':
        case L'\\': case L'|': case L'?': case L'*':
            return true;
        default: return false;
    }
}
} // namespace

std::string DownloadNaming::SafeComponent(const std::string& text) {
    std::wstring w = ToWide(text);
    for (wchar_t& c : w) {
        if (IsInvalidFileChar(c)) c = L'_';
    }
    while (!w.empty() && (w.front() == L' ' || w.front() == L'\t')) w.erase(w.begin());
    while (!w.empty() && (w.back() == L' ' || w.back() == L'\t' || w.back() == L'.')) w.pop_back();
    if (w.size() > 100) {
        w.resize(100);
        while (!w.empty() && (w.back() == L' ' || w.back() == L'.')) w.pop_back();
    }
    std::string clean = ToUtf8(w);
    if (Trim(clean).empty() || clean == "." || clean == "..") clean = "video";
    static const std::regex reReserved(R"(^(CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])(?:\.|$))", std::regex::icase);
    if (std::regex_search(clean, reReserved)) clean = "_" + clean;
    return clean;
}

bool DownloadNaming::NeedsFolder(const VideoInfo& video) {
    if (video.pages.size() > 1) return true;
    for (const auto& p : video.pages) {
        if (p.episodeId.has_value()) return true;
    }
    return false;
}

std::filesystem::path DownloadNaming::Folder(const std::filesystem::path& root, const VideoInfo& video) {
    if (!NeedsFolder(video)) return root;
    return root / PathFromUtf8(SafeComponent(video.title + " [" + video.bvid + "]"));
}

std::string DownloadNaming::AudioTitle(const VideoInfo& video, const VideoPage* page, const std::optional<std::string>& collectionItemTitle) {
    if (page && NeedsFolder(video)) {
        static const std::regex rePrefix(R"(^P\d+\s*·\s*)");
        return Trim(std::regex_replace(page->label, rePrefix, ""));
    }
    if (video.collectionItemTitle && !Trim(*video.collectionItemTitle).empty()) return *video.collectionItemTitle;
    if (collectionItemTitle && !Trim(*collectionItemTitle).empty()) return *collectionItemTitle;
    return video.title;
}

std::string DownloadNaming::AudioBaseName(const VideoInfo& video, const VideoPage* page, const std::optional<std::string>& collectionItemTitle) {
    return SafeComponent(AudioTitle(video, page, collectionItemTitle));
}

std::string DownloadNaming::BaseName(const VideoInfo& video, const VideoPage* page, int pageNumber, const VideoStream* stream, const AudioStream* audio) {
    std::string title;
    if (NeedsFolder(video) && page) {
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "%03d-", pageNumber);
        title = std::string(buf) + page->label;
    } else {
        title = video.title;
    }
    std::string quality;
    if (stream) {
        quality = "-" + StreamLabels::Video(stream->quality) + "-" + stream->codec;
    } else if (audio) {
        quality = "-" + StreamLabels::Audio(audio->quality);
    }
    return SafeComponent(title + quality);
}

bool BatchPolicy::NeedsMatroska(const AudioStream& audio) {
    return audio.quality == 30251 || StartsWith(ToLowerAscii(audio.codec), "flac");
}

bool BatchPolicy::ChooseMatroska(BatchFormat format, const AudioStream* audio) {
    switch (format) {
        case BatchFormat::Automatic: return audio && NeedsMatroska(*audio);
        case BatchFormat::Mp4: return false;
        case BatchFormat::Matroska: return true;
    }
    return false;
}

bool BatchPolicy::OutputAlreadyExists(BatchFormat format, const std::filesystem::path& mp4Path, const std::filesystem::path& mkvPath) {
    switch (format) {
        case BatchFormat::Automatic: return std::filesystem::exists(mp4Path) || std::filesystem::exists(mkvPath);
        case BatchFormat::Mp4: return std::filesystem::exists(mp4Path);
        case BatchFormat::Matroska: return std::filesystem::exists(mkvPath);
    }
    return false;
}

std::string BatchPolicy::FileName(const std::string& bvid, int number, const std::string& label, bool audioOnly, bool matroska) {
    static const std::regex reCourse(R"(^course-ss[1-9][0-9]*$)");
    bool isCourse = std::regex_match(bvid, reCourse);
    if ((!isCourse && BiliApi::ExtractBvid(bvid) != bvid) || number < 1) {
        throw std::invalid_argument("视频标识或分 P 序号无效。");
    }
    std::string clean = DownloadNaming::SafeComponent(label);
    char num[32]{};
    std::snprintf(num, sizeof(num), "_P%03d_", number);
    return bvid + num + clean + (matroska ? ".mkv" : (audioOnly ? ".m4a" : ".mp4"));
}

std::optional<VideoStream> BatchPolicy::ChooseVideo(const std::vector<VideoStream>& streams, const VideoStream* preferred) {
    if (streams.empty()) return std::nullopt;
    if (preferred) {
        for (const auto& v : streams) {
            if (v.quality == preferred->quality && v.codec == preferred->codec) return v;
        }
        const VideoStream* bestLower = nullptr;
        for (const auto& v : streams) {
            if (v.quality <= preferred->quality) {
                if (!bestLower || v.quality > bestLower->quality || (v.quality == bestLower->quality && v.bandwidth > bestLower->bandwidth)) {
                    bestLower = &v;
                }
            }
        }
        if (bestLower) return *bestLower;
    }
    auto it = std::max_element(streams.begin(), streams.end(), [](const VideoStream& a, const VideoStream& b) {
        if (a.quality != b.quality) return a.quality < b.quality;
        return a.bandwidth < b.bandwidth;
    });
    return *it;
}

std::optional<AudioStream> BatchPolicy::ChooseAudio(const std::vector<AudioStream>& streams, const AudioStream* preferred) {
    if (streams.empty()) return std::nullopt;
    if (preferred) {
        for (const auto& a : streams) {
            if (a.quality == preferred->quality && a.codec == preferred->codec) return a;
        }
        const AudioStream* bestLower = nullptr;
        for (const auto& a : streams) {
            if (a.bandwidth <= preferred->bandwidth) {
                if (!bestLower || a.bandwidth > bestLower->bandwidth) bestLower = &a;
            }
        }
        if (bestLower) return *bestLower;
    }
    auto it = std::max_element(streams.begin(), streams.end(), [](const AudioStream& a, const AudioStream& b) {
        return a.bandwidth < b.bandwidth;
    });
    return *it;
}

} // namespace bili
