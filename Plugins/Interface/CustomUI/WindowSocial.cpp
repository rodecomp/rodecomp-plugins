#include "Controls.h"
#include "Client/Session/Session.h"
#include "Contents/Messenger/MessengerWindows.h"
#include "Contents/Tables/MessageTable.h"
#include "Resource/MSGSTRINGID.h"
#include "UI/Acceptance/AcceptanceEnums.h"
#include "UI/Acceptance/UIJoinPartyAcceptWnd.h"
#include "UI/Buttons/UICheckBox.h"
#include "UI/Chat/UIChatRoomMakeWnd.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/Guild/UIGuildHelperWnd.h"
#include "UI/Party/UIApplyForPartyWnd.h"
#include "UI/Party/UIPartyInfoWnd.h"
#include "UI/Party/UIPartySettingWnd.h"
#include "UI/Party/UIRequestJoinPartyWnd.h"
#include "UI/Text/UITextViewer.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/WindowId.h"

namespace {
  using namespace cui;
  std::string Viewer(UITextViewer& viewer) {
    std::string html;
    for (const auto& line : viewer.lines) {
      if (!html.empty()) html += "<br/>";
      html += RichText(line.c_str());
    }
    return html;
  }
  class Invitation final : public ControlsWindow {
  public:
    using ControlsWindow::ControlsWindow;
    std::uint64_t Stamp(UIWindow& window) const override {
      auto& w = static_cast<UIChooseSellBuyWnd&>(window);
      Hash hash; hash.Add(w.identity);
      for (const auto& line : w.viewer->lines) hash.Add(line);
      return hash.value;
    }
    void Build(Controls& c, UIWindow& window) override {
      auto& w = static_cast<UIChooseSellBuyWnd&>(window);
      c.Confirm(Viewer(*w.viewer), Command(ID_OK), Command(ID_CANCEL), "Accept", "Decline");
    }
  };

  class SocialForm final : public ControlsWindow {
    UIEditCtrl& Edit(UIWindow& w) const {
      switch (Id()) {
      case WID_PARTYINVITATIONTOWND: return *static_cast<UIPartyInvitationToWnd&>(w).m_edit;
      case WID_CREATEGUILDWND_MODE_0:
      case WID_CREATEGUILDWND_MODE_1: return *static_cast<UICreateGuildWnd&>(w).m_nameEdit;
      default: return *static_cast<UIGuildLeaveReasonDescWnd&>(w).m_reasonEdit;
      }
    }
  public:
    using ControlsWindow::ControlsWindow;
    void Build(Controls& c, UIWindow& window) override {
      auto& edit = Edit(window);
      const bool reason = Id() == WID_GUILDLEAVEREASONDESCWND || Id() == WID_GUILDBANREASONDESCWND;
      auto submit = [this](UIWindow& w) {
        Edit(w).SetText(FromUtf8(Value("entry")).c_str());
        Command(ID_OK)(w);
      };
      c.Field("entry", reason ? "Reason" : Id() == WID_PARTYINVITATIONTOWND ? "Character name" : "Guild name",
              ToUtf8(edit.Text()), edit.maximum, FieldType::Text, submit);
      c.BeginRow();
      c.Button(reason ? (Id() == WID_GUILDLEAVEREASONDESCWND ? "Leave guild" : "Expel member") : Id() == WID_PARTYINVITATIONTOWND ? "Invite" : "Create guild", submit);
      c.Button("Cancel", Command(ID_CANCEL)); c.EndRow();
    }
  };

  class GuildTips final : public ControlsWindow {
  public:
    using ControlsWindow::ControlsWindow;
    void Build(Controls& c, UIWindow& window) override {
      c.Rich(Viewer(*static_cast<UIGuildTipWnd&>(window).m_textViewer));
      c.Button("Close", Command(ID_CLOSE));
    }
  };

