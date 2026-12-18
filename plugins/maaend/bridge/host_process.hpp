// host_runtime.hpp 的进程、窗口、图像与通知辅助实现（由 host_runtime.hpp 在
// maaend::runtime::host 命名空间内包含）。
#pragma once

// ---------------------------------------------------------------------------
// 进程、命令行与窗口
// ---------------------------------------------------------------------------

inline std::wstring QuoteArg(const std::wstring& arg) {
  if (arg.empty()) return L"\"\"";
  bool need_quote = false;
  for (wchar_t c : arg)
    if (c == L' ' || c == L'\t' || c == L'"' || c == L'\n' || c == L'\v') {
      need_quote = true;
      break;
    }
  if (!need_quote) return arg;
  std::wstring out = L"\"";
  size_t backslashes = 0;
  for (wchar_t c : arg) {
    if (c == L'\\') {
      ++backslashes;
    } else if (c == L'"') {
      out.append(backslashes * 2 + 1, L'\\');
      out.push_back(L'"');
      backslashes = 0;
    } else {
      out.append(backslashes, L'\\');
      backslashes = 0;
      out.push_back(c);
    }
  }
  out.append(backslashes * 2, L'\\');
  out.push_back(L'"');
  return out;
}

inline std::wstring JoinCommandLine(const std::wstring& program,
                                    const std::vector<std::wstring>& args) {
  std::wstring line = QuoteArg(program);
  for (const auto& arg : args) {
    line += L" ";
    line += QuoteArg(arg);
  }
  return line;
}

inline bool SplitShellWords(const std::string& text, std::vector<std::wstring>& out,
                            std::string& error) {
  out.clear();
  const std::wstring input = Wide(text);
  std::wstring current;
  bool in_word = false, single = false, doub = false;
  for (size_t i = 0; i < input.size(); ++i) {
    const wchar_t c = input[i];
    if (single) {
      if (c == L'\'') {
        single = false;
      } else {
        current.push_back(c);
      }
      in_word = true;
      continue;
    }
    if (doub) {
      if (c == L'"') {
        doub = false;
      } else if (c == L'\\' && i + 1 < input.size() &&
                 (input[i + 1] == L'"' || input[i + 1] == L'\\')) {
        current.push_back(input[++i]);
      } else {
        current.push_back(c);
      }
      in_word = true;
      continue;
    }
    if (c == L' ' || c == L'\t' || c == L'\n' || c == L'\r') {
      if (in_word) {
        out.push_back(current);
        current.clear();
        in_word = false;
      }
      continue;
    }
    if (c == L'\'') {
      single = true;
      in_word = true;
    } else if (c == L'"') {
      doub = true;
      in_word = true;
    } else if (c == L'\\' && i + 1 < input.size()) {
      current.push_back(input[++i]);
      in_word = true;
    } else {
      current.push_back(c);
      in_word = true;
    }
  }
  if (single || doub) {
    error = "Failed to parse args: unmatched quote";
    return false;
  }
  if (in_word) out.push_back(current);
  return true;
}

struct ChildResult {
  bool started = false;
  DWORD exit_code = 0;
  std::string output;
  std::string error;
};

inline ChildResult RunCapture(const std::wstring& command_line, const path* cwd,
                              bool no_window = true) {
  ChildResult result;
  SECURITY_ATTRIBUTES attributes{};
  attributes.nLength = sizeof(attributes);
  attributes.bInheritHandle = TRUE;
  HANDLE read_pipe = nullptr, write_pipe = nullptr;
  if (!CreatePipe(&read_pipe, &write_pipe, &attributes, 0)) {
    result.error = "创建输出管道失败: " + WinError(GetLastError());
    return result;
  }
  SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
  startup.wShowWindow = SW_HIDE;
  startup.hStdOutput = write_pipe;
  startup.hStdError = write_pipe;
  HANDLE nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, &attributes, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
  startup.hStdInput = nul == INVALID_HANDLE_VALUE ? GetStdHandle(STD_INPUT_HANDLE) : nul;
  PROCESS_INFORMATION child{};
  std::vector<wchar_t> mutable_command(command_line.begin(), command_line.end());
  mutable_command.push_back(L'\0');
  const DWORD flags = no_window ? CREATE_NO_WINDOW : 0;
  const BOOL ok = CreateProcessW(nullptr, mutable_command.data(), nullptr, nullptr, TRUE, flags,
                                 nullptr, cwd ? cwd->c_str() : nullptr, &startup, &child);
  CloseHandle(write_pipe);
  if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
  if (!ok) {
    result.error = WinError(GetLastError());
    CloseHandle(read_pipe);
    return result;
  }
  result.started = true;
  char buffer[4096];
  DWORD read = 0;
  while (ReadFile(read_pipe, buffer, sizeof(buffer), &read, nullptr) && read > 0)
    result.output.append(buffer, read);
  WaitForSingleObject(child.hProcess, INFINITE);
  GetExitCodeProcess(child.hProcess, &result.exit_code);
  CloseHandle(child.hThread);
  CloseHandle(child.hProcess);
  CloseHandle(read_pipe);
  return result;
}

