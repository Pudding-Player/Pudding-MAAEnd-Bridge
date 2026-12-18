// host_runtime.hpp 的更新与文件迁移实现。
#pragma once

inline std::string NormalizeRelativePath(std::string raw) {
  auto trim = [](std::string& text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    const auto last = text.find_last_not_of(" \t\r\n");
    if (first == std::string::npos)
      text.clear();
    else
      text = text.substr(first, last - first + 1);
  };
  trim(raw);
  for (;;) {
    if (raw.rfind("./", 0) == 0) {
      raw.erase(0, 2);
    } else if (raw.rfind(".\\", 0) == 0) {
      raw.erase(0, 2);
    } else if (!raw.empty() && (raw.front() == '/' || raw.front() == '\\')) {
      raw.erase(0, 1);
    } else {
      break;
    }
  }
  return raw;
}

inline bool MoveToOldFolderInDir(const path& source, const path& old_dir, path* moved_to,
                                 std::string& error) {
  const DWORD attributes = GetFileAttributesW(source.c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES) {
    const DWORD last = GetLastError();
    if (last == ERROR_FILE_NOT_FOUND || last == ERROR_PATH_NOT_FOUND) return true;
    error = "无法读取 [" + U8(source) + "] 的文件信息: " + WinError(last);
    return false;
  }
  std::error_code ec;
  std::filesystem::create_directories(old_dir, ec);
  if (ec) {
    error = "无法创建 old 目录 [" + U8(old_dir) + "]: " + ec.message();
    return false;
  }
  const auto filename = source.filename();
  if (filename.empty()) {
    error = "无法获取文件名: " + U8(source);
    return false;
  }
  path dest = old_dir / filename;
  if (AnyExists(dest)) {
    const std::wstring base = filename.wstring();
    for (int i = 1; i <= 999; ++i) {
      wchar_t suffix[32]{};
      swprintf_s(suffix, L".bak%03d", i);
      dest = old_dir / (base + suffix);
      if (!AnyExists(dest)) break;
    }
  }
  if (!MoveFileExW(source.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING)) {
    error = "无法移动 [" + U8(source) + "] -> [" + U8(dest) + "]: " + WinError(GetLastError());
    return false;
  }
  if (moved_to) *moved_to = dest;
  return true;
}

inline bool MoveToOldFolder(const path& source, std::string& error) {
  return MoveToOldFolderInDir(source, OldDir(), nullptr, error);
}

inline bool MoveToDataOldFolder(const path& source, std::string& error) {
  return MoveToOldFolderInDir(source, DataOldDir(), nullptr, error);
}

inline bool CopyDirRecursive(const path& src, const path& dst, std::string& error);
inline bool CopyFileWithMoveOld(const path& src, const path& dst, std::string& error);

inline bool CopyDirContents(const path& src, const path& dst, const std::set<std::string>& skip,
                            std::string& error) {
  std::error_code ec;
  std::filesystem::create_directories(dst, ec);
  if (ec) {
    error = "无法创建目录 [" + U8(dst) + "]: " + ec.message();
    return false;
  }
  for (const auto& entry : std::filesystem::directory_iterator(src, ec)) {
    if (ec) {
      error = "无法读取目录 [" + U8(src) + "]: " + ec.message();
      return false;
    }
    const std::string name = U8(entry.path().filename().wstring());
    if (skip.contains(name)) continue;
    const path dst_item = dst / entry.path().filename();
    const DWORD attributes = GetFileAttributesW(entry.path().c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
      if (!CopyDirRecursive(entry.path(), dst_item, error)) return false;
    } else {
      if (!CopyFileWithMoveOld(entry.path(), dst_item, error)) return false;
    }
  }
  return true;
}

inline bool CopyDirRecursive(const path& src, const path& dst, std::string& error) {
  std::error_code ec;
  std::filesystem::create_directories(dst, ec);
  if (ec) {
    error = "无法创建目录 [" + U8(dst) + "]: " + ec.message();
    return false;
  }
  for (const auto& entry : std::filesystem::directory_iterator(src, ec)) {
    if (ec) {
      error = "无法读取目录 [" + U8(src) + "]: " + ec.message();
      return false;
    }
    const path dst_item = dst / entry.path().filename();
    const DWORD attributes = GetFileAttributesW(entry.path().c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
      if (!CopyDirRecursive(entry.path(), dst_item, error)) return false;
    } else {
      if (!CopyFileWithMoveOld(entry.path(), dst_item, error)) return false;
    }
  }
  return true;
}

