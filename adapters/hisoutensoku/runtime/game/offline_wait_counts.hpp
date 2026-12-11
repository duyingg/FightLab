#pragma once

struct OfflineWaitCounts {
    unsigned long sleep_calls, sleep_requested_ms;
    unsigned long object_wait_calls, object_wait_requested_ms;
};

using ReadOfflineWaitCounts = void (__cdecl *)(OfflineWaitCounts *);
