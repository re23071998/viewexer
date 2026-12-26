#include "folder.h"
#include "loader.h"

#include <windows.h>
#include <objbase.h>
#include <oleauto.h>
#include <knownfolders.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <exdisp.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cwctype>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace viewexer {

namespace {

using Microsoft::WRL::ComPtr;

// ---------------------------------------------------------------------------
// Minimal UTF-8 JSON value + parser (for fileshelf's folder_views.json)
// ---------------------------------------------------------------------------
struct JsonValue {
    enum class Type { Null, Bool, Number, String, Array, Object };
    Type type = Type::Null;
    bool b = false;
    double n = 0.0;
    std::string s;
    std::vector<JsonValue> arr;
    std::map<std::string, JsonValue> obj;

    const JsonValue* get(const std::string& key) const {
        if (type != Type::Object) return nullptr;
        auto it = obj.find(key);
        return (it != obj.end()) ? &it->second : nullptr;
    }
};

class JsonParser {
public:
    explicit JsonParser(const std::string& src) : s_(src) {}

    std::optional<JsonValue> parse() {
        skip_ws();
        auto val = parse_value();
        if (!val) return std::nullopt;
        skip_ws();
        return val;
    }

private:
    const std::string& s_;
    size_t i_ = 0;

    void skip_ws() {
        while (i_ < s_.size() && (s_[i_] == ' ' || s_[i_] == '\t' || s_[i_] == '\r' || s_[i_] == '\n')) {
            ++i_;
        }
    }

