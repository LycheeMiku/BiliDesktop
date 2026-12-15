#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace bili {

struct LiveDanmakuCallbacks {
    std::function<void()> onLiveStarted;
    std::function<void()> onLiveEnded;
    std::function<void(const std::string& newTitle)> onTitleChanged;
};

class LiveDanmakuClient {
public:
    LiveDanmakuClient(int roomId, std::string cookie, LiveDanmakuCallbacks callbacks);
    ~LiveDanmakuClient();

    void Start();
    void Stop();

    void BeginXmlRecording(const std::filesystem::path& xmlPath, int64_t startUnixMs);
    void EndXmlRecording();

private:
    void RunLoop();
    void HandleJsonCommand(const std::string& jsonText);
    void WriteDanmakuXml(const std::string& text, double offsetSec, int mode, int fontSize, int color, int64_t timestamp, const std::string& uidHash);

    int roomId_ = 0;
    std::string cookie_;
    LiveDanmakuCallbacks callbacks_;
    std::atomic<bool> stopping_{false};
    std::thread worker_;

    std::mutex xmlMu_;
    std::ofstream xmlOut_;
    int64_t xmlStartMs_ = 0;
};

} // namespace bili
