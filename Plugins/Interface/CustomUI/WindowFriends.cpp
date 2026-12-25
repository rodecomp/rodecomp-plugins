// Friends and party are the two tabs of WID_MESSENGERGROUPWND. Keep its mode, commands and context menu:
// the game handles party permissions, confirmations, whisper windows, RODEX and changes to the party leader.
#include "CustomUI.h"

#include "Client/Input/Mouse.h"
#include "Client/Mode/CGameMode.h"
#include "Client/Mode/ModeMgr.h"
#include "Client/Session/Session.h"
#include "Contents/Actors/Pc.h"
#include "Contents/Actors/PlayerNameDictionary.h"
#include "Contents/Messenger/MessengerWindows.h"
#include "Contents/World/World.h"
#include "UI/Buttons/UIBitmapButton.h"
#include "UI/Gauges/UIPcGage.h"
#include "UI/Party/UIPartySettingWnd.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIResizer.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <utility>

namespace {
  // UIMessengerGroupWnd::UM_RESIZE reserves this much of the native height for its controls.
  constexpr int kNativeChrome = 58;

  struct Member {
    std::uint32_t id = 0;
    std::uint64_t hash = 0;
    std::string name, icon, detail, status, tip;
    bool online = false, pinned = false, dead = false, leader = false;
    int hp = 0, maximum = 0, percent = 0;
  };

  // Party packets identify a player by account; friends can be different characters of the same account.
  std::uint32_t MemberId(const MessengerMember& member, bool party) {
    return party ? member.accountId : member.characterId;
  }

  bool PendingName(const std::string& name) {
    return name.empty() || name.find("<NAMELESS>") != std::string::npos;
  }

  // Resolve the clicked identity again, not the row number from the last frame. A name reply can update
  // the session without refreshing the hidden window's copy (CSession::UpdateFriendName).
  const MessengerMember* Select(UIMessengerGroupWnd& window, std::uint32_t id, bool party) {
    const auto& roster = party ? g_session.m_partyMembers : g_session.m_friends;
    auto copy = window.members.begin();
    int index = 0;
    for (const auto& member : roster) {
      if (!member.valid) continue;
      if (MemberId(member, party) == id) {
        if (copy == window.members.end() || MemberId(*copy, party) != id || copy->name != member.name || copy->offline != member.offline) {
          g_session.RefreshMessengerGroupWindow();
        }
        window.selected = index;
        return &member;
      }
      if (copy != window.members.end()) ++copy;
      ++index;
    }
    return nullptr;
  }

  // Native commands place their companion against the hidden frame. Use the actual, scaled document instead.
  void PlaceBeside(UIWindow* window, bool onlyIfCovered = false) {
    auto* doc = cui::FindDocument("friends");
    if (!window || !doc) return;
    const auto screen = doc->GetContext()->GetDimensions();
    const auto pos = doc->GetAbsoluteOffset(Rml::BoxArea::Border);
    const int left = static_cast<int>(pos.x), top = static_cast<int>(pos.y);
    const int right = static_cast<int>(pos.x + doc->GetOffsetWidth()), bottom = static_cast<int>(pos.y + doc->GetOffsetHeight());
    const auto& r = window->geometry;
    if (onlyIfCovered && (r.x >= right || r.x + r.width <= left || r.y >= bottom || r.y + r.height <= top)) return;
    int x = right + 4, y = top;
    if (x + r.width > screen.x) {
      if (left >= r.width + 4) x = left - r.width - 4;
      else if (bottom + r.height + 4 <= screen.y) x = left, y = bottom + 4;
      else if (top >= r.height + 4) x = left, y = top - r.height - 4;
      else if (left > screen.x - right) x = 0;
    }
    window->Move(std::clamp(x, 0, std::max(0, screen.x - r.width)), std::clamp(y, 0, std::max(0, screen.y - r.height)));
  }

