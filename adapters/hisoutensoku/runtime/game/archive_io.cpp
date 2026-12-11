// Mapped payloads for the original 1.10a archive reader in the private arena.
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <emmintrin.h>
#include <intrin.h>
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <iterator>
#include "archive_io.hpp"

#pragma comment(linker, "/EXPORT:CreateFileA=_ArchiveOpen@28")
#pragma comment(linker, "/EXPORT:SetFilePointer=_ArchiveSeek@16")
#pragma comment(linker, "/EXPORT:ReadFile=_ArchiveReadFile@20")
#pragma comment(linker, "/EXPORT:CloseHandle=_ArchiveClose@4")
#pragma comment(linker, "/EXPORT:OfflineArchiveRead=@ReadArchivePayload@16")

namespace {
SRWLOCK archive_lock = SRWLOCK_INIT;
struct Lock {
    Lock() { AcquireSRWLockExclusive(&archive_lock); }
    ~Lock() { ReleaseSRWLockExclusive(&archive_lock); }
};

struct View {
    const unsigned char *bytes;
    DWORD size;
    HANDLE read_lease;
};
struct Cursor {
    HANDLE handle;
    const View *view;
    LONGLONG offset;
};
constexpr const char *archives[]{"th123a.dat", "th123b.dat", "th123c.dat", "th105a.dat", "th105b.dat", "th105c.dat"};
View views[6]{};
Cursor cursors[128]{};
size_t open_count{};
ArchiveIoCounts counts{};

int archive_index(const char *path) noexcept {
    const char *leaf = path;
    for (; *path; ++path)
        if (*path == '\\' || *path == '/') leaf = path + 1;
    for (int i = 0; i < 6; ++i)
        if (_stricmp(leaf, archives[i]) == 0) return i;
    return -1;
}

Cursor *find_cursor(HANDLE file) noexcept {
    for (size_t i = 0; i < open_count; ++i)
        if (cursors[i].handle == file) return &cursors[i];
    return nullptr;
}

void remove_cursor(Cursor *cursor) noexcept {
    *cursor = cursors[--open_count];
}

bool restore_os_cursor(Cursor *cursor) noexcept {
    LARGE_INTEGER offset{};
    offset.QuadPart = cursor->offset;
    if (!SetFilePointerEx(cursor->handle, offset, nullptr, FILE_BEGIN)) return false;
    remove_cursor(cursor);
    return true;
}

void map_archive(HANDLE file, View &view) noexcept {
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 6 || size.QuadPart > MAXDWORD) return;
    const auto mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!mapping) return;
    auto *bytes = static_cast<const unsigned char *>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0));
    CloseHandle(mapping);
    if (!bytes) return;
    HANDLE lease{};
    if (!DuplicateHandle(GetCurrentProcess(), file, GetCurrentProcess(), &lease, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        UnmapViewOfFile(bytes);
        return;
    }
    view = {bytes, size.LowPart, lease}; // Pin the immutable file for the life of the arena.
    ++counts.files;
}

void decode_bytes(unsigned char *out, const unsigned char *in, DWORD bytes, unsigned char key) noexcept {
    if (!key) {
        if (out != in && bytes) std::memcpy(out, in, bytes);
        return;
    }
    const auto mask = _mm_set1_epi8(static_cast<char>(key));
    for (; bytes >= 16; bytes -= 16, in += 16, out += 16)
        _mm_storeu_si128(reinterpret_cast<__m128i *>(out),
                         _mm_xor_si128(_mm_loadu_si128(reinterpret_cast<const __m128i *>(in)), mask));
    for (DWORD i = 0; i < bytes; ++i) out[i] = in[i] ^ key;
}

bool copy_mapping(unsigned char *out, const unsigned char *in, DWORD bytes, unsigned char key) noexcept {
    __try {
        decode_bytes(out, in, bytes, key);
        return true;
    } __except (GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        SetLastError(ERROR_READ_FAULT);
        return false;
    }
}

