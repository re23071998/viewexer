#include "app.h"
#include "file_assoc.h"

#include <objbase.h>
#include <shellapi.h>

#include <cwctype>
#include <filesystem>
#include <optional>
#include <string>

namespace {

bool equals_icase(const wchar_t* a, const wchar_t* b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (std::towlower(*a) != std::towlower(*b)) return false;
        ++a;
        ++b;
    }
    return *a == L'\0' && *b == L'\0';
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    const HRESULT com_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    std::optional<std::filesystem::path> initial_file;
    bool do_register = false;
    bool do_unregister = false;
    bool open_default_apps = false;
    bool silent = false;

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            const wchar_t* arg = argv[i];
            if (!arg || arg[0] == L'\0') continue;
            if (equals_icase(arg, L"--register") || equals_icase(arg, L"/register")) {
                do_register = true;
            } else if (equals_icase(arg, L"--unregister") || equals_icase(arg, L"/unregister")) {
                do_unregister = true;
            } else if (equals_icase(arg, L"--default-apps") || equals_icase(arg, L"/default-apps")) {
                do_register = true;
                open_default_apps = true;
            } else if (equals_icase(arg, L"--silent") || equals_icase(arg, L"/silent")) {
                silent = true;
            } else if (!initial_file) {
                initial_file = std::filesystem::path(arg);
            }
        }
        LocalFree(argv);
    }

    if (do_register || do_unregister) {
        std::wstring msg;
        const bool ok = do_unregister
            ? viewexer::unregister_windows_file_associations(msg)
            : viewexer::register_windows_file_associations(msg);
        if (ok && open_default_apps) {
            ShellExecuteW(nullptr, L"open", L"ms-settings:defaultapps", nullptr, nullptr, SW_SHOWNORMAL);
        }
        if (!silent) {
            MessageBoxW(nullptr, msg.c_str(), L"viewexer",
                        ok ? MB_ICONINFORMATION : MB_ICONERROR);
        }
        if (SUCCEEDED(com_hr)) {
            CoUninitialize();
        }
        return ok ? 0 : 1;
    }

    int rc = 1;
    {
        viewexer::App app;
        if (!app.init(instance, initial_file)) {
            MessageBoxW(nullptr, L"Failed to initialize viewexer (Direct3D 11).", L"viewexer", MB_ICONERROR);
        } else {
            rc = app.run();
        }
    }

    if (SUCCEEDED(com_hr)) {
        CoUninitialize();
    }
    return rc;
}
