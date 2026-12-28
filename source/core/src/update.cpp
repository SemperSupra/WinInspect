// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung

#include "wininspect/update.hpp"
#include <sstream>
#include <vector>
#include <cstdlib>

#if defined(_WIN32)
#include <windows.h>
#include <winhttp.h>
#include "wininspect/tinyjson.hpp"
#include "wininspect/logger.hpp"
#include <bcrypt.h>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")
#endif

namespace wininspect::update {

  std::vector<int> parse_version(const std::string& tag)
  {
    std::vector<int> parts;
    std::string s = tag;

    // Strip leading 'v' or 'V'
    if (!s.empty() && (s[0] == 'v' || s[0] == 'V'))
      s = s.substr(1);

    std::istringstream ss(s);
    std::string segment;
    while (std::getline(ss, segment, '.')) {
      try {
        parts.push_back(std::stoi(segment));
      }
      catch (...) {
        parts.clear();
        return parts;
      }
    }
    return parts;
  }

  int compare_versions(const std::vector<int>& a, const std::vector<int>& b)
  {
    size_t n = (a.size() > b.size()) ? a.size() : b.size();
    for (size_t i = 0; i < n; ++i) {
      int va = (i < a.size()) ? a[i] : 0;
      int vb = (i < b.size()) ? b[i] : 0;
      if (va < vb)
        return -1;
      if (va > vb)
        return 1;
    }
    return 0;
  }

#if defined(_WIN32)

