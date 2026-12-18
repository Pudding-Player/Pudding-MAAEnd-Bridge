// host_runtime.hpp 的 GitHub Release 查询与流式下载实现。
#pragma once

inline std::string NormalizeVersionTag(std::string value) {
  while (!value.empty() && (value.front() == 'v' || value.front() == 'V')) value.erase(value.begin());
  return LowerAscii(value);
}

inline std::string UrlDecode(std::string text) {
  std::string out;
  for (size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (c == '%' && i + 2 < text.size() && isxdigit((unsigned char)text[i + 1]) &&
        isxdigit((unsigned char)text[i + 2])) {
      auto hex = [](char h) -> int {
        if (h >= '0' && h <= '9') return h - '0';
        if (h >= 'a' && h <= 'f') return h - 'a' + 10;
        return h - 'A' + 10;
      };
      out.push_back(static_cast<char>((hex(text[i + 1]) << 4) | hex(text[i + 2])));
      i += 2;
    } else if (c == '+') {
      out.push_back(' ');
    } else {
      out.push_back(c);
    }
  }
  return out;
}

inline std::string TrimAscii(std::string text) {
  const auto first = text.find_first_not_of(" \t\r\n");
  const auto last = text.find_last_not_of(" \t\r\n");
  if (first == std::string::npos) return {};
  return text.substr(first, last - first + 1);
}

inline std::string TrimQuotes(std::string text) {
  while (!text.empty() && (text.front() == '"' || text.front() == '\'')) text.erase(text.begin());
  while (!text.empty() && (text.back() == '"' || text.back() == '\'')) text.pop_back();
  return text;
}

inline std::optional<std::string> ParseContentDisposition(const std::string& header) {
  const std::string lower = LowerAscii(header);
  if (const auto star = lower.find("filename*="); star != std::string::npos) {
    const std::string rest = header.substr(star + 10);
    if (const auto quote = rest.find("''"); quote != std::string::npos) {
      std::string encoded = rest.substr(quote + 2);
      const auto semi = encoded.find(';');
      if (semi != std::string::npos) encoded.resize(semi);
      encoded = TrimAscii(encoded);
      const std::string filename = TrimQuotes(UrlDecode(encoded));
      if (!filename.empty()) return filename;
    }
  }
  size_t search = 0;
  while (true) {
    const auto found = lower.find("filename=", search);
    if (found == std::string::npos) break;
    if (found > 0 && header[found - 1] == '*') {
      search = found + 9;
      continue;
    }
    std::string rest = header.substr(found + 9);
    const auto semi = rest.find(';');
    if (semi != std::string::npos) rest.resize(semi);
    const std::string filename = TrimQuotes(TrimAscii(rest));
    if (!filename.empty()) return filename;
    break;
  }
  return std::nullopt;
}

inline std::optional<std::string> SanitizeFilename(const std::string& filename) {
  std::string name = filename;
  const auto slash = name.find_last_of("/\\");
  if (slash != std::string::npos) name = name.substr(slash + 1);
  if (name.empty() || name == "." || name == ".." || name.rfind("..", 0) == 0)
    return std::nullopt;
  if (name.find('.') == std::string::npos) return std::nullopt;
  return name;
}

inline std::optional<std::string> FilenameFromUrl(const std::string& url) {
  const auto scheme = url.find("://");
  if (scheme == std::string::npos) return std::nullopt;
  std::string rest = url.substr(scheme + 3);
  const auto slash = rest.find('/');
  if (slash == std::string::npos) return std::nullopt;
  std::string path = rest.substr(slash);
  const auto query = path.find_first_of("?#");
  if (query != std::string::npos) path.resize(query);
  const auto last_slash = path.rfind('/');
  const std::string segment = last_slash == std::string::npos ? path : path.substr(last_slash + 1);
  if (segment.empty()) return std::nullopt;
  const std::string filename = UrlDecode(segment);
  if (filename.find('.') == std::string::npos) return std::nullopt;
  return SanitizeFilename(filename);
}