    static void append_utf8(std::string& out, uint32_t cp) {
        if (cp <= 0x7F) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FF) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0x10FFFF) {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    bool parse_hex4(uint32_t& out) {
        if (i_ + 4 > s_.size()) return false;
        uint32_t v = 0;
        for (int k = 0; k < 4; ++k) {
            const char c = s_[i_++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(c - 'A' + 10);
            else return false;
        }
        out = v;
        return true;
    }

    std::optional<std::string> parse_string() {
        if (i_ >= s_.size() || s_[i_] != '"') return std::nullopt;
        ++i_;
        std::string out;
        while (i_ < s_.size()) {
            const char c = s_[i_++];
            if (c == '"') return out;
            if (c == '\\') {
                if (i_ >= s_.size()) return std::nullopt;
                const char esc = s_[i_++];
                switch (esc) {
                case '"':  out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/':  out.push_back('/'); break;
                case 'b':  out.push_back('\b'); break;
                case 'f':  out.push_back('\f'); break;
                case 'n':  out.push_back('\n'); break;
                case 'r':  out.push_back('\r'); break;
                case 't':  out.push_back('\t'); break;
                case 'u': {
                    uint32_t cp = 0;
                    if (!parse_hex4(cp)) return std::nullopt;
                    if (cp >= 0xD800 && cp <= 0xDBFF && i_ + 2 <= s_.size() &&
                        s_[i_] == '\\' && s_[i_ + 1] == 'u') {
                        i_ += 2;
                        uint32_t low = 0;
                        if (!parse_hex4(low)) return std::nullopt;
                        if (low >= 0xDC00 && low <= 0xDFFF) {
                            cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                        }
                    }
                    append_utf8(out, cp);
                    break;
                }
                default:
                    return std::nullopt;
                }
            } else {
                out.push_back(c);
            }
        }
        return std::nullopt;
    }

    std::optional<JsonValue> parse_value() {
        skip_ws();
        if (i_ >= s_.size()) return std::nullopt;
        const char c = s_[i_];
        if (c == '"') {
            auto str = parse_string();
            if (!str) return std::nullopt;
            JsonValue v;
            v.type = JsonValue::Type::String;
            v.s = std::move(*str);
            return v;
        }
        if (c == '{') {
            ++i_;
            JsonValue v;
            v.type = JsonValue::Type::Object;
            skip_ws();
            if (i_ < s_.size() && s_[i_] == '}') {
                ++i_;
                return v;
            }
            while (i_ < s_.size()) {
                skip_ws();
                auto key = parse_string();
                if (!key) return std::nullopt;
                skip_ws();
                if (i_ >= s_.size() || s_[i_] != ':') return std::nullopt;
                ++i_;
                auto val = parse_value();
                if (!val) return std::nullopt;
                v.obj.emplace(std::move(*key), std::move(*val));
                skip_ws();
                if (i_ < s_.size() && s_[i_] == ',') {
                    ++i_;
                    continue;
                }
                if (i_ < s_.size() && s_[i_] == '}') {
                    ++i_;
                    return v;
                }
                return std::nullopt;
            }
            return std::nullopt;
        }
        if (c == '[') {
            ++i_;
            JsonValue v;
            v.type = JsonValue::Type::Array;
            skip_ws();
            if (i_ < s_.size() && s_[i_] == ']') {
                ++i_;
                return v;
            }
            while (i_ < s_.size()) {
                auto val = parse_value();
                if (!val) return std::nullopt;
                v.arr.push_back(std::move(*val));
                skip_ws();
                if (i_ < s_.size() && s_[i_] == ',') {
                    ++i_;
                    continue;
                }
                if (i_ < s_.size() && s_[i_] == ']') {
                    ++i_;
                    return v;
                }
                return std::nullopt;
            }
            return std::nullopt;
        }
        if (s_.compare(i_, 4, "true") == 0) {
            i_ += 4;
            JsonValue v;
            v.type = JsonValue::Type::Bool;
            v.b = true;
            return v;
        }
        if (s_.compare(i_, 5, "false") == 0) {
            i_ += 5;
            JsonValue v;
            v.type = JsonValue::Type::Bool;
            v.b = false;
            return v;
        }
        if (s_.compare(i_, 4, "null") == 0) {
            i_ += 4;
            return JsonValue{};
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            const size_t start = i_;
            if (s_[i_] == '-') ++i_;
            while (i_ < s_.size() && s_[i_] >= '0' && s_[i_] <= '9') ++i_;
            if (i_ < s_.size() && s_[i_] == '.') {
                ++i_;
                while (i_ < s_.size() && s_[i_] >= '0' && s_[i_] <= '9') ++i_;
            }
            if (i_ < s_.size() && (s_[i_] == 'e' || s_[i_] == 'E')) {
                ++i_;
                if (i_ < s_.size() && (s_[i_] == '+' || s_[i_] == '-')) ++i_;
                while (i_ < s_.size() && s_[i_] >= '0' && s_[i_] <= '9') ++i_;
            }
            JsonValue v;
            v.type = JsonValue::Type::Number;
            try {
                v.n = std::stod(s_.substr(start, i_ - start));
            } catch (...) {
                return std::nullopt;
            }
            return v;
        }
        return std::nullopt;
    }
};

// ---------------------------------------------------------------------------
// Path normalization matching fileshelf's `normalize_folder_key`
// ---------------------------------------------------------------------------
std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                                           nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                        out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring normalize_folder_key_w(const std::filesystem::path& path) {
    std::wstring norm = path.wstring();
    while (!norm.empty() && (norm.front() == L' ' || norm.front() == L'\t')) norm.erase(norm.begin());
    while (!norm.empty() && (norm.back() == L' ' || norm.back() == L'\t')) norm.pop_back();
    if (norm.empty()) return {};

    if (norm.rfind(L"\\\\?\\UNC\\", 0) == 0) {
        norm = L"\\\\" + norm.substr(8);
    } else if (norm.rfind(L"\\\\?\\", 0) == 0) {
        norm = norm.substr(4);
    }

    for (wchar_t& ch : norm) {
        if (ch == L'/') ch = L'\\';
    }

    const bool is_unc = (norm.rfind(L"\\\\", 0) == 0);
    while (!norm.empty() && norm.back() == L'\\') {
        if (norm.size() == 3 && norm[1] == L':') break;
        if (is_unc && norm.size() <= 2) break;
        norm.pop_back();
    }
    if (norm.size() == 2 && std::iswalpha(norm[0]) && norm[1] == L':') {
        norm.push_back(L'\\');
    }
    if (!norm.empty()) {
        CharLowerBuffW(norm.data(), static_cast<DWORD>(norm.size()));
    }
    return norm;
}

// ---------------------------------------------------------------------------
// Fileshelf folder_views.json settings + sorting/grouping
// ---------------------------------------------------------------------------
enum class FsSortField { Name, Modified, Created, Type, Size };
enum class FsGroupBy { None, Name, Modified, Created, Type, Size };

struct FileshelfViewSettings {
    FsSortField sort_field = FsSortField::Name;
    bool sort_asc = true;
    FsGroupBy group_by = FsGroupBy::None;
    bool group_asc = true;
    bool show_hidden = false;
    bool show_dotfiles = false;
};

FsSortField parse_sort_field(const std::string& s) {
    if (s == "Modified") return FsSortField::Modified;
    if (s == "Created")  return FsSortField::Created;
    if (s == "Type")     return FsSortField::Type;
    if (s == "Size")     return FsSortField::Size;
    return FsSortField::Name;
}

FsGroupBy parse_group_by(const std::string& s) {
    if (s == "Name")     return FsGroupBy::Name;
    if (s == "Modified") return FsGroupBy::Modified;
    if (s == "Created")  return FsGroupBy::Created;
    if (s == "Type")     return FsGroupBy::Type;
    if (s == "Size")     return FsGroupBy::Size;
    return FsGroupBy::None;
}

void parse_settings_obj(const JsonValue& obj, FileshelfViewSettings& out) {
    if (const auto* v = obj.get("sort_field"); v && v->type == JsonValue::Type::String) {
        out.sort_field = parse_sort_field(v->s);
    }
    if (const auto* v = obj.get("sort_order"); v && v->type == JsonValue::Type::String) {
        out.sort_asc = (v->s != "Desc");
    }
    if (const auto* v = obj.get("group_by"); v && v->type == JsonValue::Type::String) {
        out.group_by = parse_group_by(v->s);
    }
    if (const auto* v = obj.get("group_order"); v && v->type == JsonValue::Type::String) {
        out.group_asc = (v->s != "Desc");
    }
    if (const auto* v = obj.get("show_hidden"); v && v->type == JsonValue::Type::Bool) {
        out.show_hidden = v->b;
    }
    if (const auto* v = obj.get("show_dotfiles"); v && v->type == JsonValue::Type::Bool) {
        out.show_dotfiles = v->b;
    }
}

std::optional<std::filesystem::path> find_fileshelf_folder_views_json() {
    std::error_code ec;
    wchar_t env_buf[MAX_PATH * 4]{};
    const DWORD env_len = GetEnvironmentVariableW(L"FE_CONFIG_DIR", env_buf, _countof(env_buf));
    if (env_len > 0 && env_len < _countof(env_buf)) {
        auto p = std::filesystem::path(env_buf) / L"folder_views.json";
        if (std::filesystem::exists(p, ec)) return p;
    }

    PWSTR roaming = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &roaming)) && roaming) {
        std::filesystem::path base(roaming);
        CoTaskMemFree(roaming);
        auto rel = base / L"fileshelf" / L"folder_views.json";
        if (std::filesystem::exists(rel, ec)) return rel;
        auto dev = base / L"fileshelf-dev" / L"folder_views.json";
        if (std::filesystem::exists(dev, ec)) return dev;
    }
    return std::nullopt;
}

