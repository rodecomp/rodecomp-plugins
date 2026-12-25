// Party booking (legacy seek-party windows and the adventurer agency registration), battleground entry, clan,
// guild storage log and the mini party frames. Each action is the native control's own message.
#include "Controls.h"
#include "Client/Mode/CGameMode.h"
#include "Client/Mode/ModeMgr.h"
#include "Client/Session/Session.h"
#include "Contents/Clan/ClanInfo.h"
#include "Contents/Party/PartyBookingMgr.h"
#include "UI/Buttons/UIBasicButton.h"
#include "UI/Buttons/UICheckBox.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/EntryQueue/UIEntryQueueWnd.h"
#include "UI/Gauges/UIPcGage.h"
#include "UI/Guild/UIGuild_Storage_Log.h"
#include "UI/Lists/UIComboBoxDefWnd.h"
#include "UI/Lists/UIComboBoxEx.h"
#include "UI/Lists/UITabControl.h"
#include "UI/Party/UIJobSlotButton.h"
#include "UI/Party/UIMiniPartyWnd.h"
#include "UI/Party/UIPartyBookingHelpWnd.h"
#include "UI/Party/UIRegisterPartyWnd.h"
#include "UI/Party/UISeekPartyListWnd.h"
#include "UI/Party/UISeekPartyMBWnd.h"
#include "UI/Party/UISeekPartyWnd.h"
#include "UI/Text/UIStaticText.h"
#include "UI/Text/UITextViewer.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

namespace {
  using namespace cui;

  std::string Lines(UIListBox& viewer) {
    std::string html;
    for (const auto& line : viewer.lines) {
      if (!html.empty()) html += "<br/>";
      html += RichText(line.c_str());
    }
    return html;
  }

  void HashCombo(Hash& h, UIComboBoxDefWnd& combo) {
    h.Add(combo.label->GetText());
    h.Add(combo.list->lines.size());
  }

  // A native drop-down as a row of choices: picking one is Select + UM_COMBOBOX_SELECTED, what the drop-down sends.
  void Combo(Controls& c, const std::string& title, UIComboBoxDefWnd& combo, UIComboBoxDefWnd* UIWindow::*, std::function<UIComboBoxDefWnd*(UIWindow&)> find) {
    c.Label(title);
    c.BeginRow();
    const auto current = combo.label->GetText();
    for (const auto& [index, line] : combo.list->lines) {
      c.Tab(ToUtf8(line.text.c_str()), line.text == current, [find, index = index](UIWindow& w) {
        if (auto* box = find(w)) {
          box->Select(index);
          w.SendMsg(box, UM_COMBOBOX_SELECTED, index, 0, 0, 0);
        }
      });
    }
    c.EndRow();
  }
#define COMBO(Type, member) [](UIWindow& w) -> UIComboBoxDefWnd* { return static_cast<Type&>(w).member; }

  class SeekParty final : public ControlsWindow {
  public:
    SeekParty() : ControlsWindow(WID_SEEKPARTYWND, "seekparty", "Party booking", 280) {}
    std::uint64_t Stamp(UIWindow& w) const override { Hash h; h.Add(static_cast<UISeekPartyWnd&>(w).m_label->GetText()); return h.value; }
    void Build(Controls& c, UIWindow& window) override {
      c.Label(ToUtf8(static_cast<UISeekPartyWnd&>(window).m_label->GetText().c_str()));
      c.BeginRow(); c.Button("Edit jobs", Command(ID_CHARGE)); c.Button("Cancel booking", Command(ID_CLOSE)); c.EndRow();
    }
  };

