// The anti-macro windows as documents: captcha registration (WID_CAPTCHAREGISTERWND), the captcha test
// (WID_MACRODETECTORWND), the macro reporter (WID_MACROREPORTERWND), its user tooltip (WID_MACROUSERINFOWND) and the
// blacklist code check (WID_MACROBLACKLISTCHECKWND).
// Only the captcha pictures come from the game's drawing (NativeArea over the window's own image control); every other
// value and action is the window's: its edit boxes and their commands (ID_SEND, ID_OK), its combo box selection
// (UM_COMBOBOX_SELECTED), its radio buttons (UM_COMMAND ID_RADIOBTN with the mode), its row commands (ID_DELETE,
// UM_TEXT_LBTN_UP) and its keypad (ID_STORE_PASSWORD_NUMn, which reshuffles the game's keys as before).
#include "Controls.h"

#include "Client/Session/Session.h"
#include "Contents/Tables/MessageTable.h"
#include "Resource/MSGSTRINGID.h"
#include "UI/Buttons/UIBitmapButton.h"
#include "UI/Buttons/UICheckBox.h"
#include "UI/Buttons/UIRadioBtn.h"
#include "UI/Buttons/UIStaticBitmap.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/Buttons/UITextButton.h"
#include "UI/Lists/UIComboBoxDefWnd.h"
#include "UI/Lists/UIComboBoxEx.h"
#include "UI/Macro/UICaptchaPreviewWnd.h"
#include "UI/Macro/UICaptchaRegisterWnd.h"
#include "UI/Macro/UIMacroBlackListCheckWnd.h"
#include "UI/Macro/UIMacroDetectorWnd.h"
#include "UI/Macro/UIMacroUserInfoWnd.h"
#include "UI/Text/UIStaticText.h"
#include "UI/Buttons/UIBmpRadioBtn.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/WindowId.h"
#include "Utility/Text/FormatString.h"

#include <windows.h>

namespace {
  using namespace cui;
  using std::to_string;

  std::string Msg(int id) { return ToUtf8(LookupMessage(id)); }

