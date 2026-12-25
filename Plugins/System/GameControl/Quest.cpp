#include "ActionArgs.h"
#include "Client/Application/Launcher.h"
#include "Client/Replay/Replay.h"
#include "Client/Session/MemorialDungeonState.h"
#include "Contents/Actors/ActorEnums.h"
#include "Contents/Actors/Pc.h"
#include "Contents/Items/ItemId.h"
#include "Contents/Map/PrivateAirplaneMgr.h"
#include "Contents/Map/TownInfoMgr.h"
#include "Contents/Navigation/NavigationManager.h"
#include "Contents/Quest/RenewQuestMgr.h"
#include "Contents/World/World.h"
#include "File/FileEnumeration.h"
#include "Network/Connection/Connection.h"
#include "UI/Achievement/UIAchWnd.h"
#include "UI/Buttons/UIBitmapButton.h"
#include "UI/Buttons/UICheckBox.h"
#include "UI/Buttons/UIRadioButton.h"
#include "UI/Chat/UINewChatWnd.h"
#include "UI/Dialogs/UIEditctrlWnd.h"
#include "UI/Edit/UIEditBoxEx.h"
#include "UI/Lists/UIComboBoxDefWnd.h"
#include "UI/Lists/UIListBox.h"
#include "UI/Navigation/NavigationLink.h"
#include "UI/Navigation/UIListBoxNaviSearch.h"
#include "UI/Navigation/UIMemorialDunWnd.h"
#include "UI/Navigation/UIMiniMapWnd.h"
#include "UI/Navigation/UIMinimapZoomWnd.h"
#include "UI/Navigation/UIRoMapWnd.h"
#include "UI/Navigation/UIShowWarpWnd.h"
#include "UI/Quest/UIRenewQuestUI.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"

// UIEditctrlWnd.cpp owns both formats. UIMiniMapWnd::SaveMemos is inlined in its confirmation handler.
extern const char* g_miniMapMemoPath;
extern const char* g_miniMapMemoLineFormat;

namespace gamecontrol {
namespace {
  bool RequiredBool(const Json& args, const char* key) {
    if (!Has(args, key)) throw invalid_argument(std::string(key) + " is required.");
    return Bool(args, key, false);
  }

  std::string Line(const Json& args, const char* key, std::size_t limit) {
    std::string value = Text(args, key, limit);
    if (value.find_first_of("\r\n\t") != value.npos || value.find_first_not_of(' ') == value.npos || Utf8(value) != args.at(key).as_string_view())
      throw invalid_argument(std::string(key) + " must be a nonblank single line representable in the client's encoding.");
    return value;
  }

  void Interactive() {
    if (g_replayAnimationScaling || g_windowMgr.Top()) throw runtime_error("Close any modal dialog and enter a live game first.");
  }

  void Connected() {
    Interactive();
    auto& connection = GetRagConnection();
    if (connection.m_replayMode || connection.NativeSocket() == INVALID_SOCKET) throw runtime_error("No live game connection.");
  }

  bool Visible(WindowId id) {
    auto* window = g_windowMgr.LookupWindow(id);
    return window && window->geometry.visible != WINDOW_HIDDEN;
  }

  template<class T = UIWindow> T& Open(WindowId id) {
    Interactive();
    auto* window = g_windowMgr.LookupWindow(id);
    if (!window || !window->geometry.visible) window = g_windowMgr.EnsureWindow(id);
    if (!window || !window->geometry.visible) throw runtime_error("The client could not open this window.");
    return *static_cast<T*>(window);
  }

  void Close(WindowId id) {
    Interactive();
    if (g_windowMgr.LookupWindow(id) && !g_windowMgr.CloseWindow(id)) throw runtime_error("The client could not close this window.");
  }

  CRenewQuestMgr& Log() {
    if (!g_renewQuestMgr || !g_renewQuestMgr->m_initialized) throw runtime_error("The quest log is unavailable.");
    return *g_renewQuestMgr;
  }

  unsigned QuestId(const Json& args) {
    return static_cast<unsigned>(Integer(args, "id", 1, UINT_MAX));
  }

  const RenewQuestInfo& Quest(unsigned id, bool recommended) {
    auto& log = Log();
    if (recommended) {
      const auto it = log.m_recommendedQuests.find(id);
      if (it != log.m_recommendedQuests.end()) return it->second;
    } else {
      const auto it = log.m_ongoingQuests.find(id);
      if (it != log.m_ongoingQuests.end()) return it->second;
    }
    throw invalid_argument("No such quest in that list; check game_quests.");
  }

  const char* QuestTab(const RenewQuestOngoingInfo& quest) {
    return quest.questType == ONGOING_QUEST_COOLDOWN ? "cooldown" : quest.m_state ? "progress" : "hold";
  }

  Json QuestEntry(unsigned id, const RenewQuestInfo& quest, bool recommended, bool details) {
    Json entry(jsoncons::json_object_arg, {{"id", id}, {"title", Utf8(quest.m_title)}, {"summary", Utf8(quest.summary)},
      {"active", quest.m_state != 0}, {"recommended", recommended}, {"category", Utf8(quest.m_iconTooltip)}});
    if (!quest.destinationMap.empty()) {
      entry.insert_or_assign("destination", Json(jsoncons::json_object_arg, {{"map", Utf8(quest.destinationMap)},
        {"x", quest.destinationX}, {"y", quest.destinationY}}));
    }
    Json descriptions(jsoncons::json_array_arg);
    if (recommended) {
      if (details) {
        for (const auto& section : static_cast<const RenewQuestRecommendedInfo&>(quest).m_descriptions)
          for (const auto& line : section) descriptions.push_back(Utf8(line));
      }
    } else {
      const auto& ongoing = static_cast<const RenewQuestOngoingInfo&>(quest);
      entry.insert_or_assign("tab", QuestTab(ongoing));
      entry.insert_or_assign("tracked", ongoing.m_simpleView);
      entry.insert_or_assign("deadline", Utf8(ongoing.GetDateString()));
      Json hunts(jsoncons::json_array_arg);
      for (int i = 0; i < ongoing.m_huntCount && i < 3; ++i) {
        hunts.push_back(Json(jsoncons::json_object_arg, {{"target", ongoing.m_huntMobId[i]}, {"count", ongoing.m_huntKillCount[i]},
          {"goal", ongoing.m_huntMaxCount[i]}, {"text", Utf8(ongoing.GetHuntText(i))}}));
      }
      entry.insert_or_assign("hunts", std::move(hunts));
      if (details) {
        for (const auto& line : ongoing.m_descriptions) descriptions.push_back(Utf8(line));
        Json rewards(jsoncons::json_array_arg);
        for (const auto& [item, amount] : ongoing.m_rewards)
          rewards.push_back(Json(jsoncons::json_object_arg, {{"item", item}, {"amount", amount}}));
        entry.insert_or_assign("items", std::move(rewards));
        entry.insert_or_assign("base_exp", Utf8(ongoing.baseExpReward));
        entry.insert_or_assign("job_exp", Utf8(ongoing.jobExpReward));
      }
    }
    if (details) entry.insert_or_assign("descriptions", std::move(descriptions));
    return entry;
  }

  void FilterLog(CUIRenewQuestUI& window, const std::string& query, int filter) {
    if (window.searchText != query) {
      window.searchEdit->SetText(query);
      window.searchText = window.searchEdit->edit->Text();
      window.UpdateQuestLists(RENEW_QUEST_LIST_ALL);
    }
    if (!window.filterPanel->SelectIndex(filter)) throw runtime_error("Quest category not available.");
  }

