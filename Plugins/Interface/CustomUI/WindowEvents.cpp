// Attendance (WID_CHECKATTENDANCEWND), reputation (WID_REPUTEWND), the PC-cafe mileage badge (WID_MILEAGEWND) and the
// hotkey guide (WID_HOTKEYGUIDEWND) as documents.
// Attendance: the rewards g_checkAttendanceMgr->GetReward lists for each day, the days checked, the period; checking
// today is the window's own ID_OK (UICheckAttendanceWnd::SendMsg 403: sends the request only while it is due).
// Reputation: UIReputeWnd's list (m_reputes, filtered by group or search through its own handlers), its pages.
// Mileage: the points and the time to the next one (UIMileageWnd::Paint); a click is the window's own OnLBtnUp
// (opens the PC-cafe NPC, refused on tournament maps).
// Hotkey guide: the actions and their keys as UIHotkeyGuideWnd lists them, and its "hotkey settings" command.
#include "Controls.h"

#include "Client/Session/Session.h"
#include "Contents/Events/CheckAttendanceMgr.h"
#include "Contents/Items/ItemInfo.h"
#include "Contents/Repute/ReputeMgr.h"
#include "Contents/Tables/MessageTable.h"
#include "Resource/MSGSTRINGID.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/Events/UICheckAttendanceWnd.h"
#include "UI/GameSettings/UIHotkeyGuideWnd.h"
#include "UI/CashShop/UIMileageWnd.h"
#include "UI/Lists/UIComboBoxDefWnd.h"
#include "UI/Lists/UIListBox.h"
#include "UI/Repute/UIReputeWnd.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"
#include "Utility/Singleton.h"
#include "Utility/Text/FormatString.h"

// Import the exe's exported getter instead of instantiating the inline singleton in this DLL.
template <>
CReputeMgr* Singleton<CReputeMgr>::GetInstance();

namespace {
  using namespace cui;
  using Rml::StringUtilities::EncodeRml;
  using std::to_string;

  std::string Msg(int id) { return ToUtf8(LookupMessage(id)); }