  void PlaceCompanion(const UIMessengerGroupWnd& window) {
    if (window.mode == MESSENGER_TAB_FRIEND) PlaceBeside(g_windowMgr.friendOptionWnd);
    else if (g_windowMgr.partySettingWnd) PlaceBeside(g_windowMgr.partySettingWnd);
    else PlaceBeside(g_windowMgr.partyInvitationToWnd);
  }

  // Like CWorld::GetActorHealth. Native roster gauges are scrolled independently of the Rml list and
  // can still contain the last occupant's HP when no actor is present.
  bool UpdateHealth(Member& row, const CGameMode* game) {
    int hp = 0, maximum = 0;
    if (row.online && game && game->scene) {
      if (row.id == g_session.m_aid) {
        hp = g_session.hp;
        maximum = g_session.maxHp;
      } else if (const auto* pc = static_cast<const CPc*>(game->scene->GetGameActorByAID(row.id)); pc && pc->gaugeWindow) {
        hp = pc->gaugeWindow->current;
        maximum = pc->gaugeWindow->maximum;
      }
    }
    if (hp == row.hp && maximum == row.maximum) return false;
    row.hp = hp;
    row.maximum = maximum;
    row.percent = maximum > 0 ? static_cast<int>(std::clamp(100LL * hp / maximum, 0LL, 100LL)) : 0;
    return true;
  }

  bool UpdateMember(Member& row, const MessengerMember& member, bool party, const CGameMode* game) {
    const bool self = party && member.accountId == g_session.m_aid;
    const bool dead = party && (member.dead || (self && game && game->isPlayerDead));
    cui::Hash hash;
    hash.Add(party);
    hash.Add(MemberId(member, party));
    hash.Add(member.name);
    hash.Add(member.offline);
    if (party) {
      hash.Add(self);
      hash.Add(dead);
      hash.Add(member.job);
      hash.Add(member.level);
      hash.Add(member.map);
      hash.Add(member.leader);
    }
    bool changed = hash.value != row.hash;
    if (changed) {
      row = {};
      row.hash = hash.value;
      row.id = MemberId(member, party);
      row.online = !member.offline;
      row.dead = dead && row.online;
      row.status = !row.online ? "Offline" : row.dead ? "Dead" : self ? "You" : "Online";
      row.name = cui::ToUtf8(member.name.c_str());
      if (party) {
        row.leader = member.leader == 0;
        row.icon = cui::ResourceSource("유저인터페이스\\renewalparty\\icon_jobs_" + std::to_string(member.job) + (dead ? "_die.bmp" : ".bmp"));
        row.detail = "Lv. " + std::to_string(member.level) + " " + cui::ToUtf8(g_session.GetJobName(member.job, 99));
        if (row.online && !member.map.empty()) row.detail += " / " + cui::ToUtf8(g_session.GetMapDisplayName(member.map.c_str()));
        row.tip = Rml::StringUtilities::EncodeRml(row.detail);
      } else if (PendingName(member.name)) {
        row.name = "Resolving name...";
        cui::Defer([id = row.id] {
          if (!g_playerNameDictionary || !g_modeMgr.GetGameMode()) return;
          // On a miss LookupPlayerName queues the request and returns the nameless-user label. Only
          // a cache hit is a real name; the eventual reply updates the session via SetPlayerName.
          const bool cached = g_playerNameDictionary->Contains(id);
          const auto name = LookupPlayerName(id);
          if (cached && !PendingName(name)) g_session.UpdateFriendName(id, name.c_str());
        });
      }
    }
    if (party) {
      const bool pinned = g_session.FindMiniPartyRecord(static_cast<int>(row.id)).active == 1;
      changed = UpdateHealth(row, game) || row.pinned != pinned || changed;
      row.pinned = pinned;
    }
    return changed;
  }

  enum class Action { Select, Talk, Menu, Remove, Pin, Unpin };

  class Friends final : public cui::Window {
  public:
    const char* Key() const override { return "friends"; }
    int Id() const override { return WID_MESSENGERGROUPWND; }