inline bool CopyFileWithMoveOld(const path& src, const path& dst, std::string& error) {
  if (AnyExists(dst)) {
    std::string move_error;
    if (!MoveToOldFolder(dst, move_error)) DeleteFileW(dst.c_str());
  }
  if (!CopyFileW(src.c_str(), dst.c_str(), FALSE)) {
    error = "无法复制文件 [" + U8(src) + "] -> [" + U8(dst) + "]: " + WinError(GetLastError());
    return false;
  }
  return true;
}

inline bool VerifyCopied(const path& src, const path& dst) {
  const DWORD attributes = GetFileAttributesW(src.c_str());
  if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(src, ec)) {
      if (ec) return false;
      if (!VerifyCopied(entry.path(), dst / entry.path().filename())) return false;
    }
    return true;
  }
  return FileExists(dst);
}

inline bool HasDirectoryEntries(const path& dir) {
  std::error_code ec;
  if (!DirExists(dir)) return false;
  auto it = std::filesystem::directory_iterator(dir, ec);
  return !ec && it != std::filesystem::directory_iterator();
}

inline Obj HostErrorDetails(std::string_view code, std::string_view message,
                            const std::string& field, const Val& value) {
  Obj out = MakeError(code, message);
  Obj error = out.GetNamedObject(L"error");
  error.Insert(ToH(field), value);
  return out;
}

inline Obj HandleValidateUpdateTarget(const Obj& args) {
  std::string target_dir;
  if (!ArgString(args, L"targetDir", target_dir, true)) return Invalid("targetDir 必须是字符串。");
  (void)target_dir;
  return ValueNull();
}

inline Obj HandleExtractZip(const Obj& args) {
  std::string zip_path, dest_dir;
  if (!ArgString(args, L"zipPath", zip_path, true)) return Invalid("zipPath 必须是字符串。");
  if (!ArgString(args, L"destDir", dest_dir, true)) return Invalid("destDir 必须是字符串。");
  const std::string lower = LowerAscii(zip_path);
  const bool tar_gz = lower.ends_with(".tar.gz") || lower.ends_with(".tgz");
  const path zip = NarrowPath(zip_path);
  const path dest = NarrowPath(dest_dir);
  if (GetFileAttributesW(zip.c_str()) == INVALID_FILE_ATTRIBUTES)
    return HostErrorDetails("extract_failed",
                            "无法打开 " + std::string(tar_gz ? "tar.gz" : "ZIP") + " 文件 [" +
                                zip_path + "]: 文件不存在",
                            "corrupt", Val::CreateBooleanValue(false));
  std::error_code ec;
  std::filesystem::create_directories(dest, ec);
  if (ec)
    return HostErrorDetails("extract_failed", "无法创建目录 [" + dest_dir + "]: " + ec.message(),
                            "corrupt", Val::CreateBooleanValue(false));
  const std::wstring command = L"\"" + SystemTool(L"tar.exe") + L"\" -xf " + QuoteArg(zip.wstring()) +
                               L" -C " + QuoteArg(dest.wstring());
  const auto result = RunCapture(command, nullptr, true);
  if (!result.started)
    return HostErrorDetails("extract_failed", "执行解压失败: " + result.error, "corrupt",
                            Val::CreateBooleanValue(false));
  if (result.exit_code != 0) {
    const std::string lower_out = LowerAscii(result.output);
    const bool corrupt = lower_out.find("truncated") != std::string::npos ||
                         lower_out.find("corrupt") != std::string::npos ||
                         lower_out.find("checksum") != std::string::npos ||
                         lower_out.find("unexpected end") != std::string::npos ||
                         lower_out.find("invalid") != std::string::npos ||
                         lower_out.find("malformed") != std::string::npos;
    const std::string message =
        (tar_gz ? "解压 tar.gz 失败: " : "无法解析/解压 ZIP 文件: ") +
        (result.output.empty() ? ("tar.exe 退出码 " + std::to_string(result.exit_code))
                               : result.output);
    return HostErrorDetails("extract_failed", message, "corrupt",
                            Val::CreateBooleanValue(corrupt));
  }
  return ValueNull();
}

inline Obj HandleCheckChangesJson(const Obj& args) {
  std::string extract_dir;
  if (!ArgString(args, L"extractDir", extract_dir, true))
    return Invalid("extractDir 必须是字符串。");
  const path file = NarrowPath(extract_dir) / L"changes.json";
  if (!AnyExists(file)) return ValueNull();
  bool read_ok = false;
  const std::string text = ReadFileU8String(file, read_ok);
  if (!read_ok) return HostFail("无法读取 changes.json");
  Obj root;
  if (!ParseJsonObject(text, root)) return HostFail("无法解析 changes.json");
  Obj out;
  for (const wchar_t* key : {L"added", L"deleted", L"modified"}) {
    Arr array;
    Arr values;
    if (root.HasKey(key)) {
      if (!TryGetArray(root, key, array)) return HostFail("无法解析 changes.json");
      for (const auto& item : array) {
        if (item.ValueType() != JsonValueType::String) return HostFail("无法解析 changes.json");
        values.Append(item);
      }
    }
    out.Insert(key, values);
  }
  return Value(out);
}