struct SpawnResult {
  bool started = false;
  HANDLE process = nullptr;
  DWORD pid = 0;
  std::string error;
};

inline SpawnResult SpawnProcess(const std::wstring& program, const std::vector<std::wstring>& args,
                                const path* cwd, DWORD flags) {
  SpawnResult result;
  const std::wstring line = JoinCommandLine(program, args);
  std::vector<wchar_t> mutable_line(line.begin(), line.end());
  mutable_line.push_back(L'\0');
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESHOWWINDOW;
  startup.wShowWindow = SW_HIDE;
  SECURITY_ATTRIBUTES attributes{};
  attributes.nLength = sizeof(attributes);
  attributes.bInheritHandle = TRUE;
  HANDLE nul_in = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              &attributes, OPEN_EXISTING, 0, nullptr);
  HANDLE nul_out = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               &attributes, OPEN_EXISTING, 0, nullptr);
  if (nul_in != INVALID_HANDLE_VALUE && nul_out != INVALID_HANDLE_VALUE) {
    startup.dwFlags |= STARTF_USESTDHANDLES;
    startup.hStdInput = nul_in;
    startup.hStdOutput = nul_out;
    startup.hStdError = nul_out;
  }
  PROCESS_INFORMATION child{};
  const BOOL ok = CreateProcessW(nullptr, mutable_line.data(), nullptr, nullptr, TRUE, flags,
                                 nullptr, cwd ? cwd->c_str() : nullptr, &startup, &child);
  if (nul_in != INVALID_HANDLE_VALUE) CloseHandle(nul_in);
  if (nul_out != INVALID_HANDLE_VALUE) CloseHandle(nul_out);
  if (!ok) {
    result.error = WinError(GetLastError());
    return result;
  }
  result.started = true;
  result.process = child.hProcess;
  result.pid = child.dwProcessId;
  CloseHandle(child.hThread);
  return result;
}

inline bool WaitWithStop(HANDLE process, const std::string& instance_id, bool& cancelled) {
  cancelled = false;
  for (;;) {
    const DWORD wait = WaitForSingleObject(process, 100);
    if (wait == WAIT_OBJECT_0) return true;
    if (wait == WAIT_FAILED) return false;
    if (GetPreActionStop(instance_id)) {
      cancelled = true;
      return false;
    }
  }
}

inline std::wstring SystemTool(const wchar_t* name) {
  wchar_t dir[MAX_PATH]{};
  const UINT length = GetSystemDirectoryW(dir, MAX_PATH);
  if (length && length < MAX_PATH && *name) {
    const auto candidate = path(std::wstring(dir, length)) / name;
    if (FileExists(candidate)) return candidate.wstring();
  }
  return name;
}

struct CliFlags {
  bool autostart = false;
  bool skip_startup_tasks = false;
  bool quit_after_run = false;
  bool has_instance = false;
  std::string instance;
};