std::optional<FileshelfViewSettings> load_fileshelf_settings_for(const std::filesystem::path& dir) {
    const auto json_path = find_fileshelf_folder_views_json();
    if (!json_path) return std::nullopt;

    std::ifstream in(*json_path, std::ios::binary);
    if (!in) return std::nullopt;
    std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (content.empty()) return std::nullopt;

    JsonParser parser(content);
    const auto root = parser.parse();
    if (!root || root->type != JsonValue::Type::Object) return std::nullopt;

    FileshelfViewSettings settings{};
    if (const auto* g = root->get("global"); g && g->type == JsonValue::Type::Object) {
        parse_settings_obj(*g, settings);
    }

    const std::string key = wide_to_utf8(normalize_folder_key_w(dir));
    if (const auto* pf = root->get("per_folder"); pf && pf->type == JsonValue::Type::Object) {
        if (const auto* entry = pf->get(key); entry && entry->type == JsonValue::Type::Object) {
            bool use_global = true;
            if (const auto* ug = entry->get("use_global"); ug && ug->type == JsonValue::Type::Bool) {
                use_global = ug->b;
            }
            if (!use_global) {
                if (const auto* s = entry->get("settings"); s && s->type == JsonValue::Type::Object) {
                    FileshelfViewSettings per{};
                    parse_settings_obj(*s, per);
                    settings = per;
                }
            }
        }
    }

    return settings;
}

