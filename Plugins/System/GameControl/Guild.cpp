#include "ActionArgs.h"
#include "Client/Mode/GameModeEnums.h"
#include "Client/Replay/Replay.h"
#include "Contents/Actors/ActorEnums.h"
#include "Contents/Actors/GameActor.h"
#include "Contents/Actors/Pc.h"
#include "Contents/Configuration/ServiceConfiguration.h"
#include "Contents/Configuration/ServiceEnums.h"
#include "Contents/World/World.h"
#include "Network/Packets/NoticeEnums.h"
#include "UI/Acceptance/UIJoinPartyAcceptWnd.h"
#include "UI/Guild/UIGuildWnd.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"
#include "Utility/Text/TextTokens.h"

namespace gamecontrol {
namespace {
  void RequireGuild() {
    if (!g_guildInfo.m_guildId) throw runtime_error("The character is not in a guild.");
  }

  void RequireMaster() {
    RequireGuild();
    if (!g_guildInfo.isMaster) throw runtime_error("Only the guild master can do that.");
  }

  void RequireTab(int tab) {
    // UIGuildWnd::SendMsg checks these four permissions on tab changes.
    constexpr int masks[] = {0, 1, 2, 0, 16, 128};
    if (masks[tab] && !(g_guildInfo.guildTabBitmask & masks[tab])) throw runtime_error("Guild tab not permitted.");
  }

  int TabNumber(const std::string& name) {
    if (name == "info") return GUILD_TAB_INFO;
    if (name == "members") return GUILD_TAB_MEMBERS;
    if (name == "positions") return GUILD_TAB_POSITIONS;
    if (name == "skills") return GUILD_TAB_SKILLS;
    if (name == "expulsions") return GUILD_TAB_BANISHED;
    if (name == "notice") return GUILD_TAB_NOTICE;
    throw invalid_argument("Unknown guild tab.");
  }

  std::string AllowEmpty(const Json& args, const char* field, size_t limit) {
    if (Has(args, field) && args.at(field).is_string() && args.at(field).as_string_view().empty()) return {};
    return Text(args, field, limit);
  }

  std::string Reason(const Json& args) {
    return Has(args, "reason") ? AllowEmpty(args, "reason", g_inlineCharset ? 36 : 39) : std::string();
  }

  const GuildInfo::Member& Member(const Json& args) {
    RequireGuild();
    RequireTab(GUILD_TAB_MEMBERS);
    const int id = Int(args, "character_id", 1);
    for (const auto& member : g_guildInfo.m_members) {
      if (member.characterId == id && member.accountId) return member;
    }
    throw runtime_error("Member not found; refresh the guild member list.");
  }

  const GuildInfo::Member& OtherMember(const Json& args) {
    const auto& member = Member(args);
    const auto id = static_cast<std::uint32_t>(member.characterId);
    if (id == g_session.m_gid || !member.positionId || id == g_guildInfo.masterCharacterId)
      throw invalid_argument("Choose a member other than yourself or the guild master.");
    return member;
  }

  CGameActor& Target(CGameMode& game, unsigned id) {
    auto* actor = game.scene->GetGameActorByAID(id);
    if (!actor || actor->objectType != PC_TYPE || id == g_session.m_aid) throw runtime_error("Choose another visible player.");
    return *actor;
  }

  Json Reply(UIChooseSellBuyWnd* window, const Json& args) {
    if (!window) throw runtime_error("No matching guild invitation is pending.");
    if (Has(args, "guild_id") && Integer(args, "guild_id", 1, UINT_MAX) != window->identity)
      throw runtime_error("The invitation is from a different guild.");
    if (!Has(args, "accept")) throw invalid_argument("Specify accept.");
    window->SendMsg(nullptr, UM_COMMAND, Bool(args, "accept", false) ? ID_OK : ID_CANCEL, 0, 0, 0);
    return Ok();
  }

  Json SetMemberPosition(CGameMode& game, const GuildInfo::Member& member, int position) {
    if (!g_guildInfo.pendingMemberPositions.empty() || (g_windowMgr.guildMemberManageWnd && !g_windowMgr.guildMemberManageWnd->membersByCharacterId.empty()))
      throw runtime_error("Finish pending guild member changes first.");
    // The native handler serializes and clears this map synchronously.
    g_guildInfo.pendingMemberPositions.emplace(member.characterId, GuildMemberManageEntry{member.accountId, static_cast<int>(member.characterId), position});
    game.SendMsg(MM_REQ_CHANGE_MEMBERPOS, 0, 0, 0, 0);
    return Ok();
  }