  class SeekPartyRegister final : public ControlsWindow {
  public:
    SeekPartyRegister() : ControlsWindow(WID_SEEKPARTYMBWND, "seekpartyregister", "Recruit party members", 420) {}
    std::uint64_t Stamp(UIWindow& window) const override {
      auto& w = static_cast<UISeekPartyMBWnd&>(window);
      Hash h; HashCombo(h, *w.m_regionCombo); HashCombo(h, *w.m_mapCombo); HashCombo(h, *w.m_jobCategoryCombo); h.Add(w.m_jobCategory);
      if (unsigned(w.m_jobCategory) < 9) for (const auto& [job, box] : w.m_jobChecks[w.m_jobCategory]) h.Add(box->geometry.state);
      return h.value;
    }
    void Build(Controls& c, UIWindow& window) override {
      auto& w = static_cast<UISeekPartyMBWnd&>(window);
      auto submit = [this](UIWindow& win) {
        static_cast<UISeekPartyMBWnd&>(win).m_levelEdit->SetText(FromUtf8(Value("level")).c_str());
        Command(ID_OK)(win);
      };
      c.Field("level", "Your level", ToUtf8(w.m_levelEdit->Text()), w.m_levelEdit->maximum, FieldType::Number, submit);
      Combo(c, "Region", *w.m_regionCombo, nullptr, COMBO(UISeekPartyMBWnd, m_regionCombo));
      Combo(c, "Map", *w.m_mapCombo, nullptr, COMBO(UISeekPartyMBWnd, m_mapCombo));
      Combo(c, "Wanted jobs", *w.m_jobCategoryCombo, nullptr, COMBO(UISeekPartyMBWnd, m_jobCategoryCombo));
      if (unsigned(w.m_jobCategory) < 9) {
        for (const auto& [job, box] : w.m_jobChecks[w.m_jobCategory]) {
          c.Check(ToUtf8(box->m_text.c_str()), box->geometry.state != 0, [category = w.m_jobCategory, job = job](UIWindow& win) {
            auto& checks = static_cast<UISeekPartyMBWnd&>(win).m_jobChecks[category];
            if (auto it = checks.find(job); it != checks.end()) it->second->SetChecked(!it->second->geometry.state);
          });
        }
      }
      c.BeginRow(); c.Button("Register", submit); c.Button("Cancel", Command(ID_CANCEL)); c.EndRow();
    }
  };

  class SeekPartyList final : public ControlsWindow {
  public:
    SeekPartyList() : ControlsWindow(WID_SEEKPARTYLISTWND, "seekpartylist", "Party booking search", 560) {}
    std::uint64_t Stamp(UIWindow& window) const override {
      auto& w = static_cast<UISeekPartyListWnd&>(window);
      Hash h; HashCombo(h, *w.m_regionCombo); HashCombo(h, *w.m_mapCombo); HashCombo(h, *w.m_jobCategoryCombo); HashCombo(h, *w.m_jobCombo);
      h.Add(w.m_alarmCheck->geometry.state); h.Add(w.m_hoverIndex); h.Add(w.m_title->GetText());
      for (const auto& [index, e] : g_session.m_partyBooking.m_entries) { h.Add(index); h.Add(e.charName); h.Add(e.isEnd); }
      return h.value;
    }
    void Build(Controls& c, UIWindow& window) override {
      auto& w = static_cast<UISeekPartyListWnd&>(window);
      auto find = [this](UIWindow& win) {
        static_cast<UISeekPartyListWnd&>(win).m_searchEdit->SetText(FromUtf8(Value("level")).c_str());
        Command(ID_FIND)(win);
      };
      c.Label(ToUtf8(w.m_title->GetText().c_str()));
      c.Field("level", "Level", ToUtf8(w.m_searchEdit->Text()), w.m_searchEdit->maximum, FieldType::Number, find);
      Combo(c, "Region", *w.m_regionCombo, nullptr, COMBO(UISeekPartyListWnd, m_regionCombo));
      Combo(c, "Map", *w.m_mapCombo, nullptr, COMBO(UISeekPartyListWnd, m_mapCombo));
      Combo(c, "Job group", *w.m_jobCategoryCombo, nullptr, COMBO(UISeekPartyListWnd, m_jobCategoryCombo));
      Combo(c, "Job", *w.m_jobCombo, nullptr, COMBO(UISeekPartyListWnd, m_jobCombo));
      c.BeginRow();
      c.Button("Search", find);
      c.Check("Alarm on new bookings", w.m_alarmCheck->geometry.state != 0, [](UIWindow& win) {
        auto* box = static_cast<UISeekPartyListWnd&>(win).m_alarmCheck;
        box->SetChecked(!box->geometry.state);
      });
      c.EndRow();
      c.BeginList();
      int index = 0;
      for (const auto& [key, e] : g_session.m_partyBooking.m_entries) {
        const auto select = [index](UIWindow& win) { static_cast<UISeekPartyListWnd&>(win).m_hoverIndex = index; win.Invalidate(); };
        if (e.isEnd) {
          c.Row("More results\xE2\x80\xA6" "", false, select, [select](UIWindow& win) { select(win); Command(ID_WHISPER_PARTY_LEADER)(win); });
        } else {
          c.Row(ToUtf8((e.charName + "  \xC2\xB7" "  Lv " + e.level + "  \xC2\xB7" "  " + e.location + "  \xC2\xB7" "  " + e.jobs + "  \xC2\xB7" "  " + e.time).c_str()), index == w.m_hoverIndex,
                select, [select](UIWindow& win) { select(win); Command(ID_WHISPER_PARTY_LEADER)(win); });
        }
        ++index;
      }
      c.EndList();
      if (!index) c.Label("No bookings found.");
      c.BeginRow();
      c.Button("Whisper leader", Command(ID_WHISPER_PARTY_LEADER), w.m_hoverIndex != -1);
      c.Button("Next page", Command(SEEKPARTY_SEARCH_NEXT_PAGE), !g_session.m_partyBooking.m_lastPage);
      c.Button("Recruit", [](UIWindow& win) { win.SendMsg(nullptr, UM_TEXT_LBTN_UP, SEEKPARTY_BUTTON_OPEN_RECRUIT, 0, 0, 0); });
      c.Button("Help", Command(ID_HELP));
      c.Button("Close", Command(ID_CLOSE));
      c.EndRow();
    }
  };

