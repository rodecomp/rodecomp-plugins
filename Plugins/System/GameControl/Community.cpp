#include "ActionArgs.h"

#include "Contents/Actors/GameActor.h"
#include "Contents/Configuration/ServiceConfiguration.h"
#include "Contents/Configuration/ServiceEnums.h"
#include "Contents/Messenger/MessengerMember.h"
#include "Contents/Messenger/MessengerWindows.h"
#include "Contents/Messenger/WhisperBlockMgr.h"
#include "Contents/Party/AdventurerAgencyMgr.h"
#include "Contents/Tables/ForbiddenWords.h"
#include "Contents/World/World.h"
#include "UI/Acceptance/UIAutoMessageWnd.h"
#include "UI/Buttons/UICheckBox.h"
#include "UI/Chat/UIChatRoomMakeWnd.h"
#include "UI/Chat/UIChatRoomWnd.h"
#include "UI/Chat/UIWhisperWnd.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/GameSettings/TalkType.h"
#include "UI/Lists/UIComboBoxDefWnd.h"
#include "UI/Lists/UIMemberListBox.h"
#include "UI/Party/UIAdvenPartyBoardWnd.h"
#include "UI/Party/UIRequestJoinPartyWnd.h"
#include "UI/Party/UISeekPartyMBWnd.h"
#include "UI/Party/UISeekPartyWnd.h"
#include "UI/Status/UIJobListWnd.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

#include <timeapi.h>

// Exported service-option callbacks (ServiceOptionActions.cpp has no corresponding header).
void EnableWhisperBlock();
void DisableWhisperBlock();
void SendWhisperBlockPacket();

namespace gamecontrol {
namespace {
  std::string Line(const Json& args, const char* field, std::size_t limit) {
    auto value = Text(args, field, limit);
    if (Utf8(value) != args.at(field).as_string_view() || value.find_first_of("\r\n") != value.npos) {
      throw invalid_argument(std::string(field) + " must be one line representable in the client's encoding.");
    }
    return value;
  }

  bool RequiredBool(const Json& args, const char* field) {
    if (!Has(args, field)) throw invalid_argument(std::string(field) + " is required.");
    return Bool(args, field, false);
  }

  void RequireLeader() {
    if (!g_session.partyLeader || g_session.m_partyMembers.empty()) throw runtime_error("Only the party leader can do this.");
  }

  const MessengerMember& OtherMember(const Json& args) {
    RequireLeader();
    const auto name = Line(args, "name", 24);
    for (const auto& member : g_session.m_partyMembers) {
      if (member.valid && member.name == name && member.accountId != g_session.m_aid) return member;
    }
    throw runtime_error("Choose another party member from game_social.");
  }

  CAdventurerAgencyMgr& Agency() {
    if (!g_adventurerAgencyMgr || !g_adventurerAgencyMgr->enabled) throw runtime_error("The adventurer agency is unavailable.");
    return *g_adventurerAgencyMgr;
  }

  CAdventurerAgencyMgr& IdleAgency() {
    auto& agency = Agency();
    if (agency.pending) throw runtime_error("Wait for the previous agency request to finish.");
    return agency;
  }

  void ReadListing(const Json& args, CAdvenPartyInfo& info, bool recruit) {
    info.minimumLevel = Has(args, "min_level") ? Int(args, "min_level", 1, 999) : 1;
    info.maximumLevel = Has(args, "max_level") ? Int(args, "max_level", info.minimumLevel, 999) : 999;
    info.type = Has(args, "activity") ? Int(args, "activity", 0, 6) : 0;
    info.characterName = g_session.DecodePlayerName();
    if (Has(args, "memo")) {
      info.memo = Line(args, "memo", recruit ? 24 : 150);
      if (recruit && g_forbiddenWords.Contains(info.memo.c_str())) throw invalid_argument("The client rejects this memo.");
    }
    if (Has(args, "roles")) {
      const auto& roles = args.at("roles");
      if (!roles.is_array()) throw invalid_argument("roles must be an array.");
      for (const auto& role : roles.array_range()) {
        if (role == "tank") info.tanker = true;
        else if (role == "healer") info.healer = true;
        else if (role == "dealer") info.dealer = true;
        else if (role == "assist") info.assist = true;
        else throw invalid_argument("Unknown party role.");
      }
    }
  }