struct DirFileInfo {
    std::filesystem::path path;
    std::wstring filename;
    std::wstring type_label;
    uint64_t size = 0;
    int64_t modified_ms = 0;
    int64_t created_ms = 0;
};

int64_t filetime_to_unix_ms(const FILETIME& ft) {
    ULARGE_INTEGER ui{};
    ui.LowPart = ft.dwLowDateTime;
    ui.HighPart = ft.dwHighDateTime;
    constexpr uint64_t kEpochDiff = 116444736000000000ULL;
    if (ui.QuadPart <= kEpochDiff) return 0;
    return static_cast<int64_t>((ui.QuadPart - kEpochDiff) / 10000ULL);
}

std::wstring compute_type_label(const std::filesystem::path& p) {
    std::wstring ext = p.extension().wstring();
    if (!ext.empty() && ext[0] == L'.') ext.erase(ext.begin());
    if (ext.empty()) return L"File";
    for (wchar_t& c : ext) {
        if (c >= L'a' && c <= L'z') c = static_cast<wchar_t>(c - L'a' + L'A');
    }
    return ext + L" File";
}

uint8_t fileshelf_name_bucket(const std::wstring& name) {
    if (name.empty()) return 4;
    const wchar_t ch = name[0];
    if (ch >= L'0' && ch <= L'9') return 0;
    const wchar_t up = (ch >= L'a' && ch <= L'z') ? static_cast<wchar_t>(ch - L'a' + L'A') : ch;
    if (up >= L'A' && up <= L'H') return 1;
    if (up >= L'I' && up <= L'P') return 2;
    if (up >= L'Q' && up <= L'Z') return 3;
    return 4;
}

uint8_t fileshelf_size_bucket(uint64_t bytes) {
    constexpr uint64_t KB = 1024ULL;
    constexpr uint64_t MB = 1024ULL * KB;
    constexpr uint64_t GB = 1024ULL * MB;
    if (bytes == 0) return 1;
    if (bytes <= 16ULL * KB) return 2;
    if (bytes <= MB) return 3;
    if (bytes <= 128ULL * MB) return 4;
    if (bytes <= GB) return 5;
    if (bytes <= 4ULL * GB) return 6;
    return 7;
}

uint8_t fileshelf_date_bucket(int64_t ts_ms, int64_t now_ms) {
    if (ts_ms <= 0) return 7;
    constexpr int64_t kMsPerDay = 86400000LL;
    auto rem_euclid = [](int64_t a, int64_t b) -> int64_t {
        const int64_t r = a % b;
        return (r < 0) ? (r + b) : r;
    };
    auto div_euclid = [](int64_t a, int64_t b) -> int64_t {
        int64_t q = a / b;
        const int64_t r = a % b;
        if (r < 0) --q;
        return q;
    };
    const int64_t today_start = now_ms - rem_euclid(now_ms, kMsPerDay);
    const int64_t age_days = div_euclid(today_start - ts_ms, kMsPerDay);
    if (ts_ms >= today_start) return 0; // Today
    if (age_days < 1) return 1;         // Yesterday
    if (age_days < 7) return 2;         // Earlier this week
    if (age_days < 14) return 3;        // Last week
    if (age_days < 31) return 4;        // Earlier this month
    if (age_days < 365) return 5;       // Earlier this year
    return 6;                           // A long time ago
}