inline const CliFlags& CommandLineFlags() {
  static const CliFlags flags = [] {
    CliFlags out;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return out;
    auto utf8 = [](const wchar_t* value) { return U8(std::wstring(value ? value : L"")); };
    for (int i = 1; i < argc; ++i) {
      const std::wstring arg = argv[i];
      if (arg == L"--autostart") {
        out.autostart = true;
      } else if (arg == L"--skip-startup-tasks") {
        out.skip_startup_tasks = true;
      } else if (arg == L"-q" || arg == L"--quit-after-run") {
        out.quit_after_run = true;
      } else if (arg == L"-i" || arg == L"--instance") {
        if (i + 1 < argc) {
          out.has_instance = true;
          out.instance = utf8(argv[++i]);
        }
      } else if (arg.rfind(L"--instance=", 0) == 0) {
        out.has_instance = true;
        out.instance = utf8(arg.substr(11).c_str());
      } else if (arg.rfind(L"-i=", 0) == 0) {
        out.has_instance = true;
        out.instance = utf8(arg.substr(3).c_str());
      } else if (arg.rfind(L"-i", 0) == 0 && arg.size() > 2) {
        out.has_instance = true;
        out.instance = utf8(arg.substr(2).c_str());
      }
    }
    LocalFree(argv);
    return out;
  }();
  return flags;
}

inline std::string AutostartTaskName(const InterfaceInfo* provided = nullptr) {
  InterfaceInfo local;
  const InterfaceInfo& info = provided ? *provided : (local = LoadInterfaceInfo());
  if (info.ok && !info.name.empty()) return "MXU-" + info.name;
  return "MXU";
}