  // Quest rows are recycled. Scroll to the real row and use its bound callback, including the client's
  // server request for activation and its local persistence for the two display preferences.
  RenewQuestUI::CUIQuestItem& QuestRow(unsigned id, bool recommended, bool select) {
    const auto& quest = Quest(id, recommended);
    const int type = recommended ? RENEW_QUEST_LIST_RECOMMENDED :
      static_cast<const RenewQuestOngoingInfo&>(quest).questType == ONGOING_QUEST_COOLDOWN ? RENEW_QUEST_LIST_WAIT :
      quest.m_state ? RENEW_QUEST_LIST_PROGRESS : RENEW_QUEST_LIST_HOLD;
    if (!select && type == RENEW_QUEST_LIST_WAIT) throw runtime_error("Cooldown quests have no active or tracking checkbox.");
    auto& window = Open<CUIRenewQuestUI>(WID_RENEWQUESTUI);
    FilterLog(window, {}, 0);
    for (auto* page : window.questLists) {
      if (page->type != type) continue;
      window.tab->SelectPage(page);
      auto& list = *page->list;
      const auto pos = std::find(list.data.begin(), list.data.end(), id);
      if (pos == list.data.end()) break;
      const int index = static_cast<int>(std::distance(list.data.begin(), pos));
      list.scrollBar->SetPosition(index * list.rowHeight);
      for (auto* item : list.items) {
        if (item->index != index || static_cast<unsigned>(item->questId) != id || !item->geometry.visible) continue;
        if (select) {
          if (list.selected == static_cast<unsigned>(index)) list.onSelect(item, *pos);
          else list.SelectItem(item);
          if (!Visible(recommended ? WID_RECOMMENDEDQUESTINFO : WID_ONGOINGQUESTINFO)) throw runtime_error("Quest details could not be opened.");
        }
        return *item;
      }
    }
    throw runtime_error("The quest row is not available in the client.");
  }

  void CheckQuest(CUICheckBox& box, bool checked) {
    if (box.disabled || !box.geometry.visible || !box.onCheck) throw runtime_error("Quest checkbox unavailable.");
    box.checked = checked;
    box.Invalidate();
    box.onCheck(checked);
  }

  CAchievementMgr& AchievementsDb() {
    if (!g_achievementMgr || !g_achievementMgr->enabled) throw runtime_error("Achievements are not available.");
    return *g_achievementMgr;
  }

  const ::AchievementInfo& Achievement(int id) {
    auto& db = AchievementsDb().achievements;
    const auto it = db.find(id);
    if (it == db.end()) throw invalid_argument("Unknown achievement ID; check game_achievements.");
    return it->second;
  }

  bool Tracked(int id) {
    return std::any_of(g_session.trackedAchievements.begin(), g_session.trackedAchievements.end(),
      [id](const auto& item) { return item.id == id; });
  }

  bool Claimable(const ::AchievementInfo& info, const SessionRecord6144& progress) {
    return progress.completed == 1 && !progress.rewarded && (info.reward.itemId > 0 || info.reward.titleId > 0 || info.reward.buffId > 0);
  }

  Json AchievementEntry(int id, const ::AchievementInfo& info, const SessionRecord6144& progress, bool details) {
    Json entry(jsoncons::json_object_arg, {{"id", id}, {"name", Utf8(info.title)}, {"points", info.points},
      {"completed", progress.completed == 1}, {"completed_at", progress.completedAt}, {"rewarded", progress.rewarded != 0},
      {"claimable", Claimable(info, progress)}, {"tracked", Tracked(id)}});
    if (details) {
      entry.insert_or_assign("summary", Utf8(info.summaryText));
      entry.insert_or_assign("description", Utf8(info.description));
      entry.insert_or_assign("reward", Json(jsoncons::json_object_arg, {{"item", info.reward.itemId}, {"title", info.reward.titleId}, {"buff", info.reward.buffId}}));
      Json objectives(jsoncons::json_array_arg);
      for (std::size_t i = 0; i < info.rewards.size() && i < std::size(progress.objectives); ++i) {
        const auto& objective = info.rewards[i];
        objectives.push_back(Json(jsoncons::json_object_arg, {{"id", objective.conditionId}, {"text", Utf8(objective.text)},
          {"count", progress.objectives[i]}, {"goal", objective.targetCount}}));
      }
      entry.insert_or_assign("objectives", std::move(objectives));
    }
    return entry;
  }

  void PendingOnly(UIAchievementWnd& window, bool pending) {
    auto& upper = *window.upper;
    if (upper.selected != static_cast<int>(pending)) upper.SendMsg(upper.buttons[pending], UM_COMMAND, ID_RADIOBTN, 0, 0, 0);
  }

  UIAchViewWnd& SelectAchievement(int id) {
    auto& window = Open<UIAchievementWnd>(WID_ACHIEVEMENTWND);
    PendingOnly(window, false);
    window.SelectAchievement(id);
    if (!window.view->geometry.visible || !window.view->info || window.view->achievementId != id)
      throw runtime_error("The achievement is not selectable in the client.");
    return *window.view;
  }

  UIMemorialDunWnd& Memorial() {
    if (g_session.memorialDungeonName.empty()) throw runtime_error("No current memorial dungeon.");
    Interactive();
    if (!g_windowMgr.memorialDunWnd || !g_windowMgr.memorialDunWnd->geometry.visible) g_windowMgr.EnsureWindow(WID_MEMORIALDUNWND);
    if (!g_windowMgr.memorialDunWnd) throw runtime_error("The dungeon window is unavailable.");
    return *g_windowMgr.memorialDunWnd;
  }

  Json MemorialRequest(const Json& args, int command) {
    Connected();
    if (!g_session.partyLeader) throw runtime_error("Only the party leader can do this.");
    if (Line(args, "name", 60) != g_session.memorialDungeonName) throw invalid_argument("Dungeon name does not match the current reservation.");
    const int state = g_session.memorialDungeonState;
    if (state != MEMORIAL_DUNGEON_STATE_READY && !(command == ID_CANCEL && state == MEMORIAL_DUNGEON_STATE_WAITING))
      throw runtime_error("This command is not available in the current dungeon state.");
    Memorial().SendMsg(nullptr, UM_COMMAND, command, 0, 0, 0);
    return Json(jsoncons::json_object_arg, {{"requested", true}});
  }

  void NavigationReady() {
    Interactive();
    if (!g_session.IsNavigationAllowed() || !g_session.IsNavigationActive() || g_navigationManager.data.destinations.empty())
      throw runtime_error("Navigation is unavailable on this map or with the current windows open.");
  }

  UINavigationV4Wnd& Navigator() {
    NavigationReady();
    auto* window = g_windowMgr.navigationWnd;
    if (!window) window = &Open<UINavigationV4Wnd>(WID_NAVIGATIONV4WND);
    if (g_navigationManager.expandedMap || g_navigationManager.hideWindow || !window->geometry.visible)
      window->SendMsg(nullptr, UM_COMMAND, ID_BASE, 0, 0, 0);
    return *window;
  }

  struct Location {
    std::string map;
    int x;
    int y;
  };

  void ValidateLocation(const Location& location) {
    auto* info = g_navigationManager.FindObject(location.map.c_str());
    if (!info || location.map.size() >= 30) throw invalid_argument("Unknown navigation map. Use the map name without extension.");
    if (location.x == -1 && location.y == -1) return;
    if (location.x < 0 || location.y < 0 || location.x >= info->cellX || location.y >= info->cellY)
      throw invalid_argument("Cell is outside the destination map.");
  }