  class WhisperOptions final : public ControlsWindow {
  public:
    using ControlsWindow::ControlsWindow;
    std::uint64_t Stamp(UIWindow& window) const override {
      auto& w = static_cast<UIFriendOptionWnd&>(window);
      return w.option0Box->geometry.state | w.option1Box->geometry.state << 1 | w.option2Box->geometry.state << 2;
    }
    void Build(Controls& c, UIWindow& window) override {
      auto& w = static_cast<UIFriendOptionWnd&>(window);
      auto option = [&](const char* title, UICheckBox* UIFriendOptionWnd::*member) {
        c.Check(title, (w.*member)->geometry.state != 0, [member](UIWindow& window) {
          auto* box = static_cast<UIFriendOptionWnd&>(window).*member;
          box->SetChecked(!box->geometry.state);
        });
      };
      option("Open conversations automatically", &UIFriendOptionWnd::option0Box);
      option("Open conversations from friends", &UIFriendOptionWnd::option2Box);
      option("Play a sound when a conversation opens", &UIFriendOptionWnd::option1Box);
      c.Button("Done", Command(ID_CLOSE));
    }
  };

  class PartySettings final : public ControlsWindow {
    void SaveName(UIPartySettingWnd& w) {
      if (w.m_mode == PARTY_SETTING_LAYOUT_CREATE) w.m_nameEdit->SetText(FromUtf8(Value("party")).c_str());
    }
  public:
    using ControlsWindow::ControlsWindow;
    std::uint64_t Stamp(UIWindow& window) const override {
      auto& w = static_cast<UIPartySettingWnd&>(window);
      Hash hash; hash.Add(w.m_mode); hash.Add(w.m_expShare); hash.Add(w.m_itemShare); hash.Add(w.m_itemDistribute);
      hash.Add(g_session.partyLeader); return hash.value;
    }
    void Build(Controls& c, UIWindow& window) override {
      auto& w = static_cast<UIPartySettingWnd&>(window);
      auto apply = [this](UIWindow& win) { SaveName(static_cast<UIPartySettingWnd&>(win)); Command(ID_OK)(win); };
      const bool create = w.m_mode == PARTY_SETTING_LAYOUT_CREATE;
      if (create) c.Field("party", "Party name", ToUtf8(w.m_nameEdit->Text()), w.m_nameEdit->maximum, FieldType::Text, apply);
      auto choices = [&](bool exp, const char* heading) {
        c.Label(heading);
        for (int i = 0; i < 2; ++i) {
          auto* button = (exp ? w.m_expShareButtons : w.m_itemShareButtons)[i];
          auto text = exp ? (i ? MSI_EXPDIV2 : MSI_EXPDIV1) : (i ? MSI_ITEMCOLLECT2 : MSI_ITEMCOLLECT1);
          c.Check(ToUtf8(LookupMessage(text)), i == (exp ? w.m_expShare : w.m_itemShare), [this, exp, i](UIWindow& win) {
            auto& party = static_cast<UIPartySettingWnd&>(win);
            SaveName(party);
            party.SendMsg((exp ? party.m_expShareButtons : party.m_itemShareButtons)[i], UM_COMMAND, ID_RADIOBTN, 0, 0, 0);
          }, button->enabled != 0);
        }
      };
      if (w.m_mode == PARTY_SETTING_LAYOUT_EXP_SHARE) choices(true, "Experience");
      choices(false, "Item pickup");
      c.Label("Distribution: " + ToUtf8(LookupMessage(MSI_ITEMDIV1)));
      c.BeginRow(); c.Button(create ? "Create" : "Apply", apply); c.Button("Cancel", Command(ID_CANCEL)); c.EndRow();
    }
  };