inline bool LegacyRegistryAutostart() {
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0,
                    KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
    return false;
  bool found = false;
  for (const wchar_t* name : {L"mxu", L"MXU"}) {
    if (RegQueryValueExW(key, name, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS)
      found = true;
  }
  RegCloseKey(key);
  return found;
}

inline void RemoveLegacyRegistryAutostart() {
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0,
                    KEY_SET_VALUE | KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
    return;
  for (const wchar_t* name : {L"mxu", L"MXU"}) RegDeleteValueW(key, name);
  RegCloseKey(key);
}

inline std::string SchtasksQueryXml(const std::string& task_name, bool& ok) {
  ok = false;
  const std::wstring command = L"\"" + SystemTool(L"schtasks.exe") + L"\" /query /tn " +
                               QuoteArg(Wide(task_name)) + L" /xml";
  const auto result = RunCapture(command, nullptr, true);
  if (!result.started || result.exit_code != 0) return {};
  ok = true;
  return result.output;
}

inline bool XmlTagEquals(const std::string& xml, const std::string& tag,
                         const std::string& expected) {
  const std::string lower = LowerAscii(xml);
  const std::string ltag = LowerAscii(tag), lexp = LowerAscii(expected);
  size_t position = 0;
  while ((position = lower.find("<" + ltag, position)) != std::string::npos) {
    size_t cursor = position + 1 + ltag.size();
    while (cursor < lower.size() && isspace((unsigned char)lower[cursor])) ++cursor;
    if (cursor >= lower.size() || lower[cursor] != '>') {
      position = cursor;
      continue;
    }
    ++cursor;
    const size_t close = lower.find("</" + ltag, cursor);
    if (close == std::string::npos) return false;
    std::string inner = lower.substr(cursor, close - cursor);
    const auto first = inner.find_first_not_of(" \t\r\n");
    const auto last = inner.find_last_not_of(" \t\r\n");
    if (first != std::string::npos)
      inner = inner.substr(first, last - first + 1);
    else
      inner.clear();
    if (inner == lexp) return true;
    position = close + 1;
  }
  return false;
}

inline bool SchtaskXmlEnabled(const std::string& xml) {
  const std::string lower = LowerAscii(xml);
  const size_t start = lower.find("<settings");
  if (start == std::string::npos) return true;
  const size_t open_end = lower.find('>', start);
  if (open_end == std::string::npos) return true;
  const size_t close = lower.find("</settings", open_end);
  if (close == std::string::npos) return true;
  const std::string settings = xml.substr(open_end + 1, close - open_end - 1);
  return !XmlTagEquals(settings, "enabled", "false");
}

inline bool SchtaskNeedsRefresh(const std::string& task_name) {
  bool ok = false;
  const auto xml = SchtasksQueryXml(task_name, ok);
  if (!ok) return false;
  if (!SchtaskXmlEnabled(xml)) return false;
  return !(XmlTagEquals(xml, "LogonType", "InteractiveToken") &&
           XmlTagEquals(xml, "Delay", "PT30S"));
}

inline std::string CreateSchtaskAutostart(const std::string& task_name) {
  const auto exe = ExePath().wstring();
  const std::wstring command =
      L"\"" + SystemTool(L"schtasks.exe") + L"\" /create /tn " + QuoteArg(Wide(task_name)) +
      L" /tr " + QuoteArg(L"\"" + exe + L"\" --autostart") +
      L" /sc onlogon /delay 0000:30 /it /rl highest /f";
  const auto result = RunCapture(command, nullptr, true);
  if (!result.started) return "执行 schtasks 失败: " + result.error;
  if (result.exit_code != 0) return "创建计划任务失败: " + result.output;
  return {};
}

inline void DeleteSchtask(const std::string& task_name) {
  const std::wstring command = L"\"" + SystemTool(L"schtasks.exe") + L"\" /delete /tn " +
                               QuoteArg(Wide(task_name)) + L" /f";
  RunCapture(command, nullptr, true);
}

// ---------------------------------------------------------------------------
// WIC 图像、托盘与主窗口子类化
// ---------------------------------------------------------------------------

struct ComInit {
  bool initialized = false;
  ComInit() {
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    initialized = SUCCEEDED(hr);
  }
  ~ComInit() {
    if (initialized) CoUninitialize();
  }
};

template <typename T>
inline void SafeRelease(T*& pointer) {
  if (pointer) {
    pointer->Release();
    pointer = nullptr;
  }
}

struct PixelImage {
  int width = 0;
  int height = 0;
  std::vector<uint8_t> bgra;
};

inline bool DecodeImageToBgra(const path& file, PixelImage& out, std::string& error) {
  ComInit com;
  IWICImagingFactory* factory = nullptr;
  HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&factory));
  if (FAILED(hr) || !factory) {
    error = "Failed to decode image: WIC factory unavailable";
    return false;
  }
  IWICBitmapDecoder* decoder = nullptr;
  IWICBitmapFrameDecode* frame = nullptr;
  IWICFormatConverter* converter = nullptr;
  bool ok = false;
  hr = factory->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ,
                                          WICDecodeMetadataCacheOnLoad, &decoder);
  if (SUCCEEDED(hr) && decoder) hr = decoder->GetFrame(0, &frame);
  if (SUCCEEDED(hr) && frame) hr = factory->CreateFormatConverter(&converter);
  if (SUCCEEDED(hr) && converter) {
    hr = converter->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                               nullptr, 0.0, WICBitmapPaletteTypeMedianCut);
  }
  if (SUCCEEDED(hr) && converter) {
    UINT width = 0, height = 0;
    if (SUCCEEDED(converter->GetSize(&width, &height)) && width && height && width <= 8192 &&
        height <= 8192) {
      out.width = static_cast<int>(width);
      out.height = static_cast<int>(height);
      out.bgra.resize(static_cast<size_t>(width) * height * 4);
      if (SUCCEEDED(converter->CopyPixels(nullptr, width * 4,
                                          static_cast<UINT>(out.bgra.size()), out.bgra.data())))
        ok = true;
    }
  }
  SafeRelease(converter);
  SafeRelease(frame);
  SafeRelease(decoder);
  SafeRelease(factory);
  if (!ok) error = "Failed to decode image: 无法解析图像文件";
  return ok;
}