    const char* Markup() const override {
      return R"RML(
<handle class="cui-title" move_target="#document" data-event-dragend="moved">
  <span class="cui-title-text">{{title}}</span>
  <div class="cui-title-buttons"><span class="cui-icon-button" data-event-click="resizeMode">{{compact ? '+' : '-'}}</span><span
    class="cui-icon-button" data-event-click="close">&#215;</span></div>
</handle>
<div class="cui-tabs">
  <span class="cui-tab" data-class-selected="!party" data-event-click="showFriends">Friends {{friendCount}}/40</span>
  <span class="cui-tab" data-class-selected="party" data-event-click="showParty">Party {{partyCount}}/12</span>
  <span class="cui-muted friend-total">{{online}} online</span>
</div>
<div class="cui-content" data-class-compact="compact">
  <div id="friend-list" class="cui-list" data-style-height="height + 'dp'">
    <div class="cui-empty" data-if="members.size == 0">{{party ? 'Not in a party. Create one or browse the party board.' : 'No friends yet. Add a character by name below.'}}</div>
    <div class="friend-row" data-for="m, i : members" data-class-selected="selected == i" data-class-offline="!m.online">
      <div class="friend-main" data-class-draggable="party &amp;&amp; m.online &amp;&amp; !m.pinned &amp;&amp; !locked"
           data-event-mousedown="select(i)" data-event-mouseup="menu(i)" data-event-dblclick="talk(i)"
           data-event-mouseover="hovered = i" data-event-mouseout="hovered = -1" data-event-dragstart="drag" data-event-dragend="drop">
        <img class="friend-job" data-if="party" data-attr-src="m.icon"/>
        <span class="friend-dot" data-if="!party"></span>
        <div class="friend-text"><div>{{m.name}}</div><div class="cui-muted" data-if="party &amp;&amp; !compact">{{m.detail}}</div></div>
        <div class="friend-state cui-muted"><span class="friend-lead" data-if="m.leader">Lead </span><span data-class-cui-warn="m.dead">{{m.status}}</span>
          <div class="cui-gauge hp" data-class-low="m.percent &lt; 25" data-if="m.maximum > 0">
            <div class="cui-gauge-fill" data-style-width="m.percent + '%'"></div><span class="cui-gauge-text">{{m.hp}} / {{m.maximum}}</span>
          </div>
        </div>
      </div>
      <span class="cui-button friend-pin" data-class-pinned="m.pinned" data-if="party &amp;&amp; m.online &amp;&amp; !locked" data-event-click="pin(i)">{{m.pinned ? 'Unpin' : 'Pin'}}</span>
      <span class="cui-icon-button friend-menu" data-if="!locked" data-event-click="menu(i)">...</span>
    </div>
  </div>
  <div class="friend-add" data-if="!party &amp;&amp; !locked">
    <input type="text" placeholder="Character name" data-value="recipient" data-event-change="add"/>
    <span class="cui-button" data-event-click="add">Add friend</span>
  </div>
  <div class="cui-muted" data-if="!party &amp;&amp; !locked &amp;&amp; feedback != ''">{{feedback}}</div>
  <div class="friend-actions">
    <span class="cui-button" data-if="!party" data-class-disabled="locked || selected == -1" data-event-click="talk(selected)">Whisper</span>
    <span class="cui-button" data-if="!party" data-class-disabled="locked || selected == -1" data-event-click="remove(selected)">Remove</span>
    <span class="cui-button" data-if="party" data-event-click="board">Party board</span>
    <span class="cui-button" data-if="party &amp;&amp; partyCount == 0" data-class-disabled="locked" data-event-click="create">Create party</span>
    <span class="cui-button" data-if="party &amp;&amp; partyCount > 0" data-class-disabled="locked" data-event-click="invite">Invite</span>
    <span class="cui-button" data-if="!party || partyCount > 0" data-class-disabled="locked" data-event-click="settings">Settings</span>
    <span class="cui-button" data-if="party &amp;&amp; partyCount > 0" data-class-disabled="locked" data-event-click="sortPins">Sort pins</span>
    <span class="cui-button" data-if="party &amp;&amp; partyCount > 0" data-class-disabled="locked" data-event-click="leave">Leave party</span>
    <span class="cui-button" data-event-click="lock">{{locked ? 'Unlock' : 'Lock'}}</span>
  </div>
  <div class="friend-hint cui-muted">{{locked ? 'Mouse lock is on. Unlock to manage members.' : 'Double-click to whisper. Right-click for more.'}}
    <span class="friend-resize" data-event-dragstart="resize" data-event-drag="resize">//</span>
  </div>
</div>
)RML";
    }

