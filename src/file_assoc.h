#pragma once

#include <string>

namespace viewexer {

// Registers per-user Windows file associations (HKCU\Software\Classes, OpenWithProgids,
// RegisteredApplications + Capabilities) for the current viewexer.exe path. No admin required.
bool register_windows_file_associations(std::wstring& out_message);

// Removes per-user Windows file associations registered by viewexer.
bool unregister_windows_file_associations(std::wstring& out_message);

} // namespace viewexer