inline HICON IconFromFile(const path& file, std::string& error) {
  if (LowerExt(file) == ".ico") {
    HICON icon = static_cast<HICON>(
        LoadImageW(nullptr, file.c_str(), IMAGE_ICON, 0, 0, LR_LOADFROMFILE | LR_DEFAULTSIZE));
    if (icon) return icon;
  }
  PixelImage image;
  if (!DecodeImageToBgra(file, image, error)) return nullptr;
  BITMAPV5HEADER bi{};
  bi.bV5Size = sizeof(bi);
  bi.bV5Width = image.width;
  bi.bV5Height = -image.height;
  bi.bV5Planes = 1;
  bi.bV5BitCount = 32;
  bi.bV5Compression = BI_BITFIELDS;
  bi.bV5RedMask = 0x00FF0000;
  bi.bV5GreenMask = 0x0000FF00;
  bi.bV5BlueMask = 0x000000FF;
  bi.bV5AlphaMask = 0xFF000000;
  HDC dc = GetDC(nullptr);
  void* bits = nullptr;
  HBITMAP color = CreateDIBSection(dc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits,
                                   nullptr, 0);
  ReleaseDC(nullptr, dc);
  if (!color || !bits) {
    if (color) DeleteObject(color);
    error = "Failed to create tray icon bitmap";
    return nullptr;
  }
  std::vector<uint8_t> converted(static_cast<size_t>(image.width) * image.height * 4);
  for (size_t i = 0; i + 3 < image.bgra.size(); i += 4) {
    const uint8_t b = image.bgra[i], g = image.bgra[i + 1], r = image.bgra[i + 2],
                  a = image.bgra[i + 3];
    converted[i] = static_cast<uint8_t>((b * a + 127) / 255);
    converted[i + 1] = static_cast<uint8_t>((g * a + 127) / 255);
    converted[i + 2] = static_cast<uint8_t>((r * a + 127) / 255);
    converted[i + 3] = a;
  }
  memcpy(bits, converted.data(), converted.size());
  HBITMAP mask = CreateBitmap(image.width, image.height, 1, 1, nullptr);
  ICONINFO info{};
  info.fIcon = TRUE;
  info.hbmMask = mask;
  info.hbmColor = color;
  HICON icon = CreateIconIndirect(&info);
  if (mask) DeleteObject(mask);
  DeleteObject(color);
  if (!icon) error = "Failed to create tray icon";
  return icon;
}

inline bool EncodeImageToPngFile(const path& source_file, WICBitmapInterpolationMode interpolation,
                                 UINT max_size, std::string& png_bytes, std::string& error) {
  ComInit com;
  IWICImagingFactory* factory = nullptr;
  HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&factory));
  if (FAILED(hr) || !factory) {
    error = "Failed to decode notification icon: WIC unavailable";
    return false;
  }
  IWICBitmapDecoder* decoder = nullptr;
  IWICBitmapFrameDecode* frame = nullptr;
  IWICBitmapSource* source = nullptr;
  IWICBitmapScaler* scaler = nullptr;
  IWICFormatConverter* converter = nullptr;
  IStream* stream = nullptr;
  IWICBitmapEncoder* encoder = nullptr;
  IWICBitmapFrameEncode* frame_encode = nullptr;
  bool ok = false;
  if (SUCCEEDED(hr))
    hr = factory->CreateDecoderFromFilename(source_file.c_str(), nullptr, GENERIC_READ,
                                            WICDecodeMetadataCacheOnLoad, &decoder);
  if (SUCCEEDED(hr) && decoder) hr = decoder->GetFrame(0, &frame);
  if (SUCCEEDED(hr) && frame) {
    UINT width = 0, height = 0;
    frame->GetSize(&width, &height);
    if (max_size && (width > max_size || height > max_size)) {
      UINT nw = width, nh = height;
      if (width >= height) {
        nw = max_size;
        nh = static_cast<UINT>((uint64_t)height * max_size / width);
      } else {
        nh = max_size;
        nw = static_cast<UINT>((uint64_t)width * max_size / height);
      }
      if (!nw) nw = 1;
      if (!nh) nh = 1;
      hr = factory->CreateBitmapScaler(&scaler);
      if (SUCCEEDED(hr))
        hr = scaler->Initialize(frame, nw, nh, interpolation);
      source = scaler;
    } else {
      frame->AddRef();
      source = frame;
    }
  }
  if (SUCCEEDED(hr) && source) hr = factory->CreateFormatConverter(&converter);
  if (SUCCEEDED(hr) && converter) {
    hr = converter->Initialize(source, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                               nullptr, 0.0, WICBitmapPaletteTypeMedianCut);
  }
  if (SUCCEEDED(hr) && converter) hr = CreateStreamOnHGlobal(nullptr, TRUE, &stream);
  if (SUCCEEDED(hr) && stream)
    hr = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
  if (SUCCEEDED(hr) && encoder) hr = encoder->Initialize(stream, WICBitmapEncoderNoCache);
  if (SUCCEEDED(hr) && encoder) {
    hr = encoder->CreateNewFrame(&frame_encode, nullptr);
    if (SUCCEEDED(hr) && frame_encode) {
      hr = frame_encode->Initialize(nullptr);
      UINT width = 0, height = 0;
      converter->GetSize(&width, &height);
      frame_encode->SetSize(width, height);
      WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
      frame_encode->SetPixelFormat(&format);
      if (SUCCEEDED(hr)) hr = frame_encode->WriteSource(converter, nullptr);
      if (SUCCEEDED(hr)) hr = frame_encode->Commit();
      if (SUCCEEDED(hr)) hr = encoder->Commit();
    }
  }
  if (SUCCEEDED(hr) && stream) {
    HGLOBAL global = nullptr;
    if (SUCCEEDED(GetHGlobalFromStream(stream, &global)) && global) {
      const SIZE_T size = GlobalSize(global);
      if (void* data = GlobalLock(global)) {
        png_bytes.assign(static_cast<const char*>(data), size);
        GlobalUnlock(global);
        ok = true;
      }
    }
  }
  SafeRelease(frame_encode);
  SafeRelease(encoder);
  SafeRelease(stream);
  SafeRelease(converter);
  SafeRelease(scaler);
  SafeRelease(source);
  SafeRelease(frame);
  SafeRelease(decoder);
  SafeRelease(factory);
  if (!ok && error.empty()) error = "Failed to decode notification icon";
  return ok;
}