    void Bind(Rml::DataModelConstructor& c) override {
      if (auto s = c.RegisterStruct<Member>()) {
        s.RegisterMember("name", &Member::name);
        s.RegisterMember("icon", &Member::icon);
        s.RegisterMember("detail", &Member::detail);
        s.RegisterMember("status", &Member::status);
        s.RegisterMember("online", &Member::online);
        s.RegisterMember("pinned", &Member::pinned);
        s.RegisterMember("dead", &Member::dead);
        s.RegisterMember("leader", &Member::leader);
        s.RegisterMember("hp", &Member::hp);
        s.RegisterMember("maximum", &Member::maximum);
        s.RegisterMember("percent", &Member::percent);
      }
      c.RegisterArray<std::vector<Member>>();
      c.Bind("members", &m_members);
      c.Bind("party", &m_party);
      c.Bind("title", &m_title);
      c.Bind("friendCount", &m_friendCount);
      c.Bind("partyCount", &m_partyCount);
      c.Bind("online", &m_online);
      c.Bind("selected", &m_selected);
      c.Bind("hovered", &m_hovered);
      c.Bind("compact", &m_compact);
      c.Bind("locked", &m_locked);
      c.Bind("height", &m_height);
      c.Bind("recipient", &m_recipient);
      c.Bind("feedback", &m_feedback);
      c.BindEventCallback("add", &Friends::Add, this);
      c.BindEventCallback("resize", &Friends::Resize, this);
      c.BindEventCallback("moved", [](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        cui::Defer([] { if (auto* window = g_windowMgr.messengerGroupWnd) PlaceCompanion(*window); });
      });
      const auto command = [&c](const char* name, int id, int value = 0) {
        c.BindEventCallback(name, [id, value](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
          cui::Defer([id, value] {
            auto* window = g_windowMgr.messengerGroupWnd;
            if (!window) return;
            // Lock and unlock share one command; the native handler distinguishes the two buttons by address.
            UIWindow* sender = id == ID_TOGGLE_PARTY_MOUSE_LOCK ? window->buttons[g_session.m_lockMouse ? 5 : 6] : nullptr;
            const int action = id == ID_MINI && window->sizeMode ? ID_RESTORE_PARTY_LIST : id;
            window->SendMsg(sender, UM_COMMAND, action, value, 0, 0);
            if (action == ID_TOGGLE_PARTY_BOARD) PlaceBeside(cui::Lookup(WID_ADVENPARTYBOARDWND), true);
            else if (action == ID_RADIOBTN || action == ID_PARTY_SETTING || action == ID_OPEN_PARTY_SETTINGS ||
                     action == ID_OPEN_PARTY_INVITATION || action == ID_MINI || action == ID_RESTORE_PARTY_LIST) PlaceCompanion(*window);
          });
        });
      };
      command("close", ID_CLOSE);
      command("resizeMode", ID_MINI);
      command("showFriends", ID_RADIOBTN, MESSENGER_TAB_FRIEND + 1);
      command("showParty", ID_RADIOBTN, MESSENGER_TAB_PARTY + 1);
      command("settings", ID_PARTY_SETTING);
      command("lock", ID_TOGGLE_PARTY_MOUSE_LOCK);
      command("board", ID_TOGGLE_PARTY_BOARD);
      command("create", ID_OPEN_PARTY_SETTINGS);
      command("invite", ID_OPEN_PARTY_INVITATION);
      command("sortPins", ID_SORT_MINIPARTY);
      command("leave", ID_LEAVE_PARTY);

      const auto memberAction = [this, &c](const char* name, Action action) {
        c.BindEventCallback(name, [this, action](Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList& args) {
          if (event == Rml::EventId::Mouseup && event.GetParameter<int>("button", 0) != 1) return;
          if (event == Rml::EventId::Mousedown && event.GetParameter<int>("button", 0) != 0) return;
          const int i = args.empty() ? -1 : args.front().Get<int>();
          if (static_cast<size_t>(i) >= m_members.size()) return;
          const auto& row = m_members[i];
          Queue(row.id, action == Action::Pin && row.pinned ? Action::Unpin : action);
        });
      };
      memberAction("select", Action::Select);
      memberAction("talk", Action::Talk);
      memberAction("remove", Action::Remove);
      memberAction("menu", Action::Menu);
      memberAction("pin", Action::Pin);
      c.BindEventCallback("drag", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        m_drag = m_selectedId;
      });
      c.BindEventCallback("drop", [this](Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList&) {
        if (m_drag && !event.GetCurrentElement()->GetOwnerDocument()->IsPointWithinElement(event.GetUnprojectedMouseScreenPos())) {
          Queue(m_drag, Action::Pin);
        }
        m_drag = 0;
      });
    }

    void OnHide() override {
      m_drag = m_selectedId = 0;
      m_hovered = -1;
    }

    void Update(Rml::DataModelHandle h) override {
      const auto& window = *g_windowMgr.messengerGroupWnd;
      const bool party = window.mode == MESSENGER_TAB_PARTY;
      const bool opening = window.Uid() != m_uid || m_party != party;
      if (opening) {
        OnHide();
        m_uid = window.Uid();
        cui::Set(h, "recipient", m_recipient, std::string{});
        cui::Set(h, "feedback", m_feedback, std::string{});
        if (auto* doc = cui::FindDocument(Key())) {
          if (auto* list = doc->GetElementById("friend-list")) list->SetScrollTop(0);
        }
      }
      cui::Set(h, "party", m_party, party);
      cui::Set(h, "locked", m_locked, g_session.m_lockMouse);
      cui::Set(h, "compact", m_compact, window.sizeMode != 0);
      cui::Set(h, "height", m_height, window.geometry.height - kNativeChrome);
      cui::Set(h, "friendCount", m_friendCount, static_cast<int>(g_session.m_friends.size()));
      cui::Set(h, "partyCount", m_partyCount, static_cast<int>(g_session.m_partyMembers.size()));
      if (opening || m_title.empty() || (party && m_partyName != g_session.partyName)) {
        if (party) m_partyName = g_session.partyName;
        m_title = party ? "Party" : "Friends";
        if (party && !m_partyName.empty()) m_title += " / " + cui::ToUtf8(m_partyName.c_str());
        h.DirtyVariable("title");
      }

      const auto& roster = party ? g_session.m_partyMembers : g_session.m_friends;
      if (roster.size() > m_members.capacity()) m_members.reserve(roster.size());
      const auto* game = party ? g_modeMgr.GetGameMode() : nullptr;
      int count = 0, online = 0, selected = -1;
      bool changed = false;
      for (const auto& member : roster) {
        if (!member.valid) continue;
        if (m_members.size() == static_cast<size_t>(count)) m_members.emplace_back();
        auto& row = m_members[count];
        changed = UpdateMember(row, member, party, game) || changed;
        if (m_selectedId == row.id) selected = count;
        if (row.online) ++online;
        if (m_drag && row.id == m_drag) cui::Hover(row.name, "Release outside this window to pin.");
        else if (!m_drag && party && count == m_hovered) cui::Hover(row.name, row.tip);
        ++count;
      }
      if (changed || m_members.size() != static_cast<size_t>(count)) {
        m_members.resize(count);
        h.DirtyVariable("members");
      }
      if (selected == -1) m_drag = m_selectedId = 0;
      cui::Set(h, "selected", m_selected, selected);
      cui::Set(h, "online", m_online, online);
    }

  private:
    void Queue(std::uint32_t id, Action action) {
      const bool pressed = g_mouse.buttons[0] == MOUSE_BUTTON_PRESSED;
      cui::Defer([this, id, action, pressed, uid = m_uid, party = m_party] {
        auto* window = g_windowMgr.messengerGroupWnd;
        if (!window || window->Uid() != uid || (window->mode == MESSENGER_TAB_PARTY) != party) return;
        if (action != Action::Select && g_session.m_lockMouse) return;
        const auto* member = Select(*window, id, party);
        if (!member) return;
        m_selectedId = id;
        switch (action) {
        case Action::Select:
          if (pressed && !member->offline) {
            if (auto* game = g_modeMgr.GetGameMode()) {
              // ProcessMouse suppressed this press for the world. TargetActorByAid tests it for targeted skills.
              const int saved = std::exchange(g_mouse.buttons[0], MOUSE_BUTTON_PRESSED);
              game->TargetActorByAid(static_cast<int>(member->accountId));
              g_mouse.buttons[0] = saved;
            }
          }
          break;
        case Action::Talk:
          if (!PendingName(member->name)) {
            window->SendMsg(nullptr, UM_COMMAND, ID_TALK, 0, 0, 0);
            auto chat = g_windowMgr.namedWindows.find(member->name);
            if (chat != g_windowMgr.namedWindows.end()) {
              g_windowMgr.Promote(chat->second);
              PlaceBeside(chat->second, true);
            }
          }
          break;
        case Action::Menu:
          if (!g_windowMgr.macroBlackListCheckWnd) window->SendMsg(nullptr, UM_MAKEMENU, 0, 0, 0, 0);
          break;
        case Action::Remove:
          if (!party) window->SendMsg(nullptr, UM_COMMAND, ID_DELETE_FRIEND, 0, 0, 0);
          break;
        case Action::Pin:
          if (party && !member->offline && !g_session.FindMiniPartyRecord(static_cast<int>(id)).active) {
            window->OpenMiniPartyWnd(g_windowMgr.FindMiniPartyCell(), *member);
          }
          break;
        case Action::Unpin:
          if (party) g_windowMgr.CloseMiniPartyWindow(static_cast<int>(id));
          break;
        }
      });
    }

    void Add(Rml::DataModelHandle h, Rml::Event& event, const Rml::VariantList&) {
      if (event == Rml::EventId::Change && !event.GetParameter<bool>("linebreak", false)) {
        cui::Set(h, "feedback", m_feedback, std::string{});
        return;
      }
      const auto name = cui::FromUtf8(m_recipient);
      // RequestAddFriend copies all 24 bytes, even for short names. Never truncate a multibyte name.
      std::array<char, 24> field{};
      if (name.empty() || name.size() >= field.size() || cui::ToUtf8(name.c_str()) != m_recipient) {
        cui::Set(h, "feedback", m_feedback, std::string("Enter a valid character name (up to 23 bytes)."));
        return;
      }
      std::memcpy(field.data(), name.data(), name.size());
      // Clear only after RmlUi has finished the change event (including its two-way data-value binding).
      cui::Defer([this, h, field, uid = m_uid] {
        auto* window = g_windowMgr.messengerGroupWnd;
        if (!window || window->Uid() != uid || window->mode != MESSENGER_TAB_FRIEND || g_session.m_lockMouse || !g_modeMgr.GetGameMode()) return;
        const auto submitted = cui::ToUtf8(field.data());
        if (m_recipient != submitted) return;
        g_windowMgr.RequestAddFriend(field.data());
        cui::Set(h, "feedback", m_feedback, "Request sent to " + submitted + ".");
        cui::Set(h, "recipient", m_recipient, std::string{});
      });
    }

    void Resize(Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList&) {
      const float y = event.GetUnprojectedMouseScreenPos().y / cui::g_settings.scale;
      if (event == Rml::EventId::Dragstart) {
        m_resizeOffset = m_height + kNativeChrome - y;
        return;
      }
      const int height = static_cast<int>(m_resizeOffset + y);
      cui::Defer([height] {
        if (auto* window = g_windowMgr.messengerGroupWnd) {
          window->SendMsg(nullptr, UM_RESIZE, RESIZE_BOTTOM_RIGHT, window->geometry.width, height, 0);
          PlaceCompanion(*window);
        }
      });
    }

    std::vector<Member> m_members;
    std::uint32_t m_uid = 0, m_selectedId = 0, m_drag = 0;
    int m_online = 0, m_friendCount = 0, m_partyCount = 0, m_selected = -1, m_hovered = -1, m_height = 0;
    float m_resizeOffset = 0;
    bool m_party = false, m_locked = false, m_compact = false;
    std::string m_title, m_partyName, m_recipient, m_feedback;
  };
}