inline Obj HandleApplyIncrementalUpdate(const Obj& args) {
  std::string extract_dir, target_dir;
  if (!ArgString(args, L"extractDir", extract_dir, true))
    return Invalid("extractDir 必须是字符串。");
  if (!ArgString(args, L"targetDir", target_dir, true))
    return Invalid("targetDir 必须是字符串。");
  Arr deleted;
  if (!TryGetArray(args, L"deletedFiles", deleted))
    return Invalid("deletedFiles 必须是字符串数组。");
  std::vector<std::string> deleted_files;
  for (const auto& value : deleted) {
    if (value.ValueType() != JsonValueType::String)
      return Invalid("deletedFiles 必须是字符串数组。");
    deleted_files.push_back(ToUtf8(value.GetString()));
  }
  const path target = NarrowPath(target_dir);
  for (const auto& raw : deleted_files) {
    const std::string normalized = NormalizeRelativePath(raw);
    const path file = target / Wide(normalized);
    if (!AnyExists(file)) continue;
    std::string move_error;
    if (!MoveToOldFolder(file, move_error)) {
      std::string ignored;
      MoveToOldFolderInDir(file, DataOldDir(), nullptr, ignored);
      RemovePath(file);
    }
  }
  std::string error;
  if (!CopyDirContents(NarrowPath(extract_dir), target, {"changes.json"}, error))
    return HostFail(error);
  return ValueNull();
}

inline Obj HandleApplyFullUpdate(const Obj& args) {
  std::string extract_dir, target_dir;
  if (!ArgString(args, L"extractDir", extract_dir, true))
    return Invalid("extractDir 必须是字符串。");
  if (!ArgString(args, L"targetDir", target_dir, true))
    return Invalid("targetDir 必须是字符串。");
  const path extract = NarrowPath(extract_dir);
  const path target = NarrowPath(target_dir);
  // 更新开始时清空一次 cache/old。
  const path old_dir = OldDir();
  if (AnyExists(old_dir)) {
    if (!RemovePath(old_dir)) ClearDirContents(old_dir);
  }

  struct Moved {
    path original;
    path backup;
  };
  std::vector<Moved> moved;
  std::vector<path> copied;
  auto rollback = [&]() -> bool {
    bool ok = true;
    for (auto it = copied.rbegin(); it != copied.rend(); ++it) {
      if (GetFileAttributesW(it->c_str()) == INVALID_FILE_ATTRIBUTES) continue;
      if (!RemovePath(*it)) ok = false;
    }
    for (auto it = moved.rbegin(); it != moved.rend(); ++it) {
      if (GetFileAttributesW(it->original.c_str()) != INVALID_FILE_ATTRIBUTES) {
        ok = false;
        continue;
      }
      if (!MoveFileExW(it->backup.c_str(), it->original.c_str(), MOVEFILE_REPLACE_EXISTING))
        ok = false;
    }
    return ok;
  };
  auto failure = [&](const std::string& message) {
    const bool rolled = rollback();
    return HostErrorDetails("apply_update_failed", message, "rolledBack",
                            Val::CreateBooleanValue(rolled));
  };

  std::vector<std::wstring> names;
  std::error_code ec;
  if (!DirExists(extract)) return failure("无法读取解压目录: 目录不存在");
  for (const auto& entry : std::filesystem::directory_iterator(extract, ec)) {
    if (ec) return failure("无法读取解压目录: " + ec.message());
    const auto name = entry.path().filename().wstring();
    if (name == L"changes.json") continue;
    names.push_back(name);
  }
  const auto is_interface = [](const std::wstring& name) {
    return LowerAscii(U8(name)).rfind("interface.json", 0) == 0;
  };
  std::stable_sort(names.begin(), names.end(),
                   [&](const std::wstring& a, const std::wstring& b) {
                     return is_interface(a) < is_interface(b);
                   });
  for (const auto& name : names) {
    const path target_item = target / name;
    path backup;
    std::string error;
    bool success = false;
    for (int attempt = 0; attempt < 5; ++attempt) {
      error.clear();
      if (MoveToOldFolderInDir(target_item, old_dir, &backup, error)) {
        success = true;
        break;
      }
      Sleep(200 << attempt);
    }
    if (!success) return failure(error);
    if (AnyExists(backup)) moved.push_back({target_item, backup});
  }
  for (const auto& name : names) {
    const path src_item = extract / name;
    const path dst_item = target / name;
    copied.push_back(dst_item);
    std::string error;
    const DWORD attributes = GetFileAttributesW(src_item.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
      if (!CopyDirRecursive(src_item, dst_item, error)) return failure(error);
    } else {
      if (!CopyFileW(src_item.c_str(), dst_item.c_str(), FALSE)) {
        return failure("无法复制文件 [" + U8(src_item) + "] -> [" + U8(dst_item) + "]: " +
                       WinError(GetLastError()));
      }
    }
  }
  Sleep(1000);
  for (const auto& name : names) {
    if (!VerifyCopied(extract / name, target / name))
      return failure("新文件 [" + U8(target / name) + "] 在复制后丢失，可能被安全软件删除或隔离");
  }
  return ValueNull();
}