  class BookingHelp final : public ControlsWindow {
  public:
    BookingHelp() : ControlsWindow(WID_PARTYBOOKINGHELPWND, "partybookinghelp", "Party booking help", 360) {}
    void Build(Controls& c, UIWindow& window) override {
      c.Rich(Lines(*static_cast<UIPartyBookingHelpWnd&>(window).m_viewer));
      c.Button("Close", Command(ID_CLOSE));
    }
  };

  class RegisterParty final : public ControlsWindow {
    void Copy(UIRegisterPartyWnd& w) {
      w.minimum->SetText(FromUtf8(Value("min")).c_str());
      w.maximum->SetText(FromUtf8(Value("max")).c_str());
      w.memo->SetText(FromUtf8(Value("memo")).c_str());
    }
  public:
    RegisterParty() : ControlsWindow(WID_REGISTERPARTYWND, "registerparty", "Recruit for your party", 340) {}
    std::uint64_t Stamp(UIWindow& window) const override {
      auto& w = static_cast<UIRegisterPartyWnd&>(window);
      Hash h; HashCombo(h, *w.types); h.Add(w.selectedType); h.Add(w.recruit->Disabled()); h.Add(w.change->Disabled());
      for (auto* job : w.jobs) h.Add(job->selected);
      return h.value;
    }
    void Build(Controls& c, UIWindow& window) override {
      auto& w = static_cast<UIRegisterPartyWnd&>(window);
      Combo(c, "Purpose", *w.types, nullptr, COMBO(UIRegisterPartyWnd, types));
      c.BeginRow();
      c.Field("min", "Min level", ToUtf8(w.minimum->Text()), w.minimum->maximum, FieldType::Number);
      c.Field("max", "Max level", ToUtf8(w.maximum->Text()), w.maximum->maximum, FieldType::Number);
      c.EndRow();
      const char* roles[] = {"Tank", "Healer", "Damage", "Support"};
      c.BeginRow();
      for (int i = 0; i < 4; ++i) {
        c.Check(roles[i], w.jobs[i]->selected, [this, i](UIWindow& win) {
          auto& reg = static_cast<UIRegisterPartyWnd&>(win);
          Copy(reg);
          reg.jobs[i]->SetSelected(!reg.jobs[i]->selected);
        });
      }
      c.EndRow();
      c.Field("memo", "Note", ToUtf8(w.memo->Text()), w.memo->maximum);
      auto send = [this](int id) { return [this, id](UIWindow& win) { Copy(static_cast<UIRegisterPartyWnd&>(win)); Command(id)(win); }; };
      c.BeginRow();
      c.Button("Register", send(ID_REGISTER_PARTY_LISTING), !w.recruit->Disabled());
      c.Button("Update", send(ID_EDIT_OWN_PARTY_LISTING), !w.change->Disabled());
      c.Button("Close", Command(ID_CLOSE));
      c.EndRow();
    }
  };

