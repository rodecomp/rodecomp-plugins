#include "ActionArgs.h"
#include "Client/Mode/GameModeEnums.h"
#include "Client/Replay/Replay.h"
#include "Contents/Configuration/ServiceOptions.h"
#include "Contents/Events/RouletteMgr.h"
#include "UI/Events/UIRoulletteWnd.h"
#include "UI/GameSettings/TalkType.h"
#include "Contents/Actors/ActorEnums.h"
#include "Contents/Actors/GameActor.h"
#include "Contents/Actors/ActorStateFlags.h"
#include "Contents/Actors/Pc.h"
#include "Contents/Camera/Camera.h"
#include "Contents/Clan/ClanInfo.h"
#include "Contents/CashEmotion/CashEmotionMgr.h"
#include <timeapi.h>
#include "Contents/Sound/SoundMgr.h"
#include "Render/Projection/RenderProjection.h"
#include "UI/Repute/UIReputeWnd.h"
#include "Network/Connection/Connection.h"
#include "Network/Packets/PacketId.h"
#include "Network/Packets/NoticeEnums.h"
#include "Contents/Configuration/ServiceConfiguration.h"
#include "Contents/Configuration/ServiceEnums.h"
#include "Contents/World/World.h"
#include "UI/Buttons/UIRadioBtn.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/Events/UICheckAttendanceWnd.h"
#include "UI/Menu/UIMenuIconWnd.h"
#include "UI/Replay/UIReplayRECControlWnd.h"
#include "UI/Shop/UIBank_NewWnd.h"
#include "UI/Items/UICollectionSystemWnd.h"
#include "UI/Items/UIEquipWnd.h"
#include "UI/Items/UIItemCollectionWnd.h"
#include "UI/ProbabilityTable/UIProbabilityTable.h"
#include "UI/Edit/UIEditBoxEx.h"
#include "UI/Lists/UITabControl.h"
#include "UI/Acceptance/AcceptanceEnums.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

namespace gamecontrol {
namespace {
  UIWindow& RequireWindow(WindowId id) {
    auto* window = g_windowMgr.LookupWindow(id);
    if (!window) throw runtime_error("The required window is not open.");
    return *window;
  }

  Json Command(WindowId id, int command) {
    RequireWindow(id).SendMsg(nullptr, UM_COMMAND, command, 0, 0, 0);
    return Ok();
  }

  Json Menu(int command) {
    if (g_replayAnimationScaling) throw runtime_error("This action is unavailable during replay.");
    return Command(WID_MENUICONWND, command);
  }

  Json MenuWindow(const Json& args, WindowId id, int command) {
    const bool open = Bool(args, "open", true);
    if (open != (g_windowMgr.LookupWindow(id) != nullptr)) Menu(command);
    return Json(jsoncons::json_object_arg, {{"open", g_windowMgr.LookupWindow(id) != nullptr}});
  }

  bool RequiredBool(const Json& args, const char* name) {
    if (!Has(args, name)) throw invalid_argument(std::string(name) + " is required.");
    return Bool(args, name, false);
  }

  Json Transfer(CGameMode& game, const Json& args, bool deposit) {
    auto& bank = static_cast<UIBank_NewWnd&>(RequireWindow(WID_BANK_NEWWND));
    if (game.IsMenuWindowOpen() || !bank.m_amountEdit) throw runtime_error("Bank transactions are blocked.");
    const int amount = Int(args, "amount", 1);
    const long long source = deposit ? g_session.m_zeny : g_session.m_bankBalance;
    const long long destination = deposit ? g_session.m_bankBalance : g_session.m_zeny;
    if (amount > source || destination > INT_MAX - amount) throw invalid_argument("Insufficient funds or destination balance limit exceeded.");
    const auto text = std::to_string(amount);
    bank.m_amountEdit->SetText(text.c_str());
    if (text != bank.m_amountEdit->Text()) throw runtime_error("The bank did not accept the exact amount.");
    return Command(WID_BANK_NEWWND, deposit ? ID_BANK_DEPOSIT : ID_BANK_WITHDRAW);
  }

