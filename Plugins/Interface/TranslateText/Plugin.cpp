// Replaces Korean words left hard-coded in the exe (window captions, buttons, the macro report window, the play-time
// notice, the character deletion date) with English when the UI draws them (WARP TranslateClient rewrites the same
// CP949 literals in the exe's data). They are used by some twenty functions, so the plugin works at the one place
// they all end up: a TextDrawHooks rewriter on UIWindow::DrawTextAt / DrawRightAlignedText. A table entry is a CP949
// pattern where "%d" matches a run of digits; the replacement's "%d"s take those numbers in order, which covers the
// texts the game formats before drawing ("%d년 %d월 ..." becomes "2026/12/1 ..."). Text without a byte >= 0x80
// cannot hold Korean and is passed on untouched, so ordinary draws cost one scan.
#include "RoPlugin.h"
#include "TextDrawHooksApi.h"

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace {
  constexpr const char* kName = "TranslateText";

  struct Entry {
    const char* find;     // CP949
    const char* replace;  // ASCII
  };

  // WARP Inputs/Translations_EN.yml, byte for byte.
  constexpr Entry kTable[] = {
    {"%d\xB3\xE2 %d\xBF\xF9 %d\xC0\xCF %d\xBD\xC3 %d\xBA\xD0 %d\xC3\xCA", "%d/%d/%d - %d:%d:%d"},
    {"\xB8\xDE\xBD\xC3\xC1\xF6", "Message"},
    {"\xB0\xD4\xC0\xD3 \xBC\xB3\xC1\xA4", "Settings"},
    {"Total : %d \xC4\xB3\xBD\xC3", "Total : %d Cash"},
    {"\xB8\xDE\xBC\xBC\xC1\xF6", "Message"},
    {"%d\xB0\xB3", "%dea"},
    {"\xB4\xDD\xB1\xE2", "Exit"},
    {"\xC4\xAB\xC6\xAE \xC7\xD8\xC1\xA6", "Cart Off"},
    {"\xBF\xB0\xBB\xF6\xC1\xA6\xB0\xC5", "No Color"},
    {"%d \xBD\xC3\xB0\xA3\xC0\xCC \xB0\xE6\xB0\xFA\xC7\xDF\xBD\xC0\xB4\xCF\xB4\xD9.", "%d time has passed now."},
    {"\xB0\xFA\xB5\xB5\xC7\xD1 \xB0\xD4\xC0\xD3\xC0\xCC\xBF\xEB\xC0\xBA \xC1\xA4\xBB\xF3\xC0\xFB\xC0\xCE \xC0\xCF\xBB\xF3\xBB\xFD"
     "\xC8\xB0\xBF\xA1 \xC1\xF6\xC0\xE5\xC0\xBB \xC1\xD9 \xBC\xF6 \xC0\xD6\xBD\xC0\xB4\xCF\xB4\xD9.",
     "Excessive gaming can disrupt your normal daily life routine."},
    {"\xBD\xC5\xB0\xED \xB3\xBB\xBF\xEB\xC0\xBB \xC0\xD4\xB7\xC2\xC7\xCF\xBC\xBC\xBF\xE4.", "Please enter details."},
    {"\xBA\xD2\xB9\xFD \xC7\xC1\xB7\xCE\xB1\xD7\xB7\xA5 \xC0\xC7\xBD\xC9 \xBD\xC5\xB0\xED", "Report Illegal Programs"},
    {"\xB9\xF6\xB1\xD7 \xB9\xD7 \xBD\xC3\xBD\xBA\xC5\xDB \xBE\xC7\xBF\xEB", "Bugs and Exploits"},
    {"\xB1\xE2\xB4\xC9 \xBE\xC7\xBF\xEB \xBD\xC3 \xC1\xA6\xC0\xE7\xB8\xA6 \xB9\xDE\xC0\xBB \xBC\xF6 \xC0\xD6\xBD\xC0\xB4\xCF\xB4\xD9.",
     "You can get punished if you abuse it."},
    // The macro report window's title.
    {"\xC0\xAF\xC0\xFA \xBD\xC5\xB0\xED", "Report"},
  };

  bool IsDigit(char c) {
    return c >= '0' && c <= '9';
  }

  // Matches `pattern` at `text`; on success returns the matched length and the numbers' text in `numbers`.
  std::size_t Match(const char* text, const char* pattern, std::vector<std::string>& numbers) {
    numbers.clear();
    const char* t = text;
    for (const char* p = pattern; *p != '\0';) {
      if (p[0] == '%' && p[1] == 'd') {
        const char* start = t;
        while (IsDigit(*t)) {
          ++t;
        }
        if (t == start) {
          return 0;
        }
        numbers.emplace_back(start, t);
        p += 2;
      } else if (*t == *p) {
        ++t;
        ++p;
      } else {
        return 0;
      }
    }
    return static_cast<std::size_t>(t - text);
  }

  void AppendReplacement(std::string& out, const char* replace, const std::vector<std::string>& numbers) {
    std::size_t next = 0;
    for (const char* r = replace; *r != '\0'; ++r) {
      if (r[0] == '%' && r[1] == 'd') {
        if (next < numbers.size()) {
          out += numbers[next++];
        }
        ++r;
      } else {
        out += *r;
      }
    }
  }

  std::string g_buffer;

  void Rewrite(UIWindow*, bool, int&, int&, const char*& text, void*) {
    const char* scan = text;
    while (*scan != '\0' && static_cast<unsigned char>(*scan) < 0x80) {
      ++scan;
    }
    if (*scan == '\0') {
      return;
    }
    std::vector<std::string> numbers;
    std::string out;
    bool changed = false;
    for (const char* t = text; *t != '\0';) {
      std::size_t length = 0;
      for (const Entry& entry : kTable) {
        length = Match(t, entry.find, numbers);
        if (length != 0) {
          // A "%d" pattern starting mid-number would split it: only match at a number's start.
          if (entry.find[0] == '%' && t != text && IsDigit(t[-1])) {
            length = 0;
            continue;
          }
          AppendReplacement(out, entry.replace, numbers);
          break;
        }
      }
      if (length != 0) {
        t += length;
        changed = true;
      } else {
        // Copy a whole CP949 character (lead byte + trail byte) so a match never starts on a trail byte.
        const bool lead = static_cast<unsigned char>(*t) >= 0x81 && t[1] != '\0';
        out.append(t, lead ? 2 : 1);
        t += lead ? 2 : 1;
      }
    }
    if (changed) {
      g_buffer = std::move(out);
      text = g_buffer.c_str();
    }
  }
}

// The hooks are removed by the host; the text rewriter is removed from TextDrawHooks (a no-op when never added).
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) { TextDrawHooks_RemoveRewriter(&Rewrite, nullptr); }

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  if (!TextDrawHooks_AddRewriter(&Rewrite, nullptr)) {
    host->Log("%s: TextDrawHooks has no free rewriter slot", kName);
    return false;
  }
  host->Log("%s: %u texts translated", kName, static_cast<unsigned>(sizeof(kTable) / sizeof(kTable[0])));
  return true;
}
