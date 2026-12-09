#pragma once
// Windows CNG SHA256 and JSON escaping, used only outside measured request batches.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <bcrypt.h>
#include <crtdbg.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace benchmark_io {
inline void unattended_smoke_diagnostics() {
    // Test-mode process settings only. Do NOT suppress assertions or alter policies.
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    _set_error_mode(_OUT_TO_STDERR);
    // The assertion itself is still printed. UCRT's EXTRA debug abort message
    // opens a runtime-error dialog before SIGABRT, so disable that dialog only.
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#ifdef _DEBUG
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
#endif
}
inline std::string read_binary_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("cannot open file: " + path.u8string());
    std::string bytes((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    if (input.bad()) throw std::runtime_error("file read failed: " + path.u8string());
    return bytes;
}
inline std::string sha256(std::string_view bytes) {
    struct Handles {
        BCRYPT_ALG_HANDLE algorithm = nullptr;
        BCRYPT_HASH_HANDLE hash = nullptr;
        std::vector<UCHAR> object; // must outlive BCryptDestroyHash
        ~Handles() {
            if (hash) BCryptDestroyHash(hash);
            if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
        }
    } handles;
    const auto check = [](NTSTATUS status) {
        if (status < 0) throw std::runtime_error("Windows CNG SHA256 failed");
    };
    check(BCryptOpenAlgorithmProvider(&handles.algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0));
    DWORD object_size = 0, copied = 0;
    check(BCryptGetProperty(handles.algorithm, BCRYPT_OBJECT_LENGTH,
        reinterpret_cast<PUCHAR>(&object_size), sizeof(object_size), &copied, 0));
    handles.object.resize(object_size);
    check(BCryptCreateHash(handles.algorithm, &handles.hash, handles.object.data(), object_size,
                          nullptr, 0, 0));
    for (std::size_t offset = 0; offset < bytes.size();) {
        const auto count = static_cast<ULONG>((std::min)(bytes.size() - offset,
                                                        std::size_t{1048576}));
        check(BCryptHashData(handles.hash,
            reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data() + offset)), count, 0));
        offset += count;
    }
    UCHAR digest[32]{};
    check(BCryptFinishHash(handles.hash, digest, sizeof(digest), 0));
    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (auto byte : digest) output << std::setw(2) << static_cast<unsigned>(byte);
    return output.str();
}
inline std::string json_string(std::string_view value) {
    std::ostringstream output;
    output << '"';
    for (unsigned char c : value) {
        switch (c) {
        case '"': output << "\\\""; break;
        case '\\': output << "\\\\"; break;
        case '\n': output << "\\n"; break;
        case '\r': output << "\\r"; break;
        case '\t': output << "\\t"; break;
        default:
            if (c < 0x20) output << "\\u" << std::hex << std::setw(4)
                                 << std::setfill('0') << static_cast<unsigned>(c) << std::dec;
            else output << static_cast<char>(c);
        }
    }
    output << '"';
    return output.str();
}
inline std::filesystem::path executable_path() {
    std::vector<wchar_t> path(32768);
    const DWORD count = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (count == 0 || count >= path.size()) throw std::runtime_error("cannot resolve executable");
    return std::filesystem::path(std::wstring(path.data(), count));
}
} // namespace benchmark_io
