#pragma once

#include "maaend_bridge_core.h"
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace maaend {

// 只接收启动者指定的解包目录。目录模式不创建网络传输，也不读取用户配置。
class PackageCatalog final : public ITransport {
  std::filesystem::path root_;
  std::size_t remaining_ = 32 * 1024 * 1024;
  std::string response_;

  // MXU 的声明允许 JSONC。只跳过字符串外的两种注释，保留转义与行边界。
  static std::string StripComments(const std::string& input) {
    std::string output;
    bool quoted = false;
    for (size_t i = input.starts_with("\xef\xbb\xbf") ? 3 : 0; i < input.size(); ++i) {
      const char ch = input[i];
      const char next = i + 1 < input.size() ? input[i + 1] : 0;
      if (!quoted && ch == '/' && next == '/') {
        i = input.find_first_of("\r\n", i + 2);
        if (i == std::string::npos) break;
        output.push_back('\n');
      } else if (!quoted && ch == '/' && next == '*') {
        i = input.find("*/", i + 2);
        if (i == std::string::npos) throw std::runtime_error("Incomplete JSONC comment");
        ++i;
        output.push_back(' ');
      } else {
        output.push_back(ch);
        if (quoted && ch == '\\' && next) output.push_back(input[++i]);
        else if (ch == '"') quoted = !quoted;
      }
    }
    return output;
  }

  json::JsonObject Read(const std::wstring& relative) {
    namespace fs = std::filesystem;
    fs::path path(relative);
    if (relative.empty() || relative.find_first_of(L":") != std::wstring::npos ||
        relative.find(L'\0') != std::wstring::npos || path.has_root_path() ||
        path.extension() != ".json") throw std::runtime_error("Expected a relative JSON file");
    fs::path file = root_;
    for (const auto& part : path) {
      if (part == ".." || part == ".") throw std::runtime_error("Invalid catalog path");
      file /= part;
      auto attributes = GetFileAttributesW(file.c_str());
      if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
        throw std::runtime_error("Missing or linked catalog file");
    }
    const auto local = fs::canonical(file).lexically_relative(root_);
    if (local.empty() || *local.begin() == ".." || !fs::is_regular_file(file))
      throw std::runtime_error("Catalog file outside package");
    const auto size = fs::file_size(file);
    if (size > remaining_) throw std::runtime_error("Package catalog is too large");
    remaining_ -= static_cast<std::size_t>(size);
    std::string bytes(static_cast<std::size_t>(size), '\0');
    std::ifstream stream(file, std::ios::binary);
    if (!stream.read(bytes.data(), static_cast<std::streamsize>(bytes.size())))
      throw std::runtime_error("Unable to read package catalog");
    json::JsonObject parsed;
    if (!ParseJsonObject(StripComments(bytes), parsed)) throw std::runtime_error("Invalid catalog JSON");
    return parsed;
  }

 public:
  explicit PackageCatalog(const std::wstring& directory) {
    namespace fs = std::filesystem;
    if (directory.size() < 3 || directory[1] != L':' ||
        !fs::path(directory).is_absolute() ||
        GetDriveTypeW(fs::path(directory).root_path().c_str()) != DRIVE_FIXED)
      throw std::runtime_error("Use an absolute path to a local MaaEnd package");
    root_ = fs::canonical(directory);
    auto iface = Read(L"interface.json");
    if (iface.GetNamedString(L"name", L"") != kExpectedProjectName ||
        iface.GetNamedString(L"version", L"").empty())
      throw std::runtime_error("Expected MaaEnd interface.json");
    json::JsonArray tasks, imports;
    json::JsonObject options, languages, translations;
    TryGetArray(iface, L"task", tasks);
    TryGetObject(iface, L"option", options);
    if (TryGetArray(iface, L"import", imports)) {
      if (imports.Size() > 2048) throw std::runtime_error("Too many imported declarations");
      // 与 MXU merge_imported 一致：任务按顺序追加，选项按键覆盖。
      for (auto&& path : imports) {
        auto part = Read(std::wstring(path.GetString()));
        json::JsonArray extra;
        json::JsonObject opts;
        if (TryGetArray(part, L"task", extra)) for (auto&& task : extra) tasks.Append(task);
        if (TryGetObject(part, L"option", opts)) for (auto&& kv : opts) options.Insert(kv.Key(), kv.Value());
      }
    }
    iface.Insert(L"task", tasks);
    iface.Insert(L"option", options);
    if (TryGetObject(iface, L"languages", languages)) {
      for (auto lang : {L"zh_cn", L"en_us"}) {
        std::wstring file;
        if (TryGetString(languages, lang, file)) translations.Insert(lang, Read(file));
      }
    }
    json::JsonObject root;
    root.Insert(L"interface", iface);
    root.Insert(L"translations", translations);
    response_ = Stringify(root);
  }

  HttpReply Request(const HttpExchange& exchange) override {
    if (exchange.method == "GET" && exchange.path == "/api/interface")
      return {200, response_};
    return {0, {}, true, "offline_catalog"};
  }
};

}  // namespace maaend