BOOL read_payload(HANDLE file, void *out, DWORD request, DWORD *read, OVERLAPPED *overlap, unsigned char key) noexcept {
    {
        Lock lock;
        if (auto *cursor = find_cursor(file)) {
            if (!overlap && read && (out || !request)) {
                *read = 0;
                if (cursor->offset >= cursor->view->size || !request) return TRUE;
                const auto offset = static_cast<DWORD>(cursor->offset);
                const DWORD available = (std::min)(request, cursor->view->size - offset);
                if (!copy_mapping(static_cast<unsigned char *>(out), cursor->view->bytes + offset, available, key))
                    return FALSE;
                cursor->offset += available;
                *read = available;
                ++counts.reads;
                counts.bytes += available;
                return TRUE;
            }
            if (!restore_os_cursor(cursor)) return FALSE;
        }
    }
    const auto ok = ReadFile(file, out, request, read, overlap);
    if (ok && key) decode_bytes(static_cast<unsigned char *>(out), static_cast<unsigned char *>(out), *read, key);
    return ok;
}

struct StockArchiveReader {
    void *vtable;
    HANDLE file;
    DWORD bytes_read, length, begin, position;
    unsigned char xor_key;
};
static_assert(offsetof(StockArchiveReader, file) == 4 && offsetof(StockArchiveReader, xor_key) == 0x18);
}

extern "C" HANDLE WINAPI ArchiveOpen(LPCSTR path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES security,
                                      DWORD creation, DWORD flags, HANDLE template_file) noexcept {
    const auto caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
    const auto file = CreateFileA(path, access, share, security, creation, flags, template_file);
    // This is the archive payload open. Headers, score, profiles and every other
    // Win32 caller use their normal file handles and operating-system offsets.
    if (file == INVALID_HANDLE_VALUE || caller != 0x0041c1b6 || access != GENERIC_READ || share != FILE_SHARE_READ ||
        creation != OPEN_EXISTING || flags != FILE_ATTRIBUTE_NORMAL || !path) return file;
    const auto index = archive_index(path);
    if (index < 0) return file;
    const auto last_error = GetLastError();
    {
        Lock lock;
        auto &view = views[index];
        if (!view.bytes) map_archive(file, view);
        if (view.bytes && open_count < std::size(cursors)) cursors[open_count++] = {file, &view, 0};
    }
    SetLastError(last_error);
    return file;
}

extern "C" DWORD WINAPI ArchiveSeek(HANDLE file, LONG distance, PLONG high, DWORD origin) noexcept {
    {
        Lock lock;
        if (auto *cursor = find_cursor(file)) {
            if (!high && origin <= FILE_END) {
                const LONGLONG base = origin == FILE_BEGIN ? 0 : origin == FILE_CURRENT ? cursor->offset : cursor->view->size;
                const auto offset = base + distance;
                if (offset < 0 || offset > MAXDWORD) {
                    SetLastError(offset < 0 ? ERROR_NEGATIVE_SEEK : ERROR_INVALID_PARAMETER);
                    return INVALID_SET_FILE_POINTER;
                }
                cursor->offset = offset;
                ++counts.seeks;
                if (offset == MAXDWORD) SetLastError(NO_ERROR);
                return static_cast<DWORD>(offset);
            }
            if (!restore_os_cursor(cursor)) return INVALID_SET_FILE_POINTER;
        }
    }
    return SetFilePointer(file, distance, high, origin);
}

extern "C" BOOL WINAPI ArchiveReadFile(HANDLE file, LPVOID out, DWORD request, LPDWORD read, LPOVERLAPPED overlap) noexcept {
    return read_payload(file, out, request, read, overlap, 0);
}

extern "C" BOOL WINAPI ArchiveClose(HANDLE file) noexcept {
    {
        Lock lock;
        if (auto *cursor = find_cursor(file)) remove_cursor(cursor);
    }
    return CloseHandle(file);
}

extern "C" bool __fastcall ReadArchivePayload(StockArchiveReader *stream, void *, void *out, DWORD requested) noexcept {
    // Preserve the stock stream's clipping and position bookkeeping.
    const DWORD end = stream->begin + stream->length;
    if (end < stream->position + requested) requested = end - stream->position;
    stream->bytes_read = 0;
    read_payload(stream->file, out, requested, &stream->bytes_read, nullptr, stream->xor_key);
    stream->position += stream->bytes_read;
    return stream->bytes_read != 0;
}

extern "C" __declspec(dllexport) void OfflineReadArchiveIo(ArchiveIoCounts *out) noexcept {
    Lock lock;
    *out = counts;
}