  class Applicant final : public ControlsWindow {
  public:
    using ControlsWindow::ControlsWindow;
    std::uint64_t Stamp(UIWindow& window) const override {
      auto& w = static_cast<UIRequestJoinPartyWnd&>(window);
      return (std::uint64_t(w.characterId) << 1) | w.block->geometry.state;
    }
    void Build(Controls& c, UIWindow& window) override {
      auto& w = static_cast<UIRequestJoinPartyWnd&>(window);
      c.Rich(Viewer(*w.details));
      c.Label("Level " + std::to_string(w.level) + "  " + ToUtf8(g_session.GetJobName(w.job, -1)));
      c.Check("Block further requests if declined", w.block->geometry.state != 0, [](UIWindow& win) {
        auto* box = static_cast<UIRequestJoinPartyWnd&>(win).block;
        box->SetChecked(!box->geometry.state);
      });
      c.BeginRow(); c.Button("Accept", Command(REQUESTJOIN_BUTTON_ACCEPT)); c.Button("Decline", Command(REQUESTJOIN_BUTTON_REJECT)); c.EndRow();
    }
  };

  class Application final : public ControlsWindow {
  public:
    using ControlsWindow::ControlsWindow;
    std::uint64_t Stamp(UIWindow& window) const override {
      auto& info = static_cast<UIApplyForPartyWnd&>(window).info;
      Hash hash; hash.Add(info.accountId); hash.Add(info.memo); hash.Add(info.type); hash.Add(info.minimumLevel); hash.Add(info.maximumLevel);
      hash.Add(info.tanker); hash.Add(info.healer); hash.Add(info.dealer); hash.Add(info.assist); return hash.value;
    }
    void Build(Controls& c, UIWindow& window) override {
      auto& info = static_cast<UIApplyForPartyWnd&>(window).info;
      c.Label("Leader: " + ToUtf8(std::string(info.characterName).c_str()));
      c.Label(ToUtf8(UIPartyInfoWnd::TypeName(info.type)) + "  \xC2\xB7""  Levels " + std::to_string(info.minimumLevel) + "\xE2\x80\x93""" + std::to_string(info.maximumLevel));
      std::string roles;
      if (info.tanker) roles += "Tank  ";
      if (info.healer) roles += "Healer  ";
      if (info.dealer) roles += "Damage  ";
      if (info.assist) roles += "Support";
      c.Label(roles); c.Label(ToUtf8(info.memo.c_str()));
      c.BeginRow(); c.Button("Apply", Command(ID_APPLY)); c.Button("Whisper", Command(ID_WHISPER_PARTY_LEADER)); c.Button("Close", Command(ID_CLOSE)); c.EndRow();
    }
  };

  class RoomSettings final : public ControlsWindow {
    void Copy(UIChatRoomMakeWnd& w) {
      w.m_titleEdit->SetText(FromUtf8(Value("room")).c_str());
      if (auto password = Value("password"); !password.empty()) w.m_passwordEdit->SetText(FromUtf8(password).c_str());
    }
  public:
    using ControlsWindow::ControlsWindow;
    std::uint64_t Stamp(UIWindow& window) const override {
      auto& w = static_cast<UIChatRoomMakeWnd&>(window);
      return w.m_limit * 2 + w.m_public;
    }
    void Build(Controls& c, UIWindow& window) override {
      auto& w = static_cast<UIChatRoomMakeWnd&>(window);
      auto apply = [this](UIWindow& window) { Copy(static_cast<UIChatRoomMakeWnd&>(window)); Command(ID_OK)(window); };
      c.Field("room", "Room name", ToUtf8(w.m_titleEdit->Text()), w.m_titleEdit->maximum, FieldType::Text, apply);
      c.Label("Member limit"); c.BeginRow();
      for (size_t i = 0; i < w.m_limits.size(); ++i) {
        c.Tab(std::to_string(w.m_limits[i]), w.m_limit == w.m_limits[i], [this, i](UIWindow& window) {
          auto& room = static_cast<UIChatRoomMakeWnd&>(window);
          Copy(room); room.m_listKind = 0;
          room.SendMsg(nullptr, UM_COMBOBOX_SELECTED, i, 0, 0, 0);
        });
      }
      c.EndRow();
      c.Check("Private room", w.m_public == 1, [this](UIWindow& window) {
        auto& room = static_cast<UIChatRoomMakeWnd&>(window);
        Copy(room);
        room.SendMsg(room.m_publicButtons[!room.m_public], UM_COMMAND, ID_RADIOBTN, 0, 0, 0);
      });
      c.Field("password", "Private room password (4-8 bytes; leave empty to keep)", "", w.m_passwordEdit->maximum, FieldType::Password, apply);
      c.BeginRow(); c.Button(Id() == WID_CHATROOMMAKEWND ? "Create room" : "Save changes", apply); c.Button("Cancel", Command(ID_CANCEL)); c.EndRow();
    }
  };
}

