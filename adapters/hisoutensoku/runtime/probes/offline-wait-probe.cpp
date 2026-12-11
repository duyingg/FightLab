#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include "../game/offline_wait_counts.hpp"

extern "C" void WINAPI OfflineSleep(DWORD milliseconds) noexcept;
extern "C" DWORD WINAPI OfflineWaitForSingleObject(HANDLE object, DWORD milliseconds) noexcept;
extern "C" void OfflineReadWaitCounts(OfflineWaitCounts *out) noexcept;

using Clock = std::chrono::steady_clock;

int main() {
    const auto event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!event) return 1;
    if (OfflineWaitForSingleObject(event, 0) != WAIT_TIMEOUT || !SetEvent(event) ||
        OfflineWaitForSingleObject(event, 1) != WAIT_OBJECT_0) return 2;
    if (OfflineWaitForSingleObject(nullptr, 1) != WAIT_FAILED || GetLastError() != ERROR_INVALID_HANDLE) return 3;

    std::array<double, 24> sleeping{}, waiting{}, ordinary{};
    for (std::size_t i = 0; i < sleeping.size(); ++i) {
        SetLastError(ERROR_BUSY);
        auto start = Clock::now();
        OfflineSleep(1);
        if (GetLastError() != ERROR_BUSY) return 4;
        sleeping[i] = std::chrono::duration<double, std::milli>(Clock::now() - start).count();

        start = Clock::now();
        if (OfflineWaitForSingleObject(event, 1) != WAIT_TIMEOUT) return 5;
        waiting[i] = std::chrono::duration<double, std::milli>(Clock::now() - start).count();

        start = Clock::now();
        Sleep(1);
        ordinary[i] = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    }
    CloseHandle(event);
    const auto median = [](auto &values) {
        auto mid = values.begin() + values.size() / 2;
        std::nth_element(values.begin(), mid, values.end());
        return *mid;
    };
    const double sleep = median(sleeping), wait = median(waiting), normal = median(ordinary);
    std::printf("request_ms=1 sleep_median_ms=%.3f wait_median_ms=%.3f ordinary_sleep_median_ms=%.3f\n",
                sleep, wait, normal);
    if (sleep < 0.8 || wait < 0.8 || sleep > 5.0 || wait > 5.0 || GetModuleHandleW(L"winmm.dll")) return 6;
    OfflineWaitCounts counts{};
    OfflineReadWaitCounts(&counts);
    if (counts.sleep_calls != sleeping.size() || counts.sleep_requested_ms != sleeping.size() ||
        counts.object_wait_calls != waiting.size() + 2 || counts.object_wait_requested_ms != waiting.size() + 2) return 7;
    std::puts("signal_timeout_and_failure=verified winmm_mapping=none");
    return 0;
}