  // Helper: make an HTTPS GET request and return the response body
  static std::string https_get(const std::wstring& host, const std::wstring& path)
  {
    std::string body;

    HINTERNET hSession = WinHttpOpen(L"WinInspect/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession)
      return {};

    HINTERNET hConnect = WinHttpConnect(hSession, host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!hConnect) {
      WinHttpCloseHandle(hSession);
      return {};
    }

    HINTERNET hRequest =
        WinHttpOpenRequest(hConnect, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                           WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!hRequest) {
      WinHttpCloseHandle(hConnect);
      WinHttpCloseHandle(hSession);
      return {};
    }

    // GitHub API requires a User-Agent
    const wchar_t* headers = L"User-Agent: WinInspect\r\nAccept: application/vnd.github+json\r\n";
    BOOL ok = WinHttpSendRequest(hRequest, headers, (DWORD)wcslen(headers), WINHTTP_NO_REQUEST_DATA,
                                 0, 0, 0);
    if (!ok || !WinHttpReceiveResponse(hRequest, nullptr)) {
      WinHttpCloseHandle(hRequest);
      WinHttpCloseHandle(hConnect);
      WinHttpCloseHandle(hSession);
      return {};
    }

    DWORD bytesRead = 0;
    char buf[4096];
    while (WinHttpReadData(hRequest, buf, sizeof(buf) - 1, &bytesRead) && bytesRead > 0) {
      buf[bytesRead] = '\0';
      body += buf;
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return body;
  }

  UpdateInfo check_for_update(const std::string& current_version)
  {
    UpdateInfo info;
    info.current_version = current_version;

    std::string json_body =
        https_get(L"api.github.com", L"/repos/SemperSupra/WinInspect/releases/latest");
    if (json_body.empty()) {
      info.error = "Failed to query GitHub API";
      return info;
    }

    try {
      auto root = json::parse(json_body);
      if (!root.is_obj()) {
        info.error = "Invalid API response";
        return info;
      }
      const auto& obj = root.as_obj();

      auto it_tag = obj.find("tag_name");
      if (it_tag == obj.end() || !it_tag->second.is_str()) {
        info.error = "No tag_name in response";
        return info;
      }
      info.latest_version = it_tag->second.as_str();

      auto it_body = obj.find("body");
      if (it_body != obj.end() && it_body->second.is_str())
        info.release_notes = it_body->second.as_str();

      // Scan assets array for installer and portable ZIP download URLs
      auto it_assets = obj.find("assets");
      if (it_assets != obj.end() && it_assets->second.is_arr()) {
        for (const auto& asset : it_assets->second.as_arr()) {
          if (!asset.is_obj())
            continue;
          const auto& a = asset.as_obj();
          auto it_name = a.find("name");
          auto it_dl = a.find("browser_download_url");
          if (it_name == a.end() || it_dl == a.end())
            continue;
          if (!it_name->second.is_str() || !it_dl->second.is_str())
            continue;

          std::string name = it_name->second.as_str();
          if (name.find("Installer") != std::string::npos && info.installer_url.empty())
            info.installer_url = it_dl->second.as_str();
          else if (name.find("Portable") != std::string::npos &&
                   name.find(".zip") != std::string::npos && info.portable_zip_url.empty())
            info.portable_zip_url = it_dl->second.as_str();
        }
      }

      // Compare versions
      auto cur = parse_version(info.current_version);
      auto lat = parse_version(info.latest_version);
      if (cur.empty() || lat.empty()) {
        info.error = "Version parse error";
        return info;
      }
      info.update_available = (compare_versions(lat, cur) > 0);
    }
    catch (const std::exception& e) {
      info.error = std::string("JSON parse error: ") + e.what();
    }

    return info;
  }

  // Parse host and path from a URL
  static bool parse_url(const std::string& url, std::string& host, std::string& path)
  {
    if (url.rfind("https://", 0) == 0) {
      std::string rest = url.substr(8);
      size_t slash = rest.find('/');
      if (slash == std::string::npos) {
        host = rest;
        path.assign(1, '/');
      }
      else {
        host = rest.substr(0, slash);
        path = rest.substr(slash);
      }
      return true;
    }
    if (url.rfind("http://", 0) == 0) {
      std::string rest = url.substr(7);
      size_t slash = rest.find('/');
      if (slash == std::string::npos) {
        host = rest;
        path.assign(1, '/');
      }
      else {
        host = rest.substr(0, slash);
        path = rest.substr(slash);
      }
      return true;
    }
    return false;
  }

  // Shared download logic: stream an HTTPS GET to a file
  static bool download_to_file(const std::string& url, const std::wstring& outPath)
  {
    std::string host, path;
    if (!parse_url(url, host, path))
      return false;

    std::wstring whost(host.begin(), host.end());
    std::wstring wpath(path.begin(), path.end());

    HINTERNET hSession = WinHttpOpen(L"WinInspect/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession)
      return false;

    HINTERNET hConnect = WinHttpConnect(hSession, whost.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!hConnect) {
      WinHttpCloseHandle(hSession);
      return false;
    }

    HINTERNET hRequest =
        WinHttpOpenRequest(hConnect, L"GET", wpath.c_str(), nullptr, WINHTTP_NO_REFERER,
                           WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!hRequest) {
      WinHttpCloseHandle(hConnect);
      WinHttpCloseHandle(hSession);
      return false;
    }

    const wchar_t* headers = L"User-Agent: WinInspect\r\n";
    BOOL ok = WinHttpSendRequest(hRequest, headers, (DWORD)wcslen(headers), WINHTTP_NO_REQUEST_DATA,
                                 0, 0, 0);
    if (!ok || !WinHttpReceiveResponse(hRequest, nullptr)) {
      WinHttpCloseHandle(hRequest);
      WinHttpCloseHandle(hConnect);
      WinHttpCloseHandle(hSession);
      return false;
    }

    // Follow redirects if needed
    DWORD statusCode = 0;
    DWORD statusCodeSize = sizeof(statusCode);
    WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusCodeSize,
                        WINHTTP_NO_HEADER_INDEX);
    if (statusCode == 302 || statusCode == 301) {
      wchar_t redirectUrl[2048];
      DWORD redirectSize = sizeof(redirectUrl);
      if (WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX,
                              redirectUrl, &redirectSize, WINHTTP_NO_HEADER_INDEX)) {
        WinHttpCloseHandle(hRequest);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);

        // Recursively follow redirect
        std::string redir(redirectUrl, redirectUrl + redirectSize / sizeof(wchar_t));
        return download_to_file(redir, outPath);
      }
    }

    HANDLE hFile = CreateFileW(outPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
      WinHttpCloseHandle(hRequest);
      WinHttpCloseHandle(hConnect);
      WinHttpCloseHandle(hSession);
      return false;
    }

    DWORD bytesRead = 0;
    char buf[8192];
    while (WinHttpReadData(hRequest, buf, sizeof(buf), &bytesRead) && bytesRead > 0) {
      DWORD written = 0;
      WriteFile(hFile, buf, bytesRead, &written, nullptr);
    }

    CloseHandle(hFile);
    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return true;
  }

