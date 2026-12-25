#include "app.h"

#include <shellapi.h>

#include <filesystem>
#include <optional>

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    std::optional<std::filesystem::path> initial_file;

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv) {
        if (argc >= 2 && argv[1][0] != L'\0') {
            initial_file = std::filesystem::path(argv[1]);
        }
        LocalFree(argv);
    }

    viewexer::App app;
    if (!app.init(instance, initial_file)) {
        MessageBoxW(nullptr, L"Failed to initialize viewexer (Direct3D 11).", L"viewexer", MB_ICONERROR);
        return 1;
    }
    return app.run();
}