  UIWhisperWnd& Conversation(const std::string& name) {
    const auto found = g_windowMgr.namedWindows.find(name);
    if (found == g_windowMgr.namedWindows.end() || found->second->geometry.id != WID_WHISPERWND) {
      throw runtime_error("No open conversation with that name.");
    }
    return *static_cast<UIWhisperWnd*>(found->second);
  }

  UIChatRoomWnd& Room(bool owner = false) {
    auto* room = g_windowMgr.chatRoomWnd;
    if (!room) throw runtime_error("Not in a chat room.");
    if (owner) {
      const auto self = room->memberRoles.find(g_session.DecodePlayerName());
      if (self == room->memberRoles.end() || self->second != CHAT_ROOM_ROLE_OWNER) throw runtime_error("Only the room owner can do this.");
    }
    return *room;
  }

  std::string RoomMember(const Json& args) {
    auto& room = Room(true);
    auto name = Line(args, "name", 24);
    const auto target = room.memberRoles.find(name);
    if (target == room.memberRoles.end() || target->second != CHAT_ROOM_ROLE_MEMBER) throw runtime_error("Choose another room member.");
    return name;
  }

  Json RoomInfo(const ChatRoomTitleInfo& room) {
    return Json(jsoncons::json_object_arg, {{"id", static_cast<std::uint32_t>(room.id)}, {"title", Utf8(room.title)},
      {"private", room.type == CHAT_ROOM_TYPE_PRIVATE}, {"waiting_room", room.type == CHAT_ROOM_TYPE_NPC_WAITING_ROOM},
      {"count", room.memberCount}, {"limit", room.memberLimit}});
  }

  void ReadRoom(const Json& args, ChatRoomSetting& setting) {
    setting.title = Line(args, "title", 36);
    if (g_forbiddenWords.Contains(setting.title.c_str()) || (g_serviceType == ServiceAmerica && !g_session.ValidateCharacterName(setting.title.c_str()))) {
      throw invalid_argument("The client rejects this title.");
    }
    setting.limit = Int(args, "limit", 2, 20);
    if (setting.limit != 2 && setting.limit != 3 && setting.limit % 5) throw invalid_argument("limit must be 2, 3, 5, 10, 15 or 20.");
    if (Has(args, "password")) {
      setting.password = Line(args, "password", 8);
      if (setting.password.size() < 4) throw invalid_argument("Private rooms require a 4-8 byte password.");
    }
    setting.isPublic = setting.password.empty();
    setting.memberCount = 0;
    setting.roomId = -1;
  }

  void RequireOutsideRoom(CGameMode& game) {
    if (g_windowMgr.chatRoomWnd) throw runtime_error("Already in a chat room.");
    if (game.isWaitingEnterRoom && timeGetTime() <= game.chatRoomRequestTick + 1000U) throw runtime_error("Room entry is pending.");
  }

  UISeekPartyListWnd& BookingList() {
    if (!g_windowMgr.seekPartyListWnd) g_windowMgr.EnsureWindow(WID_SEEKPARTYLISTWND);
    if (!g_windowMgr.seekPartyListWnd) throw runtime_error("Party booking list unavailable.");
    return *g_windowMgr.seekPartyListWnd;
  }

  void SelectOption(UIWindow& window, UIComboBoxDefWnd* combo, int index) {
    combo->Select(index);
    window.SendMsg(combo, UM_COMBOBOX_SELECTED, index, 0, 0, 0);
  }