inline HWND FindTrayWindow() {
  struct Search {
    DWORD pid = GetCurrentProcessId();
    HWND found = nullptr;
  } search;
  EnumWindows(
      [](HWND hwnd, LPARAM lparam) -> BOOL {
        auto* state = reinterpret_cast<Search*>(lparam);
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid != state->pid) return TRUE;
        wchar_t name[128]{};
        GetClassNameW(hwnd, name, 128);
        if (wcscmp(name, L"tray_icon_app") == 0) {
          state->found = hwnd;
          return FALSE;
        }
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&search));
  return search.found;
}

inline bool IsTrayModifyOk(HWND hwnd, UINT flags, HICON icon, const wchar_t* tip) {
  NOTIFYICONDATAW data{};
  data.cbSize = sizeof(data);
  data.hWnd = hwnd;
  data.uID = 1;
  data.uFlags = flags;
  if (icon) data.hIcon = icon;
  if (tip) {
    const size_t length = (std::min)(size_t{127}, wcslen(tip));
    memcpy(data.szTip, tip, length * sizeof(wchar_t));
    data.szTip[length] = L'\0';
  }
  return Shell_NotifyIconW(NIM_MODIFY, &data) != 0;
}

inline LRESULT CALLBACK MainWindowSubclass(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam,
                                           UINT_PTR, DWORD_PTR) {
  if (message == WM_CLOSE && Shared().minimizeToTray.load()) {
    ShowWindow(hwnd, SW_HIDE);
    return 0;
  }
  return DefSubclassProc(hwnd, message, wparam, lparam);
}

inline HWND FindMainWindow() {
  struct Search {
    DWORD pid = GetCurrentProcessId();
    HWND best = nullptr;
    long long area = -1;
  } search;
  EnumWindows(
      [](HWND hwnd, LPARAM lparam) -> BOOL {
        auto* state = reinterpret_cast<Search*>(lparam);
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid != state->pid) return TRUE;
        wchar_t name[128]{};
        GetClassNameW(hwnd, name, 128);
        if (wcscmp(name, L"tray_icon_app") == 0) return TRUE;
        RECT rect{};
        if (!GetWindowRect(hwnd, &rect)) return TRUE;
        const long long area = (long long)(rect.right - rect.left) * (rect.bottom - rect.top);
        if (!state->best || area > state->area) {
          state->area = area;
          state->best = hwnd;
        }
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&search));
  return search.best;
}