inline Obj HandleCleanupExtractDir(const Obj& args) {
  std::string extract_dir;
  if (!ArgString(args, L"extractDir", extract_dir, true))
    return Invalid("extractDir 必须是字符串。");
  const path dir = NarrowPath(extract_dir);
  if (AnyExists(dir) && !RemovePath(dir)) return HostFail("无法清理目录 [" + extract_dir + "]");
  return ValueNull();
}

inline Obj HandleFallbackUpdate(const Obj& args) {
  std::string extract_dir, target_dir, new_version;
  if (!ArgString(args, L"extractDir", extract_dir, true))
    return Invalid("extractDir 必须是字符串。");
  if (!ArgString(args, L"targetDir", target_dir, true))
    return Invalid("targetDir 必须是字符串。");
  if (!ArgString(args, L"newVersion", new_version, true))
    return Invalid("newVersion 必须是字符串。");
  const path extract = NarrowPath(extract_dir);
  const path target = NarrowPath(target_dir);
  if (!HasDirectoryEntries(extract))
    return HostFail("解压目录不存在或为空，跳过兜底更新: " + extract_dir);
  std::string trimmed = new_version;
  while (!trimmed.empty() && trimmed.front() == 'v') trimmed.erase(trimmed.begin());
  const std::wstring base_name = L"v" + Wide(trimmed);
  path fallback = target / base_name;
  for (int suffix = 1; AnyExists(fallback); ++suffix)
    fallback = target / (base_name + L"-" + std::to_wstring(suffix));
  const path fallback_abs = fallback.is_absolute() ? fallback : std::filesystem::absolute(fallback);
  std::error_code ec;
  std::filesystem::create_directories(fallback, ec);
  if (ec) return HostFail("无法创建兜底目录: " + ec.message());
  std::string error;
  if (!CopyDirContents(extract, fallback, {"changes.json"}, error)) {
    RemovePath(fallback);
    return HostFail(error);
  }
  const path config_src = target / L"config";
  if (AnyExists(config_src)) {
    std::string ignored;
    CopyDirRecursive(config_src, fallback / L"config", ignored);
  }
  return ValueString(U8(fallback_abs));
}

inline Obj HandleMoveUpdatePackageToOld(const Obj& args) {
  std::string file_path;
  if (!ArgString(args, L"filePath", file_path, true))
    return Invalid("filePath 必须是字符串。");
  std::string error;
  if (!MoveToOldFolderInDir(NarrowPath(file_path), DataOldDir(), nullptr, error))
    return HostFail(error);
  return ValueNull();
}

inline Obj HandleCleanupUpdateArtifacts(const Obj& args) {
  std::string target_dir, cache_dir;
  if (!ArgString(args, L"targetDir", target_dir, true))
    return Invalid("targetDir 必须是字符串。");
  if (!ArgString(args, L"cacheDir", cache_dir, true))
    return Invalid("cacheDir 必须是字符串。");
  const path changes = NarrowPath(target_dir) / L"changes.json";
  if (AnyExists(changes)) DeleteFileW(changes.c_str());
  const path cache = NarrowPath(cache_dir);
  if (DirExists(cache)) {
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(cache, ec)) {
      if (ec) break;
      if (!entry.is_regular_file(ec)) continue;
      const std::string name = U8(entry.path().filename().wstring());
      if (name.ends_with(".downloading")) DeleteFileW(entry.path().c_str());
    }
  }
  return ValueNull();
}

inline Obj HandleCurrentExeExists() { return ValueBool(FileExists(ExePath())); }