  Location Destination(const Json& args) {
    if (Has(args, "x") != Has(args, "y")) throw invalid_argument("Supply both x and y, or neither.");
    Location point{Line(args, "map", 29), -1, -1};
    if (Has(args, "x")) {
      point.x = Int(args, "x", 0, 500);
      point.y = Int(args, "y", 0, 500);
    }
    return point;
  }

  Json Target(const NavigationTarget& target) {
    if (!target.object) return Json::null();
    const auto kind = target.type;
    const bool map = kind == NAVIGATION_TARGET_CELL || kind == NAVIGATION_TARGET_MAP;
    if (!map && kind != NAVIGATION_TARGET_NPC && kind != NAVIGATION_TARGET_MOB && kind != NAVIGATION_TARGET_ROUTE_NODE) return Json::null();
    const auto* object = map ? nullptr : static_cast<const CNavi_Object*>(target.object);
    const auto* info = map ? static_cast<const CNaviInfo*>(target.object) : object->info;
    Json result(jsoncons::json_object_arg, {{"kind", kind == NAVIGATION_TARGET_CELL ? "cell" : kind == NAVIGATION_TARGET_MAP ? "map" :
      kind == NAVIGATION_TARGET_NPC ? "npc" : kind == NAVIGATION_TARGET_MOB ? "monster" : "route"}, {"name", Utf8(target.name)}});
    if (info) {
      result.insert_or_assign("map", Utf8(info->name));
      result.insert_or_assign("map_title", Utf8(info->title));
    }
    if (object) {
      result.insert_or_assign("name", Utf8(object->name));
      result.insert_or_assign("id", object->GetIndex());
    }
    if (kind == NAVIGATION_TARGET_NPC || kind == NAVIGATION_TARGET_ROUTE_NODE || (kind == NAVIGATION_TARGET_CELL && target.cell.first >= 0)) {
      const auto& cell = object ? object->cell : target.cell;
      result.insert_or_assign("x", cell.first);
      result.insert_or_assign("y", cell.second);
    }
    return result;
  }

  Json Route() {
    const auto& nav = g_navigationManager;
    const bool active = nav.viewMode == NAVIGATION_VIEW_ROUTE;
    Json result(jsoncons::json_object_arg, {{"active", active}, {"open", Visible(WID_NAVIGATIONV4WND)}, {"minimized", nav.expandedMap},
      {"icon", nav.viewIcon}, {"gates", nav.allowGates}, {"warps", nav.allowWarps}, {"objects", nav.includeObjects}, {"selected", Target(nav.currentTarget)}});
    Json steps(jsoncons::json_array_arg);
    if (active) {
      if (nav.data.info) result.insert_or_assign("destination", Json(jsoncons::json_object_arg, {{"map", Utf8(nav.data.info->name)},
        {"x", nav.data.cellX}, {"y", nav.data.cellY}}));
      for (const auto* node : nav.nodes) {
        steps.push_back(Json(jsoncons::json_object_arg, {{"name", Utf8(node->name)}, {"map", node->info ? Utf8(node->info->name) : std::string()},
          {"x", node->cell.first}, {"y", node->cell.second}, {"to", node->linkedInfo ? Utf8(node->linkedInfo->name) : std::string()}}));
      }
    }
    result.insert_or_assign("steps", std::move(steps));
    return result;
  }

  Json StartRoute(Location point, unsigned char flags, bool hide) {
    NavigationReady();
    ValidateLocation(point);
    const int type = point.x < 0 ? NAVIGATION_TARGET_MAP : NAVIGATION_TARGET_CELL;
    if (!g_navigationManager.StartNavigation(std::move(point.map), type, flags, hide, point.x, point.y, 1002))
      throw runtime_error("The client could not find a route to that destination.");
    return Route();
  }

  Json Results(int offset, int limit) {
    const auto& nav = g_navigationManager;
    Json result = Route();
    result.insert_or_assign("query", Utf8(nav.searchText));
    Json rows(jsoncons::json_array_arg);
    int total = 0;
    for (std::size_t group = 0; group < nav.nodePaths.size(); ++group) {
      const auto& path = nav.nodePaths[group];
      const int begin = (std::max)(0, offset - total);
      total += static_cast<int>(path.size());
      for (std::size_t index = begin; index < path.size() && rows.size() < static_cast<std::size_t>(limit); ++index) {
        Json row = Target(nav.states[path[index]]);
        row.insert_or_assign("group", group);
        row.insert_or_assign("index", index);
        rows.push_back(std::move(row));
      }
    }
    result.insert_or_assign("total", total);
    result.insert_or_assign("results", std::move(rows));
    return result;
  }

  Json NavigationPanel(WindowId id, int command, bool open) {
    if (Visible(id) != open) Navigator().SendMsg(nullptr, UM_COMMAND, command, 0, 0, 0);
    if (Visible(id) != open) throw runtime_error("Navigation panel could not be changed.");
    return Ok();
  }

  void ReadRouteFiles(UINavigationV4Wnd& window) {
    window.routeFiles.clear();
    const std::string directory = std::string(g_applicationDirectory) + "\\Navigationdata\\";
    EnumerateFileNames(window.routeFiles, directory.c_str(), "*.txt");
  }

  UIMinimapZoomWnd& Mini() {
    Interactive();
    if (!g_windowMgr.minimapZoomWnd) throw runtime_error("Show the corner minimap first.");
    return *g_windowMgr.minimapZoomWnd;
  }

  UIMiniMapWnd& BookmarkMap() {
    Interactive();
    if (!g_windowMgr.miniMapWnd || g_windowMgr.editCtrlWnd) throw runtime_error("Open the enlarged local map and close any bookmark editor first.");
    const std::string_view name = g_session.m_navigationPlayerMap;
    if (name.empty() || name.find_first_of("\\/:*?\"<>|") != name.npos) throw runtime_error("Invalid current map name for bookmarks.");
    return *g_windowMgr.miniMapWnd;
  }

  bool IsBookmark(const UIBitmapButton& button) {
    return button.geometry.x > 0 && button.geometry.y > 0;
  }