inline void EnsureMainWindowSubclass() {
  auto& state = Shared();
  std::lock_guard<std::mutex> lock(state.mutex);
  if (state.subclassInstalled) return;
  state.mainWindow = FindMainWindow();
  if (state.mainWindow) {
    state.subclassInstalled =
        SetWindowSubclass(state.mainWindow, MainWindowSubclass, 0x4D585531, 0) != FALSE;
  }
}

// ---------------------------------------------------------------------------
// 通知身份与图标缓存
// ---------------------------------------------------------------------------

inline path NarrowPath(const std::string& utf8) { return path(Wide(utf8)); }

inline std::string CanonicalPathUtf8(const path& value) {
  const auto normalized = NormalizePath(value);
  HANDLE file = CreateFileW(normalized.c_str(), 0,
                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                            OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (file != INVALID_HANDLE_VALUE) {
    wchar_t buffer[32768]{};
    const DWORD length =
        GetFinalPathNameByHandleW(file, buffer, 32768, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    CloseHandle(file);
    if (length && length < 32768) {
      std::wstring text(buffer, length);
      if (text.rfind(L"\\\\?\\", 0) == 0)
        text.erase(0, 4);
      else if (text.rfind(L"\\\\?\\UNC\\", 0) == 0)
        text = L"\\\\" + text.substr(8);
      return U8(text);
    }
  }
  return U8(normalized);
}

inline std::string NotificationAppId(const path& project_root) {
  const std::string canonical = CanonicalPathUtf8(project_root);
  const std::wstring wide = Wide(canonical);
  std::string bytes;
  bytes.reserve(wide.size() * 2);
  for (wchar_t unit : wide) {
    const uint16_t u = static_cast<uint16_t>(unit);
    bytes.push_back(static_cast<char>(u & 0xFF));
    bytes.push_back(static_cast<char>(u >> 8));
  }
  const std::string digest = Sha256Hex(bytes);
  return "com.misteo.mxu.notifications." + digest.substr(0, 16);
}

inline path FindDefaultNotificationIcon() {
  const auto exe = ExeDir();
  for (const auto& candidate : {exe / L"icons" / L"icon.png", exe / L"locales" / L"MaaEnd-Tiny.png",
                                exe / L"icon.png", exe / L"locales" / L"icon.png"}) {
    if (FileExists(candidate)) return candidate;
  }
  return {};
}

inline bool CacheNotificationIcon(const path& source_file, path& cached, std::string& error) {
  std::string png;
  if (!EncodeImageToPngFile(source_file, WICBitmapInterpolationModeFant, 256, png, error))
    return false;
  const std::string hash = Sha256Hex(png);
  wchar_t local_app_data[32768]{};
  const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", local_app_data, 32768);
  if (!length || length >= 32768) {
    error = "Failed to resolve app cache directory";
    return false;
  }
  const path cache_dir =
      path(std::wstring(local_app_data, length)) / L"com.misteo.mxu" / L"notification-icons";
  std::error_code ec;
  std::filesystem::create_directories(cache_dir, ec);
  if (ec) {
    error = "Failed to create notification icon cache: " + ec.message();
    return false;
  }
  const path target = cache_dir / (hash + ".png");
  std::string existing;
  std::string ignored;
  if (!ReadAllBytes(target, existing, ignored) || existing != png) {
    const path temporary = cache_dir / (hash + ".tmp");
    if (!WriteAllBytes(temporary, png, error)) return false;
    MoveFileExW(temporary.c_str(), target.c_str(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
  }
  cached = target;
  return true;
}

inline path ResolveNotificationIcon(const InterfaceInfo& info, std::string& error) {
  path candidate;
  if (info.ok && !info.icon.empty()) {
    std::string icon = info.icon;
    if (!icon.empty() && icon.front() == '$') {
      const std::string key = icon.substr(1);
      Obj table;
      for (const wchar_t* lang : {L"en_us", L"zh_cn"}) {
        if (TryGetObject(info.translations, lang, table)) break;
      }
      if (!table || !table.HasKey(ToH(key))) {
        for (const auto& entry : info.translations) {
          if (entry.Value().ValueType() == JsonValueType::Object) {
            table = entry.Value().GetObject();
            if (table.HasKey(ToH(key))) break;
          }
        }
      }
      std::wstring resolved;
      if (table && table.HasKey(ToH(key)) && TryGetString(table, ToW(key), resolved))
        icon = ToUtf8(resolved);
      else
        icon.clear();
    }
    const std::string ext = LowerAscii(U8(path(Wide(icon)).extension()));
    if (!icon.empty() && (ext == ".png" || ext == ".ico") &&
        icon.rfind("http://", 0) != 0 && icon.rfind("https://", 0) != 0) {
      const path base = NarrowPath(info.basePath);
      const path joined = NormalizePath(base / Wide(icon));
      if (PathStartsWith(joined, base) && FileExists(joined)) candidate = joined;
    }
  }
  if (candidate.empty()) candidate = FindDefaultNotificationIcon();
  if (candidate.empty()) {
    error = "Failed to decode notification icon: 未找到可用图标资源";
    return {};
  }
  return candidate;
}

inline bool RegisterNotificationApp(const std::string& app_id, const std::string& display_name,
                                    const path& icon, std::string& error) {
  const std::wstring subkey = L"Software\\Classes\\AppUserModelId\\" + Wide(app_id);
  HKEY key = nullptr;
  if (RegCreateKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE,
                      KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
    error = "Failed to register notification application: " + WinError(GetLastError());
    return false;
  }
  auto set_expand = [&](const wchar_t* name, const std::wstring& value) -> bool {
    const DWORD bytes = static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t));
    return RegSetValueExW(key, name, 0, REG_EXPAND_SZ,
                          reinterpret_cast<const BYTE*>(value.c_str()), bytes) == ERROR_SUCCESS;
  };
  bool ok = set_expand(L"DisplayName", Wide(display_name));
  if (ok) ok = set_expand(L"IconUri", icon.wstring());
  RegCloseKey(key);
  if (!ok) error = "Failed to set notification application: " + WinError(GetLastError());
  return ok;
}

inline void EnsureApartmentForCurrentThread() {
  thread_local bool tried = false;
  if (tried) return;
  tried = true;
  try {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
  } catch (...) {
  }
}

inline Obj ShowToastNotification(const std::string& title, const std::string& body) {
  const auto info = LoadInterfaceInfo();
  const path root =
      info.ok && !info.basePath.empty() ? NarrowPath(info.basePath) : ExeDir();
  std::string icon_error;
  const path source_icon = ResolveNotificationIcon(info, icon_error);
  if (source_icon.empty()) return HostFail(icon_error);
  path cached_icon;
  if (!CacheNotificationIcon(source_icon, cached_icon, icon_error)) return HostFail(icon_error);
  const std::string display_name = info.name.empty() ? "mxu" : info.name;
  const std::string app_id = NotificationAppId(root);
  std::string register_error;
  if (!RegisterNotificationApp(app_id, display_name, cached_icon, register_error))
    return HostFail(register_error);
  EnsureApartmentForCurrentThread();
  try {
    namespace wn = winrt::Windows::UI::Notifications;
    const auto notifier = wn::ToastNotificationManager::CreateToastNotifier(ToH(app_id));
    try {
      const auto setting = notifier.Setting();
      if (setting != wn::NotificationSetting::Enabled)
        return HostFail("Windows notifications are disabled");
    } catch (const winrt::hresult_error& error) {
      if (error.code() != HRESULT_FROM_WIN32(ERROR_NOT_FOUND))
        return HostFail("Failed to query Windows notification settings: " +
                        ToUtf8(error.message()));
    }
    winrt::Windows::Data::Xml::Dom::XmlDocument xml;
    xml.LoadXml(
        L"<toast><visual><binding template=\"ToastGeneric\"><text/><text/></binding></visual></toast>");
    const auto nodes = xml.GetElementsByTagName(L"text");
    nodes.Item(0).AppendChild(xml.CreateTextNode(ToH(title)));
    nodes.Item(1).AppendChild(xml.CreateTextNode(ToH(body)));
    const wn::ToastNotification toast(xml);
    notifier.Show(toast);
  } catch (const winrt::hresult_error& error) {
    return HostFail("Failed to show Windows notification: " + ToUtf8(error.message()));
  } catch (...) {
    return HostFail("Failed to show Windows notification");
  }
  return ValueNull();
}