  class Attendance final : public ControlsWindow {
  public:
    Attendance() : ControlsWindow(WID_CHECKATTENDANCEWND, "attendance", "Attendance", 470, Command(ID_CLOSE)) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& a = static_cast<UICheckAttendanceWnd&>(w);
      Hash h;
      for (int v : {a.m_rewardCount, a.m_checkedDays, a.m_daysLeft, static_cast<int>(a.m_blinking)}) h.Add(static_cast<std::uint64_t>(v));
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& a = static_cast<UICheckAttendanceWnd&>(w);
      c.Label(ToUtf8(FormatOwnedString(LookupMessage(MSI_CHECK_ATTENDANCE_REWARD), g_session.m_serverName.c_str()).c_str()));
      if (g_checkAttendanceMgr) {
        const int start = g_checkAttendanceMgr->m_startDate, end = g_checkAttendanceMgr->m_endDate;
        c.Label(ToUtf8(FormatOwnedString(LookupMessage(MSI_CHECK_ATTENDANCE_DATE_INFO), start % 10000 / 100, start % 100,
                                         end % 10000 / 100, end % 100).c_str()));
      }
      if (a.m_daysLeft > 0) c.Label(Msg(MSI_CHECK_ATTENDANCE_DDAY) + " " + to_string(a.m_daysLeft) + " " + Msg(MSI_DATE_DAY));
      const std::string status = a.m_blinking ? FormatOwnedString(LookupMessage(MSI_CHECK_ATTENDANCE_CHECK_BEFORE), a.m_checkedDays + 1)
                                              : FormatOwnedString(LookupMessage(MSI_CHECK_ATTENDANCE_CHECK_AFTER), a.m_checkedDays);
      c.Rich("<b>" + EncodeRml(ToUtf8(status.c_str())) + "</b>");
      c.BeginRow();
      for (int index = 0; index < a.m_rewardCount && g_checkAttendanceMgr; ++index) {
        const int day = index + 1;
        const auto reward = g_checkAttendanceMgr->GetReward(day);
        ITEM_INFO item;
        item.SetItemId(reward.first);
        item.quantity = reward.second;
        item.identified = 1;
        const bool checked = index < a.m_checkedDays;
        const bool today = index == a.m_checkedDays && a.m_blinking;
        c.Rich(std::string("<span class='cui-muted'>") + (checked ? "\xE2\x9C\x93 " : "") + "Day " + to_string(day) + "</span>");
        // UICheckAttendanceWnd::OnLBtnUp: only today's slot, while due, sends ID_OK.
        c.Item(item, today ? Command(ID_OK) : Action{});
      }
      c.EndRow();
      c.Button(a.m_blinking ? "Check in today" : "Checked in", Command(ID_OK), a.m_blinking != 0);
    }
  };

  class Reputation final : public ControlsWindow {
  public:
    Reputation() : ControlsWindow(WID_REPUTEWND, "reputation", "Reputation", 640, Command(ID_CLOSE)) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& r = static_cast<UIReputeWnd&>(w);
      Hash h;
      h.Add(r.m_page);
      h.Add(r.m_pageCount);
      h.Add(r.m_groupSelected);
      h.Add(static_cast<std::uint64_t>(r.m_totalPoints));
      h.Add(Singleton<CReputeMgr>::GetInstance()->m_waitingForPoints);
      if (r.m_groupCombo) h.Add(r.m_groupCombo->GetSelectedText());
      for (const ReputeInfo* info : r.m_reputes) {
        h.Add(reinterpret_cast<std::uintptr_t>(info));
        if (info) {
          h.Add(static_cast<std::uint64_t>(info->point));
          h.Add(info->updated);
        }
      }
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& r = static_cast<UIReputeWnd&>(w);
      if (Singleton<CReputeMgr>::GetInstance()->m_waitingForPoints) {
        c.Label(Msg(MSI_REPUTE_NOW_LOADING));
        return;
      }
      // Groups: the window's own combo box selection (UM_COMBOBOX_SELECTED from it), as choosing a line does.
      if (UIComboBoxDefWnd* combo = r.m_groupCombo) {
        const std::string current = combo->GetSelectedText();
        c.BeginRow();
        auto group = [&c, &current](const std::string& name, int index) {
          c.Tab(ToUtf8(name.c_str()), current == name, [index](UIWindow& target) {
            auto& live = static_cast<UIReputeWnd&>(target);
            if (!live.m_groupCombo) return;
            live.m_groupCombo->Select(index);
            live.SendMsg(live.m_groupCombo, UM_COMBOBOX_SELECTED, 0, 0, 0, 0);
          });
        };
        group(LookupMessage(MSI_REPUTE_TOTAL), 0);
        int index = 1;
        for (const std::string& name : Singleton<CReputeMgr>::GetInstance()->GetGroupNames()) group(name, index++);
        c.EndRow();
      }
      // Search: the window's own edit box and ID_SEARCH (an empty search restores the group).
      c.Field("search", "", r.m_searchEdit && r.m_searchEdit->Text() ? ToUtf8(r.m_searchEdit->Text()) : "", 40, FieldType::Text,
              Search());
      c.Button("Search", Search());
      if (r.m_groupSelected) c.Label("Group: " + to_string(r.m_totalPoints) + " P");

      for (unsigned i = 0; i < r.m_perPage; ++i) {
        const unsigned index = (r.m_page - 1) * r.m_perPage + i;
        if (index >= r.m_reputes.size()) break;
        const ReputeInfo* info = r.m_reputes[index];
        if (!info) continue;
        const bool negative = info->point < 0;
        const std::uint64_t value = negative ? static_cast<std::uint64_t>(-info->point) : static_cast<std::uint64_t>(info->point);
        const std::uint64_t max = negative ? info->maxPointNegative : info->maxPointPositive;
        std::string level;
        for (std::uint64_t k = 0; k < max / 1000; ++k) level += k < value / 1000 ? (negative ? "\xE2\x97\x86" : "\xE2\x97\x87") : "\xC2\xB7";
        std::string name = ToUtf8(info->name.c_str());
        if (info->updated) name = "\xE2\x98\x85 " + name;
        c.Rich("<b>" + EncodeRml(name) + "</b>  " + EncodeRml(level));
        c.Progress(ToUtf8(FormatOwnedString(LookupMessage(MSI_REPUTE_POINT), value % 1000).c_str()) + (negative ? " (-)" : ""),
                   static_cast<int>(value % 1000), 1000);
      }
      c.BeginRow();
      c.Button("<", Command(ID_PREV_PAGE), r.m_page > 1);
      c.Label(to_string(r.m_page) + " / " + to_string(r.m_pageCount));
      c.Button(">", Command(ID_NEXT_PAGE), r.m_page < r.m_pageCount);
      c.EndRow();
    }

  private:
    Action Search() const {
      return [this](UIWindow& w) {
        auto& r = static_cast<UIReputeWnd&>(w);
        if (!r.m_searchEdit) return;
        r.m_searchEdit->SetText(FromUtf8(Value("search")).c_str());
        r.SendMsg(nullptr, UM_COMMAND, ID_SEARCH, 0, 0, 0);
      };
    }
  };

  class Mileage final : public ControlsWindow {
  public:
    Mileage() : ControlsWindow(WID_MILEAGEWND, "mileage", "PC cafe", 160) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& m = static_cast<UIMileageWnd&>(w);
      Hash h;
      for (int v : {m.m_point, m.m_remaining, m.m_bonus}) h.Add(static_cast<std::uint64_t>(v));
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& m = static_cast<UIMileageWnd&>(w);
      c.Label(m.m_point >= 300 ? std::string("-- : --") : ToUtf8(FormatOwnedString("%02d : %02d", m.m_remaining / 60, m.m_remaining % 60).c_str()));
      c.Progress("Points", m.m_point, 300);
      if (m.m_bonus) c.Label("Bonus x" + to_string(m.m_bonus));
      c.Button("Open", [](UIWindow& target) { target.OnLBtnUp(0, 0); });
    }
  };

  class HotkeyGuide final : public ControlsWindow {
  public:
    HotkeyGuide() : ControlsWindow(WID_HOTKEYGUIDEWND, "hotkeyguide", "Hotkeys", 520, Command(ID_CLOSE)) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& g = static_cast<UIHotkeyGuideWnd&>(w);
      Hash h;
      for (const HotkeyGuideEntry& e : g.m_entries) {
        h.Add(static_cast<std::uint64_t>(e.id));
        h.Add(static_cast<std::uint64_t>(e.keys.first));
        h.Add(static_cast<std::uint64_t>(e.keys.second));
      }
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& g = static_cast<UIHotkeyGuideWnd&>(w);
      auto key = [&g](int id) -> std::string {
        const auto found = g.m_labels.find(id);
        return found == g.m_labels.end() ? std::string() : ToUtf8(found->second.text.c_str());
      };
      auto row = [&c](const std::string& name, const std::string& caps) {
        c.Raw("<div class='hkg-row'><span class='hk-name'>" + EncodeRml(name) + "</span><span class='hk-keys'>" + caps + "</span></div>");
      };
      auto cap = [](const std::string& text) { return "<span class='hk-cap'>" + EncodeRml(text) + "</span>"; };
      // The window actions with their current keys (UIHotkeyGuideWnd::Paint).
      c.Raw("<div class='hkg-grid'>");
      for (const HotkeyGuideEntry& e : g.m_entries) {
        if (e.keys.first == 0) {
          row(Msg(e.id), "<span class='hk-none'>" + EncodeRml(Msg(MSI_HOTKEY_NOTHING)) + "</span>");
          continue;
        }
        std::string caps = e.keys.second != 0 ? cap(key(e.keys.second)) : std::string();
        row(Msg(e.id), caps + cap(key(e.keys.first)));
      }
      // Fixed keys the guide's picture labels.
      c.Raw("<div class='hkg-section'>" + EncodeRml(Msg(MSI_OPTION)) + "</div>");
      row(Msg(MSI_OPTION) + " / " + Msg(MSI_CLOSE), cap("Esc"));
      row(Msg(MSI_SKILL_HOTKEY_F1_F9), cap("F1") + cap("F9"));
      row(Msg(MSI_IMAGE_CAPTURE), cap("Print Screen"));
      row(Msg(MSI_ZOOM_IN) + " / " + Msg(MSI_ZOOM_OUT), cap("Wheel"));
      row(Msg(MSI_MOVE), cap("Left click"));
      row(Msg(MSI_ROTATE), cap("Right drag"));
      c.Raw("</div>");
      c.Raw("<div class='hk-footer'><div class='hk-battle'></div>");
      c.Button(Msg(MSI_HOTKEY_SETTING), Command(ID_HOTKEY_SETTINGS));
      c.Button(Msg(MSI_CLOSE), Command(ID_CLOSE));
      c.Raw("</div>");
    }
  };
}

namespace cui {
  std::unique_ptr<Window> MakeAttendance() { return std::make_unique<Attendance>(); }
  std::unique_ptr<Window> MakeReputation() { return std::make_unique<Reputation>(); }
  std::unique_ptr<Window> MakeMileage() { return std::make_unique<Mileage>(); }
  std::unique_ptr<Window> MakeHotkeyGuide() { return std::make_unique<HotkeyGuide>(); }
}
