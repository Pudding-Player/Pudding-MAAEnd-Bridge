// host_runtime.hpp 的文件、日志导出与运行历史实现。
#pragma once

// ---------------------------------------------------------------------------
// 日志脱敏与 zip 分卷写入
// ---------------------------------------------------------------------------

inline std::vector<std::string> SortedLogSecrets() {
  auto& state = Shared();
  std::vector<std::string> secrets;
  {
    std::lock_guard<std::mutex> lock(state.mutex);
    secrets.assign(state.logSecrets.begin(), state.logSecrets.end());
  }
  std::sort(secrets.begin(), secrets.end(),
            [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
  return secrets;
}

inline std::string ReplaceAllBytes(std::string text, const std::string& from,
                                   const std::string& to) {
  if (from.empty()) return text;
  size_t position = 0;
  while ((position = text.find(from, position)) != std::string::npos) {
    text.replace(position, from.size(), to);
    position += to.size();
  }
  return text;
}

inline std::string RedactText(std::string text, const std::vector<std::string>& secrets) {
  for (const auto& secret : secrets)
    if (!secret.empty()) text = ReplaceAllBytes(std::move(text), secret, "******");
  return text;
}

inline uint32_t* Crc32Table() {
  static uint32_t table[256];
  static bool ready = false;
  if (!ready) {
    for (uint32_t i = 0; i < 256; ++i) {
      uint32_t c = i;
      for (int k = 0; k < 8; ++k) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
      table[i] = c;
    }
    ready = true;
  }
  return table;
}

inline uint32_t Crc32Update(uint32_t crc, const void* data, size_t size) {
  const auto* bytes = static_cast<const uint8_t*>(data);
  const auto* table = Crc32Table();
  for (size_t i = 0; i < size; ++i) crc = table[(crc ^ bytes[i]) & 0xFF] ^ (crc >> 8);
  return crc;
}

inline void PutU16(std::string& out, uint16_t value) {
  out.push_back(static_cast<char>(value & 0xFF));
  out.push_back(static_cast<char>((value >> 8) & 0xFF));
}
inline void PutU32(std::string& out, uint32_t value) {
  for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>((value >> (8 * i)) & 0xFF));
}

inline void DosTimeDate(uint16_t& dos_time, uint16_t& dos_date) {
  SYSTEMTIME now{};
  GetLocalTime(&now);
  dos_time = static_cast<uint16_t>((now.wHour << 11) | (now.wMinute << 5) | (now.wSecond / 2));
  dos_date =
      static_cast<uint16_t>(((now.wYear - 1980) << 9) | (now.wMonth << 5) | now.wDay);
}

struct ZipEntryRecord {
  std::string name;
  uint32_t crc = 0;
  uint32_t size = 0;
  uint32_t offset = 0;
};

struct ZipVolume {
  FILE* file = nullptr;
  uint64_t position = 0;
  std::vector<ZipEntryRecord> entries;

  ~ZipVolume() { Close(); }
  void Close() {
    if (file) {
      fclose(file);
      file = nullptr;
    }
  }
  bool Open(const path& target) {
    file = nullptr;
    if (_wfopen_s(&file, target.c_str(), L"wb") != 0) file = nullptr;
    position = 0;
    entries.clear();
    return file != nullptr;
  }
  bool Write(const void* data, size_t size) {
    if (!size) return true;
    if (fwrite(data, 1, size, file) != size) return false;
    position += size;
    return true;
  }
  bool BeginEntry(const std::string& name, uint64_t& offset, uint64_t& header_offset,
                  uint64_t& header_size) {
    offset = position;
    uint16_t time = 0, date = 0;
    DosTimeDate(time, date);
    std::string header;
    PutU32(header, 0x04034b50);
    PutU16(header, 20);
    PutU16(header, 0);
    PutU16(header, 0);
    PutU16(header, time);
    PutU16(header, date);
    PutU32(header, 0);
    PutU32(header, 0);
    PutU32(header, 0);
    PutU16(header, static_cast<uint16_t>(name.size()));
    PutU16(header, 0);
    header += name;
    header_offset = position;
    header_size = header.size();
    return Write(header.data(), header.size());
  }
  bool PatchEntry(uint64_t header_offset, uint32_t crc, uint32_t size) {
    const uint64_t saved = position;
    if (_fseeki64(file, static_cast<__int64>(header_offset + 14), SEEK_SET) != 0) return false;
    std::string patch;
    PutU32(patch, crc);
    PutU32(patch, size);
    PutU32(patch, size);
    const bool ok = fwrite(patch.data(), 1, patch.size(), file) == patch.size();
    if (_fseeki64(file, static_cast<__int64>(saved), SEEK_SET) != 0) return false;
    return ok;
  }
  bool Finish() {
    const uint64_t central_start = position;
    for (const auto& entry : entries) {
      uint16_t time = 0, date = 0;
      DosTimeDate(time, date);
      std::string record;
      PutU32(record, 0x02014b50);
      PutU16(record, 20);
      PutU16(record, 20);
      PutU16(record, 0);
      PutU16(record, 0);
      PutU16(record, time);
      PutU16(record, date);
      PutU32(record, entry.crc);
      PutU32(record, entry.size);
      PutU32(record, entry.size);
      PutU16(record, static_cast<uint16_t>(entry.name.size()));
      PutU16(record, 0);
      PutU16(record, 0);
      PutU16(record, 0);
      PutU16(record, 0);
      PutU32(record, 0);
      PutU32(record, entry.offset);
      record += entry.name;
      if (!Write(record.data(), record.size())) return false;
    }
    const uint64_t central_size = position - central_start;
    if (entries.size() > 0xFFFF || central_start > 0xFFFFFFFFULL ||
        central_size > 0xFFFFFFFFULL)
      return false;
    std::string end;
    PutU32(end, 0x06054b50);
    PutU16(end, 0);
    PutU16(end, 0);
    PutU16(end, static_cast<uint16_t>(entries.size()));
    PutU16(end, static_cast<uint16_t>(entries.size()));
    PutU32(end, static_cast<uint32_t>(central_size));
    PutU32(end, static_cast<uint32_t>(central_start));
    PutU16(end, 0);
    const bool ok = Write(end.data(), end.size());
    fflush(file);
    return ok;
  }
};

// ---------------------------------------------------------------------------
// 日志导出
// ---------------------------------------------------------------------------

struct ExportEntry {
  path source;
  std::string archive;
  bool text = false;
  bool gzip = false;
  bool staged = false;
  bool trace = false;
  uint64_t size = 0;
};

inline bool IsTextLogExtension(const std::string& ext) {
  return ext == ".log" || ext == ".txt" || ext == ".json" || ext == ".jsonl" || ext == ".jsonc" ||
         ext == ".yaml" || ext == ".yml" || ext == ".toml" || ext == ".xml" || ext == ".csv";
}

inline bool IsGzipLog(const path& value) {
  return LowerAscii(U8(value.filename().wstring())).ends_with(".log.gz");
}

inline std::string NormalizeArchivePath(const path& relative) {
  std::string text = U8(relative.wstring());
  for (auto& c : text)
    if (c == '\\') c = '/';
  return text;
}

inline std::string EncodeArchivePath(const path& relative) {
  std::string out;
  bool first = true;
  for (const auto& component : relative) {
    if (component == relative.root_name() || component == relative.root_directory()) return {};
    if (!first) out += "/";
    first = false;
    const std::string part = U8(component.wstring());
    std::string encoded;
    for (unsigned char c : part) {
      if (c == '%') encoded += "%25";
      else if (c == '\\') encoded += "%5C";
      else if (c == ':') encoded += "%3A";
      else encoded.push_back(static_cast<char>(c));
    }
    out += encoded;
  }
  return out;
}

inline std::string MakeExportDirName(const std::string& project_name,
                                     const std::string& project_version) {
  std::string name = project_name.empty() ? "mxu" : project_name;
  std::string version = project_version;
  std::string project = version.empty() ? name + "-logs" : name + "-logs-" + version;
  for (auto& c : project)
    if (c == '/' || c == '\\' || c == ':') c = '_';
  SYSTEMTIME now{};
  GetLocalTime(&now);
  char stamp[32]{};
  snprintf(stamp, sizeof(stamp), "%04d%02d%02d-%02d%02d%02d", now.wYear, now.wMonth, now.wDay,
           now.wHour, now.wMinute, now.wSecond);
  return project + "-" + stamp;
}

inline void CollectFilesRecursive(const path& dir, const std::string& prefix,
                                  std::vector<ExportEntry>& out, bool images_only,
                                  bool recursive, std::vector<ExportEntry>* image_out = nullptr) {
  if (!DirExists(dir) || IsReparse(dir)) return;
  struct Item {
    path source;
    path relative;
    std::filesystem::file_time_type mtime;
    bool has_mtime = false;
  };
  std::vector<Item> found;
  std::error_code ec;
  std::vector<path> stack{dir};
  while (!stack.empty()) {
    const path current = stack.back();
    stack.pop_back();
    for (const auto& entry : std::filesystem::directory_iterator(current, ec)) {
      if (ec) break;
      const DWORD attributes = GetFileAttributesW(entry.path().c_str());
      if (attributes == INVALID_FILE_ATTRIBUTES ||
          (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        continue;
      if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
        if (recursive) stack.push_back(entry.path());
        continue;
      }
      const std::string ext = LowerExt(entry.path());
      if (images_only) {
        if (ext != ".png" && ext != ".jpg" && ext != ".jpeg") continue;
      } else {
        if (ext != ".log" && ext != ".json" && ext != ".dmp" && !IsGzipLog(entry.path()))
          continue;
      }
      Item item;
      item.source = entry.path();
      const auto relative = entry.path().lexically_relative(dir);
      if (relative.empty()) continue;
      if (images_only) {
        const auto encoded = EncodeArchivePath(relative);
        if (encoded.empty()) continue;
        item.relative = path(encoded);
      } else {
        item.relative = relative;
      }
      bool mt_ok = false;
      item.mtime = MTime(entry.path(), mt_ok);
      item.has_mtime = mt_ok;
      found.push_back(std::move(item));
    }
  }
  std::sort(found.begin(), found.end(), [](const Item& a, const Item& b) {
    if (a.has_mtime != b.has_mtime) return a.has_mtime;
    if (a.has_mtime && a.mtime != b.mtime) return a.mtime > b.mtime;
    return U8(a.relative) < U8(b.relative);
  });
  for (auto& item : found) {
    ExportEntry export_entry;
    export_entry.source = item.source;
    std::string rel = NormalizeArchivePath(item.relative);
    if (images_only) rel = U8(item.relative);
    export_entry.archive = prefix.empty() ? rel : prefix + "/" + rel;
    export_entry.text = IsTextLogExtension(LowerExt(item.source));
    export_entry.gzip = IsGzipLog(item.source);
    if (image_out) image_out->push_back(std::move(export_entry));
    else out.push_back(std::move(export_entry));
  }
}

inline std::string PowerShellQuote(const path& value) {
  std::wstring text = value.wstring();
  std::wstring out;
  for (wchar_t c : text) {
    if (c == L'\'') out += L"''";
    else out.push_back(c);
  }
  return U8(out);
}

inline std::string Base64Utf16(std::wstring text) {
  std::string bytes;
  bytes.reserve(text.size() * 2);
  for (wchar_t unit : text) {
    const uint16_t u = static_cast<uint16_t>(unit);
    bytes.push_back(static_cast<char>(u & 0xFF));
    bytes.push_back(static_cast<char>(u >> 8));
  }
  return Base64Encode(bytes.data(), bytes.size());
}

inline bool RunGzipTool(const path& input, const path& output, bool decompress,
                        std::string& error) {
  std::wstring script;
  if (decompress) {
    script = L"$ErrorActionPreference='Stop';$in=[IO.File]::OpenRead('" +
             Wide(PowerShellQuote(input)) +
             L"');$gz=New-Object IO.Compression.GZipStream($in,[IO.Compression.CompressionMode]::Decompress);$out=[IO.File]::Create('" +
             Wide(PowerShellQuote(output)) +
             L"');$gz.CopyTo($out);$out.Dispose();$gz.Dispose();$in.Dispose()";
  } else {
    script = L"$ErrorActionPreference='Stop';$in=[IO.File]::ReadAllBytes('" +
             Wide(PowerShellQuote(input)) +
             L"');$out=[IO.File]::Create('" +
             Wide(PowerShellQuote(output)) +
             L"');$gz=New-Object IO.Compression.GZipStream($out,[IO.Compression.CompressionMode]::Compress);$gz.Write($in,0,$in.Length);$gz.Dispose();$out.Dispose()";
  }
  const std::wstring powershell = SystemTool(L"WindowsPowerShell\\v1.0\\powershell.exe");
  const std::wstring command = L"\"" + powershell +
                               L"\" -NoProfile -NonInteractive -EncodedCommand " +
                               Wide(Base64Utf16(script));
  const auto result = RunCapture(command, nullptr, true);
  if (!result.started) {
    error = "gzip 处理失败: " + result.error;
    return false;
  }
  if (result.exit_code != 0) {
    error = result.output.empty() ? "gzip 处理失败" : result.output;
    return false;
  }
  return true;
}

inline path SystemToolRelative(const wchar_t* name) {
  wchar_t dir[MAX_PATH]{};
  const UINT length = GetSystemDirectoryW(dir, MAX_PATH);
  if (length && length < MAX_PATH) return path(std::wstring(dir, length)) / name;
  return path(name);
}


inline bool StageGzipRedaction(const path& source, const path& staged_dir, size_t index,
                               path& staged_path, std::string& error) {
  const path plain = staged_dir / (std::to_wstring(index) + L".plain");
  const path staged = staged_dir / (std::to_wstring(index) + L".log.gz");
  std::string tool_error;
  if (!RunGzipTool(source, plain, true, tool_error)) {
    error = U8(source) + ": " + tool_error;
    return false;
  }
  bool ok = false;
  const std::string text = ReadFileU8String(plain, ok);
  DeleteFileW(plain.c_str());
  if (!ok) {
    error = U8(source) + ": 读取解压日志失败";
    return false;
  }
  const auto secrets = SortedLogSecrets();
  const std::string redacted = RedactText(text, secrets);
  const path redacted_plain = staged_dir / (std::to_wstring(index) + L".redacted");
  if (!WriteAllBytes(redacted_plain, redacted, error)) return false;
  if (!RunGzipTool(redacted_plain, staged, false, tool_error)) {
    DeleteFileW(redacted_plain.c_str());
    error = U8(source) + ": " + tool_error;
    return false;
  }
  DeleteFileW(redacted_plain.c_str());
  staged_path = staged;
  return true;
}

inline std::optional<std::string> ParseExportTimestamp(const std::string& name) {
  constexpr size_t kLength = 15;
  if (name.size() < kLength) return std::nullopt;
  const std::string tail = name.substr(name.size() - kLength);
  for (size_t i = 0; i < 8; ++i)
    if (!isdigit((unsigned char)tail[i])) return std::nullopt;
  if (tail[8] != '-') return std::nullopt;
  for (size_t i = 9; i < 15; ++i)
    if (!isdigit((unsigned char)tail[i])) return std::nullopt;
  return tail;
}

inline void PruneOldExports(const path& exports_root, const path& current) {
  std::vector<std::pair<path, std::string>> dirs;
  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator(exports_root, ec)) {
    if (ec) break;
    if (!entry.is_directory(ec)) continue;
    if (NormalizePath(entry.path()) == NormalizePath(current)) continue;
    const auto stamp = ParseExportTimestamp(U8(entry.path().filename().wstring()));
    if (stamp) dirs.emplace_back(entry.path(), *stamp);
  }
  if (dirs.size() <= 9) return;
  std::sort(dirs.begin(), dirs.end(),
            [](const auto& a, const auto& b) { return a.second > b.second; });
  for (size_t i = 9; i < dirs.size(); ++i) RemovePath(dirs[i].first);
}

inline std::vector<ExportEntry> CollectTraceEntries(const path& trace_dir) {
  std::vector<ExportEntry> out;
  if (!DirExists(trace_dir) || IsReparse(trace_dir)) return out;
  std::error_code ec;
  for (const auto& session : std::filesystem::directory_iterator(trace_dir, ec)) {
    if (ec) break;
    const std::string session_name = U8(session.path().filename().wstring());
    if (session_name.rfind("session-", 0) != 0 || !session.is_directory(ec)) continue;
    auto add = [&](const path& file, const path& relative) {
      if (!FileExists(file)) return;
      const auto encoded = EncodeArchivePath(relative);
      if (encoded.empty()) return;
      ExportEntry entry;
      entry.source = file;
      entry.archive = "maa-traces/" + encoded;
      entry.text = IsTextLogExtension(LowerExt(file));
      entry.trace = true;
      out.push_back(std::move(entry));
    };
    add(session.path() / L"manifest.json", path(session_name) / L"manifest.json");
    add(session.path() / L"events.jsonl", path(session_name) / L"events.jsonl");
    for (const auto& sub : std::filesystem::directory_iterator(session.path(), ec)) {
      if (ec) break;
      if (!sub.is_directory(ec)) continue;
      const std::string sub_name = U8(sub.path().filename().wstring());
      std::vector<std::string> exts;
      if (sub_name == "configs") exts = {".json"};
      else if (sub_name == "artifacts") exts = {".png", ".bin"};
      else continue;
      for (const auto& item : std::filesystem::directory_iterator(sub.path(), ec)) {
        if (ec) break;
        if (!item.is_regular_file(ec)) continue;
        const std::string ext = LowerExt(item.path());
        if (std::find(exts.begin(), exts.end(), ext) == exts.end()) continue;
        add(item.path(), path(session_name) / sub_name / item.path().filename());
      }
    }
  }
  std::sort(out.begin(), out.end(),
            [](const ExportEntry& a, const ExportEntry& b) { return a.archive < b.archive; });
  return out;
}

inline bool WriteZipTextEntry(ZipVolume& zip, const ExportEntry& entry,
                              const std::vector<std::string>& secrets, int& error_code) {
  error_code = 0;
  uint64_t offset = 0, header_offset = 0, header_size = 0;
  if (!zip.BeginEntry(entry.archive, offset, header_offset, header_size)) {
    error_code = 1;
    return false;
  }
  const auto data_crc_offset = static_cast<uint64_t>(zip.position);
  bool ok = false;
  std::string error;
  if (entry.gzip || !entry.text) {
    FILE* source = nullptr;
    if (_wfopen_s(&source, entry.source.c_str(), L"rb") != 0 || !source) {
      error_code = 2;
      return false;
    }
    uint32_t crc = 0xFFFFFFFFu;
    uint64_t total = 0;
    std::vector<char> buffer(64 * 1024);
    for (;;) {
      const size_t read = fread(buffer.data(), 1, buffer.size(), source);
      if (!read) break;
      crc = Crc32Update(crc, buffer.data(), read);
      if (!zip.Write(buffer.data(), read)) {
        fclose(source);
        error_code = 1;
        return false;
      }
      total += read;
    }
    fclose(source);
    if (total > 0xFFFFFFFFULL) {
      error_code = 3;
      return false;
    }
    ok = zip.PatchEntry(header_offset, crc ^ 0xFFFFFFFFu, static_cast<uint32_t>(total));
    if (!ok) {
      error_code = 1;
      return false;
    }
    ZipEntryRecord record;
    record.name = entry.archive;
    record.crc = crc ^ 0xFFFFFFFFu;
    record.size = static_cast<uint32_t>(total);
    record.offset = static_cast<uint32_t>(offset);
    zip.entries.push_back(record);
    return true;
  }
  std::string bytes;
  if (!ReadAllBytes(entry.source, bytes, error)) {
    error_code = 2;
    return false;
  }
  const std::string redacted = RedactText(std::move(bytes), secrets);
  if (redacted.size() > 0xFFFFFFFFULL) {
    error_code = 3;
    return false;
  }
  uint32_t crc = Crc32Update(0xFFFFFFFFu, redacted.data(), redacted.size()) ^ 0xFFFFFFFFu;
  if (!zip.Write(redacted.data(), redacted.size())) {
    error_code = 1;
    return false;
  }
  ok = zip.PatchEntry(header_offset, crc, static_cast<uint32_t>(redacted.size()));
  if (!ok) {
    error_code = 1;
    return false;
  }
  ZipEntryRecord record;
  record.name = entry.archive;
  record.crc = crc;
  record.size = static_cast<uint32_t>(redacted.size());
  record.offset = static_cast<uint32_t>(offset);
  zip.entries.push_back(record);
  (void)data_crc_offset;
  return true;
}

inline uint64_t ExportEntryEstimate(const ExportEntry& entry) {
  const DWORD low = 0, high = 0;
  (void)low;
  (void)high;
  std::error_code ec;
  const auto size = std::filesystem::file_size(entry.source, ec);
  return ec ? 0 : size;
}

inline Obj HandleExportLogs(const Obj& args) {
  std::optional<std::string> project_name, project_version;
  std::string arg_error;
  if (!ArgOptString(args, L"projectName", project_name, arg_error)) return Invalid(arg_error);
  if (!ArgOptString(args, L"projectVersion", project_version, arg_error))
    return Invalid(arg_error);
  const path data_dir = DataDir();
  const path debug_dir = data_dir / L"debug";
  const path exports_root = data_dir / L"debug_exports";
  const path config_dir = data_dir / L"config";
  path trace_dir;
  wchar_t env_trace[32768]{};
  const DWORD trace_len = GetEnvironmentVariableW(L"MAA_TRACE_DIR", env_trace, 32768);
  if (trace_len && trace_len < 32768 && *env_trace)
    trace_dir = path(std::wstring(env_trace, trace_len));
  else
    trace_dir = path(L"maa-traces");
  std::error_code ec;
  const path absolute_trace = trace_dir.is_absolute() ? trace_dir : std::filesystem::absolute(trace_dir, ec);
  auto trace_entries = CollectTraceEntries(absolute_trace);

  const bool debug_exists = AnyExists(debug_dir);
  if (!debug_exists && trace_entries.empty()) return HostFail("日志目录不存在");

  std::vector<ExportEntry> entries;
  // 1. debug 根级 log/dmp 文件
  if (DirExists(debug_dir)) {
    std::vector<ExportEntry> top;
    for (const auto& entry : std::filesystem::directory_iterator(debug_dir, ec)) {
      if (ec) break;
      const DWORD attributes = GetFileAttributesW(entry.path().c_str());
      if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) ||
          (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
        continue;
      const std::string ext = LowerExt(entry.path());
      if (ext != ".log" && ext != ".dmp" && !IsGzipLog(entry.path())) continue;
      ExportEntry item;
      item.source = entry.path();
      item.archive = U8(entry.path().filename().wstring());
      item.text = IsTextLogExtension(ext);
      item.gzip = IsGzipLog(entry.path());
      top.push_back(std::move(item));
    }
    std::sort(top.begin(), top.end(),
              [](const ExportEntry& a, const ExportEntry& b) { return a.archive < b.archive; });
    entries.insert(entries.end(), top.begin(), top.end());
  }
  // config 目录递归
  {
    // config 目录包含非日志扩展名文件；单独遍历保持宿主语义。
    std::vector<ExportEntry> all_config;
    if (DirExists(config_dir) && !IsReparse(config_dir)) {
      std::vector<path> stack{config_dir};
      while (!stack.empty()) {
        const path current = stack.back();
        stack.pop_back();
        for (const auto& item : std::filesystem::directory_iterator(current, ec)) {
          if (ec) break;
          const DWORD attributes = GetFileAttributesW(item.path().c_str());
          if (attributes == INVALID_FILE_ATTRIBUTES ||
              (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
            continue;
          if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
            stack.push_back(item.path());
            continue;
          }
          const auto relative = item.path().lexically_relative(config_dir);
          if (relative.empty()) continue;
          ExportEntry entry;
          entry.source = item.path();
          entry.archive = "config/" + NormalizeArchivePath(relative);
          entry.text = IsTextLogExtension(LowerExt(item.path()));
          entry.gzip = IsGzipLog(item.path());
          all_config.push_back(std::move(entry));
        }
      }
      std::sort(all_config.begin(), all_config.end(),
                [](const ExportEntry& a, const ExportEntry& b) { return a.archive < b.archive; });
    }
    entries.insert(entries.end(), all_config.begin(), all_config.end());
  }
  // debug 子目录的 log/json/dmp 文件
  if (DirExists(debug_dir)) {
    std::vector<ExportEntry> sub_entries;
    for (const auto& sub : std::filesystem::directory_iterator(debug_dir, ec)) {
      if (ec) break;
      const DWORD attributes = GetFileAttributesW(sub.path().c_str());
      if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY) ||
          (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
        continue;
      const std::string prefix = U8(sub.path().filename().wstring());
      std::vector<ExportEntry> found;
      CollectFilesRecursive(sub.path(), prefix, found, false, true);
      sub_entries.insert(sub_entries.end(), found.begin(), found.end());
    }
    std::sort(sub_entries.begin(), sub_entries.end(),
              [](const ExportEntry& a, const ExportEntry& b) { return a.archive < b.archive; });
    entries.insert(entries.end(), sub_entries.begin(), sub_entries.end());
  }
  // 图片：on_error / vision / screencap
  for (const auto& spec : {std::tuple{debug_dir / L"on_error", "on_error", false},
                           std::tuple{debug_dir / L"vision", "vision", false},
                           std::tuple{debug_dir / L"screencap", "screencap", true}}) {
    std::vector<ExportEntry> images;
    CollectFilesRecursive(std::get<0>(spec), std::get<1>(spec), images, true, std::get<2>(spec),
                          &images);
    entries.insert(entries.end(), images.begin(), images.end());
  }
  // 排除与 trace 同名的条目，并移除与 trace 重叠的数据目录会话
  {
    std::set<std::string> trace_names;
    for (const auto& item : trace_entries) trace_names.insert(item.archive);
    entries.erase(std::remove_if(entries.begin(), entries.end(),
                                 [&](const ExportEntry& e) {
                                   return trace_names.contains(e.archive);
                                 }),
                  entries.end());
  }
  entries.insert(entries.end(), trace_entries.begin(), trace_entries.end());
  if (entries.empty()) return HostFail("没有可导出的日志文件");

  std::error_code mkdir_ec;
  std::filesystem::create_directories(exports_root, mkdir_ec);
  if (mkdir_ec) return HostFail("创建导出目录失败: " + mkdir_ec.message());
  const ULONGLONG ticks = GetTickCount64();
  const std::string unique = std::to_string(GetCurrentProcessId()) + "-" + std::to_string(ticks);
  const path pending_dir = exports_root / (L".mxu-export-" + Wide(unique));
  const path stage_dir = pending_dir / L".stage";
  std::filesystem::create_directories(stage_dir, mkdir_ec);
  if (mkdir_ec) return HostFail("创建导出目录失败: " + mkdir_ec.message());
  auto cleanup = [&]() { RemovePath(pending_dir); };

  // 对 gzip 日志做脱敏重压；失败按宿主规则中止导出。
  const auto secrets = SortedLogSecrets();
  bool needs_gz = false;
  for (const auto& entry : entries) needs_gz = needs_gz || entry.gzip;
  if (needs_gz && !secrets.empty()) {
    const path powershell = SystemTool(L"WindowsPowerShell\\v1.0\\powershell.exe");
    (void)powershell;
    size_t counter = 0;
    for (auto& entry : entries) {
      if (!entry.gzip) continue;
      path staged;
      std::string gz_error;
      if (!StageGzipRedaction(entry.source, stage_dir, counter++, staged, gz_error)) {
        cleanup();
        return HostFail(gz_error);
      }
      entry.source = staged;
      entry.staged = true;
      entry.gzip = false;
      entry.text = false;
    }
  }
  for (auto& entry : entries) {
    if (!entry.gzip && !entry.text) {
      // 统一计算大小用于分卷预算。
    }
    entry.size = ExportEntryEstimate(entry);
  }

  const uint64_t max_volume = 24'500'000ULL;
  const int width = entries.size() >= 100 ? 3 : 2;
  const std::string dir_name =
      MakeExportDirName(project_name.value_or("mxu"), project_version.value_or(""));
  size_t volume_index = 1;
  size_t cursor = 0;
  path first_volume;
  std::vector<std::string> warnings;
  while (cursor < entries.size()) {
    char volume_suffix[64]{};
    char format[16]{};
    snprintf(format, sizeof(format), "-part%%0%dd.zip", width);
    snprintf(volume_suffix, sizeof(volume_suffix), format, static_cast<int>(volume_index));
    const path volume_path = pending_dir / (Wide(dir_name) + Wide(volume_suffix));
    ZipVolume zip;
    if (!zip.Open(volume_path)) {
      cleanup();
      return HostFail("创建分卷文件失败 [" + U8(volume_path) + "]: " + WinError(GetLastError()));
    }
    uint64_t projected = 22;
    bool wrote_any = false;
    while (cursor < entries.size()) {
      const auto& entry = entries[cursor];
      const uint64_t local_overhead = 30 + entry.archive.size();
      const uint64_t central = 46 + entry.archive.size();
      if (wrote_any && projected + local_overhead + entry.size + central > max_volume) break;
      int code = 0;
      const bool ok = WriteZipTextEntry(zip, entry, secrets, code);
      ++cursor;
      if (!ok) {
        if (entry.staged) {
          zip.Close();
          DeleteFileW(volume_path.c_str());
          cleanup();
          return HostFail("写入日志分卷失败: " + entry.archive);
        }
        warnings.push_back(entry.archive);
        continue;
      }
      wrote_any = true;
      projected += local_overhead + entry.size + central;
    }
    if (!zip.Finish()) {
      zip.Close();
      DeleteFileW(volume_path.c_str());
      cleanup();
      return HostFail("完成分卷压缩失败 [" + U8(volume_path) + "]");
    }
    zip.Close();
    if (first_volume.empty()) first_volume = volume_path;
    ++volume_index;
  }
  if (first_volume.empty()) {
    cleanup();
    return HostFail("没有可导出的日志文件");
  }
  RemovePath(stage_dir);
  const std::string stamp = dir_name.size() >= 15 ? dir_name.substr(dir_name.size() - 15) : std::string();
  const std::string project = dir_name.size() >= 16 ? dir_name.substr(0, dir_name.size() - 16) : dir_name;
  const path final_dir = exports_root / (Wide(project) + L"-" + Wide(unique) + L"-" + Wide(stamp));
  if (!MoveFileExW(pending_dir.c_str(), final_dir.c_str(), 0)) {
    cleanup();
    return HostFail("发布日志分卷失败: " + WinError(GetLastError()));
  }
  PruneOldExports(exports_root, final_dir);
  const path result = final_dir / first_volume.filename();
  return ValueString(U8(result));
}

// ---------------------------------------------------------------------------
// 清理日志、文件读取与运行历史
// ---------------------------------------------------------------------------

inline uint64_t RemoveLogFilesRecursively(const path& dir, const std::string& exclude) {
  if (!DirExists(dir) || IsReparse(dir)) return 0;
  uint64_t deleted = 0;
  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
    if (ec) break;
    const DWORD attributes = GetFileAttributesW(entry.path().c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
      continue;
    if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
      deleted += RemoveLogFilesRecursively(entry.path(), exclude);
      continue;
    }
    const std::string name = U8(entry.path().filename().wstring());
    const std::string lower = LowerAscii(name);
    if (!(lower.ends_with(".log") || lower.ends_with(".log.gz")) || name == exclude ||
        name == "mxu-tauri.log")
      continue;
    if (DeleteFileW(entry.path().c_str())) ++deleted;
  }
  return deleted;
}

inline Obj HandleClearLogFiles(const Obj& args) {
  std::optional<std::string> exclude;
  std::string error;
  if (!ArgOptString(args, L"excludeFileName", exclude, error)) return Invalid(error);
  const path data = DataDir();
  const path debug = data / L"debug";
  uint64_t deleted = RemoveLogFilesRecursively(debug, exclude.value_or(""));
  for (const wchar_t* name : {L"on_error", L"vision"}) {
    const path dir = debug / name;
    if (DirExists(dir)) deleted += ClearDirContents(dir);
  }
  const path exports = data / L"debug_exports";
  if (DirExists(exports)) deleted += ClearDirContents(exports);
  return ValueInt(static_cast<long long>(deleted));
}

inline Obj HandleReadLocalFile(const Obj& args, bool base64) {
  std::string filename;
  if (!ArgString(args, L"filename", filename, true)) return Invalid("filename 必须是字符串。");
  path resolved;
  std::string error;
  if (!ResolveLocalFile(filename, resolved, error)) return HostFail(error);
  std::string bytes;
  if (!ReadAllBytes(resolved, bytes, error)) return HostFail(error);
  if (base64) return ValueString(Base64Encode(bytes.data(), bytes.size()));
  if (!IsValidUtf8(bytes))
    return HostFail("读取文件失败 [" + U8(resolved) + "]: stream did not contain valid UTF-8");
  return ValueString(bytes);
}

inline Obj HandleLocalFileExists(const Obj& args) {
  std::string filename;
  if (!ArgString(args, L"filename", filename, true)) return Invalid("filename 必须是字符串。");
  path resolved;
  std::string error;
  if (!ResolveLocalFile(filename, resolved, error)) return HostFail(error);
  return ValueBool(AnyExists(resolved));
}

inline Obj HandleCheckExePath() {
  const path exe_dir = ExeDir();
  if (exe_dir.empty()) return ValueNull();
  const std::string path_str = LowerAscii(U8(exe_dir));
  if (!exe_dir.parent_path().empty() && exe_dir.parent_path() == exe_dir.root_path())
    return ValueString("root");
  const auto relative = exe_dir.lexically_relative(exe_dir.root_path());
  if (relative.empty() || relative == L".") return ValueString("root");
  static const char* indicators[] = {
      "\\temp\\",           "/temp/",             "\\tmp\\",
      "/tmp/",              "\\appdata\\local\\temp", "/appdata/local/temp",
      "\\temporary internet files\\", "\\7zocab",   "\\7zo",
      "\\rar$",             "\\wz",               "\\360zip$",
      "\\360zip_tmp",       "\\360xtract",        "\\2345zip",
      "\\haozip$",          "\\kuaizip$",         "\\bztmp",
      "\\bandizip$",        "\\baiduyundownload", "\\baidupcs",
      "\\thundernetwork",   "\\xunlei\\downloads\\.tmp", "\\tencent\\qq\\temp",
      "\\tencent files\\",  "\\weixin files\\",   "\\temp_",
      "\\.tmp\\"};
  for (const char* indicator : indicators)
    if (path_str.find(indicator) != std::string::npos) return ValueString("temp");
  auto env_prefix = [&](const wchar_t* name) {
    wchar_t buffer[32768]{};
    const DWORD length = GetEnvironmentVariableW(name, buffer, 32768);
    if (!length || length >= 32768) return false;
    const std::string prefix = LowerAscii(U8(std::wstring(buffer, length)));
    return !prefix.empty() && path_str.rfind(prefix, 0) == 0;
  };
  if (env_prefix(L"TEMP") || env_prefix(L"TMP")) return ValueString("temp");
  if (!FileExists(exe_dir / L"interface.json")) return ValueString("missing_interface");
  return ValueNull();
}

inline Obj HandleGetCwd() {
  wchar_t buffer[32768]{};
  const DWORD length = GetCurrentDirectoryW(32768, buffer);
  if (!length || length >= 32768)
    return HostFail("Failed to get current directory: " + WinError(GetLastError()));
  return ValueString(U8(std::wstring(buffer, length)));
}

inline Obj HandleSaveRunHistory(const Obj& args) {
  std::string instance_id;
  if (!ArgString(args, L"instanceId", instance_id, true, 128) || instance_id.empty())
    return Invalid("instanceId 必须是非空字符串。");
  for (char c : instance_id) {
    if (!(isalnum((unsigned char)c) || c == '-' || c == '_'))
      return HostFail("非法的实例 ID: " + instance_id);
  }
  if (!args.HasKey(L"record")) return Invalid("record 必须是 JSON 值。");
  const auto record_value = args.Lookup(L"record");
  const path file = DataDir() / L"history" / (Wide(instance_id) + L".json");
  auto& state = Shared();
  std::lock_guard<std::mutex> lock(state.mutex);
  std::error_code ec;
  std::filesystem::create_directories(file.parent_path(), ec);
  if (ec) return HostFail("创建历史记录目录失败: " + ec.message());
  Arr records;
  if (FileExists(file)) {
    bool read_ok = false;
    const auto text = ReadFileU8String(file, read_ok);
    bool parsed = read_ok && Arr::TryParse(ToH(text), records);
    if (!parsed) {
      const path backup = file.parent_path() / (Wide(instance_id) + L".json.bak");
      MoveFileExW(file.c_str(), backup.c_str(), MOVEFILE_REPLACE_EXISTING);
      records = Arr{};
    }
  }
  bool has_id = false;
  json::IJsonValue record_id{nullptr};
  if (record_value.ValueType() == JsonValueType::Object) {
    const auto obj = record_value.GetObject();
    if (obj.HasKey(L"id")) {
      has_id = true;
      record_id = obj.Lookup(L"id");
    }
  }
  bool replaced = false;
  if (has_id) {
    for (uint32_t i = 0; i < records.Size(); ++i) {
      const auto item = records.GetAt(i);
      if (item.ValueType() != JsonValueType::Object) continue;
      const auto obj = item.GetObject();
      if (obj.HasKey(L"id") && DeepEqual(obj.Lookup(L"id"), record_id)) {
        records.SetAt(i, record_value);
        replaced = true;
        break;
      }
    }
  }
  if (!replaced) records.Append(record_value);
  while (records.Size() > 50) records.RemoveAt(0);
  const std::string text = ToUtf8(records.Stringify());
  const path temp = file.parent_path() / (Wide(instance_id) + L".json.tmp");
  std::string error;
  if (!WriteAllBytes(temp, text, error)) return HostFail("写入历史记录失败: " + error);
  if (!MoveFileExW(temp.c_str(), file.c_str(),
                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    return HostFail("写入历史记录失败: " + WinError(GetLastError()));
  return ValueNull();
}

inline Obj HandleLogToStdout(const Obj& args) {
  std::string message;
  if (!ArgString(args, L"message", message, true)) return Invalid("message 必须是字符串。");
  SYSTEMTIME now{};
  GetLocalTime(&now);
  char stamp[64]{};
  snprintf(stamp, sizeof(stamp), "[%04d-%02d-%02d %02d:%02d:%02d.%03d] ", now.wYear, now.wMonth,
           now.wDay, now.wHour, now.wMinute, now.wSecond, now.wMilliseconds);
  std::string output;
  size_t start = 0;
  while (start <= message.size()) {
    const auto end = message.find('\n', start);
    const std::string line =
        message.substr(start, end == std::string::npos ? std::string::npos : end - start);
    const std::string clean = line.ends_with("\r") ? line.substr(0, line.size() - 1) : line;
    output += stamp + clean + "\n";
    if (end == std::string::npos) break;
    start = end + 1;
  }
  HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
  if (out && out != INVALID_HANDLE_VALUE) {
    DWORD written = 0;
    WriteFile(out, output.data(), static_cast<DWORD>(output.size()), &written, nullptr);
  }
  OutputDebugStringA(output.c_str());
  return ValueNull();
}