  std::string download_update(const std::string& url, const std::string& version_tag,
                              const std::string& type_hint)
  {
    if (url.empty())
      return {};

    // Build output path in TEMP with appropriate extension
    wchar_t tempPath[MAX_PATH];
    if (!GetTempPathW(MAX_PATH, tempPath))
      return {};

    std::wstring wtag(version_tag.begin(), version_tag.end());
    std::wstring outFile;
    if (type_hint == "portable") {
      outFile = std::wstring(tempPath) + L"WinInspectPortable-" + wtag + L".zip";
    }
    else {
      outFile = std::wstring(tempPath) + L"WinInspect-Installer-" + wtag + L".exe";
    }

    if (!download_to_file(url, outFile))
      return {};

    // Return narrow path
    int len = WideCharToMultiByte(CP_UTF8, 0, outFile.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string result(len - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, outFile.c_str(), -1, &result[0], len, nullptr, nullptr);
    return result;
  }

  bool verify_checksum(const std::string& file_path, const std::string& expected_hex)
  {
    if (expected_hex.empty())
      return true; // skip verification if no checksum provided

    HANDLE hFile = CreateFileA(file_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
      LOG_ERROR("Cannot open file for checksum: " + file_path);
      return false;
    }

    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
    if (!hAlg) {
      CloseHandle(hFile);
      return false;
    }

    DWORD hashLen = 0, resultLen = 0;
    BCryptGetProperty(hAlg, BCRYPT_HASH_LENGTH, (PUCHAR)&hashLen, sizeof(hashLen), &resultLen, 0);
    std::vector<uint8_t> hash(hashLen);
    BCRYPT_HASH_HANDLE hHash = nullptr;
    BCryptCreateHash(hAlg, &hHash, nullptr, 0, nullptr, 0, 0);

    uint8_t buf[8192];
    DWORD bytesRead = 0;
    while (ReadFile(hFile, buf, sizeof(buf), &bytesRead, nullptr) && bytesRead > 0) {
      BCryptHashData(hHash, buf, bytesRead, 0);
    }
    BCryptFinishHash(hHash, hash.data(), (ULONG)hash.size(), 0);
    BCryptDestroyHash(hHash);
    BCryptCloseAlgorithmProvider(hAlg, 0);
    CloseHandle(hFile);

    // Convert hash to hex string
    static const char* hex = "0123456789abcdef";
    std::string computed;
    for (uint8_t b : hash) {
      computed += hex[b >> 4];
      computed += hex[b & 0xf];
    }

    if (computed != expected_hex) {
      LOG_ERROR("Checksum mismatch: computed=" + computed + " expected=" + expected_hex);
      return false;
    }
    LOG_INFO("Checksum verified: " + file_path);
    return true;
  }

  bool apply_update(const std::string& installer_path, const std::string& restart_command)
  {
    // Build the silent install command: NSIS /S = silent, /D sets install directory
    // The daemon is already running from Program Files, so we install to the same place
    wchar_t exePath[MAX_PATH];
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::wstring exeDir(exePath);
    size_t lastBS = exeDir.rfind(L'\\');
    if (lastBS != std::wstring::npos)
      exeDir.resize(lastBS);

    std::wstring wPath(installer_path.begin(), installer_path.end());
    std::wstring cmd = L"\"" + wPath + L"\" /S /D=" + exeDir;

    LOG_INFO("Applying update: " + installer_path);

    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                        nullptr, &si, &pi)) {
      LOG_ERROR("Failed to start installer: " + std::to_string(GetLastError()));
      return false;
    }

    // Wait for installer to complete (up to 2 minutes)
    DWORD waitResult = WaitForSingleObject(pi.hProcess, 120000);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);

    if (waitResult != WAIT_OBJECT_0) {
      LOG_ERROR("Installer did not complete within 2 minutes");
      return false;
    }

    LOG_INFO("Update installed successfully");

    // Restart the daemon if a restart command is provided
    if (!restart_command.empty()) {
      LOG_INFO("Restarting daemon: " + restart_command);
      std::wstring wRestart(restart_command.begin(), restart_command.end());
      STARTUPINFOW si2 = {};
      si2.cb = sizeof(si2);
      PROCESS_INFORMATION pi2 = {};
      if (CreateProcessW(nullptr, &wRestart[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                         nullptr, &si2, &pi2)) {
        CloseHandle(pi2.hProcess);
        CloseHandle(pi2.hThread);
      }
    }

    return true;
  }

#else

  UpdateInfo check_for_update(const std::string& /*current_version*/)
  {
    UpdateInfo info;
    info.error = "Update check is not supported on non-Windows platforms";
    return info;
  }

  std::string download_update(const std::string& /*url*/, const std::string& /*version_tag*/,
                              const std::string& /*type_hint*/)
  {
    return "";
  }

  bool verify_checksum(const std::string& /*file_path*/, const std::string& /*expected_hex*/)
  {
    return false;
  }

  bool apply_update(const std::string& /*installer_path*/,
                    const std::string& /*restart_command*/)
  {
    return false;
  }

#endif

} // namespace wininspect::update
