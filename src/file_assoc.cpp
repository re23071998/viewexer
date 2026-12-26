#include "file_assoc.h"

#include <windows.h>
#include <shlobj.h>

#include <string>
#include <vector>

namespace viewexer {

namespace {

constexpr const wchar_t* kProgId = L"viewexer.image";
constexpr const wchar_t* kAppName = L"View-exer";
constexpr const wchar_t* kAppDesc = L"Fast DX11 image and VFX/game texture viewer";
constexpr const wchar_t* kCapabilitiesPath = L"Software\\viewexer\\Capabilities";
constexpr const wchar_t* kAppsExeKey = L"Software\\Classes\\Applications\\viewexer.exe";

constexpr const wchar_t* kExtensions[] = {
    // Standard images & VFX/game textures
    L".exr",  L".tx",   L".dds",  L".avif", L".jxl",
    L".heic", L".heif", L".svg",  L".png",  L".apng",
    L".jpg",  L".jpeg", L".jfif", L".webp", L".tga",
    L".tif",  L".tiff", L".bmp",  L".gif",  L".hdr",
    L".psd",  L".ppm",  L".pgm",  L".pnm",
    // RE Engine textures (.tex and versioned .tex.<version> final extensions)
    L".tex",
    L".8",         // RE7
    L".10",        // RE2
    L".11",        // DMC5
    L".190820018", // RE3
    L".28",        // MHRise
    L".30",        // RE8
    L".34",        // RE2/3 RT
    L".35",        // RE7 RT
    L".143221013", // RE4 / SF6
    L".760230703", // DD2 (Old)
    L".251211553", // DD2
    L".240606151", // DRDR
    L".240701001", // ONI2
    L".241106027", // MHWilds
    L".250813143", // RE9
    L".251111100", // Pragmata / MHST3 / Onimusha
};

bool set_reg_sz(HKEY root, const std::wstring& subkey, const wchar_t* value_name, const std::wstring& data) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(root, subkey.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE,
                        KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    const DWORD bytes = static_cast<DWORD>((data.size() + 1) * sizeof(wchar_t));
    const LSTATUS st = RegSetValueExW(key, value_name, 0, REG_SZ,
                                      reinterpret_cast<const BYTE*>(data.c_str()), bytes);
    RegCloseKey(key);
    return st == ERROR_SUCCESS;
}

bool set_reg_none(HKEY root, const std::wstring& subkey, const wchar_t* value_name) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(root, subkey.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE,
                        KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    const LSTATUS st = RegSetValueExW(key, value_name, 0, REG_NONE, nullptr, 0);
    RegCloseKey(key);
    return st == ERROR_SUCCESS;
}

void delete_reg_value(HKEY root, const std::wstring& subkey, const wchar_t* value_name) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subkey.c_str(), 0, KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
        RegDeleteValueW(key, value_name);
        RegCloseKey(key);
    }
}

std::wstring get_current_exe_path() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) return {};
        if (len < buf.size() - 1) {
            buf.resize(len);
            return buf;
        }
        buf.resize(buf.size() * 2);
    }
}

} // namespace

bool register_windows_file_associations(std::wstring& out_message) {
    const std::wstring exe = get_current_exe_path();
    if (exe.empty()) {
        out_message = L"Failed to resolve viewexer.exe path.";
        return false;
    }

    const std::wstring open_cmd = L"\"" + exe + L"\" \"%1\"";
    const std::wstring default_icon = L"\"" + exe + L"\",0";

    // 1. ProgID: HKCU\Software\Classes\viewexer.image
    const std::wstring prog_key = std::wstring(L"Software\\Classes\\") + kProgId;
    if (!set_reg_sz(HKEY_CURRENT_USER, prog_key, nullptr, L"View-exer Image") ||
        !set_reg_sz(HKEY_CURRENT_USER, prog_key + L"\\DefaultIcon", nullptr, default_icon) ||
        !set_reg_sz(HKEY_CURRENT_USER, prog_key + L"\\shell\\open\\command", nullptr, open_cmd)) {
        out_message = L"Failed to write ProgID registry keys.";
        return false;
    }

    // 2. Applications entry: HKCU\Software\Classes\Applications\viewexer.exe
    if (!set_reg_sz(HKEY_CURRENT_USER, kAppsExeKey, L"FriendlyAppName", kAppName) ||
        !set_reg_sz(HKEY_CURRENT_USER, std::wstring(kAppsExeKey) + L"\\DefaultIcon", nullptr, default_icon) ||
        !set_reg_sz(HKEY_CURRENT_USER, std::wstring(kAppsExeKey) + L"\\shell\\open\\command", nullptr, open_cmd)) {
        out_message = L"Failed to write Applications registry keys.";
        return false;
    }

    // 3. Capabilities + RegisteredApplications (makes viewexer appear in Windows Settings -> Default apps)
    if (!set_reg_sz(HKEY_CURRENT_USER, kCapabilitiesPath, L"ApplicationName", kAppName) ||
        !set_reg_sz(HKEY_CURRENT_USER, kCapabilitiesPath, L"ApplicationDescription", kAppDesc) ||
        !set_reg_sz(HKEY_CURRENT_USER, L"Software\\RegisteredApplications", kAppName, kCapabilitiesPath)) {
        out_message = L"Failed to register application capabilities.";
        return false;
    }

    // 4. Register every supported extension under Capabilities\FileAssociations,
    //    Applications\viewexer.exe\SupportedTypes, and <ext>\OpenWithProgids.
    const std::wstring cap_assoc_key = std::wstring(kCapabilitiesPath) + L"\\FileAssociations";
    const std::wstring supported_types_key = std::wstring(kAppsExeKey) + L"\\SupportedTypes";

    size_t count = 0;
    for (const wchar_t* ext : kExtensions) {
        set_reg_sz(HKEY_CURRENT_USER, cap_assoc_key, ext, kProgId);
        set_reg_sz(HKEY_CURRENT_USER, supported_types_key, ext, L"");
        set_reg_none(HKEY_CURRENT_USER, std::wstring(L"Software\\Classes\\") + ext + L"\\OpenWithProgids", kProgId);
        ++count;
    }

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);

    out_message = L"Registered viewexer for " + std::to_wstring(count) +
                  L" file extensions (including RE Engine .tex formats).\n\nExecutable:\n" + exe +
                  L"\n\nYou can now choose viewexer in Windows \"Open with\" or Settings -> Default apps.";
    return true;
}

bool unregister_windows_file_associations(std::wstring& out_message) {
    for (const wchar_t* ext : kExtensions) {
        delete_reg_value(HKEY_CURRENT_USER,
                         std::wstring(L"Software\\Classes\\") + ext + L"\\OpenWithProgids",
                         kProgId);
    }

    delete_reg_value(HKEY_CURRENT_USER, L"Software\\RegisteredApplications", kAppName);
    RegDeleteTreeW(HKEY_CURRENT_USER, kCapabilitiesPath);
    RegDeleteTreeW(HKEY_CURRENT_USER, kAppsExeKey);
    RegDeleteTreeW(HKEY_CURRENT_USER, (std::wstring(L"Software\\Classes\\") + kProgId).c_str());

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);

    out_message = L"Unregistered viewexer Windows file associations.";
    return true;
}

} // namespace viewexer