  Json Playback(int command) {
    const int state = Replay::Instance().state;
    if (state != REPLAY_STATE_PLAYING && state != REPLAY_STATE_PLAYBACK_PAUSED) throw runtime_error("No replay is playing.");
    auto& window = RequireWindow(WID_REPLAYCONTROLWND);
    const bool toggle = command == ID_PAUSE_REPLAY || command == ID_RESUME_REPLAY;
    // The start button is ID_PAUSE_REPLAY, the pause button ID_RESUME_REPLAY.
    if (toggle && (command == ID_PAUSE_REPLAY) == (state == REPLAY_STATE_PLAYING)) return Ok();
    window.SendMsg(nullptr, UM_COMMAND, command, 0, 0, 0);
    if (toggle) window.SendMsg(nullptr, UM_REFRESHBUTTON, 0, 0, 0, 0);
    return Ok();
  }
}

Json Resurrect(CGameMode& game, const Json&) {
  if (!game.isPlayerDead) throw runtime_error("The player is alive.");
  return Command(WID_REBIRTHWND, ID_REBIRTH);
}

Json RouletteOpen(CGameMode&, const Json&) {
  return g_windowMgr.roulletteWnd ? Ok() : Command(WID_OPENROULLETTEWND, ID_STATUS);
}

Json RouletteState(CGameMode&, const Json&) {
  const auto& window = static_cast<UIRoulletteWnd&>(RequireWindow(WID_ROULLETTEWND));
  const auto& r = *g_rouletteMgr;
  return Json(jsoncons::json_object_arg, {{"gold", r.m_goldPoint}, {"silver", r.m_silverPoint}, {"bronze", r.m_bronzePoint},
    {"stage", r.m_stage}, {"spinning", r.m_spinning != 0}, {"can_spin", window.m_enabled == 1}, {"claimable", r.m_resultShown == 1}});
}

Json RouletteSpin(CGameMode&, const Json&) {
  if (static_cast<UIRoulletteWnd&>(RequireWindow(WID_ROULLETTEWND)).m_enabled != 1) throw runtime_error("Spin unavailable.");
  return Command(WID_ROULLETTEWND, ID_ROULETTE_GENERATE);
}

Json RouletteClaim(CGameMode&, const Json&) {
  RequireWindow(WID_ROULLETTEWND);
  if (g_rouletteMgr->m_resultShown != 1) throw runtime_error("No prize available.");
  return Command(WID_ROULLETTEWND, ID_ROULETTE_RECEIVE_ITEM);
}

Json RouletteClose(CGameMode&, const Json&) {
  RequireWindow(WID_ROULLETTEWND);
  if (g_rouletteMgr->m_spinning) throw runtime_error("Wait for the spin to finish.");
  return Command(WID_ROULLETTEWND, ID_CLOSE);
}

Json PlayerOptions(CGameMode&, const Json&) {
  Json result(jsoncons::json_object_arg);
#define GC_OPTION(handler, name, label, type) result.insert_or_assign(name, ServiceOptions::Get(type));
#include "Options.inc"
#undef GC_OPTION
  return result;
}

static Json SetSwitch(CGameMode& game, const Json& args, int type) {
  const bool enabled = RequiredBool(args, "enabled");
  if (ServiceOptions::Get(type) != enabled) game.SendMsg(MM_PROCESS_TALK_TYPE, type, 0, 0, 0);
  if (ServiceOptions::Get(type) != enabled) throw runtime_error("This setting could not be changed on this client.");
  return Json(jsoncons::json_object_arg, {{"enabled", enabled}});
}

#define GC_OPTION(handler, name, label, type) Json handler(CGameMode& game, const Json& args) { return SetSwitch(game, args, type); }
#include "Options.inc"
#undef GC_OPTION

static Json Volume(CGameMode& game, const Json& args, int type) {
  std::string parts[3] = {std::to_string(Int(args, "volume", 0, 127))};
  game.SendMsg(MM_PROCESS_TALK_TYPE, type, reinterpret_cast<int>(parts), 0, 0);
  return Ok();
}

Json MusicVolume(CGameMode& game, const Json& args) { return Volume(game, args, TT_BVOLUME); }
Json SoundVolume(CGameMode& game, const Json& args) { return Volume(game, args, TT_VOLUME); }

Json HuntingList(CGameMode& game, const Json&) {
  game.SendMsg(MM_REQ_HUNTING, 0, 0, 0, 0);
  return Ok();
}

Json StarPlaceRespond(CGameMode&, const Json& args) {
  return Command(WID_STARPLACEACCEPTWND, RequiredBool(args, "accept") ? ID_OK : ID_CANCEL);
}

Json CollectionState(CGameMode&, const Json&) {
  const auto& window = static_cast<CUICollectionSystemWnd&>(RequireWindow(WID_COLLECTIONSYSTEMWND));
  return Json(jsoncons::json_object_arg, {{"id", window.collectionId}, {"ready", window.animationIndex == 0}});
}

Json CollectionTry(CGameMode&, const Json& args) {
  auto& window = static_cast<CUICollectionSystemWnd&>(RequireWindow(WID_COLLECTIONSYSTEMWND));
  if (window.animationIndex != 0 || window.collectionId != Int(args, "id")) throw runtime_error("Collection is busy or has changed.");
  window.OnLBtnDown(0, 0);
  return Ok();
}

static CView& ViewFor(CGameMode& game) {
  if (!game.camera) throw runtime_error("No active camera.");
  return *game.camera;
}

Json CameraState(CGameMode& game, const Json&) {
  const auto& c = ViewFor(game).camera;
  return Json(jsoncons::json_object_arg, {{"yaw", c.yaw}, {"pitch", c.pitch}, {"distance", c.distance},
    {"target_yaw", c.desiredYaw}, {"target_pitch", c.desiredPitch}, {"target_distance", c.desiredDistance}});
}

Json CameraRotate(CGameMode& game, const Json& args) {
  auto& yaw = ViewFor(game).camera.desiredYaw;
  const float next = yaw + Int(args, "degrees", -360, 360);
  if (game.hasViewParameters) yaw = std::clamp(next, float(game.viewParameters[3]), float(game.viewParameters[4]));
  else if (!game.canRotateView) yaw = std::clamp(next, game.fixedLongitude - 20.f, game.fixedLongitude + 20.f);
  else yaw = next;
  g_soundMgr->SetListenerYaw(yaw);
  return CameraState(game, args);
}

Json CameraTilt(CGameMode& game, const Json& args) {
  auto& c = ViewFor(game).camera;
  const float range = game.canRotateView ? 20.f : g_projectionDepthOffset;
  const float low = game.hasViewParameters ? float(game.viewParameters[7]) : -45.f - range;
  const float high = game.hasViewParameters ? float(game.viewParameters[6]) : range - (c.desiredDistance <= g_serviceOptionJitterScale ? 45.f : 70.f);
  c.desiredPitch = g_cameraPitch = std::min(high, std::max(low, c.desiredPitch + Int(args, "degrees", -90, 90)));
  return CameraState(game, args);
}

Json CameraZoom(CGameMode& game, const Json& args) {
  auto& distance = ViewFor(game).camera.desiredDistance;
  const float low = game.hasViewParameters ? float(game.viewParameters[0]) : g_cameraMinDistance;
  const float high = game.hasViewParameters ? low + game.viewParameters[1] : (game.canRotateView ? g_serviceOptionJitterScale : g_cameraBaseDistance);
  distance = g_cameraDistance = std::min(high, std::max(low, distance + Int(args, "delta", -1000, 1000)));
  return CameraState(game, args);
}

Json CameraReset(CGameMode& game, const Json& args) {
  auto& c = ViewFor(game).camera;
  c.desiredYaw = game.hasViewParameters ? float(game.viewParameters[5]) : (game.canRotateView ? 0.f : game.fixedLongitude);
  c.desiredPitch = g_cameraPitch = game.hasViewParameters ? float(game.viewParameters[8]) : -50.f;
  c.desiredDistance = g_cameraDistance = game.hasViewParameters ? float(game.viewParameters[2]) : g_cameraBaseDistance;
  g_soundMgr->SetListenerYaw(c.desiredYaw);
  return CameraState(game, args);
}

Json ClanInfo(CGameMode&, const Json&) {
  if (!g_clanInfo || !g_clanInfo->m_hasClan) return Json::null();
  const auto& clan = *g_clanInfo;
  Json relations(jsoncons::json_array_arg);
  for (const auto& entry : clan.m_relations) relations.push_back(Json(jsoncons::json_object_arg, {{"name", Utf8(entry.name)}, {"kind", entry.kind}}));
  return Json(jsoncons::json_object_arg, {{"id", clan.m_clanId}, {"name", Utf8(clan.m_clanName)}, {"master", Utf8(clan.m_masterName)},
    {"map", Utf8(clan.m_mapName)}, {"online", clan.m_connectedMembers}, {"members", clan.m_totalMembers}, {"relations", std::move(relations)}});
}

Json ClanWindow(CGameMode&, const Json& args) {
  if (Bool(args, "open", true)) g_windowMgr.EnsureWindow(WID_CLANINFOMANAGEWND);
  else g_windowMgr.CloseWindow(WID_CLANINFOMANAGEWND);
  return Json(jsoncons::json_object_arg, {{"open", g_windowMgr.LookupWindow(WID_CLANINFOMANAGEWND) != nullptr}});
}

Json ReputeList(CGameMode&, const Json&) {
  const auto& window = static_cast<UIReputeWnd&>(RequireWindow(WID_REPUTEWND));
  Json rows(jsoncons::json_array_arg);
  const auto start = (window.m_page - 1) * window.m_perPage;
  for (unsigned i = start; i < window.m_reputes.size() && i - start < window.m_perPage; ++i) {
    const auto& row = *window.m_reputes[i];
    rows.push_back(Json(jsoncons::json_object_arg, {{"name", Utf8(row.name)}, {"points", row.point}, {"updated", row.updated}}));
  }
  return Json(jsoncons::json_object_arg, {{"page", window.m_page}, {"pages", window.m_pageCount}, {"points", window.m_totalPoints}, {"rows", std::move(rows)}});
}

Json ReputePage(CGameMode& game, const Json& args) {
  auto& window = static_cast<UIReputeWnd&>(RequireWindow(WID_REPUTEWND));
  const int page = Int(args, "page", 1, window.m_pageCount);
  window.ClearUpdated();
  window.SetPage(page);
  window.Invalidate();
  return ReputeList(game, args);
}

Json ReputeSearch(CGameMode& game, const Json& args) {
  auto& window = static_cast<UIReputeWnd&>(RequireWindow(WID_REPUTEWND));
  const auto query = Has(args, "text") ? Text(args, "text", 128) : std::string();
  window.m_searchEdit->SetText(query.c_str());
  if (window.m_searchEdit->Text() != query) throw invalid_argument("Search text too long.");
  window.SendMsg(nullptr, UM_COMMAND, ID_SEARCH, 0, 0, 0);
  return ReputeList(game, args);
}

Json EmotePacks(CGameMode&, const Json&) {
  auto& mgr = *g_cashEmotionMgr;
  Json packs(jsoncons::json_array_arg);
  const auto now = mgr.GetServerTime();
  for (const auto& [id, pack] : mgr.packs) {
    packs.push_back(Json(jsoncons::json_object_arg, {{"id", id}, {"name", Utf8(pack.name)}, {"price", pack.price},
      {"owned", id == mgr.BasePackId() || mgr.IsOwnedPack(id)}, {"available", pack.IsAvailable(now)}}));
  }
  return Json(jsoncons::json_object_arg, {{"base", mgr.BasePackId()}, {"payment_item", mgr.purchaseItemId}, {"packs", std::move(packs)}});
}

Json EmoteList(CGameMode&, const Json& args) {
  auto& mgr = *g_cashEmotionMgr;
  const int pack = Has(args, "pack") ? Int(args, "pack") : mgr.BasePackId();
  const auto found = mgr.emotionOrder.find(pack);
  if (found == mgr.emotionOrder.end()) throw invalid_argument("Unknown emote pack.");
  Json entries(jsoncons::json_array_arg);
  for (int id : found->second) entries.push_back(Json(jsoncons::json_object_arg, {{"id", id}, {"name", Utf8(mgr.GetEmotionName(pack, id))}}));
  return entries;
}

Json EmotePlay(CGameMode& game, const Json& args) {
  const int pack = Int(args, "pack", 0, 65535);
  const int id = Int(args, "emotion", 0, 65535);
  if (game.isEmotionRequested || timeGetTime() <= game.emotionRequestTick + 2500U) throw runtime_error("Emote cooldown active.");
  game.SendMsg(MM_REQ_EMOTION, id, pack, 0, 0);
  if (!game.isEmotionRequested) throw runtime_error("The client refused the emote.");
  return Ok();
}

Json EmoteBuy(CGameMode&, const Json& args) {
  const int pack = Int(args, "pack", 1);
  const int price = Int(args, "price");
  auto& mgr = *g_cashEmotionMgr;
  if (pack == mgr.BasePackId() || mgr.IsOwnedPack(pack) || !mgr.IsPackAvailable(mgr.GetServerTime(), pack) || mgr.GetPackPrice(pack) != price)
    throw runtime_error("Pack unavailable, owned or priced differently.");
  if (price > g_session.GetInventoryItemCount(mgr.purchaseItemId)) throw runtime_error("Not enough payment items.");
  auto& window = RequireWindow(WID_CASHEMOTIONLISTWND);
  window.SendMsg(nullptr, UM_TOGGLEPUSH, pack, 0, 0, 0);
  window.SendMsg(nullptr, UM_COMMAND, ID_CASHEMOTION_BUY, 0, 0, 0);
  return Json(jsoncons::json_object_arg, {{"requested", true}});
}


Json StatusPanel(CGameMode&, const Json& args) { return MenuWindow(args, WID_STATUSWND, ID_STATUS); }
Json EquipmentPanel(CGameMode&, const Json& args) { return MenuWindow(args, WID_EQUIPWND, ID_EQUIP); }
Json SkillPanel(CGameMode&, const Json& args) { return MenuWindow(args, WID_SKILLLISTWND, ID_SKILL); }
Json QuestPanel(CGameMode&, const Json& args) { return MenuWindow(args, WID_RENEWQUESTUI, ID_QUEST); }
Json OptionsPanel(CGameMode&, const Json& args) { return MenuWindow(args, WID_ESCOPTIONWND, ID_OPTION); }

Json EmotePanel(CGameMode&, const Json& args) {
  if (Bool(args, "open", true)) g_windowMgr.EnsureWindow(WID_CASHEMOTIONLISTWND);
  else g_windowMgr.CloseWindow(WID_CASHEMOTIONLISTWND);
  return Json(jsoncons::json_object_arg, {{"open", g_windowMgr.LookupWindow(WID_CASHEMOTIONLISTWND) != nullptr}});
}

Json GuildPanel(CGameMode&, const Json& args) {
  const bool open = Bool(args, "open", true);
  const auto visible = [] { return g_windowMgr.LookupWindow(WID_GUILDWND) || g_windowMgr.LookupWindow(WID_GUILDHELPERWND); };
  if (visible() != open) Menu(MENUICON_GUILD);
  return Json(jsoncons::json_object_arg, {{"open", visible()}});
}

static Json Probabilities() {
  auto& table = static_cast<CUIProbabilityTable&>(RequireWindow(WID_PROBABILITYTABLE));
  Json rows(jsoncons::json_array_arg);
  for (const auto& entry : table.m_list->data) rows.push_back(Json(jsoncons::json_object_arg, {{"name", Utf8(entry.name)}, {"probability", entry.probability}}));
  return Json(jsoncons::json_object_arg, {{"item", table.m_itemId}, {"selected", static_cast<int>(table.m_list->selected)}, {"entries", std::move(rows)}});
}

Json ItemProbabilities(CGameMode&, const Json&) {
  auto& item = static_cast<UIItemCollectionWnd&>(RequireWindow(WID_ITEMCOLLECTIONWND));
  if (!item.m_helpButton || item.m_helpButton->geometry.visible == WINDOW_HIDDEN || item.m_helpButton->Disabled()) throw runtime_error("No probability table offered for this item.");
  item.SendMsg(item.m_helpButton, UM_COMMAND, ID_HELP, 0, 0, 0);
  return Probabilities();
}

Json ProbabilitySearch(CGameMode&, const Json& args) {
  auto& table = static_cast<CUIProbabilityTable&>(RequireWindow(WID_PROBABILITYTABLE));
  table.m_searchEdit->SetText(Text(args, "text", 8));
  table.Search();
  return Probabilities();
}

Json ProbabilityClose(CGameMode&, const Json&) {
  if (!g_windowMgr.CloseWindow(WID_PROBABILITYTABLE)) throw runtime_error("No probability table open.");
  return Ok();
}

static Json EscCommand(int command) {
  auto* window = g_windowMgr.EnsureWindow(WID_ESCOPTIONWND);
  if (!window) throw runtime_error("Game options unavailable.");
  window->SendMsg(nullptr, UM_COMMAND, command, 0, 0, 0);
  return Ok();
}

Json ExitGame(CGameMode&, const Json&) { return EscCommand(ID_QUIT); }
Json GameSettingsOpen(CGameMode&, const Json&) { return EscCommand(ID_OPEN_GAME_SETTINGS); }
Json HotkeysOpen(CGameMode&, const Json&) { return EscCommand(ID_OPEN_HOTKEY); }

Json BankOpen(CGameMode&, const Json&) {
  return g_windowMgr.bankNewWnd ? Ok() : Menu(MENUICON_BANK);
}

Json BankState(CGameMode&, const Json&) {
  RequireWindow(WID_BANK_NEWWND);
  return Json(jsoncons::json_object_arg, {{"balance", g_session.m_bankBalance}, {"zeny", g_session.m_zeny}});
}

Json BankDeposit(CGameMode& game, const Json& args) { return Transfer(game, args, true); }
Json BankWithdraw(CGameMode& game, const Json& args) { return Transfer(game, args, false); }
Json BankClose(CGameMode&, const Json&) { return Command(WID_BANK_NEWWND, ID_CLOSE); }

Json AttendanceOpen(CGameMode&, const Json&) {
  return g_windowMgr.LookupWindow(WID_CHECKATTENDANCEWND) ? Ok() : Menu(MENUICON_ATTENDANCE);
}

Json AttendanceState(CGameMode&, const Json&) {
  const auto& window = static_cast<UICheckAttendanceWnd&>(RequireWindow(WID_CHECKATTENDANCEWND));
  return Json(jsoncons::json_object_arg, {{"days", window.m_checkedDays}, {"rewards", window.m_rewardCount}, {"claimable", window.m_blinking != 0}});
}

Json AttendanceClaim(CGameMode&, const Json&) {
  if (!static_cast<UICheckAttendanceWnd&>(RequireWindow(WID_CHECKATTENDANCEWND)).m_blinking) throw runtime_error("No attendance reward is available.");
  return Command(WID_CHECKATTENDANCEWND, ID_OK);
}

Json AttendanceClose(CGameMode&, const Json&) { return Command(WID_CHECKATTENDANCEWND, ID_CLOSE); }

Json UserCount(CGameMode& game, const Json&) {
  if (g_serviceType == ServiceTaiwan || g_serviceType == ServiceChina || g_serviceType == ServiceMalaysia || g_serviceType == ServiceSingapore) throw runtime_error("User count unavailable on this service.");
  game.SendMsg(MM_REQ_NUM_USER, 0, 0, 0, 0);
  return Ok();
}

Json GaugeToggle(CGameMode& game, const Json&) {
  game.SendMsg(MM_TOGGLE_PLAYERGAGE, 0, 0, 0, 0);
  return Json(jsoncons::json_object_arg, {{"visible", game.playerGaugeWindow != nullptr}});
}

Json Ranking(CGameMode& game, const Json& args) {
  const auto category = Text(args, "category", 16);
  const int type = category == "blacksmith" ? RANKING_POINT_BLACKSMITH : category == "alchemist" ? RANKING_POINT_ALCHEMIST :
                   category == "taekwon" ? RANKING_POINT_TAEKWON : category == "killer" ? RANKING_POINT_KILLER : -1;
  if (type < 0) throw invalid_argument("Unknown ranking category.");
  game.SendMsg(MM_REQ_RANKING, type, 0, 0, 0);
  return Ok();
}

static UIEquipWnd& SelectEquipmentTab(unsigned page) {
  auto& window = static_cast<UIEquipWnd&>(RequireWindow(WID_EQUIPWND));
  if (!window.m_tabs || page >= window.m_tabs->labels.size()) throw runtime_error("Equipment tab unavailable.");
  if (window.m_page != page) window.m_tabs->SelectTab(page);
  return window;
}

Json EquipmentPage(CGameMode&, const Json& args) {
  const auto page = Text(args, "page", 12);
  if (page == "normal") SelectEquipmentTab(EQUIPMENT_PAGE_NORMAL);
  else if (page == "costume") SelectEquipmentTab(EQUIPMENT_PAGE_COSTUME);
  else if (page == "title") SelectEquipmentTab(EQUIPMENT_PAGE_TITLE);
  else if (page == "damage") SelectEquipmentTab(EQUIPMENT_PAGE_DAMAGE_SKIN);
  else throw invalid_argument("Unknown equipment page.");
  return Ok();
}

Json TakeOffAll(CGameMode&, const Json& args) {
  const bool costume = Bool(args, "costume", false);
  if (!(costume ? g_session.CountDistinctCostumeItems() : g_session.CountDistinctEquippedItems())) throw runtime_error("This set is empty.");
  SelectEquipmentTab(costume ? EQUIPMENT_PAGE_COSTUME : EQUIPMENT_PAGE_NORMAL);
  return Command(WID_EQUIPWND, ID_TAKEOFF_ALL);
}

Json CostumeVisibility(CGameMode& game, const Json& args) {
  game.SendMsg(MM_CONFIG_CALL, RequiredBool(args, "visible"), 0, 0, 0);
  return Ok();
}

Json DamageSkins(CGameMode&, const Json&) {
  const auto& window = static_cast<UIEquipWnd&>(RequireWindow(WID_EQUIPWND));
  Json names(jsoncons::json_array_arg);
  for (const auto& name : window.m_damageSkinNames) names.push_back(Utf8(name));
  return Json(jsoncons::json_object_arg, {{"skins", std::move(names)}, {"index", g_session.m_damageSkinIndex}, {"mode", g_session.m_damageSkinMode}});
}

Json ApplyDamageSkin(CGameMode&, const Json& args) {
  const int index = Int(args, "index", 0, g_session.damageSkinCount - 1);
  const int mode = Int(args, "mode", 0, 3);
  auto& window = SelectEquipmentTab(EQUIPMENT_PAGE_DAMAGE_SKIN);
  if (static_cast<unsigned>(index) >= window.m_damageSkinNames.size()) throw runtime_error("Skin unavailable.");
  window.m_selectedSlot = index;
  window.SendMsg(window.damageSkinRadios[mode], UM_COMMAND, ID_RADIOBTN, 0, 0, 0);
  return Command(WID_EQUIPWND, ID_APPLY);
}

Json EquipmentProperties(CGameMode&, const Json& args) {
  const bool open = Bool(args, "open", true);
  if (open != (g_windowMgr.LookupWindow(WID_EQUIPMENTPROPERTIESWND) != nullptr)) Command(WID_EQUIPWND, ID_EQUIPMENT_PROPERTIES);
  return Json(jsoncons::json_object_arg, {{"open", g_windowMgr.LookupWindow(WID_EQUIPMENTPROPERTIESWND) != nullptr}});
}

Json EquipmentVisibility(CGameMode& game, const Json& args) {
  game.SendMsg(MM_OPEN_EQUIPEDITEM_CHANGE, RequiredBool(args, "visible"), 0, 0, 0);
  return Ok();
}

Json EmotionMacro(CGameMode&, const Json& args) {
  const unsigned index = Int(args, "slot", 1, 10) - 1;
  const auto& slots = g_session.m_emotionHotkeys;
  if (index >= slots.size() || slots[index].empty() || slots[index].size() >= 256) throw runtime_error("No usable macro in that slot.");
  g_windowMgr.SendEmotionHotkey(index);
  return Ok();
}

Json FamilyState(CGameMode&, const Json&) {
  return Json(jsoncons::json_object_arg, {{"couple", g_windowMgr.LookupWindow(WID_COUPLEACCEPTWND) != nullptr},
    {"adoption", g_windowMgr.LookupWindow(WID_BABYACCEPTWND) != nullptr}, {"confirmation", g_windowMgr.LookupWindow(WID_BABYACCEPTWND2) != nullptr}});
}

static unsigned PlayerTarget(CGameMode& game, const Json& args) {
  const auto aid = static_cast<unsigned>(Integer(args, "target", 1, UINT_MAX));
  auto* actor = game.scene->GetGameActorByAID(aid);
  if (g_replayAnimationScaling || g_windowMgr.itemStoreWnd || !actor || actor->objectType != PC_TYPE || aid == g_session.m_aid ||
      actor->storedActorEntry == 1 || !g_session.IsPlayerJob(actor->job) || g_session.IsAllyActor(aid, actor->job) == 1 ||
      !game.nameCard.Contains(aid) || game.ActorName(aid).empty()) throw runtime_error("Choose an available player in sight.");
  return aid;
}

Json InspectPlayer(CGameMode& game, const Json& args) {
  const auto aid = PlayerTarget(game, args);
  const auto flags = game.scene->player->GetStateFlags();
  if (IsHiding(flags) || IsCloaking(flags)) throw runtime_error("Equipment inspection unavailable while hidden.");
  // MENUID_VIEW_OTHERUSER_EQUIPWND uses a packed request local to GameMode.cpp.
#pragma pack(push, 1)
  struct InspectRequest { std::int16_t id; std::uint32_t aid; };
#pragma pack(pop)
  const InspectRequest packet{ID_CZ_EQUIPWIN_MICROSCOPE, aid};
  auto& connection = GetRagConnection();
  if (connection.GetPacketSize(packet.id) != sizeof packet || !connection.Send(sizeof packet, &packet)) throw runtime_error("Inspection request failed.");
  return Ok();
}

Json InspectedEquipment(CGameMode&, const Json&) {
  RequireWindow(WID_EQUIPWND_VIEWOTHER_1);
  const auto slots = [](const auto& items) {
    Json result(jsoncons::json_array_arg);
    for (const auto& item : items) result.push_back(item.itemIndex > 0 ? ItemJson(item) : Json::null());
    return result;
  };
  const auto& name = g_session.m_equipViewName;
  return Json(jsoncons::json_object_arg, {{"name", Utf8(std::string(name, strnlen(name, sizeof name)))},
    {"equipment", slots(g_session.alternateEquippedItems)}, {"costume", slots(g_session.alternateCostumeItems)}});
}

Json CloseInspection(CGameMode&, const Json&) { return Command(WID_EQUIPWND_VIEWOTHER_1, ID_CLOSE); }

Json AdoptInvite(CGameMode& game, const Json& args) {
  const auto aid = PlayerTarget(game, args);
  if (!g_session.IsPartyRecommendTarget(aid)) throw runtime_error("The client does not offer adoption for this player.");
  game.SendMsg(MM_REQ_JOIN_BABY, static_cast<int>(aid), 0, 0, 0);
  return Ok();
}

Json AdoptRespond(CGameMode&, const Json& args) { return Command(WID_BABYACCEPTWND, RequiredBool(args, "accept") ? ID_OK : ID_CANCEL); }
Json AdoptConfirm(CGameMode&, const Json& args) { return Command(WID_BABYACCEPTWND2, RequiredBool(args, "accept") ? ID_OK : ID_CANCEL); }
Json CoupleRespond(CGameMode&, const Json& args) { return Command(WID_COUPLEACCEPTWND, RequiredBool(args, "accept") ? ID_OK : ID_CANCEL); }

Json ReplayStatus(CGameMode&, const Json&) {
  const auto& replay = Replay::Instance();
  return Json(jsoncons::json_object_arg, {{"state", replay.state}, {"speed", replay.speed}, {"elapsed", replay.elapsed},
    {"recording", replay.state == REPLAY_STATE_RECORDING}, {"paused", replay.state == REPLAY_STATE_PLAYBACK_PAUSED}});
}

Json RecordStart(CGameMode&, const Json&) {
  if (Replay::Instance().state != REPLAY_STATE_IDLE) throw runtime_error("The replay system is busy.");
  if (!g_windowMgr.LookupWindow(WID_REPLAYRECCONTROLWND)) Menu(MENUICON_REC);
  auto& rec = static_cast<UIReplayRECControlWnd&>(RequireWindow(WID_REPLAYRECCONTROLWND));
  if (rec.replayPathEnabled) throw runtime_error("Select automatic replay naming before recording.");
  rec.SendMsg(nullptr, UM_COMMAND, ID_START_REPLAY_RECORDING, 0, 0, 0);
  if (Replay::Instance().state != REPLAY_STATE_RECORDING) throw runtime_error("The client could not start recording.");
  return Ok();
}

Json RecordStop(CGameMode& game, const Json&) {
  if (Replay::Instance().state != REPLAY_STATE_RECORDING) throw runtime_error("No recording is running.");
  if (g_windowMgr.LookupWindow(WID_REPLAYRECCONTROLWND)) return Command(WID_REPLAYRECCONTROLWND, ID_STOP_REPLAY_RECORDING);
  game.SendMsg(MM_STOP_REPLAY_RECORDING, 0, 0, 0, 0);
  return Ok();
}

Json ReplayPause(CGameMode&, const Json&) { return Playback(ID_RESUME_REPLAY); }
Json ReplayResume(CGameMode&, const Json&) { return Playback(ID_PAUSE_REPLAY); }
Json ReplayRestart(CGameMode&, const Json&) { return Playback(ID_RESTART_REPLAY); }
Json ReplayExit(CGameMode&, const Json&) { return Playback(ID_EXIT_REPLAY); }
Json ReplayFaster(CGameMode&, const Json&) { return Playback(ID_INCREASE_REPLAY_SPEED); }
Json ReplaySlower(CGameMode&, const Json&) { return Playback(ID_DECREASE_REPLAY_SPEED); }

Json Tips(CGameMode&, const Json& args) { return MenuWindow(args, WID_TIPBOXWND, MENUICON_TIP); }
Json Guide(CGameMode&, const Json& args) { return MenuWindow(args, WID_ADVENTUREGUIDE, MENUICON_ADVENTURE_GUIDE); }
Json Reputation(CGameMode&, const Json& args) { return MenuWindow(args, WID_REPUTEWND, MENUICON_REPUTE); }
Json HotkeyGuide(CGameMode&, const Json& args) { return MenuWindow(args, WID_HOTKEYGUIDEWND, ID_OPEN_HOTKEY); }
}