  class Battleground final : public ControlsWindow {
  public:
    Battleground() : ControlsWindow(WID_JOINTO_BATTLEFIELDWND, "battleground", "Battlegrounds", 460) {}
    std::uint64_t Stamp(UIWindow& window) const override {
      auto& w = static_cast<UIEntryQueueWnd&>(window);
      Hash h; h.Add(w.m_list->selected); h.Add(w.m_list->lines.size());
      for (auto* v : w.m_values) if (v) h.Add(v->GetText());
      return h.value;
    }
    void Build(Controls& c, UIWindow& window) override {
      auto& w = static_cast<UIEntryQueueWnd&>(window);
      c.BeginList();
      for (size_t i = 0; i < w.m_list->lines.size(); ++i) {
        c.Row(ToUtf8(w.m_list->lines[i].c_str()), int(i) == w.m_list->selected, [i](UIWindow& win) {
          auto& q = static_cast<UIEntryQueueWnd&>(win);
          q.m_list->selected = int(i);
          q.SendMsg(q.m_list, UM_LIST_SELECTION, q.m_list->geometry.id, int(i), 0, 0);
        });
      }
      c.EndList();
      for (int i = 0; i < 7; ++i) {
        if (w.m_labels[i] && w.m_values[i]) c.Label(ToUtf8(w.m_labels[i]->GetText().c_str()) + "  " + ToUtf8(w.m_values[i]->GetText().c_str()));
      }
      c.BeginRow();
      c.Button("Join solo", Command(ENTRYQUEUE_BUTTON_INDIVIDUAL), w.m_list->selected != -1);
      c.Button("Join as party", Command(ENTRYQUEUE_BUTTON_PARTY), w.m_list->selected != -1);
      c.Button("Join as guild", Command(ENTRYQUEUE_BUTTON_GUILD), w.m_list->selected != -1);
      c.EndRow();
      c.BeginRow(); c.Button("Help", Command(ENTRYQUEUE_BUTTON_HELP)); c.Button("Close", Command(ENTRYQUEUE_BUTTON_CLOSE)); c.EndRow();
    }
  };

  class Clan final : public ControlsWindow {
  public:
    Clan() : ControlsWindow(WID_CLANINFOMANAGEWND, "clan", "Clan", 420) {}
    std::uint64_t Stamp(UIWindow&) const override {
      const auto& k = *g_clanInfo;
      Hash h; h.Add(k.m_clanId); h.Add(k.m_connectedMembers); h.Add(k.m_totalMembers); h.Add(k.m_masterName); h.Add(k.m_mapName);
      for (const auto& r : k.m_relations) { h.Add(r.kind); h.Add(r.name); }
      return h.value;
    }
    void Build(Controls& c, UIWindow&) override {
      const auto& k = *g_clanInfo;
      if (k.m_clanId) {
        char path[128];
        std::snprintf(path, sizeof(path), "\xEC\x9C\xA0" "\xEC\xA0\x80" "\xEC\x9D\xB8" "\xED\x84\xB0" "\xED\x8E\x98" "\xEC\x9D\xB4" "\xEC\x8A\xA4" "\\clan_system\\clan_illust%02d.bmp", k.m_clanId);
        c.Image(ResourceSource(path));
      }
      c.Label("Clan: " + ToUtf8(k.m_clanName.c_str()));
      c.Label("Level: " + std::to_string(k.m_clanLevel));
      c.Label("Master: " + ToUtf8(k.m_masterName.c_str()));
      c.Label("Members online: " + std::to_string(k.m_connectedMembers) + " / " + std::to_string(k.m_totalMembers));
      if (!k.m_mapName.empty()) c.Label("Territory: " + ToUtf8(g_session.GetMapDisplayName(k.m_mapName.c_str())));
      for (int kind : {0, 1}) {
        c.Label(kind ? "Hostile clans" : "Allied clans");
        bool any = false;
        for (const auto& r : k.m_relations) if (r.kind == kind) { c.Label("  " + ToUtf8(r.name.c_str())); any = true; }
        if (!any) c.Label("  \xE2\x80\x94" "");
      }
      c.Button("Close", Command(ID_CLOSE));
    }
  };

  class StorageLog final : public ControlsWindow {
  public:
    StorageLog() : ControlsWindow(WID_GUILD_STORAGE_LOG, "guildstoragelog", "Guild storage log", 460) {}
    std::uint64_t Stamp(UIWindow& window) const override {
      auto& w = static_cast<UIGuild_Storage_Log&>(window);
      Hash h; h.Add(w.m_category); h.Add(w.m_page);
      for (int i = 0; i < 10; ++i) {
        h.Add(w.m_timeTexts[i]->GetText()); h.Add(w.m_userTexts[i]->GetText());
        h.Add(w.m_itemTexts[i]->GetText()); h.Add(w.m_countTexts[i]->GetText());
      }
      return h.value;
    }
    void Build(Controls& c, UIWindow& window) override {
      auto& w = static_cast<UIGuild_Storage_Log&>(window);
      c.BeginRow();
      for (size_t i = 0; i < w.m_tabs->labels.size(); ++i) {
        c.Tab(ToUtf8(w.m_tabs->labels[i].c_str()), int(i) == w.m_category, [i](UIWindow& win) { static_cast<UIGuild_Storage_Log&>(win).m_tabs->SelectTab(int(i)); });
      }
      c.EndRow();
      c.BeginList();
      bool any = false;
      for (int i = 0; i < 10; ++i) {
        const auto item = w.m_itemTexts[i]->GetText();
        if (item.empty()) continue;
        any = true;
        c.Row(ToUtf8((w.m_timeTexts[i]->GetText() + "  " + w.m_userTexts[i]->GetText() + "  " + item).c_str()) + "  \xC3\x97" +
              ToUtf8(w.m_countTexts[i]->GetText().c_str()), false, {});
      }
      c.EndList();
      if (!any) c.Label("No entries.");
      const unsigned pages = unsigned(w.m_category) < 3 ? w.m_pageCounts[w.m_category] : 0;
      c.BeginRow();
      c.Button("\xE2\x80\xB9" "", Command(ID_PREV), w.m_page > 1);
      c.Label(std::to_string(w.m_page) + " / " + std::to_string(pages ? pages : 1));
      c.Button("\xE2\x80\xBA" "", Command(ID_NEXT), w.m_page < pages);
      c.Button("Close", Command(ID_OK));
      c.EndRow();
    }
  };

