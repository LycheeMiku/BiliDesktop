#include "core/single_instance.hpp"
#include "core/utf8.hpp"

#include <sddl.h>
#include <stdexcept>
#include <vector>

namespace bili {

namespace {
std::string CurrentUserSidString() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
    DWORD len = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &len);
    std::vector<uint8_t> buf(len);
    std::string sidStr;
    if (len > 0 && GetTokenInformation(token, TokenUser, buf.data(), len, &len)) {
        auto* tu = reinterpret_cast<TOKEN_USER*>(buf.data());
        LPWSTR s = nullptr;
        if (ConvertSidToStringSidW(tu->User.Sid, &s) && s) {
            sidStr = ToUtf8(s);
            LocalFree(s);
        }
    }
    CloseHandle(token);
    return sidStr;
}
} // namespace

SingleInstance::SingleInstance(const std::string& identityOverride) {
    std::string id = identityOverride.empty() ? CurrentUserSidString() : identityOverride;
    if (id.empty()) {
        wchar_t user[256]{};
        DWORD n = 256;
        if (GetUserNameW(user, &n)) id = ToUtf8(user);
    }
    std::string suffix = Sha256HexUpper(id.data(), id.size()).substr(0, 24);
    pipePath_ = L"\\\\.\\pipe\\BiliDesktop-activation-" + ToWide(suffix);
    std::wstring mutexName = L"Global\\BiliDesktop-instance-" + ToWide(suffix);

    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    mutex_ = CreateMutexW(nullptr, FALSE, mutexName.c_str());
    if (!mutex_) {
        // Fallback to Local\ if Global\ creation fails due to session privileges
        mutexName = L"Local\\BiliDesktop-instance-" + ToWide(suffix);
        mutex_ = CreateMutexW(nullptr, FALSE, mutexName.c_str());
    }
    if (!mutex_) throw std::runtime_error("CreateMutexW failed");

    DWORD wait = WaitForSingleObject(mutex_, 0);
    isPrimary_ = (wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED);
}

SingleInstance::~SingleInstance() {
    Stop();
    if (mutex_) {
        if (isPrimary_) ReleaseMutex(mutex_);
        CloseHandle(mutex_);
        mutex_ = nullptr;
    }
    if (stopEvent_) {
        CloseHandle(stopEvent_);
        stopEvent_ = nullptr;
    }
}

void SingleInstance::StartListening(std::function<void()> onActivate) {
    if (!isPrimary_ || listener_.joinable()) return;
    listener_ = std::thread([this, cb = std::move(onActivate)] {
        std::string sidStr = CurrentUserSidString();
        std::wstring sddl = sidStr.empty()
            ? L"D:P(A;;GA;;;OW)"
            : (L"D:P(A;;GA;;;" + ToWide(sidStr) + L")");

        while (!stopping_.load()) {
            PSECURITY_DESCRIPTOR sd = nullptr;
            SECURITY_ATTRIBUTES sa{};
            sa.nLength = sizeof(sa);
            sa.bInheritHandle = FALSE;
            if (ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) {
                sa.lpSecurityDescriptor = sd;
            }
            HANDLE pipe = CreateNamedPipeW(
                pipePath_.c_str(),
                PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                1, 64, 64, 0,
                sd ? &sa : nullptr);
            if (sd) LocalFree(sd);
            if (pipe == INVALID_HANDLE_VALUE) {
                WaitForSingleObject(stopEvent_, 100);
                continue;
            }

            OVERLAPPED ov{};
            ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            BOOL connected = ConnectNamedPipe(pipe, &ov);
            DWORD err = GetLastError();
            bool hasClient = false;
            if (connected || err == ERROR_PIPE_CONNECTED) {
                hasClient = true;
            } else if (err == ERROR_IO_PENDING) {
                HANDLE handles[2] = {ov.hEvent, stopEvent_};
                DWORD w = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
                if (w == WAIT_OBJECT_0) {
                    DWORD transferred = 0;
                    hasClient = GetOverlappedResult(pipe, &ov, &transferred, FALSE) != 0;
                } else {
                    CancelIoEx(pipe, &ov);
                }
            }

            if (hasClient && !stopping_.load()) {
                uint8_t req = 0;
                DWORD rd = 0;
                ResetEvent(ov.hEvent);
                BOOL ok = ReadFile(pipe, &req, 1, &rd, &ov);
                if (!ok && GetLastError() == ERROR_IO_PENDING) {
                    HANDLE handles[2] = {ov.hEvent, stopEvent_};
                    if (WaitForMultipleObjects(2, handles, FALSE, 3000) == WAIT_OBJECT_0) {
                        ok = GetOverlappedResult(pipe, &ov, &rd, FALSE);
                    } else {
                        CancelIoEx(pipe, &ov);
                    }
                }
                if (ok && rd == 1 && req == 1) {
                    if (cb) cb();
                    uint8_t resp = 1;
                    DWORD wr = 0;
                    ResetEvent(ov.hEvent);
                    if (!WriteFile(pipe, &resp, 1, &wr, &ov) && GetLastError() == ERROR_IO_PENDING) {
                        WaitForSingleObject(ov.hEvent, 3000);
                    }
                    FlushFileBuffers(pipe);
                }
            }
            CloseHandle(ov.hEvent);
            DisconnectNamedPipe(pipe);
            CloseHandle(pipe);
        }
    });
}

bool SingleInstance::NotifyPrimary(int timeoutMs) {
    if (isPrimary_) return false;
    ULONGLONG deadline = GetTickCount64() + static_cast<ULONGLONG>(timeoutMs);
    while (GetTickCount64() < deadline) {
        HANDLE pipe = CreateFileW(pipePath_.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (pipe != INVALID_HANDLE_VALUE) {
            uint8_t req = 1, resp = 0;
            DWORD wr = 0, rd = 0;
            bool ok = WriteFile(pipe, &req, 1, &wr, nullptr) && wr == 1 &&
                      ReadFile(pipe, &resp, 1, &rd, nullptr) && rd == 1 && resp == 1;
            CloseHandle(pipe);
            return ok;
        }
        DWORD err = GetLastError();
        if (err == ERROR_PIPE_BUSY) {
            WaitNamedPipeW(pipePath_.c_str(), 200);
        } else {
            Sleep(50);
        }
    }
    return false;
}

void SingleInstance::Stop() {
    stopping_.store(true);
    if (stopEvent_) SetEvent(stopEvent_);
    if (listener_.joinable()) listener_.join();
}

} // namespace bili