bool try_fileshelf_order(const std::filesystem::path& dir,
                         const std::wstring& target_name,
                         std::vector<std::filesystem::path>& out) {
    const auto settings_opt = load_fileshelf_settings_for(dir);
    if (!settings_opt) return false;
    const FileshelfViewSettings& st = *settings_opt;

    std::wstring search_pattern = dir.wstring();
    if (!search_pattern.empty() && search_pattern.back() != L'\\' && search_pattern.back() != L'/') {
        search_pattern.push_back(L'\\');
    }
    search_pattern.push_back(L'*');

    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileExW(search_pattern.c_str(), FindExInfoBasic, &fd,
                                    FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (hFind == INVALID_HANDLE_VALUE) return false;

    std::vector<DirFileInfo> entries;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
        const std::wstring fname(fd.cFileName);
        if (fname.empty()) continue;

        const bool is_target = (_wcsicmp(fname.c_str(), target_name.c_str()) == 0);
        if (!is_target) {
            if (!st.show_hidden && (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) != 0) continue;
            if (!st.show_dotfiles && fname[0] == L'.') continue;
        }

        std::filesystem::path full = dir / fname;
        if (!is_supported_image_extension(full.extension().wstring())) continue;

        DirFileInfo info{};
        info.path = std::move(full);
        info.filename = fname;
        info.type_label = compute_type_label(info.path);
        ULARGE_INTEGER sz{};
        sz.LowPart = fd.nFileSizeLow;
        sz.HighPart = fd.nFileSizeHigh;
        info.size = sz.QuadPart;
        info.modified_ms = filetime_to_unix_ms(fd.ftLastWriteTime);
        info.created_ms = filetime_to_unix_ms(fd.ftCreationTime);
        entries.push_back(std::move(info));
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);

    if (entries.empty()) return false;

    // 1) Sort entries by sort_field + sort_order (with natural name tiebreaker)
    std::sort(entries.begin(), entries.end(), [&](const DirFileInfo& a, const DirFileInfo& b) {
        int cmp = 0;
        switch (st.sort_field) {
        case FsSortField::Name:
            cmp = StrCmpLogicalW(a.filename.c_str(), b.filename.c_str());
            break;
        case FsSortField::Modified:
            cmp = (a.modified_ms < b.modified_ms) ? -1 : (a.modified_ms > b.modified_ms) ? 1 : 0;
            break;
        case FsSortField::Created:
            cmp = (a.created_ms < b.created_ms) ? -1 : (a.created_ms > b.created_ms) ? 1 : 0;
            break;
        case FsSortField::Type:
            cmp = StrCmpLogicalW(a.type_label.c_str(), b.type_label.c_str());
            break;
        case FsSortField::Size:
            cmp = (a.size < b.size) ? -1 : (a.size > b.size) ? 1 : 0;
            break;
        }
        if (cmp != 0) {
            return st.sort_asc ? (cmp < 0) : (cmp > 0);
        }
        return StrCmpLogicalW(a.filename.c_str(), b.filename.c_str()) < 0;
    });

    // 2) Apply grouping buckets stably (matching fileshelf crates/core/src/group.rs)
    if (st.group_by != FsGroupBy::None) {
        const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();

        if (st.group_by == FsGroupBy::Type) {
            std::stable_sort(entries.begin(), entries.end(), [&](const DirFileInfo& a, const DirFileInfo& b) {
                const int cmp = StrCmpLogicalW(a.type_label.c_str(), b.type_label.c_str());
                return st.group_asc ? (cmp < 0) : (cmp > 0);
            });
        } else {
            auto bucket_of = [&](const DirFileInfo& e) -> uint8_t {
                switch (st.group_by) {
                case FsGroupBy::Name:     return fileshelf_name_bucket(e.filename);
                case FsGroupBy::Size:     return fileshelf_size_bucket(e.size);
                case FsGroupBy::Modified: return fileshelf_date_bucket(e.modified_ms, now_ms);
                case FsGroupBy::Created:  return fileshelf_date_bucket(e.created_ms, now_ms);
                default:                  return 0;
                }
            };
            std::stable_sort(entries.begin(), entries.end(), [&](const DirFileInfo& a, const DirFileInfo& b) {
                const uint8_t ba = bucket_of(a);
                const uint8_t bb = bucket_of(b);
                return st.group_asc ? (ba < bb) : (ba > bb);
            });
        }
    }

    out.clear();
    out.reserve(entries.size());
    for (auto& e : entries) {
        out.push_back(std::move(e.path));
    }
    return true;
}