  // Every mini party frame (UIWindowMgr::snapExcluded) in one panel shown while the first frame is.
  class MiniParty final : public ControlsWindow {
    static UIMiniPartyWnd* Frame(std::uint32_t account) {
      for (auto* w : g_windowMgr.snapExcluded) {
        auto* frame = static_cast<UIMiniPartyWnd*>(w);
        if (frame->m_member.accountId == account) return frame;
      }
      return nullptr;
    }
  public:
    MiniParty() : ControlsWindow(WID_MINIPARTYWND, "miniparty", "Party", 220) {}
    std::uint64_t Stamp(UIWindow&) const override {
      Hash h;
      for (auto* w : g_windowMgr.snapExcluded) {
        auto* f = static_cast<UIMiniPartyWnd*>(w);
        auto* info = static_cast<UIMiniPartyInfoWnd*>(f->m_infoWnd);
        h.Add(f->m_member.accountId); h.Add(f->m_member.offline); h.Add(f->m_member.dead); h.Add(f->m_member.map); h.Add(f->m_member.level);
        if (info && info->m_gauge) { h.Add(info->m_gauge->current); h.Add(info->m_gauge->maximum); }
      }
      return h.value;
    }
    void Build(Controls& c, UIWindow&) override {
      for (auto* w : g_windowMgr.snapExcluded) {
        auto* f = static_cast<UIMiniPartyWnd*>(w);
        const auto& m = f->m_member;
        auto* info = static_cast<UIMiniPartyInfoWnd*>(f->m_infoWnd);
        std::string title = (m.leader ? "\xE2\x98\x85" " " : "") + ToUtf8(m.name.c_str()) + "  Lv " + std::to_string(m.level) + "  " + ToUtf8(g_session.GetJobName(m.job, -1));
        if (m.offline) title += "  (offline)";
        else if (m.dead) title += "  (dead)";
        c.Row(title + "  \xC2\xB7" "  " + ToUtf8(g_session.GetMapDisplayName(m.map.c_str())), false,
              [account = m.accountId](UIWindow&) {
                auto* frame = Frame(account);
                if (frame && frame->m_member.valid && !frame->m_member.offline) if (auto* mode = g_modeMgr.GetGameMode()) mode->TargetActorByAid(account);
              },
              [account = m.accountId](UIWindow&) { if (auto* frame = Frame(account); frame && frame->m_infoWnd) frame->m_infoWnd->SendMsg(nullptr, UM_MAKEMENU, 0, 0, 0, 0); });
        if (!m.offline && info && info->m_gauge && info->m_gauge->maximum > 0) c.Progress("HP", info->m_gauge->current, info->m_gauge->maximum);
      }
    }
  };
#undef COMBO
}

std::unique_ptr<cui::Window> cui::MakeSeekParty() { return std::make_unique<SeekParty>(); }
std::unique_ptr<cui::Window> cui::MakeSeekPartyRegister() { return std::make_unique<SeekPartyRegister>(); }
std::unique_ptr<cui::Window> cui::MakeSeekPartyList() { return std::make_unique<SeekPartyList>(); }
std::unique_ptr<cui::Window> cui::MakePartyBookingHelp() { return std::make_unique<BookingHelp>(); }
std::unique_ptr<cui::Window> cui::MakeRegisterParty() { return std::make_unique<RegisterParty>(); }
std::unique_ptr<cui::Window> cui::MakeBattleground() { return std::make_unique<Battleground>(); }
std::unique_ptr<cui::Window> cui::MakeClan() { return std::make_unique<Clan>(); }
std::unique_ptr<cui::Window> cui::MakeGuildStorageLog() { return std::make_unique<StorageLog>(); }
std::unique_ptr<cui::Window> cui::MakeMiniParty() { return std::make_unique<MiniParty>(); }
