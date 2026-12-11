#pragma once
#include <windows.h>
#include <algorithm>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <vector>

namespace fightlab {
// Parallel training threads can have unrelated CRT file descriptors open while
// PowerShell starts. Only the three standard streams belong in the package process.
inline HANDLE launch_with_standard_streams(const std::filesystem::path &exe, std::wstring cmd) {
    using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;
    auto stream = [](DWORD id) -> Handle {
        auto source = GetStdHandle(id);
        HANDLE copy = nullptr;
        if (source && source != INVALID_HANDLE_VALUE) {
            if (!DuplicateHandle(GetCurrentProcess(), source, GetCurrentProcess(), &copy, 0, TRUE, DUPLICATE_SAME_ACCESS))
                throw std::runtime_error("Cannot duplicate child standard stream");
        } else {
            SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
            copy = CreateFileW(L"NUL", id == STD_INPUT_HANDLE ? GENERIC_READ : GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
            if (copy == INVALID_HANDLE_VALUE) throw std::runtime_error("Cannot open child standard stream");
        }
        return Handle(copy, CloseHandle);
    };
    auto in=stream(STD_INPUT_HANDLE), out=stream(STD_OUTPUT_HANDLE), err=stream(STD_ERROR_HANDLE);
    HANDLE streams[]{in.get(), out.get(), err.get()};
    STARTUPINFOEXW si{};
    si.StartupInfo.cb=sizeof(si);
    si.StartupInfo.dwFlags=STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput=in.get();
    si.StartupInfo.hStdOutput=out.get();
    si.StartupInfo.hStdError=err.get();
    SIZE_T size=0;
    InitializeProcThreadAttributeList(nullptr,1,0,&size);
    std::vector<unsigned char> storage(size);
    si.lpAttributeList=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(si.lpAttributeList,1,0,&size))
        throw std::runtime_error("Cannot initialize child stream list");
    PROCESS_INFORMATION pi{};
    const bool started=UpdateProcThreadAttribute(si.lpAttributeList,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                                 streams,sizeof(streams),nullptr,nullptr) &&
        CreateProcessW(exe.c_str(),cmd.data(),nullptr,nullptr,TRUE,EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW,
                       nullptr,nullptr,&si.StartupInfo,&pi);
    const auto error=GetLastError();
    DeleteProcThreadAttributeList(si.lpAttributeList);
    if (!started) throw std::runtime_error("Cannot start child process (Win32 " + std::to_string(error) + ")");
    CloseHandle(pi.hThread);
    return pi.hProcess;
}
}