  std::uint64_t BookingJobs(const Json& args) {
    if (!Has(args, "jobs") || !args.at("jobs").is_array() || args.at("jobs").empty() || args.at("jobs").size() > 6) {
      throw invalid_argument("Choose 1-6 booking jobs.");
    }
    std::uint64_t jobs = 0;
    for (const auto& job : args.at("jobs").array_range()) {
      if (!job.is_uint64() || job.as<std::uint64_t>() < 1 || job.as<std::uint64_t>() > 63) throw invalid_argument("Invalid booking job id.");
      const auto bit = std::uint64_t{1} << job.as<unsigned>();
      if (jobs & bit) throw invalid_argument("Duplicate booking job id.");
      jobs |= bit;
    }
    return jobs;
  }
}

Json PartyExpel(CGameMode& game, const Json& args) {
  const auto& member = OtherMember(args);
  game.SendMsg(MM_REQ_EXPEL_GROUP_MEMBER, reinterpret_cast<int>(member.name.c_str()), 0, 0, 0);
  return Ok();
}

Json PartyTransfer(CGameMode& game, const Json& args) {
  const auto& member = OtherMember(args);
  if (member.offline) throw runtime_error("The new leader must be online.");
  game.SendMsg(MM_GROUP_CHANGE_MASTER, member.accountId, 0, 0, 0);
  return Ok();
}

Json PartySettings(CGameMode& game, const Json& args) {
  RequireLeader();
  const int exp = Bool(args, "share_exp", g_session.partyExpShare == 1);
  const int pickup = Bool(args, "shared_pickup", g_session.partyItemCollect != 0);
  const int share = Bool(args, "even_share", g_session.partyItemDistribute != 0);
  if (Has(args, "share_exp") || Has(args, "shared_pickup") || Has(args, "even_share")) {
    if (exp != g_session.partyExpShare || pickup != g_session.partyItemCollect || share != g_session.partyItemDistribute) {
      game.SendMsg(MM_GROUPINFO_CHANGE_V2, exp, pickup, share, 0);
    }
  }
  return Json(jsoncons::json_object_arg, {{"share_exp", exp != 0}, {"shared_pickup", pickup != 0}, {"even_share", share != 0}});
}

Json PartyInvitations(CGameMode& game, const Json& args) {
  game.ExecuteTalkType(RequiredBool(args, "allow") ? TT_REQ_ACCEPT_INVITE_PARTY : TT_REQ_REFUSE_INVITE_PARTY, nullptr);
  return Ok();
}

Json FriendRemove(CGameMode& game, const Json& args) {
  const auto name = Line(args, "name", 24);
  for (const auto& member : g_session.m_friends) {
    if (member.valid && member.name == name) {
      game.SendMsg(MM_DELETE_FRIEND, member.accountId, member.characterId, 0, 0);
      return Ok();
    }
  }
  throw runtime_error("Choose a friend from game_social.");
}

Json FriendGreet(CGameMode&, const Json& args) {
  if (g_session.m_friends.empty() || g_session.IsBerserkActive()) throw runtime_error("Cannot greet friends now.");
  auto message = Has(args, "text") ? Line(args, "text", 220) : std::string();
  std::string draft;
  draft.swap(g_windowMgr.chatInputText);
  g_session.HiFriends(message.empty() ? nullptr : message.data());
  draft.swap(g_windowMgr.chatInputText);
  if (!draft.empty()) throw runtime_error("The client refused a greeting.");
  return Ok();
}

Json FriendOptions(CGameMode&, const Json& args) {
  const bool friends = Bool(args, "friends", g_session.m_autoOpenFriendWhisperWindow != 0);
  const bool others = Bool(args, "others", g_session.m_autoOpenWhisperWindow != 0);
  const bool sound = Bool(args, "sound", g_session.m_whisperOpenSound != 0);
  if (Has(args, "friends") || Has(args, "others") || Has(args, "sound")) {
    const bool wasOpen = g_windowMgr.friendOptionWnd != nullptr;
    if (!g_windowMgr.EnsureWindow(WID_FRIENDOPTIONWND)) throw runtime_error("Friend options unavailable.");
    auto& window = *g_windowMgr.friendOptionWnd;
    window.option2Box->SetChecked(friends);
    window.option0Box->SetChecked(others);
    window.option1Box->SetChecked(sound);
    if (!wasOpen) g_windowMgr.CloseWindow(WID_FRIENDOPTIONWND);
  }
  return Json(jsoncons::json_object_arg, {{"friends", g_session.m_autoOpenFriendWhisperWindow != 0},
    {"others", g_session.m_autoOpenWhisperWindow != 0}, {"sound", g_session.m_whisperOpenSound != 0}});
}

Json WhisperOpen(CGameMode&, const Json& args) {
  const auto name = Line(args, "name", 24);
  if (name == g_session.DecodePlayerName()) throw invalid_argument("Choose another character.");
  g_windowMgr.SendNotice(UIM_MAKE_WHISPER_WINDOW, reinterpret_cast<std::intptr_t>(name.c_str()), 0, 0, 0, 0);
  Conversation(name);
  return Ok();
}

Json WhisperClose(CGameMode&, const Json& args) {
  Conversation(Line(args, "name", 24)).SendMsg(nullptr, UM_COMMAND, ID_CLOSE, 0, 0, 0);
  return Ok();
}

Json WhisperHistory(CGameMode&, const Json& args) {
  const auto& log = Conversation(Line(args, "name", 24)).m_chatHistory->historyTexts;
  const std::size_t count = Has(args, "count") ? Int(args, "count", 1, 200) : 50;
  Json lines(jsoncons::json_array_arg);
  for (auto i = log.size() > count ? log.size() - count : 0; i < log.size(); ++i) lines.push_back(Utf8(log[i]));
  return lines;
}

Json WhisperSave(CGameMode&, const Json& args) {
  Conversation(Line(args, "name", 24)).WriteChatToFile();
  return Json(jsoncons::json_object_arg, {{"requested", true}});
}

Json WhisperFilters(CGameMode&, const Json&) {
  if (!g_whisperBlockMgr) throw runtime_error("Whisper filters unavailable.");
  Json names(jsoncons::json_array_arg);
  for (const auto& name : g_whisperBlockMgr->Names()) names.push_back(Utf8(name));
  return Json(jsoncons::json_object_arg, {{"blocked", std::move(names)}, {"auto_reply", g_session.m_autoReplyEnabled}});
}

Json WhisperFilter(CGameMode& game, const Json& args) {
  if (!g_whisperBlockMgr) throw runtime_error("Whisper filters unavailable.");
  auto name = Line(args, "name", 23);
  game.ExecuteTalkType(RequiredBool(args, "block") ? TT_REQ_WHISPER_PC_EX : TT_REQ_WHISPER_PC_IN, &name);
  return Ok();
}

Json WhisperFilterAll(CGameMode&, const Json& args) {
  if (!g_whisperBlockMgr) throw runtime_error("Whisper filters unavailable.");
  // TT_EX_WHISPER_ALL_BLOCK maps to DisableWhisperBlock (state 0); accepting all clears the saved names.
  if (RequiredBool(args, "block")) DisableWhisperBlock();
  else EnableWhisperBlock();
  return Ok();
}

Json WhisperRequestList(CGameMode&, const Json&) {
  SendWhisperBlockPacket();
  return Ok();
}

Json WhisperAutoReply(CGameMode& game, const Json& args) {
  if (!Has(args, "text")) {
    if (g_session.m_autoReplyEnabled) game.ExecuteTalkType(TT_AUTO_MSG_ON_OFF, nullptr);
    if (g_windowMgr.autoMessageWnd) g_windowMgr.CloseWindow(WID_AUTOMESSAGEWND);
  } else {
    const auto text = Line(args, "text", 100);
    if (!g_session.m_autoReplyEnabled) game.ExecuteTalkType(TT_AUTO_MSG_ON_OFF, nullptr);
    else g_windowMgr.EnsureWindow(WID_AUTOMESSAGEWND);
    auto* window = g_windowMgr.autoMessageWnd;
    if (!window) throw runtime_error("Auto-reply window unavailable.");
    window->m_edit->SetText(text.c_str());
    window->SendMsg(nullptr, UM_COMMAND, ID_OK, 0, 0, 0);
    if (!g_session.m_autoReplyEnabled || g_session.autoReplyText != text) throw runtime_error("Auto-reply was not applied.");
  }
  return Ok();
}

Json Chatrooms(CGameMode& game, const Json&) {
  Json visible(jsoncons::json_array_arg), current = Json::null();
  for (const auto* actor : game.scene->actors) {
    const auto* room = static_cast<const UIChatRoomTitle*>(actor->actorWindows[1]);
    if (!room || room->info.type == CHAT_ROOM_TYPE_PK_ZONE) continue;
    auto entry = RoomInfo(room->info);
    entry.insert_or_assign("actor", actor->render.accountId);
    visible.push_back(std::move(entry));
  }
  if (const auto* room = g_windowMgr.chatRoomWnd) {
    current = RoomInfo(room->info);
    Json members(jsoncons::json_array_arg);
    for (const auto& [name, role] : room->memberRoles) {
      members.push_back(Json(jsoncons::json_object_arg, {{"name", Utf8(name)}, {"owner", role == CHAT_ROOM_ROLE_OWNER}}));
    }
    current.insert_or_assign("members", std::move(members));
  }
  return Json(jsoncons::json_object_arg, {{"visible", std::move(visible)}, {"current", std::move(current)}});
}

Json ChatroomCreate(CGameMode& game, const Json& args) {
  RequireOutsideRoom(game);
  if (g_windowMgr.merchantShopMakeWnd || g_windowMgr.merchantItemMyShopWnd || g_session.IsTrickDeadActive() ||
      g_windowMgr.HasTitleAtActorCell(g_session.m_aid)) throw runtime_error("Cannot make a chat room here.");
  ChatRoomSetting setting;
  ReadRoom(args, setting);
  game.SendMsg(MM_CREATE_CHATROOM, reinterpret_cast<int>(&setting), 0, 0, 0);
  g_windowMgr.CloseWindow(WID_CHATROOMMAKEWND);
  return Ok();
}

Json ChatroomChange(CGameMode& game, const Json& args) {
  Room(true);
  ChatRoomSetting setting;
  ReadRoom(args, setting);
  game.SendMsg(MM_CHANGE_CHATROOM, reinterpret_cast<int>(&setting), 0, 0, 0);
  g_windowMgr.CloseWindow(WID_CHATROOMCHANGEWND);
  return Ok();
}

Json ChatroomJoin(CGameMode& game, const Json& args) {
  RequireOutsideRoom(game);
  const int id = Int(args, "id", 1, UINT_MAX);
  for (const auto* actor : game.scene->actors) {
    const auto* room = static_cast<const UIChatRoomTitle*>(actor->actorWindows[1]);
    if (!room || room->info.id != id || room->info.type == CHAT_ROOM_TYPE_PK_ZONE) continue;
    if ((room->info.type == CHAT_ROOM_TYPE_PRIVATE) != Has(args, "password")) throw invalid_argument("Supply a password only for a private room.");
    const auto password = Has(args, "password") ? Line(args, "password", 8) : std::string();
    game.SendMsg(MM_REQ_ENTER_ROOM, id, password.empty() ? 0 : reinterpret_cast<int>(password.c_str()), 0, 0);
    return Ok();
  }
  throw runtime_error("Choose a visible room from game_chatrooms.");
}

Json ChatroomLeave(CGameMode& game, const Json&) {
  Room();
  game.SendMsg(MM_REQ_EXIT_ROOM, 0, 0, 0, 0);
  return Ok();
}

Json ChatroomExpel(CGameMode& game, const Json& args) {
  const auto name = RoomMember(args);
  game.SendMsg(MM_REQ_EXPEL_MEMBER, reinterpret_cast<int>(name.c_str()), 0, 0, 0);
  return Ok();
}

Json ChatroomTransfer(CGameMode& game, const Json& args) {
  const auto name = RoomMember(args);
  game.SendMsg(MM_REQ_ROLE_CHANGE, reinterpret_cast<int>(name.c_str()), CHAT_ROOM_ROLE_OWNER, 0, 0);
  return Ok();
}

Json ChatroomChat(CGameMode& game, const Json& args) {
  Room();
  // TT_NORMAL_FROM_CHATROOM uses MM_CHATMSG, like public chat, without channel selection.
  return RunAction(Tool::PublicChat, args, game);
}

Json ChatroomSave(CGameMode&, const Json&) {
  Room().WriteChatToFile();
  return Json(jsoncons::json_object_arg, {{"requested", true}});
}

Json PartyBoard(CGameMode&, const Json&) {
  auto& agency = Agency();
  Json entries(jsoncons::json_array_arg), request = Json::null();
  for (const auto& info : agency.entries) {
    entries.push_back(Json(jsoncons::json_object_arg, {{"name", Utf8(info.characterName)}, {"account_id", info.accountId},
      {"character_id", info.characterId}, {"min_level", info.minimumLevel}, {"max_level", info.maximumLevel}, {"activity", info.type},
      {"memo", Utf8(info.memo)}, {"tank", info.tanker}, {"healer", info.healer}, {"dealer", info.dealer}, {"assist", info.assist}}));
  }
  if (auto* applicant = g_windowMgr.requestJoinPartyWnd) {
    request = Json(jsoncons::json_object_arg, {{"account_id", applicant->accountId}, {"character_id", applicant->characterId}});
  }
  const auto* board = g_windowMgr.advenPartyBoardWnd;
  return Json(jsoncons::json_object_arg, {{"pending", agency.pending}, {"registered", agency.registered}, {"page", board ? board->page : 0},
    {"pages", board ? board->totalPages : 0}, {"listings", std::move(entries)}, {"applicant", std::move(request)}});
}

Json PartyBrowse(CGameMode&, const Json& args) {
  IdleAgency();
  const int page = Has(args, "page") ? Int(args, "page", 1) : 1;
  if (!g_windowMgr.advenPartyBoardWnd) {
    if (page != 1) throw invalid_argument("Open the first page first.");
    if (!g_windowMgr.EnsureWindow(WID_ADVENPARTYBOARDWND)) throw runtime_error("Cannot open the party board.");
  } else {
    auto& board = *g_windowMgr.advenPartyBoardWnd;
    if (page > board.totalPages && page != 1) throw invalid_argument("No such page.");
    board.searching = false;
    board.page = page;
    board.LoadPage(page);
  }
  return Ok();
}

Json PartySearch(CGameMode&, const Json& args) {
  auto& agency = IdleAgency();
  auto* board = g_windowMgr.advenPartyBoardWnd;
  if (!board) throw runtime_error("Open the board with game_party_browse first.");
  const int page = Has(args, "page") ? Int(args, "page", 1, board->totalPages) : 1;
  CAdvenPartyInfo filter;
  ReadListing(args, filter, false);
  board->page = page;
  board->searching = true;
  agency.RequestSearch(filter, page);
  return Ok();
}

Json PartyRegister(CGameMode&, const Json& args) {
  RequireLeader();
  auto& agency = IdleAgency();
  CAdvenPartyInfo listing;
  ReadListing(args, listing, true);
  agency.RequestRegistration(listing);
  return Ok();
}

Json PartyStopRecruiting(CGameMode&, const Json&) {
  RequireLeader();
  auto& agency = IdleAgency();
  if (!agency.registered) throw runtime_error("No registered listing. Refresh the board with game_party_browse.");
  agency.RequestStop();
  return Ok();
}

Json PartyApply(CGameMode&, const Json& args) {
  auto& agency = IdleAgency();
  const auto id = Integer(args, "account_id", 1, UINT_MAX);
  if (!g_session.m_partyMembers.empty()) throw runtime_error("Already in a party.");
  for (const auto& listing : agency.entries) {
    if (listing.accountId == id && id != g_session.m_aid) {
      // CompletePartyInfo rechecks membership and level before it sends the join request.
      agency.RequestInfo(listing.accountId);
      return Ok();
    }
  }
  throw runtime_error("Choose a leader from game_party_board.");
}

Json PartyApplicantRespond(CGameMode&, const Json& args) {
  RequireLeader();
  auto* window = g_windowMgr.requestJoinPartyWnd;
  if (!window || window->characterId != Integer(args, "character_id", 1, UINT_MAX)) throw runtime_error("No matching application is pending.");
  const bool accept = RequiredBool(args, "accept");
  const bool block = Bool(args, "block_today", false);
  if (accept && block) throw invalid_argument("Only rejected applicants can be blocked.");
  window->block->SetChecked(block);
  window->SendMsg(nullptr, UM_COMMAND, accept ? REQUESTJOIN_BUTTON_ACCEPT : REQUESTJOIN_BUTTON_REJECT, 0, 0, 0);
  return Ok();
}

Json PartyBookingOptions(CGameMode&, const Json&) {
  const auto& list = BookingList();
  Json maps(jsoncons::json_array_arg), jobs(jsoncons::json_array_arg);
  for (const auto& [region, entries] : list.m_regionMaps) {
    if (region < 2) continue;
    int index = 0;
    for (const auto& entry : entries) {
      maps.push_back(Json(jsoncons::json_object_arg, {{"region", region - 1}, {"map", index++}, {"name", Utf8(entry.name)}}));
    }
  }
  int id = 1;
  for (int category = 1; category <= 8; ++category) {
    for (const auto& job : list.m_jobOptions[category]) jobs.push_back(Json(jsoncons::json_object_arg, {{"id", id++}, {"name", Utf8(job)}}));
  }
  return Json(jsoncons::json_object_arg, {{"maps", std::move(maps)}, {"jobs", std::move(jobs)}});
}

Json PartyBookings(CGameMode&, const Json&) {
  const auto& booking = g_session.m_partyBooking;
  Json entries(jsoncons::json_array_arg), jobs(jsoncons::json_array_arg);
  for (const auto& [index, entry] : booking.m_entries) {
    if (entry.isEnd) continue;
    entries.push_back(Json(jsoncons::json_object_arg, {{"index", index}, {"name", Utf8(entry.charName)}, {"leader", Utf8(entry.leaderName)},
      {"level", Utf8(entry.level)}, {"location", Utf8(entry.location)}, {"jobs", Utf8(entry.jobs)}, {"time", Utf8(entry.time)}}));
  }
  if (g_windowMgr.seekPartyWnd) {
    for (const auto& [id, selected] : g_partyBookingJobs) if (selected) jobs.push_back(id);
  }
  const auto marker = booking.m_entries.find(booking.m_lastIndex + 1);
  return Json(jsoncons::json_object_arg, {{"entries", std::move(entries)}, {"more", marker != booking.m_entries.end() && marker->second.isEnd},
    {"registered", g_windowMgr.seekPartyWnd != nullptr}, {"jobs", std::move(jobs)}});
}

Json PartyBookingSearch(CGameMode&, const Json& args) {
  const int level = Has(args, "level") ? Int(args, "level", 0, g_session.m_maxLevel) : 0;
  const int region = Has(args, "region") ? Int(args, "region", 1, 127) : 0;
  const int map = Has(args, "map") ? Int(args, "map", 0, 255) : 0;
  const int job = Has(args, "job") ? Int(args, "job", 1, 63) : -1;
  auto& list = BookingList();
  const auto found = list.m_regionMaps.find(region + 1);
  if ((!region && Has(args, "map")) || (region && (found == list.m_regionMaps.end() || map >= static_cast<int>(found->second.size())))) {
    throw invalid_argument("Choose a map from game_party_booking_options.");
  }
  if (level == list.m_filter.level && ((region << 8) | map) == list.m_filter.mapId && job == list.m_filter.job) {
    throw runtime_error("The client already has this filter. Read game_party_bookings.");
  }
  int category = 0, option = 0;
  if (job > 0) {
    category = 1;
    option = job - 1;
    while (category <= 8 && option >= static_cast<int>(list.m_jobOptions[category].size())) {
      option -= static_cast<int>(list.m_jobOptions[category++].size());
    }
    if (category > 8) throw invalid_argument("Unknown job.");
  }
  list.m_searchEdit->SetText(std::to_string(level).c_str());
  SelectOption(list, list.m_regionCombo, region);
  if (region) SelectOption(list, list.m_mapCombo, map);
  SelectOption(list, list.m_jobCategoryCombo, category);
  SelectOption(list, list.m_jobCombo, option);
  list.SendMsg(nullptr, UM_COMMAND, ID_FIND, 0, 0, 0);
  return Ok();
}

Json PartyBookingNext(CGameMode&, const Json&) {
  auto* list = g_windowMgr.seekPartyListWnd;
  auto& booking = g_session.m_partyBooking;
  const int index = booking.m_lastIndex + 1;
  const auto marker = booking.m_entries.find(index);
  if (!list || list->m_filter.level < 0 || marker == booking.m_entries.end() || !marker->second.isEnd) throw runtime_error("No further page of bookings.");
  list->SendMsg(nullptr, UM_COMMAND, SEEKPARTY_SEARCH_NEXT_PAGE, 0, 0, 0);
  booking.EraseEntry(index);
  return Ok();
}

Json PartyBookingRegister(CGameMode&, const Json& args) {
  if (g_windowMgr.seekPartyWnd) throw runtime_error("Already registered. Cancel the existing booking first.");
  const int level = Int(args, "level", 1, g_session.m_maxLevel);
  const int region = Int(args, "region", 1, 127);
  const int map = Int(args, "map", 0, 255);
  const auto jobs = BookingJobs(args);
  if (!g_windowMgr.EnsureWindow(WID_SEEKPARTYMBWND)) throw runtime_error("Booking registration is unavailable.");
  auto& window = *g_windowMgr.seekPartyMessageWnd;
  const auto found = window.m_regionMaps.find(region + 1);
  if (found == window.m_regionMaps.end() || map >= static_cast<int>(found->second.size())) throw invalid_argument("Unknown booking map.");
  window.m_levelEdit->SetText(std::to_string(level).c_str());
  SelectOption(window, window.m_regionCombo, region - 1);
  SelectOption(window, window.m_mapCombo, map);
  for (int category = 0; category < 8; ++category) {
    // Hidden categories disable SetChecked, so visit each changed category as the player would.
    for (const auto& [id, box] : window.m_jobChecks[category]) {
      const bool selected = (jobs & (std::uint64_t{1} << id)) != 0;
      if (selected != (box->geometry.state != 0)) {
        if (category != window.m_jobCategory) SelectOption(window, window.m_jobCategoryCombo, category);
        box->SetChecked(selected);
      }
    }
  }
  window.SendMsg(nullptr, UM_COMMAND, ID_OK, 0, 0, 0);
  return Ok();
}

Json PartyBookingUpdate(CGameMode&, const Json& args) {
  auto* booking = g_windowMgr.seekPartyWnd;
  if (!booking) throw runtime_error("No active party booking.");
  const auto jobs = BookingJobs(args);
  std::uint64_t available = 0;
  for (const auto& entry : g_partyBookingJobs) available |= std::uint64_t{1} << entry.first;
  if (jobs & ~available) throw invalid_argument("Select jobs from the original booking only.");
  booking->SendMsg(nullptr, UM_COMMAND, ID_CHARGE, 0, 0, 0);
  auto* window = g_windowMgr.jobListWnd;
  if (!window) throw runtime_error("Booking job list unavailable.");
  int index = 0;
  for (const auto& entry : g_partyBookingJobs) window->m_jobChecks[index++]->SetChecked((jobs & (std::uint64_t{1} << entry.first)) != 0);
  window->SendMsg(nullptr, UM_COMMAND, ID_OK, 0, 0, 0);
  return Ok();
}

Json PartyBookingAlert(CGameMode&, const Json& args) {
  const bool enabled = RequiredBool(args, "enabled");
  auto& list = BookingList();
  list.m_alarmCheck->SetChecked(enabled);
  return Json(jsoncons::json_object_arg, {{"enabled", list.m_alarmCheck->geometry.state != CHECKBOX_UNCHECKED}});
}

Json PartyBookingCancel(CGameMode&, const Json&) {
  if (!g_windowMgr.seekPartyWnd) throw runtime_error("No active party booking.");
  g_windowMgr.seekPartyWnd->SendMsg(nullptr, UM_COMMAND, ID_CLOSE, 0, 0, 0);
  return Ok();
}
}
