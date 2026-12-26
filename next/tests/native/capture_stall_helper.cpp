#include <windows.h>
#include <cstdint>
#include <cwchar>
#include <filesystem>
#include <fstream>

int wmain(int argc, wchar_t **argv) {
    if (argc != 6) return 2;
    wchar_t *end{};
    const auto value = std::wcstoull(argv[5], &end, 10);
    if (!value || !end || *end) return 13;
    const auto pipe = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(value));
    if (GetFileType(pipe) != FILE_TYPE_PIPE || pipe == GetStdHandle(STD_OUTPUT_HANDLE))
        return 13;
    const auto marker = std::filesystem::path(argv[1]) / L"capture-stall.pid";
    std::ofstream output(marker, std::ios::trunc);
    output << GetCurrentProcessId() << '\n';
    output.close();
    Sleep(INFINITE);
    return 0;
}
