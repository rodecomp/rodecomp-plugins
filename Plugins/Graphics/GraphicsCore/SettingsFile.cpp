// The installed manifests use one [settings.<Key>] table per setting. Edit only changed values, keeping
// other settings (including ones the owner did not register), comments and line endings intact.
#include "Settings.h"

#include "RoPlugin.h"

#include <windows.h>

#include <charconv>
#include <cstring>
#include <cmath>
#include <cstdio>
#include <format>
#include <string>
#include <string_view>

namespace enhanced {
  float g_savedSettings[kMaxSettings];

  namespace {
    // RegisterSettings appends a plugin's settings in one contiguous block, all with the same owner pointer.
    int OwnerEnd(int first) {
      int end = first + 1;
      while (end < kSettingCount && g_settingPlugins[end] == g_settingPlugins[first]) ++end;
      return end;
    }

    std::wstring FilePath(const char* plugin) {
      HMODULE module = nullptr;
      wchar_t path[MAX_PATH];
      if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              reinterpret_cast<const wchar_t*>(g_savedSettings), &module)) return {};
      const DWORD length = GetModuleFileNameW(module, path, MAX_PATH);
      if (!length || length >= MAX_PATH) return {};
      wchar_t* name = std::wcsrchr(path, L'\\') + 1;
      if (!MultiByteToWideChar(CP_UTF8, 0, plugin, -1, name, static_cast<int>(path + MAX_PATH - name))) return {};
      return std::wstring(path) + L".toml";
    }

    bool ReadFileText(const std::wstring& path, std::string& text) {
      std::FILE* file = _wfopen(path.c_str(), L"rb");
      if (!file) return false;
      char buffer[4096];
      for (std::size_t read; (read = std::fread(buffer, 1, sizeof(buffer), file)) > 0;) text.append(buffer, read);
      const bool ok = !std::ferror(file);
      std::fclose(file);
      return ok;
    }

    bool ReplaceFileText(const std::wstring& path, const std::string& text) {
      const std::wstring temporary = path + L".tmp";
      std::FILE* file = _wfopen(temporary.c_str(), L"wb");
      if (!file) return false;
      const bool written = std::fwrite(text.data(), 1, text.size(), file) == text.size();
      if (std::fclose(file) != 0 || !written || !MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(temporary.c_str());
        return false;
      }
      return true;
    }

    std::string_view Trim(std::string_view text) {
      const auto begin = text.find_first_not_of(" \t\r");
      if (begin == text.npos) return {};
      return text.substr(begin, text.find_last_not_of(" \t\r") - begin + 1);
    }

    bool ParseDefault(const SettingInfo& info, std::string_view text, float& value) {
      if (info.kind == Kind::Amount) {
        const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
        return result.ec == std::errc{} && result.ptr == text.data() + text.size() && std::isfinite(value);
      }
      if (info.kind == Kind::Toggle) {
        if (text != "true" && text != "false") return false;
        value = text == "true" ? 1.0f : 0.0f;
        return true;
      }
      if (text.size() < 2 || (text.front() != '"' && text.front() != '\'') || text.back() != text.front()) return false;
      text = text.substr(1, text.size() - 2);
      for (int i = 0; i < info.count; ++i) {
        if (text == info.names[i]) {
          value = static_cast<float>(i);
          return true;
        }
      }
      return false;
    }

    std::string Formatted(int index) {
      const SettingInfo& info = kSettingInfo[index];
      const float value = PersistentSetting(index);
      if (info.kind == Kind::Toggle) return value != 0.0f ? "true" : "false";
      if (info.kind == Kind::Choice) return std::format("\"{}\"", info.names[static_cast<int>(value)]);
      std::string text = std::format("{:.7g}", value);
      if (text.find_first_of(".e") == text.npos) text += ".0";
      return text;
    }

    // Keep views into the original file in file order, not registration order. A value may precede its default.
    struct Table {
      int index;
      std::string_view original;
      std::string_view value;
    };

    struct Manifest {
      std::wstring path;
      std::string text;
      Table tables[kMaxSettings];
      int count = 0;

      bool Read(int first, int end) {
        path = FilePath(g_settingPlugins[first]);
        if (path.empty() || !ReadFileText(path, text)) return false;
        Table* table = nullptr;
        bool seen[kMaxSettings] = {};
        std::string_view rest = text;
        while (!rest.empty()) {
          const auto newline = rest.find('\n');
          std::string_view line = Trim(rest.substr(0, newline));
          rest.remove_prefix(newline == rest.npos ? rest.size() : newline + 1);
          if (line.starts_with('[')) {
            table = nullptr;
            constexpr std::string_view prefix = "[settings.";
            if (!line.starts_with(prefix)) continue;
            const auto close = line.find(']');
            if (close == line.npos) return false;
            const auto key = line.substr(prefix.size(), close - prefix.size());
            for (int i = first; i < end; ++i) {
              if (key != kSettingInfo[i].key) continue;
              if (seen[i]) return false;
              seen[i] = true;
              table = &tables[count++];
              table->index = i;
              break;
            }
          } else if (table) {
            const auto equals = line.find('=');
            if (equals == line.npos) continue;
            const auto key = Trim(line.substr(0, equals));
            if (key != "default" && key != "value") continue;
            auto& field = key == "default" ? table->original : table->value;
            if (!field.empty()) return false;
            line.remove_prefix(equals + 1);
            field = Trim(line.substr(0, line.find('#')));
            if (field.empty()) return false;
          }
        }
        return count == end - first;
      }

      bool Save() const {
        std::string output;
        output.reserve(text.size());
        std::size_t copied = 0;
        for (int i = 0; i < count; ++i) {
          const Table& table = tables[i];
          if (PersistentSetting(table.index) == g_savedSettings[table.index]) continue;
          if (table.original.empty()) return false;
          if (!table.value.empty()) {
            const std::size_t start = table.value.data() - text.data();
            output.append(text, copied, start - copied);
            copied = start + table.value.size();
          } else {
            // Insert immediately after the default, before any nested choices table.
            std::size_t start = text.find('\n', table.original.data() - text.data());
            if (start == text.npos) start = text.size();
            if (text[start - 1] == '\r') --start;
            output.append(text, copied, start - copied);
            output += text[start] == '\r' ? "\r\nvalue = " : "\nvalue = ";
            copied = start;
          }
          output += Formatted(table.index);
        }
        output.append(text, copied);
        return ReplaceFileText(path, output);
      }
    };
  }

  bool DefaultSettings() {
    // Do not call any provider until all the manifests and all their defaults have been read successfully.
    float defaults[kMaxSettings];
    for (int first = 0, end; first < kSettingCount; first = end) {
      end = OwnerEnd(first);
      Manifest manifest;
      if (!manifest.Read(first, end)) {
        g_host->Log("%s: could not read defaults from plugins\\%s.toml", kName, g_settingPlugins[first]);
        return false;
      }
      for (int i = 0; i < manifest.count; ++i) {
        const Table& table = manifest.tables[i];
        const SettingInfo& info = kSettingInfo[table.index];
        if (table.original.empty() || !ParseDefault(info, table.original, defaults[table.index])) {
          g_host->Log("%s: invalid default for %s in plugins\\%s.toml", kName, info.key, g_settingPlugins[first]);
          return false;
        }
      }
    }
    for (int i = 0; i < kSettingCount; ++i) SetSetting(i, defaults[i]);
    return true;
  }

  bool SaveSettings(const char* plugin) {
    bool saved = true;
    for (int first = 0, end; first < kSettingCount; first = end) {
      end = OwnerEnd(first);
      if (plugin && std::strcmp(g_settingPlugins[first], plugin) != 0) continue;
      int dirty = first;
      while (dirty < end && PersistentSetting(dirty) == g_savedSettings[dirty]) ++dirty;
      if (dirty == end) continue;
      Manifest manifest;
      if (!manifest.Read(first, end) || !manifest.Save()) {
        g_host->Log("%s: could not save changes to plugins\\%s.toml", kName, g_settingPlugins[first]);
        saved = false;
        continue;
      }
      for (int i = dirty; i < end; ++i) g_savedSettings[i] = PersistentSetting(i);
    }
    return saved;
  }
}