  // A registered captcha shown to the GM (WID_CAPTCHAPREVIEWWND): the picture is the window's own image control.
  class CaptchaPreview final : public ControlsWindow {
  public:
    CaptchaPreview() : ControlsWindow(WID_CAPTCHAPREVIEWWND, "captchapreview", "Captcha preview", 240, Command(ID_CLOSE)) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      return static_cast<std::uint64_t>(static_cast<UICaptchaPreviewWnd&>(w).m_imageReceived);
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& p = static_cast<UICaptchaPreviewWnd&>(w);
      if (!p.m_image || p.m_imageReceived < p.m_imageSize) {
        c.Label("Receiving the picture…");
      } else {
        const auto& g = p.m_image->geometry;
        c.NativeArea(w, g.x, g.y, g.width, g.height);
      }
      c.Button("Close", Command(ID_CLOSE));
    }
  };

  class CaptchaRegister final : public ControlsWindow {
  public:
    CaptchaRegister() : ControlsWindow(WID_CAPTCHAREGISTERWND, "captcharegister", "Register captcha", 300, Command(ID_CLOSE)) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& r = static_cast<UICaptchaRegisterWnd&>(w);
      Hash h;
      h.Add(r.m_selectedFile);
      h.Add(static_cast<std::uint64_t>(r.m_decompressedSize));
      h.Add(r.registerButton ? static_cast<std::uint64_t>(r.registerButton->m_disabled) : 2);
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& r = static_cast<UICaptchaRegisterWnd&>(w);
      if (r.m_pathText) c.Label(ToUtf8(r.m_pathText->tooltip.c_str()));
      if (UIComboBoxDefWnd* combo = r.m_fileComboBox) {
        c.BeginList();
        for (const auto& [index, line] : combo->list->lines) {
          c.Row(ToUtf8(line.text.c_str()), line.text == r.m_selectedFile, [index = index](UIWindow& target) {
            auto& live = static_cast<UICaptchaRegisterWnd&>(target);
            if (!live.m_fileComboBox) return;
            live.m_fileComboBox->Select(index);
            live.SendMsg(live.m_fileComboBox, UM_COMBOBOX_SELECTED, 0, 0, 0, 0);
          });
        }
        c.EndList();
      }
      if (r.m_captchaBitmap && !r.m_selectedFile.empty()) {
        const auto& g = r.m_captchaBitmap->geometry;
        c.NativeArea(w, g.x, g.y, g.width, g.height);
      }
      c.Field("answer", "Answer", r.m_editCtrl ? ToUtf8(r.m_editCtrl->Text()) : "", 16, FieldType::Text, Submit());
      const bool disabled = r.registerButton && r.registerButton->m_disabled;
      c.Button("Register", Submit(), !disabled);
    }

  private:
    Action Submit() const {
      return [this](UIWindow& w) {
        auto& r = static_cast<UICaptchaRegisterWnd&>(w);
        if (!r.m_editCtrl) return;
        r.m_editCtrl->SetText(FromUtf8(Value("answer")).c_str());
        r.SendMsg(nullptr, UM_COMMAND, ID_SEND, 0, 0, 0);
      };
    }
  };

  class MacroDetector final : public ControlsWindow {
  public:
    MacroDetector() : ControlsWindow(WID_MACRODETECTORWND, "macrodetector", "Anti-macro check", 340) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& d = static_cast<UIMacroDetectorWnd&>(w);
      Hash h;
      h.Add(d.message);
      h.Add(d.remainingAttempts);
      h.Add(static_cast<std::uint64_t>(d.m_imageReceived));
      // The countdown, once a second.
      h.Add(static_cast<std::uint64_t>((d.messageDuration + d.startTick - timeGetTime()) / 1000));
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& d = static_cast<UIMacroDetectorWnd&>(w);
      c.Label(Msg(MSI_MACRO_DETECTOR_NOTICE1));
      c.Label(Msg(MSI_MACRO_DETECTOR_NOTICE2));
      c.Label(Msg(MSI_MACRO_DETECTOR_NOTICE3));
      if (!d.message.empty()) c.Rich("<b>" + Rml::StringUtilities::EncodeRml(ToUtf8(d.message.c_str())) + "</b>");
      const std::uint32_t remaining = d.messageDuration + d.startTick - timeGetTime();
      if (remaining != 0 && remaining <= d.totalDuration) {
        c.Progress(ToUtf8(FormatOwnedString(LookupMessage(MSI_MACRO_DETECTOR_REMAIN_COUNT), d.remainingAttempts).c_str()),
                   static_cast<int>(remaining / 1000), static_cast<int>(d.totalDuration / 1000));
      }
      if (d.m_image) {
        const auto& g = d.m_image->geometry;
        c.NativeArea(w, g.x, g.y, g.width, g.height);
      }
      c.Field("answer", "Answer", d.m_editCtrl ? ToUtf8(d.m_editCtrl->Text()) : "", 16, FieldType::Text, Submit());
      c.Button("Send", Submit());
    }

  private:
    Action Submit() const {
      return [this](UIWindow& w) {
        auto& d = static_cast<UIMacroDetectorWnd&>(w);
        if (!d.m_editCtrl) return;
        d.m_editCtrl->SetText(FromUtf8(Value("answer")).c_str());
        d.SendMsg(nullptr, UM_COMMAND, ID_SEND, 0, 0, 0);
      };
    }
  };

  class MacroReporter final : public ControlsWindow {
  public:
    MacroReporter() : ControlsWindow(WID_MACROREPORTERWND, "macroreporter", "Report macro user", 320, Command(ID_CLOSE)) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& r = static_cast<UIMacroReporterWnd&>(w);
      Hash h;
      h.Add(static_cast<std::uint64_t>(r.m_mode));
      h.Add(r.activeOnly);
      h.Add(static_cast<std::uint64_t>(r.radius));
      for (const auto& e : r.m_entries) {
        h.Add(e.id);
        h.Add(e.name);
      }
      for (const auto& name : r.m_names) h.Add(name);
      h.Add(r.m_target);
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& r = static_cast<UIMacroReporterWnd&>(w);
      static const int kModes[4] = {MSI_MACRO_REPORTER_SELECT_MODE_CHAR, MSI_MACRO_REPORTER_SELECT_MODE_CELL,
                                    MSI_MACRO_REPORTER_SELECT_MODE_MAP, MSI_MACRO_REPORTER_SELECT_MODE_QUIZ};
      c.BeginRow();
      for (int mode = 0; mode < 4; ++mode) {
        // The radio button's own click: UM_COMMAND ID_RADIOBTN from it, with its mode.
        c.Tab(Msg(kModes[mode]), r.m_mode == mode, [mode](UIWindow& target) {
          auto& live = static_cast<UIMacroReporterWnd&>(target);
          if (live.m_tabs[mode]) live.SendMsg(live.m_tabs[mode], UM_COMMAND, ID_RADIOBTN, mode, 0, 0);
        });
      }
      c.EndRow();
      if (r.activeCheckBox) {
        c.Check("Pick on the map", r.activeOnly, [](UIWindow& target) {
          auto& live = static_cast<UIMacroReporterWnd&>(target);
          if (live.activeCheckBox) live.activeCheckBox->SetChecked(CHECKBOX_CHECKED - static_cast<int>(live.activeCheckBox->geometry.state));
        });
      }
      if (r.m_mode == MACRO_REPORT_MODE_MAP || r.m_mode == MACRO_REPORT_MODE_QUIZ) {
        // Map names or the quiz target: the window's own fields, committed like their Enter (UM_DEFPUSH from them).
        const int count = r.m_mode == MACRO_REPORT_MODE_QUIZ ? 1 : r.m_visibleRows;
        for (int row = 0; row < count && row < 10; ++row) {
          const std::string initial = r.m_mode == MACRO_REPORT_MODE_QUIZ ? r.m_target : r.m_names[row];
          c.Field("field" + to_string(row), row == 0 ? Msg(MSI_MACRO_REPORTER_TOOLTIP_MAP_QUIZ_INPUT) : "", ToUtf8(initial.c_str()), 16,
                  FieldType::Text, Commit(row));
        }
      } else {
        c.BeginList();
        for (const MacroReporterEntry& e : r.m_entries) {
          const unsigned id = e.id;
          c.Row(ToUtf8(e.name.c_str()), false, [id](UIWindow& target) { Row(target, id, false); }, {});
          c.Button("Remove", [id](UIWindow& target) { Row(target, id, true); });
        }
        c.EndList();
        if (r.m_entries.empty()) c.Label("Pick players on the map to add them.");
      }
      c.Button("Report", Command(ID_SEND));
    }

  private:
    Action Commit(int row) const {
      return [this, row](UIWindow& w) {
        auto& r = static_cast<UIMacroReporterWnd&>(w);
        if (UIEditCtrl* field = r.m_fields[row]) {
          field->SetText(FromUtf8(Value("field" + to_string(row))).c_str());
          r.SendMsg(field, UM_DEFPUSH, 0, 0, 0, 0);
        }
      };
    }

    // The row's buttons: the name opens the user tooltip (UM_TEXT_LBTN_UP from the text button), the bitmap removes it
    // (ID_DELETE from the bitmap button).
    static void Row(UIWindow& target, unsigned id, bool remove) {
      auto& r = static_cast<UIMacroReporterWnd&>(target);
      for (unsigned index = 0; index < r.m_entries.size() && index < r.m_rows.size(); ++index) {
        if (r.m_entries[index].id != id) continue;
        auto& row = r.m_rows[index];
        if (remove) r.SendMsg(row.first, UM_COMMAND, ID_DELETE, id, 0, 0);
        else r.SendMsg(row.second, UM_TEXT_LBTN_UP, id, 0, 0, 0);
        return;
      }
    }
  };

  class MacroUserInfo final : public ControlsWindow {
  public:
    MacroUserInfo() : ControlsWindow(WID_MACROUSERINFOWND, "macrouserinfo", "", 220) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& i = static_cast<UIMacroUserInfoWnd&>(w);
      Hash h;
      h.Add(i.m_name);
      h.Add(i.m_message);
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& i = static_cast<UIMacroUserInfoWnd&>(w);
      c.Rich("<b>" + Rml::StringUtilities::EncodeRml(ToUtf8(i.m_name.c_str())) + "</b>");
      c.Label(ToUtf8(i.m_message.c_str()));
      c.Button("Close", Command(ID_CLOSE));
    }
  };

  class MacroBlacklist final : public ControlsWindow {
  public:
    MacroBlacklist() : ControlsWindow(WID_MACROBLACKLISTCHECKWND, "macroblacklist", "Anti-macro check", 380) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& b = static_cast<UIMacroBlackListCheckWnd&>(w);
      Hash h;
      h.Add(std::string(b.code));
      h.Add(static_cast<std::uint64_t>(b.inputLength));
      h.Add(b.resultState);
      for (char d : b.digits) h.Add(static_cast<std::uint64_t>(d));
      h.Add(static_cast<std::uint64_t>((b.startTick + b.duration - timeGetTime()) / 1000));
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& b = static_cast<UIMacroBlackListCheckWnd&>(w);
      c.Label(ToUtf8(FormatOwnedString(LookupMessage(MSI_MACRO_BLACKLIST_USER_CHCEK_NOTICE1)).c_str()));
      c.Rich("<b style='font-size: 20dp;'>" + Rml::StringUtilities::EncodeRml(std::string(b.code)) + "</b>");
      c.Label(ToUtf8(FormatOwnedString(LookupMessage(MSI_MACRO_BLACKLIST_USER_CHCEK_ANSWER_INPUT), b.resultState).c_str()) + "  " +
              std::string(static_cast<std::size_t>(b.inputLength), '*'));
      const unsigned remaining = (b.startTick + static_cast<unsigned>(b.duration) - timeGetTime()) / 1000u;
      c.Label(to_string(remaining / 60) + ":" + (remaining % 60 < 10 ? "0" : "") + to_string(remaining % 60));
      // The keypad in the game's shuffled order (digits[] is the key at each position).
      for (int row = 0; row < 4; ++row) {
        c.BeginRow();
        for (int col = 0; col < 3; ++col) {
          const int position = row * 3 + col;
          if (position < 10) {
            const int digit = b.digits[position];
            c.Button(to_string(digit), Command(ID_STORE_PASSWORD_NUM0 + digit));
          } else if (position == 10) {
            c.Button("Reset", Command(ID_STORE_PASSWORD_NUM_RESET));
          }
        }
        c.EndRow();
      }
      c.Label(ToUtf8(FormatOwnedString(LookupMessage(MSI_MACRO_BLACKLIST_USER_CHCEK_NOTICE2), b.resultState).c_str()));
      c.Button("OK", Command(ID_OK), b.inputLength >= 4 && b.inputLength <= 8);
    }
  };
}

namespace cui {
  std::unique_ptr<Window> MakeCaptchaRegister() { return std::make_unique<CaptchaRegister>(); }
  std::unique_ptr<Window> MakeCaptchaPreview() { return std::make_unique<CaptchaPreview>(); }
  std::unique_ptr<Window> MakeMacroDetector() { return std::make_unique<MacroDetector>(); }
  std::unique_ptr<Window> MakeMacroReporter() { return std::make_unique<MacroReporter>(); }
  std::unique_ptr<Window> MakeMacroUserInfo() { return std::make_unique<MacroUserInfo>(); }
  std::unique_ptr<Window> MakeMacroBlacklist() { return std::make_unique<MacroBlacklist>(); }
}