// ---------------------------------------------------------------------------
// Live Windows File Explorer view order via IShellWindows + IFolderView2
// ---------------------------------------------------------------------------
bool try_windows_explorer_order(const std::filesystem::path& dir,
                                const std::wstring& target_name,
                                std::vector<std::filesystem::path>& out) {
    ComPtr<IShellWindows> shell_windows;
    if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&shell_windows))) || !shell_windows) {
        return false;
    }

    long count = 0;
    if (FAILED(shell_windows->get_Count(&count)) || count <= 0) {
        return false;
    }

    const std::wstring want_dir = normalize_folder_key_w(dir);
    if (want_dir.empty()) return false;

    for (long idx = count - 1; idx >= 0; --idx) {
        VARIANT v_idx{};
        VariantInit(&v_idx);
        v_idx.vt = VT_I4;
        v_idx.lVal = idx;

        ComPtr<IDispatch> disp;
        const HRESULT hr_item = shell_windows->Item(v_idx, &disp);
        VariantClear(&v_idx);
        if (FAILED(hr_item) || !disp) continue;

        ComPtr<IServiceProvider> sp;
        if (FAILED(disp.As(&sp)) || !sp) continue;

        ComPtr<IShellBrowser> browser;
        if (FAILED(sp->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&browser))) || !browser) continue;

        ComPtr<IShellView> shell_view;
        if (FAILED(browser->QueryActiveShellView(&shell_view)) || !shell_view) continue;

        ComPtr<IFolderView2> fv2;
        if (FAILED(shell_view.As(&fv2)) || !fv2) continue;

        ComPtr<IPersistFolder2> pf2;
        if (FAILED(fv2->GetFolder(IID_PPV_ARGS(&pf2))) || !pf2) continue;

        PIDLIST_ABSOLUTE pidl = nullptr;
        if (FAILED(pf2->GetCurFolder(&pidl)) || !pidl) continue;

        wchar_t folder_buf[MAX_PATH * 4]{};
        const BOOL got_path = SHGetPathFromIDListW(pidl, folder_buf);
        CoTaskMemFree(pidl);
        if (!got_path) continue;

        if (normalize_folder_key_w(std::filesystem::path(folder_buf)) != want_dir) {
            continue;
        }

        ComPtr<IShellItemArray> items;
        if (FAILED(fv2->Items(SVGIO_ALLVIEW | SVGIO_FLAG_VIEWORDER, IID_PPV_ARGS(&items))) || !items) {
            continue;
        }

        DWORD item_count = 0;
        if (FAILED(items->GetCount(&item_count)) || item_count == 0) {
            continue;
        }

        std::vector<std::filesystem::path> candidate;
        candidate.reserve(item_count);
        bool found_target = false;

        for (DWORD i = 0; i < item_count; ++i) {
            ComPtr<IShellItem> item;
            if (FAILED(items->GetItemAt(i, &item)) || !item) continue;

            SFGAOF attrs = 0;
            if (SUCCEEDED(item->GetAttributes(SFGAO_FOLDER, &attrs)) && (attrs & SFGAO_FOLDER) != 0) {
                continue;
            }

            PWSTR full_path = nullptr;
            if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &full_path)) || !full_path) {
                continue;
            }
            std::filesystem::path p(full_path);
            CoTaskMemFree(full_path);

            if (!is_supported_image_extension(p.extension().wstring())) continue;
            if (_wcsicmp(p.filename().c_str(), target_name.c_str()) == 0) {
                found_target = true;
            }
            candidate.push_back(std::move(p));
        }

        if (found_target && !candidate.empty()) {
            out = std::move(candidate);
            return true;
        }
    }

    return false;
}

} // namespace