  Json Bookmarks(const UIMiniMapWnd& window) {
    Json marks(jsoncons::json_array_arg);
    for (std::size_t i = 0; i < std::size(window.memoButtons); ++i) {
      const auto& button = *window.memoButtons[i];
      if (IsBookmark(button)) marks.push_back(Json(jsoncons::json_object_arg, {{"index", i}, {"text", Utf8(button.m_tooltip)},
        {"x", std::lround((button.geometry.x + 6 - window.originX) / window.scale)}, {"y", std::lround((window.originY - button.geometry.y - 6) / window.scale)}}));
    }
    return marks;
  }
}

Json Quests(CGameMode&, const Json&) {
  const auto& log = Log();
  Json ongoing(jsoncons::json_array_arg), recommended(jsoncons::json_array_arg);
  for (const auto& [id, info] : log.m_ongoingQuests) ongoing.push_back(QuestEntry(id, info, false, false));
  for (const auto& [id, info] : log.m_recommendedQuests) recommended.push_back(QuestEntry(id, info, true, false));
  return Json(jsoncons::json_object_arg, {{"ongoing", std::move(ongoing)}, {"recommended", std::move(recommended)},
    {"open", Visible(WID_RENEWQUESTUI)}, {"tracker_visible", Visible(WID_QUESTDISPLAY)}});
}

Json QuestInfo(CGameMode&, const Json& args) {
  const unsigned id = QuestId(args);
  const bool recommended = Bool(args, "recommended", false);
  QuestRow(id, recommended, true);
  return QuestEntry(id, Quest(id, recommended), recommended, true);
}

Json QuestFilter(CGameMode&, const Json& args) {
  Log();
  const std::string query = Has(args, "query") ? Line(args, "query", 20) : "";
  const std::string category = Has(args, "filter") ? Text(args, "filter", 12) : "all";
  const std::string tab = Has(args, "tab") ? Text(args, "tab", 12) : "progress";
  constexpr std::string_view filters[] = {"all", "normal", "sub", "daily", "event", "other"};
  constexpr std::string_view tabs[] = {"progress", "recommended", "hold", "cooldown"};
  const auto* filter = std::find(std::begin(filters), std::end(filters), category);
  const auto* page = std::find(std::begin(tabs), std::end(tabs), tab);
  if (filter == std::end(filters) || page == std::end(tabs)) throw invalid_argument("Unknown quest tab or filter.");
  auto& window = Open<CUIRenewQuestUI>(WID_RENEWQUESTUI);
  FilterLog(window, query, static_cast<int>(filter - filters));
  if (!window.tab->SelectIndex(static_cast<unsigned>(page - tabs))) throw runtime_error("Quest tab not available.");
  Json result(jsoncons::json_object_arg);
  for (std::size_t i = 0; i < window.questLists.size(); ++i) {
    Json ids(jsoncons::json_array_arg);
    for (const auto id : window.questLists[i]->list->data) ids.push_back(id);
    result.insert_or_assign(tabs[i], std::move(ids));
  }
  return result;
}

Json QuestActive(CGameMode&, const Json& args) {
  const unsigned id = QuestId(args);
  const bool active = RequiredBool(args, "active");
  Connected();
  const bool changed = (Quest(id, false).m_state != 0) != active;
  auto& row = QuestRow(id, false, false);
  if (changed) CheckQuest(*row.activeCheckBox, active);
  return Json(jsoncons::json_object_arg, {{"requested", changed}, {"active", active}});
}

Json QuestTrack(CGameMode&, const Json& args) {
  const unsigned id = QuestId(args);
  const bool tracked = RequiredBool(args, "tracked");
  auto& row = QuestRow(id, false, false);
  if (row.simpleViewCheckBox->checked != tracked) CheckQuest(*row.simpleViewCheckBox, tracked);
  if (Log().m_ongoingQuests.at(id).m_simpleView != tracked) throw runtime_error("Quest tracking was not changed.");
  return Ok();
}

Json QuestRecommend(CGameMode&, const Json& args) {
  const unsigned id = QuestId(args);
  const bool active = RequiredBool(args, "active");
  auto& row = QuestRow(id, true, false);
  if (row.activeCheckBox->checked != active) CheckQuest(*row.activeCheckBox, active);
  if ((Quest(id, true).m_state != 0) != active) throw runtime_error("The recommendation was not changed.");
  return Ok();
}

Json QuestTracker(CGameMode&, const Json& args) {
  const bool visible = RequiredBool(args, "visible");
  Log();
  auto& window = Open<CUIRenewQuestUI>(WID_RENEWQUESTUI);
  if (!g_windowMgr.questDisplayWnd && visible) g_windowMgr.EnsureWindow(WID_QUESTDISPLAY);
  window.SendMsg(nullptr, UM_COMMAND, ID_CHECK, visible, 0, 0);
  if (Visible(WID_QUESTDISPLAY) != visible) throw runtime_error("Quest tracker visibility did not change.");
  return Ok();
}

Json QuestNavigate(CGameMode&, const Json& args) {
  const auto& quest = Quest(QuestId(args), Bool(args, "recommended", false));
  if (quest.npcSprite.empty() || quest.destinationMap.empty()) throw runtime_error("This quest has no NPC navigation target.");
  return StartRoute({quest.destinationMap, quest.destinationX, quest.destinationY}, 5, false);
}

Json Achievements(CGameMode&, const Json& args) {
  const auto& db = AchievementsDb().achievements;
  const int after = Has(args, "after") ? Int(args, "after") : 0;
  const int limit = Has(args, "limit") ? Int(args, "limit", 1, 200) : 50;
  const auto filter = Has(args, "filter") ? Text(args, "filter", 12) : "all";
  if (filter != "all" && filter != "started" && filter != "incomplete" && filter != "completed" && filter != "claimable" && filter != "tracked")
    throw invalid_argument("Unknown achievement filter.");
  Json entries(jsoncons::json_array_arg), titles(jsoncons::json_array_arg);
  bool more = false;
  for (auto it = db.upper_bound(after); it != db.end(); ++it) {
    const auto& [id, info] = *it;
    const auto progress = g_session.FindAchievementRecord(id);
    if ((filter == "started" && !progress.registered) || (filter == "incomplete" && progress.completed) ||
        (filter == "completed" && !progress.completed) || (filter == "claimable" && !Claimable(info, progress)) || (filter == "tracked" && !Tracked(id))) continue;
    if (entries.size() == static_cast<std::size_t>(limit)) { more = true; break; }
    entries.push_back(AchievementEntry(id, info, progress, false));
  }
  for (int id : g_session.jobTitles) titles.push_back(Json(jsoncons::json_object_arg, {{"id", id}, {"name", Utf8(g_session.GetJobTitleString(id))}}));
  return Json(jsoncons::json_object_arg, {{"score", g_session.achievementScore}, {"level", g_session.achievementLevel},
    {"level_points", g_session.achievementCompleted}, {"next_level_points", g_session.achievementTotal}, {"titles", std::move(titles)},
    {"current_title", g_session.jobTitle}, {"achievements", std::move(entries)}, {"more", more}});
}

Json AchievementWindow(CGameMode&, const Json& args) {
  if (!Bool(args, "open", true)) {
    if (Has(args, "group") || Has(args, "subgroup") || Has(args, "pending_only")) throw invalid_argument("Cannot filter a closed window.");
    Close(WID_ACHIEVEMENTWND);
    return Ok();
  }
  AchievementsDb();
  auto& window = Open<UIAchievementWnd>(WID_ACHIEVEMENTWND);
  if (Has(args, "subgroup") && !Has(args, "group")) throw invalid_argument("A subgroup requires a group.");
  const int group = Has(args, "group") ? Int(args, "group") : window.group;
  const int sub = Has(args, "subgroup") ? Int(args, "subgroup") : Has(args, "group") ? -1 : window.sub;
  const auto& groups = window.tab->groups;
  const auto it = groups.find(group);
  if (it == groups.end() || (sub != -1 && !it->second.subs.count(sub))) throw invalid_argument("Unknown achievement category.");
  PendingOnly(window, Bool(args, "pending_only", window.upper->selected != 0));
  if (Has(args, "group")) window.SendMsg(nullptr, UM_TAB, group, sub, 0, 0);
  Json categories(jsoncons::json_array_arg), ids(jsoncons::json_array_arg);
  for (const auto& [id, category] : groups) {
    Json subs(jsoncons::json_array_arg);
    for (const auto& [index, label] : category.subs) subs.push_back(Json(jsoncons::json_object_arg, {{"id", index}, {"name", Utf8(label)}}));
    categories.push_back(Json(jsoncons::json_object_arg, {{"id", id}, {"name", Utf8(category.name)}, {"subgroups", std::move(subs)}}));
  }
  if (window.group) for (int id : window.list->ids) ids.push_back(id);
  return Json(jsoncons::json_object_arg, {{"categories", std::move(categories)}, {"group", window.group}, {"subgroup", window.sub},
    {"pending_only", window.upper->selected != 0}, {"ids", std::move(ids)}});
}

Json AchievementInfo(CGameMode&, const Json& args) {
  const int id = Int(args, "id", 1);
  const auto& info = Achievement(id);
  SelectAchievement(id);
  return AchievementEntry(id, info, g_session.FindAchievementRecord(id), true);
}

Json AchievementTrack(CGameMode&, const Json& args) {
  const int id = Int(args, "id", 1);
  const bool tracked = RequiredBool(args, "tracked");
  Achievement(id);
  Interactive();
  if (Tracked(id) != tracked) {
    if (tracked && g_session.trackedAchievements.size() >= 3) throw runtime_error("Unpin an achievement first; three are already tracked.");
    // ToggleTrackedAchievement returns false both for failure and when removing the final pin.
    if (g_session.ToggleTrackedAchievement(id)) Open(WID_ACHTRACINGWND).Invalidate();
    if (Tracked(id) != tracked) throw runtime_error("The achievement's pin did not change.");
    if (auto* window = static_cast<UIAchievementWnd*>(g_windowMgr.LookupWindow(WID_ACHIEVEMENTWND))) window->list->Invalidate();
  }
  return Ok();
}

Json AchievementExpand(CGameMode&, const Json& args) {
  const int id = Int(args, "id", 1);
  const bool expanded = RequiredBool(args, "expanded");
  Interactive();
  auto* window = g_windowMgr.LookupWindow(WID_ACHTRACINGWND);
  auto it = std::find_if(g_session.trackedAchievements.begin(), g_session.trackedAchievements.end(), [id](const auto& row) { return row.id == id; });
  if (!window || it == g_session.trackedAchievements.end()) throw runtime_error("No such entry is displayed in the achievement tracker.");
  if ((it->expanded != 0) != expanded) window->SendMsg(nullptr, UM_TEXT_LBTN_UP, ID_TOGGLE_TRACKED_ACHIEVEMENT, id, 0, 0);
  if ((it->expanded != 0) != expanded) throw runtime_error("The tracker did not change.");
  return Ok();
}

Json AchievementClaim(CGameMode&, const Json& args) {
  const int id = Int(args, "id", 1);
  Connected();
  if (!Claimable(Achievement(id), g_session.FindAchievementRecord(id))) throw runtime_error("This achievement has no unclaimed completed reward.");
  auto& view = SelectAchievement(id);
  if (view.receiveButton->Disabled() || !view.receiveButton->geometry.visible) throw runtime_error("The claim button is disabled.");
  view.SendMsg(view.receiveButton, UM_COMMAND, ID_RECEIVE_ACHIEVEMENT_REWARD, 0, 0, 0);
  return Json(jsoncons::json_object_arg, {{"requested", true}, {"id", id}});
}

Json SetTitle(CGameMode&, const Json& args) {
  const int id = Int(args, "id");
  Connected();
  if (id && std::find(g_session.jobTitles.begin(), g_session.jobTitles.end(), id) == g_session.jobTitles.end())
    throw invalid_argument("This character does not own that title.");
  const bool changed = g_session.jobTitle != id;
  if (changed) Open(WID_EQUIPWND).SendMsg(nullptr, UM_COMMAND, ID_TITLE_LIST, id, 0, 0);
  return Json(jsoncons::json_object_arg, {{"requested", changed}, {"id", id}});
}

Json MemorialDungeon(CGameMode&, const Json&) {
  const auto& name = g_session.memorialDungeonName;
  const int state = g_session.memorialDungeonState;
  const char* status = name.empty() ? "none" : state == MEMORIAL_DUNGEON_STATE_WAITING ? "waiting" : state == MEMORIAL_DUNGEON_STATE_READY ? "ready" :
    state == MEMORIAL_DUNGEON_STATE_IN_PROGRESS ? "in_progress" : state == MEMORIAL_DUNGEON_STATE_ENTRY_EXPIRED ? "expired" : "unknown";
  return Json(jsoncons::json_object_arg, {{"state", status}, {"name", Utf8(name)}, {"party_leader", g_session.partyLeader != 0},
    {"visible", g_windowMgr.memorialDunWnd && g_windowMgr.memorialDunWnd->geometry.visible != 0},
    {"queue_position", state == MEMORIAL_DUNGEON_STATE_WAITING && !name.empty() ? Json(g_session.memorialQueuePosition) : Json::null()},
    {"creation_time", g_session.memorialCreationTime}, {"expiration_time", g_session.memorialExpirationTime}});
}

Json MemorialWindow(CGameMode&, const Json& args) {
  const bool visible = RequiredBool(args, "visible");
  Interactive();
  if (visible) Memorial();
  else if (auto* window = g_windowMgr.memorialDunWnd) window->SendMsg(nullptr, UM_COMMAND, ID_CLOSE, 0, 0, 0);
  if (visible != (g_windowMgr.memorialDunWnd && g_windowMgr.memorialDunWnd->geometry.visible != 0)) throw runtime_error("Dungeon window did not change.");
  return Ok();
}

Json MemorialCancel(CGameMode&, const Json& args) { return MemorialRequest(args, ID_CANCEL); }
Json MemorialDestroy(CGameMode&, const Json& args) { return MemorialRequest(args, ID_DELETE); }

Json MemorialDismiss(CGameMode&, const Json&) {
  if (g_session.memorialDungeonState != MEMORIAL_DUNGEON_STATE_ENTRY_EXPIRED) throw runtime_error("No expired entry notice.");
  Memorial().SendMsg(nullptr, UM_COMMAND, ID_OK, 0, 0, 0);
  if (g_windowMgr.memorialDunWnd) throw runtime_error("The dungeon notice did not close.");
  return Ok();
}

Json Navigation(CGameMode&, const Json& args) {
  Json result = Results(Has(args, "offset") ? Int(args, "offset") : 0, Has(args, "limit") ? Int(args, "limit", 1, 200) : 50);
  Json payments(jsoncons::json_array_arg);
  if (g_privateAirplaneItems) {
    for (int id : g_privateAirplaneItems->m_needItems) {
      int count = 0;
      for (const auto& item : g_session.m_inventoryItems) if (item.GetItemId() == id) count += item.quantity;
      payments.push_back(Json(jsoncons::json_object_arg, {{"id", id}, {"count", count}, {"requires_confirmation", id == ITEMID_NYANGVINE_FRUIT}}));
    }
  }
  result.insert_or_assign("airship_payments", std::move(payments));
  return result;
}

Json NavigationWindow(CGameMode&, const Json& args) {
  const bool open = Bool(args, "open", true), minimized = Bool(args, "minimized", false);
  Interactive();
  if (open) {
    auto& window = Navigator();
    window.SendMsg(nullptr, UM_COMMAND, minimized ? ID_MINI : ID_BASE, 0, 0, 0);
    if (g_windowMgr.roMapWnd) g_windowMgr.roMapWnd->UpdateNavigationButtons();
  } else {
    if (Has(args, "minimized")) throw invalid_argument("Cannot minimize a closed window.");
    if (g_navigationManager.viewMode == NAVIGATION_VIEW_ROUTE) throw runtime_error("Use game_navigation_stop before closing Navigation.");
    if (auto* window = g_windowMgr.navigationWnd) window->SendMsg(nullptr, UM_COMMAND, ID_CLOSE, 0, 0, 0);
  }
  if (Visible(WID_NAVIGATIONV4WND) != open) throw runtime_error("The navigation window did not change.");
  return Route();
}

Json NavigationSearch(CGameMode&, const Json& args) {
  const auto query = Line(args, "query", 30);
  const auto kind = Has(args, "kind") ? Text(args, "kind", 8) : "all";
  const int type = kind == "all" ? NAVIGATION_SEARCH_ALL : kind == "map" ? NAVIGATION_SEARCH_MAP : kind == "npc" ? NAVIGATION_SEARCH_NPC :
    kind == "monster" ? NAVIGATION_SEARCH_MOB : -1;
  if (type < 0) throw invalid_argument("kind must be all, map, npc or monster.");
  auto& window = Navigator();
  // RefreshLayout indexes nodePaths using selectedPath, even after the result set shrinks.
  g_navigationManager.selectedPath = g_navigationManager.selectedPathNode = -1;
  window.searchType->Select(type);
  window.SendMsg(window.searchType, UM_COMBOBOX_SELECTED, type, 0, 0, 0);
  window.searchEdit->SetText(query.c_str());
  window.SendMsg(window.searchEdit, UM_COMMAND, ID_SEARCH, 0, 0, 0);
  return Results(0, 50);
}

Json NavigationSelect(CGameMode&, const Json& args) {
  auto& nav = g_navigationManager;
  if (nav.nodePaths.empty()) throw runtime_error("Search for a destination or load a route first.");
  const int group = Int(args, "group", 0, nav.nodePaths.size() - 1);
  const auto& path = nav.nodePaths[group];
  const int index = Has(args, "index") ? Int(args, "index", 0, path.size() - 1) : 0;
  auto& window = Navigator();
  nav.displayMode = NAVIGATION_DISPLAY_SEARCH;
  window.roadList->selected = group;
  window.SelectRoute(group);
  window.RefreshLayout();
  window.SelectRouteNode(index);
  if (nav.selectedPathNode != index || !nav.currentTarget.object || nav.currentTarget.object != nav.states[path[index]].object)
    throw runtime_error("The client could not select this navigation target.");
  return Route();
}

Json NavigationPreview(CGameMode&, const Json& args) {
  NavigationReady();
  const auto point = Destination(args);
  ValidateLocation(point);
  if (!g_navigationManager.SetDestinationMap(point.map, point.x < 0 ? 1000 : point.x, point.y < 0 ? 1000 : point.y) || !Visible(WID_NAVIGATIONV4WND))
    throw runtime_error("The client could not preview this location.");
  return Route();
}

Json Navigate(CGameMode&, const Json& args) {
  const unsigned char mode = (Bool(args, "gates", true) ? 1 : 0) | (Bool(args, "objects", false) ? 2 : 0) | (Bool(args, "warps", true) ? 4 : 0);
  return StartRoute(Destination(args), mode, Bool(args, "hide", false));
}

Json NavigateSelected(CGameMode&, const Json& args) {
  auto& nav = g_navigationManager;
  if (!nav.currentTarget.object || nav.displayMode != NAVIGATION_DISPLAY_SEARCH) throw runtime_error("Select a navigation search result or preview a location first.");
  auto& window = Navigator();
  if (Has(args, "services")) window.filterCheck->SetChecked(Bool(args, "services", false));
  // As NAVI_BUTTON_FIND, retaining the native result that the window itself discards.
  int result = nav.SaveCurrentTarget();
  if (result == NAVIGATION_RESULT_SUCCESS) result = nav.Navigate(nav.savedTarget.cell);
  nav.ShowRouteResult(result, NAVIGATION_RESULT_DISPLAY_CHAT);
  if (result < 0) throw runtime_error("No route to the selected destination (client result " + std::to_string(result) + ").");
  nav.displayMode = NAVIGATION_DISPLAY_ROUTE;
  nav.SelectTarget(nav.selectedNode);
  if (g_windowMgr.roMapWnd) g_windowMgr.roMapWnd->RefreshWorldMapMarks();
  window.RefreshLayout();
  if (auto* steps = g_windowMgr.LookupWindow(WID_NAVIGATIONRUIDEWND)) {
    if (nav.data.info) steps->SendMsg(nullptr, UM_REFRESH, 0, 0, 0, 0);
    else Close(WID_NAVIGATIONRUIDEWND);
  }
  Json route = Route();
  route.insert_or_assign("result", result);
  return route;
}

Json NavigationStop(CGameMode&, const Json&) {
  Interactive();
  auto& nav = g_navigationManager;
  if (nav.viewMode != NAVIGATION_VIEW_ROUTE && !nav.savedTarget.object) throw runtime_error("There is no navigation route to stop.");
  // Confirmed ID_CLOSE branch, without opening a blocking modal on the game thread.
  nav.SetViewMode(NAVIGATION_VIEW_SEARCH);
  nav.displayMode = NAVIGATION_DISPLAY_SEARCH;
  nav.ClearSavedTarget();
  Close(WID_NAVIGATIONRUIDEWND);
  if (g_windowMgr.navigationWnd) g_windowMgr.navigationWnd->RefreshLayout();
  g_worldViewMgr.ClearMarks();
  return Route();
}

Json NavigationIcon(CGameMode&, const Json& args) {
  const int icon = Int(args, "icon", 1, 8);
  Navigator().SendMsg(nullptr, UM_SETCURITEM, icon, 0, 0, 0);
  if (g_navigationManager.viewIcon != icon) throw runtime_error("The marker icon did not change.");
  return Ok();
}

Json NavigationSteps(CGameMode&, const Json& args) {
  const bool open = RequiredBool(args, "open");
  if (open && (g_navigationManager.nodes.empty() || !g_navigationManager.data.info)) throw runtime_error("No multi-step route is available.");
  return NavigationPanel(WID_NAVIGATIONRUIDEWND, NAVI_BUTTON_ROAD_LIST, open);
}

Json NavigationHelp(CGameMode&, const Json& args) { return NavigationPanel(WID_NAVIGATIONHELPWND, ID_HELP, RequiredBool(args, "open")); }

Json NavigationFiles(CGameMode&, const Json&) {
  auto& window = Navigator();
  ReadRouteFiles(window);
  Json names(jsoncons::json_array_arg);
  for (const auto& name : window.routeFiles) names.push_back(Utf8(name));
  return Json(jsoncons::json_object_arg, {{"files", std::move(names)}});
}

Json NavigationLoad(CGameMode&, const Json& args) {
  const auto name = Line(args, "name", MAX_PATH - 1);
  auto& window = Navigator();
  ReadRouteFiles(window);
  const auto it = std::find(window.routeFiles.begin(), window.routeFiles.end(), name);
  if (it == window.routeFiles.end()) throw invalid_argument("Choose a file listed by game_navigation_files.");
  auto& nav = g_navigationManager;
  nav.selectedPath = nav.selectedPathNode = -1;
  if (!window.LoadRoute(static_cast<int>(it - window.routeFiles.begin())) || nav.states.empty()) throw runtime_error("No valid waypoints could be loaded.");
  nav.ResetCurrentTarget();
  nav.displayMode = NAVIGATION_DISPLAY_SEARCH;
  window.RefreshLayout();
  return Results(0, 50);
}

Json NavigationLink(CGameMode&, const Json& args) {
  NavigationReady();
  const auto point = Destination(args);
  ValidateLocation(point);
  auto* parser = g_navigationLinkParser;
  if (!parser) throw runtime_error("Navigation links are unavailable.");
  const auto link = g_naviLinkTagBegin + point.map + parser->EncodeNavigationNumber(point.x < 0 ? 1000 : point.x) +
                    parser->EncodeNavigationNumber(point.y < 0 ? 1000 : point.y) + g_naviLinkTagEnd;
  const bool insert = Bool(args, "insert", false);
  if (insert) {
    auto* edit = g_windowMgr.chatWnd ? g_windowMgr.chatWnd->m_chatEdit : nullptr;
    if (!edit || edit->disabled || edit->text.size() + parser->DisplayNavigationLink(link).size() > static_cast<unsigned>(edit->maximum))
      throw runtime_error("The chat draft is unavailable or too long for this link.");
    g_windowMgr.SetFocus(edit);
    edit->SendMsg(nullptr, UM_INSERT_ITEM_LINK, reinterpret_cast<std::intptr_t>(link.c_str()), 0, 0, 0);
    if (std::none_of(edit->links.begin(), edit->links.end(), [](const auto* entry) { return entry->geometry.id == ID_NAVI_LINK; }))
      throw runtime_error("The client did not insert the navigation link.");
  }
  return Json(jsoncons::json_object_arg, {{"link", Utf8(link)}, {"inserted", insert}});
}

Json PrivateAirship(CGameMode& game, const Json& args) {
  const auto name = Line(args, "map", 11);
  const int id = Int(args, "item", 1);
  if (!RequiredBool(args, "confirm_cost")) throw invalid_argument("Confirm the ticket cost first.");
  Connected();
  NavigationReady();
  if (!Visible(WID_NAVIGATIONV4WND) || g_windowMgr.LookupWindow(WID_WAITWND) || game.scene->player->render.state == ST_DEAD ||
      !g_privateAirplaneItems || g_navigationManager.displayMode != NAVIGATION_DISPLAY_SEARCH || g_navigationManager.GetCurrentTargetName() != name)
    throw runtime_error("Select the destination in Navigation while alive and not waiting for another operation.");
  const auto destination = name + ".gat";
  auto origin = game.MapName();
  origin = origin.substr(0, origin.find(".rsw")) + ".gat";
  if (origin == destination || !g_privateAirplaneItems->IsStartableMap(origin) || !g_privateAirplaneItems->IsEndableMap(destination))
    throw runtime_error("This airship route is unavailable.");
  if (!g_privateAirplaneItems->m_needItems.count(id)) throw invalid_argument("Not a private airship payment item.");
  if (std::none_of(g_session.m_inventoryItems.begin(), g_session.m_inventoryItems.end(), [id](const auto& item) { return item.quantity > 0 && item.GetItemId() == id; }))
    throw runtime_error("The character has no such ticket.");
  g_navigationManager.RequestPrivateAirship(destination, id);
  return Json(jsoncons::json_object_arg, {{"requested", true}, {"map", Utf8(name)}, {"item", id}});
}

Json MapState(CGameMode& game, const Json&) {
  int x, y;
  game.PlayerCell(&x, &y);
  Json result(jsoncons::json_object_arg, {{"map", Utf8(g_session.m_navigationPlayerMap)}, {"name", Utf8(g_session.GetPlayerMapDisplayName())},
    {"width", game.TerrainWidth()}, {"height", game.TerrainHeight()}, {"x", x}, {"y", y}, {"navigation_allowed", g_session.IsNavigationAllowed()},
    {"world_map", g_windowMgr.roMapWnd != nullptr}, {"local_map", g_windowMgr.miniMapWnd != nullptr}, {"zoom", g_windowMgr.minimapZoom},
    {"minimap", !g_windowMgr.minimapZoomWnd ? "hidden" : g_windowMgr.minimapColor == 0xFFFFFFFFu ? "opaque" : "translucent"},
    {"markers_visible", g_windowMgr.minimapMarkersVisible != 0}});
  Json towns(jsoncons::json_array_arg), markers(jsoncons::json_array_arg), pings(jsoncons::json_array_arg);
  if (g_townInfoMgr) {
    const auto it = g_townInfoMgr->m_towns.find(g_session.m_navigationPlayerMap);
    if (it != g_townInfoMgr->m_towns.end()) for (const auto& town : it->second)
      towns.push_back(Json(jsoncons::json_object_arg, {{"type", town.type}, {"name", Utf8(town.name)}, {"x", town.x}, {"y", town.y}}));
  }
  for (const auto& [id, mark] : game.minimapMarkers)
    markers.push_back(Json(jsoncons::json_object_arg, {{"id", id}, {"x", mark.x}, {"y", mark.y}, {"effect", mark.effectType}, {"icon", mark.questIconId}}));
  for (const auto& [id, ping] : game.compassPosList)
    pings.push_back(Json(jsoncons::json_object_arg, {{"id", id}, {"x", ping.x}, {"y", ping.y}, {"color", ping.color}, {"persistent", ping.persistent != 0}}));
  result.insert_or_assign("towns", std::move(towns));
  result.insert_or_assign("markers", std::move(markers));
  result.insert_or_assign("compass", std::move(pings));
  if (const auto* window = g_windowMgr.miniMapWnd) {
    result.insert_or_assign("bookmarks", Bookmarks(*window));
    result.insert_or_assign("layers", Json(jsoncons::json_object_arg, {{"towns", window->townCheckBox->geometry.state != 0},
      {"quests", window->questCheckBox->geometry.state != 0}, {"members", window->guildCheckBox->geometry.state != 0}}));
  }
  return result;
}

Json WorldMap(CGameMode&, const Json& args) {
  if (!Bool(args, "open", true)) {
    if (Has(args, "world") || Has(args, "labels")) throw invalid_argument("Cannot configure a closed world map.");
    Close(WID_ROMAPWND);
    return Ok();
  }
  const auto& worlds = g_worldViewMgr.worlds;
  if (worlds.empty()) throw runtime_error("No world map data loaded.");
  const int selected = Has(args, "world") ? Int(args, "world", 0, worlds.size() - 1) : -1;
  auto& window = Open<UIRoMapWnd>(WID_ROMAPWND);
  if (selected >= 0) {
    window.m_worldCombo->Select(selected);
    window.SendMsg(window.m_worldCombo, UM_COMBOBOX_SELECTED, selected, 0, 0, 0);
  }
  const bool labels = Bool(args, "labels", window.m_showLabels != 0);
  if ((window.m_showLabels != 0) != labels) window.SendMsg(nullptr, UM_COMMAND, ID_STATUS, 0, 0, 0);
  Json names(jsoncons::json_array_arg);
  for (std::size_t i = 0; i < worlds.size(); ++i) names.push_back(Json(jsoncons::json_object_arg, {{"index", i}, {"name", Utf8(worlds[i]->name)}}));
  return Json(jsoncons::json_object_arg, {{"worlds", std::move(names)}, {"world", g_worldViewMgr.currentWorld}, {"labels", window.m_showLabels != 0}});
}

Json WorldMapSearch(CGameMode&, const Json& args) {
  const auto query = Line(args, "query", 60);
  NavigationReady();
  auto& window = Open<UIRoMapWnd>(WID_ROMAPWND);
  if (g_windowMgr.navigationWnd && !g_navigationManager.expandedMap) throw runtime_error("Minimize Navigation first to use the world map search.");
  g_navigationManager.selectedPath = g_navigationManager.selectedPathNode = -1;
  window.m_searchEdit->SetText(query.c_str());
  window.SendMsg(window.m_searchEdit, UM_COMMAND, ID_SEARCH, 0, 0, 0);
  return Results(0, 50);
}

Json MinimapDisplay(CGameMode& game, const Json& args) {
  const auto mode = Text(args, "mode", 12);
  if (mode != "hidden" && mode != "opaque" && mode != "translucent") throw invalid_argument("mode must be hidden, opaque or translucent.");
  Interactive();
  if (g_windowMgr.roMapWnd || !game.canRotateView) throw runtime_error("The minimap hotkey is unavailable here.");
  if (mode == "hidden") Close(WID_MINIMAPZOOMWND);
  else {
    Open<UIMinimapZoomWnd>(WID_MINIMAPZOOMWND);
    // HK_MINIMAP_ONOFF cycles through these two colors and closing the window.
    g_windowMgr.minimapColor = mode == "opaque" ? 0xFFFFFFFFu : 0xAAFFFFFFu;
  }
  return Ok();
}

Json MinimapZoom(CGameMode&, const Json& args) {
  const bool in = RequiredBool(args, "in");
  Mini().SendMsg(nullptr, UM_COMMAND, in ? ID_PLUS : ID_MINUS, 0, 0, 0);
  return Json(jsoncons::json_object_arg, {{"zoom", g_windowMgr.minimapZoom}});
}

Json MinimapMarkers(CGameMode&, const Json& args) {
  const bool visible = RequiredBool(args, "visible");
  auto& window = Mini();
  if ((g_windowMgr.minimapMarkersVisible != 0) != visible) window.SendMsg(nullptr, UM_COMMAND, ID_TOGGLE_MINIMAP_MARKERS, 0, 0, 0);
  if ((g_windowMgr.minimapMarkersVisible != 0) != visible) throw runtime_error("Marker visibility did not change.");
  return Ok();
}

Json LocalMap(CGameMode& game, const Json& args) {
  const bool open = Bool(args, "open", true);
  if (!open) {
    if (Has(args, "towns") || Has(args, "quests") || Has(args, "members")) throw invalid_argument("Cannot configure a closed local map.");
    if (g_windowMgr.editCtrlWnd) throw runtime_error("Close the bookmark editor first.");
    Close(WID_MINIMAPWND);
    return Ok();
  }
  if (!game.canRotateView || !g_session.IsNavigationAllowed()) throw runtime_error("Local map unavailable here.");
  auto& window = Open<UIMiniMapWnd>(WID_MINIMAPWND);
  const bool towns = Bool(args, "towns", window.townCheckBox->geometry.state != 0);
  const bool quests = Bool(args, "quests", window.questCheckBox->geometry.state != 0);
  const bool members = Bool(args, "members", window.guildCheckBox->geometry.state != 0);
  const auto layer = [](UICheckBox& box, bool enabled) {
    if ((box.geometry.state != 0) != enabled) box.SetChecked(enabled);
    if ((box.geometry.state != 0) != enabled) throw runtime_error("This map layer is disabled.");
  };
  layer(*window.townCheckBox, towns);
  layer(*window.questCheckBox, quests);
  layer(*window.guildCheckBox, members);
  return MapState(game, args);
}

Json MapBookmark(CGameMode& game, const Json& args) {
  const int x = Int(args, "x", 0, game.TerrainWidth() - 1), y = Int(args, "y", 0, game.TerrainHeight() - 1);
  const auto text = Line(args, "text", 20);
  if (text.find(',') != text.npos) throw invalid_argument("Bookmark labels cannot contain commas.");
  auto& window = BookmarkMap();
  const int count = window.LoadMemos();
  if (count >= 20) throw runtime_error("The map already has 20 bookmarks.");
  const int left = static_cast<int>(window.originX + x * window.scale) - 6;
  const int top = static_cast<int>(window.originY - y * window.scale) - 6;
  if (left <= 0 || top < 13 || left + 6 > window.geometry.width - 2 || top + 6 > window.geometry.height - 19)
    throw invalid_argument("That cell is outside the bookmarkable area of this map.");
  // UIMiniMapWnd's bookmark placement stores the icon's top left; UIEditctrlWnd owns the append and reload.
  g_windowMgr.miniMapWndInfo.x = left;
  g_windowMgr.miniMapWndInfo.y = top;
  auto& editor = Open<UIEditctrlWnd>(WID_EDITCTRLWND);
  editor.edit->SetText(text.c_str());
  editor.SendMsg(editor.edit, UM_COMMAND, ID_OK, 0, 0, 0);
  if (g_windowMgr.editCtrlWnd) {
    Close(WID_EDITCTRLWND);
    throw runtime_error("The client could not write the bookmark file.");
  }
  const auto& added = *window.memoButtons[count];
  if (added.geometry.x != left || added.geometry.y != top) throw runtime_error("The client did not reload the new bookmark.");
  return Bookmarks(window);
}

Json MapBookmarkDelete(CGameMode&, const Json& args) {
  const int index = Int(args, "index", 0, 19);
  const auto text = Line(args, "text", 1024);
  auto& window = BookmarkMap();
  // The native button opens a blocking confirmation. Match the user's confirmation against the reloaded
  // label, then write the same remaining entries as SaveMemos, replacing the file only after a full write.
  const int count = window.LoadMemos();
  if (index >= count || text != window.memoButtons[index]->m_tooltip) throw invalid_argument("Bookmark index or label changed; check game_map.");
  char path[MAX_PATH];
  const int size = std::snprintf(path, sizeof(path), g_miniMapMemoPath, g_applicationDirectory, g_session.m_navigationPlayerMap);
  if (size <= 0 || size >= MAX_PATH - 4) throw runtime_error("Bookmark path is too long.");
  const std::string temporary = std::string(path) + ".tmp";
  FILE* file = nullptr;
  if (fopen_s(&file, temporary.c_str(), "wbx") != 0) throw runtime_error("Cannot create a temporary bookmark file.");
  bool written = true;
  for (int i = 0; i < count; ++i) {
    const auto& button = *window.memoButtons[i];
    if (i != index && IsBookmark(button) && std::fprintf(file, g_miniMapMemoLineFormat, button.geometry.x, button.geometry.y, button.m_tooltip.c_str()) < 0) {
      written = false;
      break;
    }
  }
  if (std::fclose(file) != 0 || !written || !MoveFileExA(temporary.c_str(), path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    DeleteFileA(temporary.c_str());
    throw runtime_error("Could not save the remaining bookmarks.");
  }
  window.memoCount = window.LoadMemos();
  if (window.memoCount != count - 1) throw runtime_error("The client could not reload the remaining bookmarks.");
  return Bookmarks(window);
}

Json WarpList(CGameMode&, const Json& args) {
  auto* window = static_cast<UIShowWarpWnd*>(g_windowMgr.LookupWindow(WID_SHOWWARPWND));
  if (!window) throw runtime_error("There is no read-only warp list open.");
  Json names(jsoncons::json_array_arg);
  for (const auto& name : window->m_list->lines) names.push_back(Utf8(name));
  if (Bool(args, "close", false)) {
    Interactive();
    window->SendMsg(nullptr, UM_COMMAND, ID_CLOSE, 0, 0, 0);
    if (Visible(WID_SHOWWARPWND)) throw runtime_error("The warp list did not close.");
  }
  return Json(jsoncons::json_object_arg, {{"destinations", std::move(names)}});
}
}