inline Obj HandleGithubRelease(const Obj& args) {
  std::string owner, repo, target_version;
  std::optional<std::string> pat, proxy;
  std::string error;
  if (!ArgString(args, L"owner", owner, true, 512)) return Invalid("owner 必须是字符串。");
  if (!ArgString(args, L"repo", repo, true, 512)) return Invalid("repo 必须是字符串。");
  if (!ArgString(args, L"targetVersion", target_version, true, 512))
    return Invalid("targetVersion 必须是字符串。");
  if (!ArgOptString(args, L"githubPat", pat, error)) return Invalid(error);
  if (!ArgOptString(args, L"proxyUrl", proxy, error)) return Invalid(error);
  const std::string url = "https://api.github.com/repos/" + owner + "/" + repo + "/releases";
  std::vector<HttpHeader> headers;
  headers.push_back({"Accept", "application/vnd.github.v3+json"});
  headers.push_back({"User-Agent", "mxu"});
  if (pat && !TrimAscii(*pat).empty()) headers.push_back({"Authorization", "token " + TrimAscii(*pat)});
  const auto reply = ExternalRequest(url, headers, 10000, 3000, proxy.value_or(""));
  if (reply.network_error) {
    if (reply.error.rfind("代理配置失败", 0) == 0) return HostFail(reply.error);
    const auto colon = reply.error.find(": ");
    return HostFail("请求失败: " + (colon == std::string::npos ? reply.error : reply.error.substr(colon + 2)));
  }
  if (reply.status < 200 || reply.status >= 300)
    return HostFail("GitHub API 错误: " + std::to_string(reply.status));
  Arr releases;
  if (!Arr::TryParse(ToH(reply.body), releases)) return HostFail("解析 JSON 失败: releases 不是数组");
  const std::string target = NormalizeVersionTag(target_version);
  for (const auto& value : releases) {
    if (value.ValueType() != JsonValueType::Object) continue;
    const auto release = value.GetObject();
    std::wstring tag, name, body;
    bool prerelease = false;
    if (!TryGetString(release, L"tag_name", tag)) continue;
    if (NormalizeVersionTag(ToUtf8(tag)) != target) continue;
    TryGetString(release, L"name", name);
    const bool has_body = TryGetString(release, L"body", body);
    TryGetBool(release, L"prerelease", prerelease);
    Obj out;
    InsertStrUtf8(out, L"tag_name", ToUtf8(tag));
    InsertStrUtf8(out, L"name", ToUtf8(name));
    if (has_body)
      out.Insert(L"body", Val::CreateStringValue(body));
    else
      out.Insert(L"body", Val::CreateNullValue());
    InsertBool(out, L"prerelease", prerelease);
    Arr assets;
    Arr raw_assets;
    if (TryGetArray(release, L"assets", raw_assets)) {
      for (const auto& item : raw_assets) {
        if (item.ValueType() != JsonValueType::Object) continue;
        const auto asset = item.GetObject();
        std::wstring asset_name, download_url;
        TryGetString(asset, L"name", asset_name);
        TryGetString(asset, L"browser_download_url", download_url);
        const double size = asset.GetNamedNumber(L"size", 0);
        Obj entry;
        InsertStrUtf8(entry, L"name", ToUtf8(asset_name));
        InsertStrUtf8(entry, L"browser_download_url", ToUtf8(download_url));
        entry.Insert(L"size", Val::CreateNumberValue(size));
        assets.Append(entry);
      }
    }
    out.Insert(L"assets", assets);
    return Value(out);
  }
  return ValueNull();
}

