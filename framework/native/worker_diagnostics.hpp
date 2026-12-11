#pragma once
#include <windows.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <vector>

namespace fightlab::packaged {
// Attribute-list inheritance prevents another concurrent launch from inheriting this lane's file.
class WorkerDiagnostics {
    static void check(bool ok,const char *message) { if (!ok) throw std::runtime_error(message); }
    struct Handle {
        HANDLE value=INVALID_HANDLE_VALUE;
        ~Handle() { if (value!=INVALID_HANDLE_VALUE) CloseHandle(value); }
    };
    std::filesystem::path path_;
    bool retain_=false;
public:
    ~WorkerDiagnostics() {
        std::error_code ignored;
        if (!retain_ && !path_.empty()) std::filesystem::remove(path_,ignored);
    }
    HANDLE launch(const std::filesystem::path &executable, const std::filesystem::path &cache, const std::string &token,std::wstring &cmd,DWORD &pid) {
        const auto folder=cache / "worker-diagnostics";
        std::filesystem::create_directories(folder);
        path_=folder / (token+".stderr.log");
        SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES),nullptr,TRUE};
        Handle output{CreateFileW(path_.c_str(),GENERIC_WRITE,FILE_SHARE_READ,&inherit,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr)};
        Handle empty{CreateFileW(L"NUL",GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,&inherit,OPEN_EXISTING,0,nullptr)};
        check(output.value!=INVALID_HANDLE_VALUE && empty.value!=INVALID_HANDLE_VALUE,"Cannot open packaged game diagnostic handles");
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb=sizeof(startup);
        startup.StartupInfo.dwFlags=STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdError=output.value;
        startup.StartupInfo.hStdInput=startup.StartupInfo.hStdOutput=empty.value;
        SIZE_T needed{};
        InitializeProcThreadAttributeList(nullptr,1,0,&needed);
        std::vector<unsigned char> buffer(needed);
        startup.lpAttributeList=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(buffer.data());
        check(InitializeProcThreadAttributeList(startup.lpAttributeList,1,0,&needed)!=FALSE,"Cannot initialize game handle list");
        const HANDLE handles[]{output.value,empty.value};
        const bool bound=UpdateProcThreadAttribute(startup.lpAttributeList,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
            const_cast<HANDLE *>(handles),sizeof(handles),nullptr,nullptr)!=FALSE;
        PROCESS_INFORMATION pi{};
        const auto launched=bound && CreateProcessW(executable.c_str(),cmd.data(),nullptr,nullptr,TRUE,
            CREATE_NO_WINDOW|EXTENDED_STARTUPINFO_PRESENT,nullptr,nullptr,&startup.StartupInfo,&pi);
        const auto last_error=GetLastError();
        DeleteProcThreadAttributeList(startup.lpAttributeList);
        if (!launched) throw std::runtime_error("Cannot launch packaged game: "+std::to_string(last_error));
        CloseHandle(pi.hThread);
        pid=pi.dwProcessId;
        return pi.hProcess;
    }
    std::string stderr_tail() const {
        std::ifstream file(path_,std::ios::binary|std::ios::ate);
        if (!file || file.tellg()<=0) return {};
        const auto bytes=std::min<std::streamoff>(file.tellg(),8192);
        file.seekg(-bytes,std::ios::end);
        std::string tail(size_t(bytes),'\0');
        file.read(tail.data(),bytes);
        return tail;
    }
    std::string failure() {
        retain_=true;
        return "; stderr="+path_.u8string()+"\n"+stderr_tail();
    }
};

}
