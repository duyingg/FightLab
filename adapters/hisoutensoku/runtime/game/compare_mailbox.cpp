#include "../../soku_live/frame_ipc.hpp"
#include <memory>

using fightlab_ipc::FrameMailbox;

extern "C" __declspec(dllexport) FrameMailbox *create_mailbox(const char *token) noexcept {
    try {
        auto mailbox = std::make_unique<FrameMailbox>();
        if (!mailbox->open(token, true) || !mailbox->adaptiveAvailable()) return nullptr;
        mailbox->enableAdaptive();
        return mailbox.release();
    } catch (...) {
        return nullptr;
    }
}

extern "C" __declspec(dllexport) void close_mailbox(FrameMailbox *mailbox) noexcept {
    delete mailbox;
}

extern "C" __declspec(dllexport) BOOL send_mailbox(FrameMailbox *mailbox, const char *data, size_t size) noexcept {
    return mailbox->send(data, size, false);
}

extern "C" __declspec(dllexport) BOOL receive_mailbox(FrameMailbox *mailbox, HANDLE worker, char *data,
                                                    size_t size) noexcept {
    size_t received = 0;
    return mailbox->receive(data, size, received, true, 150000, worker) == WAIT_OBJECT_0 && received == size;
}