inline Obj HandleDownloadFile(const Obj& args) {
  std::string url, save_path;
  std::optional<uint64_t> total_size;
  std::optional<std::string> proxy_url;
  std::string arg_error;
  if (!ArgString(args, L"url", url, true, 16384)) return Invalid("url 必须是字符串。");
  if (!ArgString(args, L"savePath", save_path, true, 32768)) return Invalid("savePath 必须是字符串。");
  if (!ArgOptU64(args, L"totalSize", total_size, arg_error)) return Invalid(arg_error);
  if (!ArgOptString(args, L"proxyUrl", proxy_url, arg_error)) return Invalid(arg_error);
  auto& state = Shared();
  const uint64_t session_id = state.downloadSession.fetch_add(1) + 1;
  state.downloadCancelled.store(false);

  std::string proxy_error;
  const std::string proxy = StripProxyScheme(proxy_url.value_or(""), proxy_error);
  if (!proxy_error.empty()) return HostFail(proxy_error);

  path save_obj = NarrowPath(save_path);
  if (!save_obj.parent_path().empty()) {
    std::error_code ec;
    std::filesystem::create_directories(save_obj.parent_path(), ec);
    if (ec) return HostFail("无法创建目录: " + ec.message());
  }
  const std::wstring wurl = Wide(url);
  URL_COMPONENTSW parts{};
  parts.dwStructSize = sizeof(parts);
  wchar_t host[512]{};
  wchar_t url_path[8192]{};
  parts.lpszHostName = host;
  parts.dwHostNameLength = static_cast<DWORD>(std::size(host));
  parts.lpszUrlPath = url_path;
  parts.dwUrlPathLength = static_cast<DWORD>(std::size(url_path));
  if (!WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0, &parts) ||
      (parts.nScheme != INTERNET_SCHEME_HTTP && parts.nScheme != INTERNET_SCHEME_HTTPS))
    return HostFail("请求失败: URL 无效或协议不支持");

  const wchar_t* agent = L"MXU/0.1.0 (windows; x86_64) Tauri/2.9.5";
  HINTERNET session = nullptr;
  if (!proxy.empty()) {
    const std::wstring wproxy = Wide(proxy);
    session = WinHttpOpen(agent, WINHTTP_ACCESS_TYPE_NAMED_PROXY, wproxy.c_str(),
                          WINHTTP_NO_PROXY_BYPASS, 0);
  } else {
    session = WinHttpOpen(agent, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                          WINHTTP_NO_PROXY_BYPASS, 0);
  }
  if (!session) return HostFail("创建 HTTP 客户端失败: " + WinError(GetLastError()));
  WinHttpSetTimeouts(session, 10000, 10000, 60000, 60000);
  HINTERNET connection =
      WinHttpConnect(session, std::wstring(host, parts.dwHostNameLength).c_str(),
                     parts.nPort ? parts.nPort : (parts.nScheme == INTERNET_SCHEME_HTTPS ? 443 : 80),
                     0);
  HINTERNET request = nullptr;
  if (connection) {
    const std::wstring wpath = std::wstring(parts.lpszUrlPath, parts.dwUrlPathLength);
    request = WinHttpOpenRequest(connection, L"GET", wpath.c_str(), nullptr, WINHTTP_NO_REFERER,
                                 WINHTTP_DEFAULT_ACCEPT_TYPES,
                                 parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
  }
  auto close_all = [&]() {
    if (request) WinHttpCloseHandle(request);
    if (connection) WinHttpCloseHandle(connection);
    if (session) WinHttpCloseHandle(session);
  };
  if (!request) {
    close_all();
    return HostFail("创建 HTTP 客户端失败: " + WinError(GetLastError()));
  }
  BOOL ok = WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0,
                               0, 0);
  if (ok) ok = WinHttpReceiveResponse(request, nullptr);
  if (!ok) {
    const std::string message = "请求失败: " + WinError(GetLastError());
    close_all();
    return HostFail(message);
  }
  DWORD status = 0, status_size = sizeof(status);
  WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                      WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size, WINHTTP_NO_HEADER_INDEX);
  if (status < 200 || status >= 300) {
    close_all();
    return HostFail("HTTP 错误: " + std::to_string(status));
  }
  // 最终 URL 与 Content-Disposition
  std::wstring final_url_wide(32768, L'\0');
  DWORD final_url_size = static_cast<DWORD>(final_url_wide.size() * sizeof(wchar_t));
  if (!WinHttpQueryOption(request, WINHTTP_OPTION_URL, final_url_wide.data(), &final_url_size))
    final_url_wide = wurl;
  else
    final_url_wide.resize(final_url_size / sizeof(wchar_t) - (final_url_size > 0 ? 1 : 0));
  std::string detected;
  {
    DWORD cd_size = 0;
    WinHttpQueryHeaders(request, WINHTTP_QUERY_CUSTOM, L"Content-Disposition", nullptr, &cd_size,
                        WINHTTP_NO_HEADER_INDEX);
    if (GetLastError() == ERROR_INSUFFICIENT_BUFFER && cd_size > 0) {
      std::wstring buffer(cd_size / sizeof(wchar_t) + 1, L'\0');
      if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CUSTOM, L"Content-Disposition", buffer.data(),
                              &cd_size, WINHTTP_NO_HEADER_INDEX)) {
        buffer.resize(wcslen(buffer.c_str()));
        if (const auto parsed = ParseContentDisposition(U8(buffer))) {
          if (const auto safe = SanitizeFilename(*parsed)) detected = *safe;
        }
      }
    }
  }
  if (detected.empty()) {
    if (const auto from_url = FilenameFromUrl(U8(final_url_wide))) detected = *from_url;
  }
  path actual_save = save_obj;
  if (!detected.empty()) {
    actual_save = (save_obj.has_parent_path() ? save_obj.parent_path() : path{}) / Wide(detected);
  }
  // Content-Length
  bool has_length = false;
  uint64_t content_length = 0;
  {
    DWORD64 length64 = 0;
    DWORD length_size = sizeof(length64);
    if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER64,
                            WINHTTP_HEADER_NAME_BY_INDEX, &length64, &length_size,
                            WINHTTP_NO_HEADER_INDEX))
      has_length = true, content_length = length64;
  }
  const uint64_t total =
      total_size ? *total_size : (has_length ? content_length : 0);
  const path temp_path = NarrowPath(U8(actual_save) + "." + std::to_string(GetCurrentProcessId()) +
                                    "." + std::to_string(session_id) + ".downloading");
  HANDLE file = CreateFileW(temp_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    const std::string message = "无法创建文件: " + WinError(GetLastError());
    close_all();
    return HostFail(message);
  }
  uint64_t downloaded = 0;
  std::string download_error;
  for (;;) {
    if (state.downloadCancelled.load() || state.downloadSession.load() != session_id) {
      download_error = "下载已取消";
      break;
    }
    DWORD available = 0;
    if (!WinHttpQueryDataAvailable(request, &available)) {
      download_error = "下载数据失败: " + WinError(GetLastError());
      break;
    }
    if (!available) break;
    std::vector<char> buffer(available);
    DWORD read = 0;
    if (!WinHttpReadData(request, buffer.data(), available, &read)) {
      download_error = "下载数据失败: " + WinError(GetLastError());
      break;
    }
    if (!read) break;
    DWORD written = 0;
    if (!WriteFile(file, buffer.data(), read, &written, nullptr) || written != read) {
      download_error = "写入文件失败: " + WinError(GetLastError());
      break;
    }
    downloaded += read;
  }
  if (download_error.empty() &&
      (state.downloadCancelled.load() || state.downloadSession.load() != session_id))
    download_error = "下载已取消";
  FlushFileBuffers(file);
  CloseHandle(file);
  close_all();
  if (!download_error.empty()) {
    DeleteFileW(temp_path.c_str());
    return HostFail(download_error);
  }
  bool has_expected = false;
  uint64_t expected = 0;
  if (has_length) {
    has_expected = true;
    expected = content_length;
  } else if (total_size && *total_size > 0) {
    has_expected = true;
    expected = *total_size;
  }
  if (has_expected && downloaded != expected) {
    DeleteFileW(temp_path.c_str());
    return HostFail("下载不完整：已下载 " + std::to_string(downloaded) + " 字节，应为 " +
                    std::to_string(expected) + " 字节");
  }
  if (AnyExists(actual_save)) {
    std::string ignored;
    MoveToDataOldFolder(actual_save, ignored);
  }
  if (!MoveFileExW(temp_path.c_str(), actual_save.c_str(), MOVEFILE_REPLACE_EXISTING)) {
    const std::string message = "重命名文件失败: " + WinError(GetLastError());
    DeleteFileW(temp_path.c_str());
    return HostFail(message);
  }
  Obj out;
  InsertInt(out, L"session_id", static_cast<long long>(session_id));
  InsertStrUtf8(out, L"actual_save_path", U8(actual_save));
  if (detected.empty())
    out.Insert(L"detected_filename", Val::CreateNullValue());
  else
    InsertStrUtf8(out, L"detected_filename", detected);
  return Value(out);
}

inline Obj HandleCancelDownload(const Obj& args) {
  std::string save_path;
  if (!ArgString(args, L"savePath", save_path, true))
    return Invalid("savePath 必须是字符串。");
  Shared().downloadCancelled.store(true);
  const path temp = NarrowPath(save_path + ".downloading");
  if (AnyExists(temp)) DeleteFileW(temp.c_str());
  return ValueNull();
}