#define SOCIAL_WINDOW(Name, Type, Id, Key, Title) \
  std::unique_ptr<cui::Window> cui::Make##Name() { return std::make_unique<Type>(Id, Key, Title); }
SOCIAL_WINDOW(PartyInvite, Invitation, WID_JOINPARTYACCEPTWND, "partyinvite", "Party invitation")
SOCIAL_WINDOW(GuildInvite, Invitation, WID_JOINGUILDACCEPTWND, "guildinvite", "Guild invitation")
SOCIAL_WINDOW(AllianceInvite, Invitation, WID_ALLYGUILDACCEPTWND, "allianceinvite", "Alliance proposal")
SOCIAL_WINDOW(FriendInvite, Invitation, WID_JOINFRIENDACCEPTWND, "friendinvite", "Friend request")
SOCIAL_WINDOW(CoupleInvite, Invitation, WID_COUPLEACCEPTWND, "coupleinvite", "Couple request")
SOCIAL_WINDOW(Adoption, Invitation, WID_BABYACCEPTWND, "adoption", "Adoption request")
SOCIAL_WINDOW(AdoptionConfirm, Invitation, WID_BABYACCEPTWND2, "adoptionconfirm", "Confirm adoption")
SOCIAL_WINDOW(PartyInviteTo, SocialForm, WID_PARTYINVITATIONTOWND, "inviteplayer", "Invite to party")
SOCIAL_WINDOW(CreateGuild, SocialForm, WID_CREATEGUILDWND_MODE_0, "createguild", "Create guild")
SOCIAL_WINDOW(CreateGuildAlt, SocialForm, WID_CREATEGUILDWND_MODE_1, "createguildalt", "Create guild")
SOCIAL_WINDOW(GuildLeave, SocialForm, WID_GUILDLEAVEREASONDESCWND, "guildleave", "Leave guild")
SOCIAL_WINDOW(GuildExpel, SocialForm, WID_GUILDBANREASONDESCWND, "guildexpel", "Expel member")
SOCIAL_WINDOW(GuildTips, GuildTips, WID_GUILDTIPWND, "guildtips", "Guild guide")
SOCIAL_WINDOW(WhisperOptions, WhisperOptions, WID_FRIENDOPTIONWND, "whisperoptions", "Whisper settings")
SOCIAL_WINDOW(PartySettings, PartySettings, WID_PARTYSETTINGWND_PARTYCOUNT, "partysettings", "Party settings")
SOCIAL_WINDOW(CreateParty, PartySettings, WID_PARTYSETTINGWND_HEIGHT_220, "createparty", "Create party")
SOCIAL_WINDOW(Applicant, Applicant, WID_REQUESTJOINPARTYWND, "applicant", "Party application")
SOCIAL_WINDOW(Application, Application, WID_APPLYFORPARTYWND, "application", "Join party")
SOCIAL_WINDOW(CreateRoom, RoomSettings, WID_CHATROOMMAKEWND, "createroom", "Create chat room")
SOCIAL_WINDOW(ChangeRoom, RoomSettings, WID_CHATROOMCHANGEWND, "changeroom", "Chat room settings")
#undef SOCIAL_WINDOW