void FolderNavigator::open_file(const std::filesystem::path& target_file, bool prefer_fileshelf) {
    files_.clear();
    index_ = 0;

    std::error_code ec;
    const auto canonical_target = std::filesystem::weakly_canonical(target_file, ec);
    const auto dir = canonical_target.parent_path();
    if (dir.empty() || !std::filesystem::exists(dir, ec)) {
        if (std::filesystem::exists(target_file, ec)) {
            files_.push_back(target_file);
        }
        return;
    }

    const auto target_name = canonical_target.filename().wstring();
    bool ordered = false;

    if (prefer_fileshelf) {
        ordered = try_fileshelf_order(dir, target_name, files_);
        if (!ordered) {
            ordered = try_windows_explorer_order(dir, target_name, files_);
        }
    } else {
        ordered = try_windows_explorer_order(dir, target_name, files_);
    }

    if (!ordered) {
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
            if (!entry.is_regular_file(ec)) {
                continue;
            }
            const auto& p = entry.path();
            if (is_supported_image_extension(p.extension().wstring())) {
                files_.push_back(p);
            }
        }

        std::sort(files_.begin(), files_.end(), [](const auto& a, const auto& b) {
            return StrCmpLogicalW(a.filename().c_str(), b.filename().c_str()) < 0;
        });
    }

    for (size_t i = 0; i < files_.size(); ++i) {
        if (_wcsicmp(files_[i].filename().c_str(), target_name.c_str()) == 0) {
            index_ = i;
            break;
        }
    }

    if (files_.empty() && std::filesystem::exists(target_file, ec)) {
        files_.push_back(target_file);
        index_ = 0;
    }

    has_ocio_files_ = false;
    for (const auto& f : files_) {
        std::wstring ext = f.extension().wstring();
        for (wchar_t& c : ext) c = static_cast<wchar_t>(std::towlower(c));
        if (ext == L".exr" || ext == L".tx" || ext == L".hdr" ||
            ext == L".tif" || ext == L".tiff" || ext == L".dds") {
            has_ocio_files_ = true;
            break;
        }
    }
}

const std::filesystem::path& FolderNavigator::current_path() const {
    static const std::filesystem::path kEmpty;
    return files_.empty() ? kEmpty : files_[index_];
}

std::filesystem::path FolderNavigator::peek_next() const {
    if (!has_next()) return {};
    return files_[index_ + 1];
}

std::filesystem::path FolderNavigator::peek_prev() const {
    if (!has_prev()) return {};
    return files_[index_ - 1];
}

std::filesystem::path FolderNavigator::peek_offset(int delta) const {
    if (files_.empty()) return {};
    const int64_t target = static_cast<int64_t>(index_) + static_cast<int64_t>(delta);
    if (target < 0 || static_cast<size_t>(target) >= files_.size()) return {};
    return files_[static_cast<size_t>(target)];
}

bool FolderNavigator::step_next() {
    if (!has_next()) return false;
    ++index_;
    return true;
}

bool FolderNavigator::step_prev() {
    if (!has_prev()) return false;
    --index_;
    return true;
}

} // namespace viewexer