  Json Propose(CGameMode& game, const Json& args, bool hostile) {
    RequireMaster();
    const auto id = static_cast<unsigned>(Integer(args, "id", 1, UINT_MAX));
    const int guild = Target(game, id).GetGdid();
    if (!guild || guild == g_guildInfo.m_guildId) throw runtime_error("Choose a visible player in another guild.");
    for (const auto& relation : g_guildInfo.relatedGuilds) {
      if (relation.guildId == guild && relation.relation == int(hostile)) throw runtime_error("This guild relation already exists.");
    }
    game.SendMsg(hostile ? MM_REQ_HOSTILE_GUILD : MM_REQ_ALLY_GUILD, static_cast<int>(id), 0, 0, 0);
    return Ok();
  }

  Json EndRelation(CGameMode& game, const Json& args, int relation) {
    RequireMaster();
    const int id = Int(args, "guild_id", 1);
    for (const auto& guild : g_guildInfo.relatedGuilds) {
      if (guild.guildId == id && guild.relation == relation) {
        game.SendMsg(MM_REQ_DELETE_RELATED_GUILD, id, relation, 0, 0);
        return Ok();
      }
    }
    throw runtime_error("No such guild relation; refresh guild info.");
  }

  const CSkillInfo& GuildSkill(const Json& args) {
    RequireMaster();
    const int id = Int(args, "skill", 10000, 10019);
    for (const auto& skill : g_session.m_additionalSkills) {
      if (skill.id == id && skill.available) return skill;
    }
    throw runtime_error("Guild skill unavailable; refresh guild skills.");
  }

  int Castle(const Json& args) {
    RequireGuild();
    const int id = Int(args, "castle_id", 1, 255);
    for (int castle : g_guildInfo.agitIds) if (castle == id) return id;
    throw runtime_error("The castle is not on the guild's list.");
  }

