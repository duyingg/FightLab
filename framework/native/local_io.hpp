#pragma once
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <algorithm>
#include <memory>
#include <nlohmann/json.hpp>
#include "common.hpp"

namespace fightlab::local {
// Serialize forced termination with this experiment's package publisher only.
class PublicationGuard {
    HANDLE mutex=nullptr;
    bool owned=false;
public:
    PublicationGuard(const std::filesystem::path &dir,DWORD timeout) {
        const auto digest=fightlab::sha256(std::filesystem::absolute(dir).lexically_normal().generic_u8string());
        const auto name=L"Local\\FightLabTrial-"+std::wstring(digest.begin(),digest.end());
        mutex=CreateMutexW(nullptr,FALSE,name.c_str());
        if(!mutex)throw std::runtime_error("Cannot open trial publication guard");
        const auto result=WaitForSingleObject(mutex,timeout);
        owned=result==WAIT_OBJECT_0 || result==WAIT_ABANDONED;
        if(!owned && result!=WAIT_TIMEOUT){
            CloseHandle(mutex);
            throw std::runtime_error("Cannot wait for trial publication guard");
        }
    }
    PublicationGuard(const PublicationGuard&)=delete;
    bool acquired() const {return owned;}
    ~PublicationGuard(){if(owned)ReleaseMutex(mutex);CloseHandle(mutex);}
};
inline std::string read_bytes(const std::filesystem::path &p) {
    std::string bytes;
    {
        // A polling reader may keep its snapshot while the writer replaces the path.
        auto raw = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (raw == INVALID_HANDLE_VALUE)
            throw std::system_error(GetLastError(), std::system_category(), "Open " + p.u8string());
        std::unique_ptr<void, decltype(&CloseHandle)> handle(raw, CloseHandle);
        LARGE_INTEGER size;
        if (!GetFileSizeEx(raw, &size))
            throw std::system_error(GetLastError(), std::system_category(), "Size " + p.u8string());
        bytes.resize(static_cast<size_t>(size.QuadPart));
        size_t offset = 0;
        while (offset < bytes.size()) {
            DWORD count;
            auto length = static_cast<DWORD>((std::min)(bytes.size() - offset, size_t(1 << 20)));
            if (!ReadFile(raw, bytes.data() + offset, length, &count, nullptr))
                throw std::system_error(GetLastError(), std::system_category(), "Read " + p.u8string());
            if (!count) throw std::runtime_error("Incomplete record " + p.u8string());
            offset += count;
        }
    }
    return bytes;
}
inline std::filesystem::path status_snapshot(const std::filesystem::path &p) {
    const auto pending=p.parent_path()/"status.pending.json";
    return std::filesystem::is_regular_file(pending) ? pending : p;
}
inline nlohmann::json read(const std::filesystem::path &p) {
    if (p.filename()=="status.json") {
        const auto snapshot=status_snapshot(p);
        if (snapshot!=p) {
            try { return nlohmann::json::parse(read_bytes(snapshot)); }
            catch (const std::system_error &e) {
                if (e.code().value()!=ERROR_FILE_NOT_FOUND) throw;
                // The writer just reconciled the pending snapshot to the usual path.
            }
        }
    }
    return nlohmann::json::parse(read_bytes(p));
}
inline bool sharing_error(DWORD e) {
    return e==ERROR_SHARING_VIOLATION || e==ERROR_ACCESS_DENIED || e==ERROR_LOCK_VIOLATION;
}
inline void replace_file(const std::filesystem::path &temp, const std::filesystem::path &p) {
    const auto deadline = GetTickCount64() + 8000;
    DWORD delay = 10;
    while (!MoveFileExW(temp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD error = GetLastError();
        if (!sharing_error(error) || GetTickCount64() >= deadline) {
            std::error_code ignored;
            std::filesystem::remove(temp, ignored);
            throw std::runtime_error("Replace " + p.u8string() + " (Win32 " + std::to_string(error) + ")");
        }
        Sleep(delay);
        delay = (std::min)(delay * 2, DWORD(200));
    }
}
inline std::filesystem::path stage_record(const std::filesystem::path &p,const std::string &bytes) {
    auto temp = p;
    temp += L".tmp-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetCurrentThreadId());
    // A NULL security descriptor argument makes this handle non-inheritable.
    HANDLE raw=CreateFileW(temp.c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(raw==INVALID_HANDLE_VALUE) throw std::system_error(GetLastError(),std::system_category(),"Stage " + p.u8string());
    std::unique_ptr<void,decltype(&CloseHandle)> handle(raw,CloseHandle);
    for(size_t pos=0;pos<bytes.size();) {
        DWORD written=0;
        const auto count=static_cast<DWORD>((std::min)(bytes.size()-pos,size_t(1<<20)));
        if(!WriteFile(raw,bytes.data()+pos,count,&written,nullptr) || written!=count) {
            const auto error=GetLastError();
            handle.reset();
            DeleteFileW(temp.c_str());
            throw std::runtime_error("Write " + p.u8string() + " (Win32 " + std::to_string(error) + ")");
        }
        pos+=written;
    }
    return temp;
}
inline void write(const std::filesystem::path &p, const nlohmann::json &j) {
    std::filesystem::create_directories(p.parent_path());
    const auto bytes=j.dump(2)+"\n";
    if(p.filename()!="status.json") {replace_file(stage_record(p,bytes),p);return;}
    const auto pending=p.parent_path()/"status.pending.json";
    const bool recovering=std::filesystem::is_regular_file(pending);
    // When a reader holds the legacy path, persist each transition here first.
    // A crash during reconciliation leaves the latest confirmed state readable.
    if(recovering) replace_file(stage_record(pending,bytes),pending);
    const auto temp=stage_record(p,bytes);
    if(MoveFileExW(temp.c_str(),p.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) {
        if(recovering) DeleteFileW(pending.c_str());
        return;
    }
    const DWORD error=GetLastError();
    if(!sharing_error(error)) {
        DeleteFileW(temp.c_str());
        throw std::runtime_error("Replace " + p.u8string() + " (Win32 " + std::to_string(error) + ")");
    }
    if(recovering) DeleteFileW(temp.c_str());
    else replace_file(temp,pending);
}
} // namespace fightlab::local