std::unique_ptr<cui::Window> cui::MakeFriends() {
  return std::make_unique<Friends>();
}

std::string cui::FriendsSheet() {
  return R"(
.cui-friends { width: 360dp; }
.cui-friends .cui-title-text { margin-right: 64dp; }
.cui-friends .cui-tabs, .friend-row, .friend-main, .friend-add, .friend-actions { display: flex; align-items: center; }
.friend-total { margin-left: auto; margin-right: 4dp; }
.friend-row { padding: 2dp 3dp; margin-bottom: 2dp; border-radius: 5dp; }
.friend-row:hover { background-color: #HOVER; }
.friend-row.selected { background-color: #ACCENT44; }
.friend-main { min-width: 0; flex: 1; cursor: pointer; min-height: 28dp; }
.friend-main.draggable { drag: drag; }
.friend-main * { pointer-events: none; }
.friend-job { width: 28dp; height: 28dp; margin-right: 6dp; }
.friend-dot { width: 8dp; height: 8dp; border-radius: 4dp; margin: 0 9dp 0 5dp; background-color: #3fb950; }
.friend-text { min-width: 0; flex: 1; line-height: 18dp; }
.friend-text div { white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }
.friend-row.offline .friend-dot { background-color: #MUTED; }
.friend-row.offline .friend-job { opacity: 0.5; }
.friend-row.offline .friend-text { color: #MUTED; }
.friend-state { width: 90dp; margin: 0 4dp; text-align: center; }
.friend-lead { color: #TEXT; font-weight: bold; }
.friend-state .cui-gauge { margin: 1dp 0; }
.compact .friend-state .cui-gauge { height: 5dp; }
.compact .friend-state .cui-gauge-text { display: none; }
.friend-pin { width: 41dp; padding: 0; margin: 0; font-size: 12dp; text-align: center; }
.friend-pin.pinned { background-color: #ACCENT66; }
.friend-menu { background-color: #HOVER; line-height: 22dp; font-weight: bold; }
.friend-menu:hover { background-color: #ACCENT66; }
.friend-add { gap: 5dp; margin: 4dp 0; }
.friend-add input { flex: 1; min-width: 0; height: 20dp; padding: 3dp 6dp; background-color: #TRACK; color: #TEXT; border: 1dp #BORDER; border-radius: 5dp; }
.friend-add input:focus { border-color: #ACCENT; }
.friend-add .cui-button { background-color: #ACCENT; color: #ffffff; }
.friend-add .cui-button:hover { background-color: #ACCENTcc; }
.friend-actions { gap: 4dp; flex-wrap: wrap; margin-top: 6dp; padding-top: 6dp; border-top: 1dp #BORDER; }
.friend-add .cui-button, .friend-actions .cui-button { margin: 0; white-space: nowrap; }
.friend-actions .cui-button { flex: 1 0 auto; text-align: center; }
.friend-actions .disabled { pointer-events: none; opacity: 0.45; }
.friend-hint { position: relative; margin: 4dp 20dp 0 0; line-height: 20dp; }
.friend-resize { position: absolute; bottom: -6dp; right: -28dp; width: 28dp; line-height: 26dp; text-align: center; drag: drag; cursor: ns-resize; }
.friend-resize:hover { color: #TEXT; background-color: #HOVER; }
)";
}