  UIGuildInfoManageWnd& EmblemWindow() {
    RequireMaster();
    auto* window = g_windowMgr.guildInfoManageWnd;
    if (!window || window->m_guildId != static_cast<unsigned>(g_guildInfo.m_guildId)) throw runtime_error("Open your guild info tab first.");
    return *window;
  }
}

Json GuildState(CGameMode&, const Json&) {
  const auto& guild = g_guildInfo;
  Json result(jsoncons::json_object_arg, {{"guild_id", guild.m_guildId}, {"name", Utf8(guild.guildName)},
      {"invitation_guild_id", g_windowMgr.joinGuildAcceptWnd ? g_windowMgr.joinGuildAcceptWnd->identity : 0u},
      {"alliance_guild_id", g_windowMgr.allyGuildAcceptWnd ? g_windowMgr.allyGuildAcceptWnd->identity : 0u}});
  if (!guild.m_guildId) return result;
  result.insert_or_assign("master", Utf8(guild.masterName));
  result.insert_or_assign("master_character_id", guild.masterCharacterId);
  result.insert_or_assign("is_master", guild.isMaster != 0);
  result.insert_or_assign("can_invite", guild.canInvite != 0);
  result.insert_or_assign("can_expel", guild.canExpel != 0);
  result.insert_or_assign("tab_permissions", guild.guildTabBitmask);
  result.insert_or_assign("level", guild.guildLevel);
  result.insert_or_assign("experience", guild.exp);
  result.insert_or_assign("next_experience", guild.nextExp);
  result.insert_or_assign("points", guild.points);
  result.insert_or_assign("member_count", guild.memberCount);
  result.insert_or_assign("max_members", guild.maxMemberCount);
  result.insert_or_assign("online_count", guild.onlineMemberCount);
  result.insert_or_assign("average_level", guild.memberAverageLevel);
  result.insert_or_assign("subject", Utf8(guild.subject));
  result.insert_or_assign("notice", Utf8(guild.notice));
  result.insert_or_assign("skill_points", g_session.m_guildSkillPoint);
  Json members(jsoncons::json_array_arg), positions(jsoncons::json_array_arg), relations(jsoncons::json_array_arg);
  Json bans(jsoncons::json_array_arg), skills(jsoncons::json_array_arg), castles(jsoncons::json_array_arg);
  for (const auto& m : guild.m_members) {
    members.push_back(Json(jsoncons::json_object_arg, {{"character_id", m.characterId}, {"account_id", m.accountId}, {"name", Utf8(m.name)},
        {"position_id", m.positionId}, {"position", Utf8(m.positionName)}, {"online", m.online != 0}, {"level", m.level},
        {"job", m.job}, {"experience", m.exp}, {"memo", Utf8(m.memo)}}));
  }
  for (const auto& p : guild.positions) {
    positions.push_back(Json(jsoncons::json_object_arg, {{"position_id", p.positionId}, {"name", Utf8(p.name)}, {"tax", p.tax},
        {"invite", p.canInvite != 0}, {"expel", p.canExpel != 0}, {"storage", p.canStorage != 0}}));
  }
  for (const auto& r : guild.relatedGuilds) {
    relations.push_back(Json(jsoncons::json_object_arg, {{"guild_id", r.guildId}, {"name", Utf8(r.name)}, {"hostile", r.relation != 0}}));
  }
  for (const auto& ban : guild.bannedMembers) {
    bans.push_back(Json(jsoncons::json_object_arg, {{"name", Utf8(ban.name)}, {"reason", Utf8(ban.reason)}}));
  }
  for (const auto& skill : g_session.m_additionalSkills) {
    if (skill.available && (skill.upgradable || skill.level)) {
      skills.push_back(Json(jsoncons::json_object_arg, {{"id", skill.id}, {"name", Utf8(skill.DisplayName())}, {"level", skill.level},
          {"upgradable", skill.upgradable != 0}, {"type", skill.type}}));
    }
  }
  for (int castle : guild.agitIds) castles.push_back(castle);
  result.insert_or_assign("members", std::move(members));
  result.insert_or_assign("positions", std::move(positions));
  result.insert_or_assign("relations", std::move(relations));
  result.insert_or_assign("expulsions", std::move(bans));
  result.insert_or_assign("skills", std::move(skills));
  result.insert_or_assign("castle_ids", std::move(castles));
  return result;
}

Json GuildRefresh(CGameMode& game, const Json& args) {
  RequireGuild();
  const auto section = Text(args, "section", 16);
  if (section == "permissions") {
    game.SendMsg(MM_REQ_GUILD_MENUINTERFACE, 0, 0, 0, 0);
  } else {
    const int tab = TabNumber(section);
    if (tab == GUILD_TAB_NOTICE) throw invalid_argument("Notice is not a requestable guild section.");
    RequireTab(tab);
    int* flags[] = {&g_guildInfo.infoRequested, &g_guildInfo.membersRequested, &g_guildInfo.positionsRequested,
                    &g_guildInfo.skillsRequested, &g_guildInfo.bansRequested};
    constexpr GuildMenuRequest menus[] = {GUILD_MENU_INFO, GUILD_MENU_MEMBERS, GUILD_MENU_POSITIONS, GUILD_MENU_SKILLS, GUILD_MENU_EXPULSIONS};
    *flags[tab] = 1;
    game.SendMsg(MM_REQ_GUILD_MENU, menus[tab], 0, 0, 0);
  }
  return Ok();
}

Json GuildTabOpen(CGameMode&, const Json& args) {
  RequireGuild();
  auto* window = g_windowMgr.GetGuildWindow();
  if (!window) throw runtime_error("Open the guild window first.");
  const int tab = TabNumber(Text(args, "tab", 16));
  RequireTab(tab);
  window->SendMsg(nullptr, UM_CHANGE_GUILD_TAB, tab, 0, 0, 0);
  return Ok();
}

Json GuildCreate(CGameMode& game, const Json& args) {
  if (g_guildInfo.m_guildId || game.scene->player->hasSp == 1) throw runtime_error("Leave your guild or clan first.");
  const auto name = Text(args, "name", 23);
  // The client probes the first and last two bytes before checking the length.
  if (name.size() < 2 || name.find_first_of(" \t\r\n") != name.npos || name.compare(0, 2, "\xA1\xA1") == 0 ||
      name.compare(name.size() - 2, 2, "\xA1\xA1") == 0 || name.find("<ITEML>") != name.npos || name.find("</ITEML>") != name.npos ||
      (g_serviceType == ServiceBrazil && name.find('#') != name.npos) || g_forbiddenWords.Contains(name.c_str()))
    throw invalid_argument("Invalid guild name.");
  game.SendMsg(MM_REQ_MAKE_GUILD, reinterpret_cast<int>(name.c_str()), 0, 0, 0);
  return Ok();
}

Json GuildDisband(CGameMode& game, const Json& args) {
  RequireMaster();
  const auto name = Text(args, "name", 39);
  if (name != g_guildInfo.guildName) throw invalid_argument("Confirm with the exact current guild name.");
  game.SendMsg(MM_REQ_DISORGANIZE_GUILD, reinterpret_cast<int>(name.c_str()), 0, 0, 0);
  return Ok();
}

Json GuildInvite(CGameMode& game, const Json& args) {
  RequireGuild();
  if (!g_guildInfo.canInvite) throw runtime_error("No permission to invite guild members.");
  if (Has(args, "id") == Has(args, "name")) throw invalid_argument("Supply either id or name.");
  if (Has(args, "id")) {
    const auto id = static_cast<unsigned>(Integer(args, "id", 1, UINT_MAX));
    auto& actor = Target(game, id);
    if (actor.GetGdid() || actor.hasSp) throw runtime_error("Player already belongs to a guild or clan.");
    game.SendMsg(MM_REQ_JOIN_GUILD, static_cast<int>(id), 0, 0, 0);
  } else {
    const auto name = Text(args, "name", 23);
    if (g_session.IsGuildMemberName(name.c_str()) || name == g_session.DecodePlayerName()) throw invalid_argument("Already in your guild.");
    game.SendMsg(MM_REQ_JOIN_GUILD2, reinterpret_cast<int>(name.c_str()), 0, 0, 0);
  }
  return Ok();
}

Json GuildRespond(CGameMode& game, const Json& args) {
  if (Bool(args, "accept", false) && (g_guildInfo.m_guildId || game.scene->player->hasSp)) throw runtime_error("Already in a guild or clan.");
  return Reply(g_windowMgr.joinGuildAcceptWnd, args);
}

Json GuildAllyRespond(CGameMode&, const Json& args) {
  if (Bool(args, "accept", false)) RequireMaster();
  return Reply(g_windowMgr.allyGuildAcceptWnd, args);
}

Json GuildLeave(CGameMode& game, const Json& args) {
  RequireGuild();
  if (g_guildInfo.isMaster) throw runtime_error("Transfer guild leadership or disband the guild instead.");
  const auto reason = Reason(args);
  game.SendMsg(MM_REQ_LEAVE_GUILD, reinterpret_cast<int>(reason.c_str()), 0, 0, 0);
  return Ok();
}

Json GuildExpel(CGameMode& game, const Json& args) {
  const auto& member = OtherMember(args);
  if (!g_guildInfo.isMaster && !g_guildInfo.canExpel) throw runtime_error("No permission to expel guild members.");
  const auto reason = Reason(args);
  const std::uint32_t ids[] = {static_cast<unsigned>(g_guildInfo.m_guildId), static_cast<unsigned>(member.accountId), static_cast<unsigned>(member.characterId)};
  game.SendMsg(MM_REQ_BAN_GUILD, reinterpret_cast<int>(ids), reinterpret_cast<int>(reason.c_str()), 0, 0);
  return Ok();
}

Json GuildMemberInfo(CGameMode& game, const Json& args) {
  game.SendMsg(MM_REQ_OPEN_MEMBER_INFO, Member(args).accountId, 0, 0, 0);
  return Ok();
}

Json GuildAssignPosition(CGameMode& game, const Json& args) {
  RequireMaster();
  const auto& member = OtherMember(args);
  const int id = Int(args, "position_id", 1);
  if (id == member.positionId || !g_guildInfo.m_positions.count(id)) throw invalid_argument("Choose a different listed non-master position.");
  return SetMemberPosition(game, member, id);
}

Json GuildTransfer(CGameMode& game, const Json& args) {
  RequireMaster();
  const auto& member = OtherMember(args);
  if (Text(args, "name", 23) != member.name) throw invalid_argument("Confirm with the exact member name.");
  return SetMemberPosition(game, member, 0);
}

Json GuildEditPosition(CGameMode& game, const Json& args) {
  RequireMaster();
  RequireTab(GUILD_TAB_POSITIONS);
  if (!g_guildInfo.pendingPositionChanges.empty() || (g_windowMgr.guildPositionManageWnd && !g_windowMgr.guildPositionManageWnd->m_positionMap.empty()))
    throw runtime_error("Finish pending guild position changes first.");
  const int id = Int(args, "position_id");
  for (const auto& p : g_guildInfo.positions) {
    if (p.positionId != id) continue;
    GuildPositionEntry change = p;
    if (Has(args, "name")) change.name = Text(args, "name", 23);
    if (change.name.empty() || change.name.size() > 23) throw invalid_argument("Specify a valid position name.");
    if (Has(args, "tax")) change.tax = Int(args, "tax", 0, 50);
    change.canInvite = Bool(args, "invite", p.canInvite != 0);
    change.canExpel = Bool(args, "expel", p.canExpel != 0);
    change.canStorage = Bool(args, "storage", p.canStorage != 0);
    if (change.name == p.name && change.tax == p.tax && change.canInvite == p.canInvite && change.canExpel == p.canExpel && change.canStorage == p.canStorage)
      throw invalid_argument("No position settings changed.");
    g_guildInfo.pendingPositionChanges.emplace(id, std::move(change));
    game.SendMsg(MM_REQ_CHANGE_GUILD_POSITIONINFO, 0, 0, 0, 0);
    return Ok();
  }
  throw runtime_error("Unknown guild position; refresh positions.");
}

Json GuildSetNotice(CGameMode& game, const Json& args) {
  RequireMaster();
  RequireTab(GUILD_TAB_NOTICE);
  const auto subject = AllowEmpty(args, "subject", g_inlineCharset ? 56 : 59);
  const auto body = AllowEmpty(args, "body", g_inlineCharset ? 116 : 119);
  if (g_forbiddenWords.Contains(subject.c_str()) || g_forbiddenWords.Contains(body.c_str())) throw invalid_argument("Notice contains forbidden words.");
  game.SendMsg(MM_GUILD_NOTICE, g_guildInfo.m_guildId, reinterpret_cast<int>(subject.c_str()), reinterpret_cast<int>(body.c_str()), 0);
  return Ok();
}

Json GuildAlly(CGameMode& game, const Json& args) { return Propose(game, args, false); }
Json GuildHostile(CGameMode& game, const Json& args) { return Propose(game, args, true); }
Json GuildEndAlliance(CGameMode& game, const Json& args) { return EndRelation(game, args, 0); }
Json GuildEndHostility(CGameMode& game, const Json& args) { return EndRelation(game, args, 1); }

Json GuildRaiseSkill(CGameMode& game, const Json& args) {
  const auto& skill = GuildSkill(args);
  if (!skill.upgradable || g_session.m_guildSkillPoint < 1 || game.isReqUpgradeSkillLevel) throw runtime_error("Cannot upgrade this guild skill now.");
  game.SendMsg(MM_UPGRADE_SKILLLEVEL, skill.id, 0, 0, 0);
  return Ok();
}

Json GuildUseSkill(CGameMode& game, const Json& args) {
  const auto& skill = GuildSkill(args);
  if (skill.level <= 0 || skill.type == SKILLTYPE_PASSIVE || static_cast<size_t>(skill.id - 10000) >= g_session.extendedSkillLevels.size())
    throw runtime_error("Choose a learned active guild skill.");
  if (g_replayAnimationScaling || game.scene->player->isRiding || game.IsMenuWindowOpen() || g_windowMgr.merchantItemMyShopWnd ||
      g_windowMgr.LookupWindow(WID_COLLECTIONSYSTEMWND)) throw runtime_error("Cannot use a guild skill now.");
  const int level = g_session.UseLevel(skill.id);
  if (level < 1 || level > skill.level) throw runtime_error("Invalid selected guild skill level.");
  game.SendMsg(MM_USING_SKILL, reinterpret_cast<int>(&skill), level, 0, 0);
  return Ok();
}

Json GuildCastleMove(CGameMode& game, const Json& args) {
  const int id = Castle(args);
  if (g_session.GetSiegeMode() == 1) throw runtime_error("Castle travel is unavailable on this map.");
  if (!Bool(args, "confirm_cost", false)) throw invalid_argument("Confirm travel charges with confirm_cost=true.");
  game.SendMsg(MM_REQ_MOVE_GUILD_AGIT, id, 0, 0, 0);
  return Ok();
}

Json GuildCastleInvestment(CGameMode& game, const Json& args) {
  game.SendMsg(MM_REQ_AGIT_INVESTMENT, Castle(args), 0, 0, 0);
  return Ok();
}

Json GuildEmblems(CGameMode&, const Json&) {
  auto& window = EmblemWindow();
  window.SendMsg(nullptr, UM_COMMAND, ID_CHANGE_GUILE_EMBLEM, 0, 0, 0);
  Json files(jsoncons::json_array_arg);
  for (const auto& name : window.emblemFiles) files.push_back(Utf8(name));
  return files;
}

Json GuildSetEmblem(CGameMode&, const Json& args) {
  auto& window = EmblemWindow();
  const auto name = Text(args, "name", MAX_PATH - 1);
  int index = 0;
  for (const auto& file : window.emblemFiles) {
    if (file == name) {
      window.SendMsg(nullptr, UM_COMBOBOX_SELECTED, index, 0, 0, 0);
      return Json(jsoncons::json_object_arg, {{"submitted_to_client", true}, {"name", Utf8(name)}});
    }
    ++index;
  }
  throw invalid_argument("Choose an exact filename from game_guild_emblems.");
}
}
