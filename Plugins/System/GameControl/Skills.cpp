#include "ActionArgs.h"
#include "Client/Mode/GameModeEnums.h"
#include "Contents/Actors/ActorEnums.h"
#include "Contents/Actors/Pc.h"
#include "Contents/Items/ItemInfo.h"
#include "Contents/Items/ItemType.h"
#include "Contents/Skills/SkillId.h"
#include "Contents/Skills/SkillInfo.h"
#include "Contents/World/World.h"
#include "Resource/World/TerrainResource.h"
#include "UI/Dialogs/UITalkboxTrapInputWnd.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/Items/UISpellListWnd.h"
#include "UI/Lists/UIListBox.h"
#include "UI/Navigation/UIChooseWarpWnd.h"
#include "UI/Shortcuts/UIQuickSlotWnd.h"
#include "UI/Shortcuts/UIShortCutWnd.h"
#include "UI/Skill/UIGraffiStrboxWnd.h"
#include "UI/Skill/UINewSkillListWnd.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

// ServiceOptionActions.cpp exports the rotation used by the two turn commands, without a header declaration.
void RotatePlayerDirection(bool clockwise);

namespace gamecontrol {
namespace {
  int PreferredLevel(const CSkillInfo& skill) {
    if ((skill.id > 0 && skill.id <= 0x1F3E && static_cast<unsigned>(skill.id) < g_session.m_skillBundle.skillValues.size()) ||
        (skill.id > 10000 && static_cast<unsigned>(skill.id - 10000) < g_session.extendedSkillLevels.size())) {
      const int level = g_session.UseLevel(skill.id);
      if (level > 0 && level <= skill.level) return level;
    }
    return skill.level;
  }

  Json TargetState(CGameMode& game) {
    if (game.skillUseType == SUT_NOSKILL) return Json::null();
    return Json(jsoncons::json_object_arg, {{"skill", game.skillId}, {"level", game.skillUseLevel}, {"type", game.skillUseType}});
  }

  void CheckSkill(CGameMode& game, const CSkillInfo& skill) {
    if (!skill.available || skill.level <= 0 || !skill.type) throw runtime_error("That skill is not active and learned.");
    if (game.isPlayerDead || game.scene->player->isRiding || game.scene->player->render.state == ST_SIT ||
        game.IsMenuWindowOpen() || g_windowMgr.LookupWindow(WID_COLLECTIONSYSTEMWND) || g_windowMgr.merchantItemMyShopWnd || g_windowMgr.chatRoomWnd)
      throw runtime_error("The current character or window state prevents skill use.");
    if (!g_session.IsRequestReady(skill.id)) throw runtime_error("The skill is on cooldown.");
    if (skill.id == MC_VENDING || skill.id == MC_CHANGECART) {
      if (g_session.cartType <= 0) throw runtime_error("This skill requires an equipped cart.");
      if (g_session.m_sp < (skill.id == MC_VENDING ? 30 : 40)) throw runtime_error("Not enough SP.");
    }
  }

  Json Activated(CGameMode& game, const CSkillInfo& skill) {
    if (skill.type != SKILLTYPE_TOME && (game.skillUseType == SUT_NOSKILL || game.skillId != skill.id))
      throw runtime_error("The client did not select the skill.");
    return Json(jsoncons::json_object_arg, {{"skill", skill.id}, {"action", skill.type == SKILLTYPE_TOME ? "requested" : "targeting"},
                                           {"targeting", TargetState(game)}});
  }

  Json Activate(CGameMode& game, int id, const Json& args) {
    const CSkillInfo skill = g_session.LookupSkill(id);
    if (skill.id != id || g_session.IsHomunculusSkill(id) || g_session.IsMercenarySkill(id)) throw runtime_error("Not a character skill.");
    CheckSkill(game, skill);
    const int level = Has(args, "level") ? Int(args, "level", 1, skill.level) : PreferredLevel(skill);
    if (level != skill.level && !CSkillInfo::UsesLevel(id)) throw invalid_argument("This skill has a fixed use level.");
    game.SendMsg(MM_USING_SKILL, reinterpret_cast<std::intptr_t>(&skill), level, 0, 0);
    return Activated(game, skill);
  }

  void FinishTarget(CGameMode& game, int action) {
    CPlayer& player = *game.scene->player;
    if (player.proceedType != action || player.skillId != game.skillId) throw runtime_error("The character cannot target that skill now.");
    if (action == PT_GROUNDSKILL) player.SendMsg(nullptr, AM_SET_SKILL_USE_LEVEL, game.skillUseLevel, 0, 0, 0, 0, 0);
    game.SendMsg(MM_CANCEL_USE_SKILL, 0, 0, 0, 0);
  }

  UISpellListWnd& SpellPrompt() {
    if (!g_windowMgr.spellListWnd) throw runtime_error("No spell or skill selection prompt is open.");
    return *g_windowMgr.spellListWnd;
  }

  UIChooseWarpWnd& WarpPrompt() {
    if (!g_windowMgr.chooseWarpWnd || !g_windowMgr.chooseWarpWnd->m_list) throw runtime_error("No warp selection prompt is open.");
    return *g_windowMgr.chooseWarpWnd;
  }

  Json RespondText(const Json& args, bool cancel) {
    auto* graffiti = static_cast<UIGraffiStrboxWnd*>(g_windowMgr.LookupWindow(WID_GRAFFISTRBOXWND));
    auto* trap = static_cast<UITalkboxTrapInputWnd*>(g_windowMgr.LookupWindow(WID_TALKBOXTRAPINPUTWND));
    if (graffiti && trap) throw runtime_error("More than one skill text prompt is open.");
    UIWindow* prompt = graffiti ? static_cast<UIWindow*>(graffiti) : trap;
    if (!prompt || prompt->geometry.visible == WINDOW_HIDDEN) throw runtime_error("No skill text prompt is open.");
    UIEditCtrl* edit = graffiti ? graffiti->edit : trap->edit;
    if (!cancel) edit->SetText(Text(args, "text", edit->maximum).c_str());
    prompt->SendMsg(nullptr, UM_COMMAND, cancel ? ID_CANCEL : ID_OK, 0, 0, 0);
    return Ok();
  }

  UIShortCutWnd& ShortcutBar() {
    if (!g_windowMgr.shortCutWnd) throw runtime_error("The shortcut bar is not initialized.");
    return *g_windowMgr.shortCutWnd;
  }

  UIQuickSlotWnd* QuickBar() {
    return static_cast<UIQuickSlotWnd*>(g_windowMgr.LookupWindow(WID_QUIKSLOTWND));
  }

  Json ActivateSlot(CGameMode& game, UIWindow& bar, int index, unsigned id, bool isSkill, const NormalItemSlot* slot) {
    if (!id) throw runtime_error("This slot is empty.");
    if (isSkill) {
      const CSkillInfo skill = g_session.LookupSkill(id);
      CheckSkill(game, skill);
      if (slot && !ShortcutBar().MatchesShortcut(skill, slot)) throw runtime_error("This skill shortcut is unavailable.");
      bar.SendMsg(nullptr, UM_USE_SHORTEN_ITEM, index % 9, index / 9, 0, 0);
      return Activated(game, skill);
    }
    const ITEM_INFO item = g_session.LookupClientItem(static_cast<int>(id), 1);
    if (item.itemIndex <= 0) throw runtime_error("That item is not in the inventory.");
    const bool consume = item.itemType == TYPE_HEAL || item.itemType == TYPE_SCHANGE || item.itemType == TYPE_SPECIAL || item.itemType == TYPE_CASH_POINT_ITEM;
    if (consume && game.waitingUseItemAck) throw runtime_error("Another item request is pending.");
    const auto wear = game.waitingWearEquipAck;
    bar.SendMsg(nullptr, UM_USE_SHORTEN_ITEM, index % 9, index / 9, 0, 0);
    if (consume ? !game.waitingUseItemAck : game.waitingWearEquipAck == wear) throw runtime_error("The item shortcut was declined or unavailable.");
    const char* action = consume ? "use_requested" : item.bindOnEquip == 1 ? "confirm_binding" : "equip_requested";
    return Json(jsoncons::json_object_arg, {{"item", id}, {"action", action}});
  }
}

Json Skills(CGameMode& game, const Json&) {
  Json skills(jsoncons::json_array_arg);
  auto append = [&](const CSkillInfo& skill, bool additional) {
    skills.push_back(Json(jsoncons::json_object_arg, {{"id", skill.id}, {"name", Utf8(skill.DisplayName())}, {"id_name", Utf8(skill.IdName())},
      {"level", skill.level}, {"max_level", skill.maxLevel}, {"use_level", PreferredLevel(skill)}, {"available", skill.available != 0},
      {"upgradable", skill.upgradable != 0}, {"type", skill.type}, {"range", skill.range}, {"sp_cost", skill.spCost}, {"ap_cost", skill.apCost}, {"additional", additional}}));
  };
  for (const auto& skill : g_session.m_skillBundle.skills) append(skill, false);
  for (const auto& skill : g_session.m_additionalSkills) append(skill, true);
  Json result(jsoncons::json_object_arg, {{"skill_points", g_session.m_skillPoint}, {"targeting", TargetState(game)}, {"casting", game.scene->player->actorWindows[3] != 0}});
  result.insert_or_assign("skills", std::move(skills));
  return result;
}

Json SetSkillLevel(CGameMode&, const Json& args) {
  const int id = Int(args, "skill", 1, 0x1F3E);
  const CSkillInfo* skill = g_session.m_skillBundle.Find(id);
  if (!skill || !skill->available || skill->level <= 0 || !CSkillInfo::UsesLevel(id)) throw runtime_error("Not an adjustable learned skill.");
  const int level = Int(args, "level", 1, skill->level);
  g_session.m_skillBundle.SetSkillValue(id, level);
  if (auto* window = g_windowMgr.skillListWnd) {
    window->m_needsRedraw = 1;
    window->Invalidate();
  }
  return Ok();
}

Json SelectSkill(CGameMode& game, const Json& args) { return Activate(game, Int(args, "skill", 1, 65535), args); }

Json TargetSkillLevel(CGameMode& game, const Json& args) {
  if (!game.skillUseType) throw runtime_error("No skill is awaiting a target.");
  const auto* skill = g_session.m_skillBundle.Find(game.skillId);
  if (!skill || !CSkillInfo::UsesLevel(game.skillId)) throw runtime_error("The selected skill does not support level changes.");
  const int level = Int(args, "level", 1, skill->level);
  const int delta = level - game.skillUseLevel;
  game.SendMsg(delta < 0 ? MM_USESKILL_LEVEL_MINUS : MM_USESKILL_LEVEL_PLUS, delta < 0 ? -delta : delta, 0, 0, 0);
  if (game.skillUseLevel != level) throw runtime_error("The client refused the requested level.");
  return TargetState(game);
}

Json TargetSkillActor(CGameMode& game, const Json& args) {
  if (game.skillUseType != SUT_TO_CHARACTER && game.skillUseType != SUT_TO_ALL) throw runtime_error("No selected skill expects an actor.");
  const auto target = static_cast<std::uint32_t>(Integer(args, "target", 1, UINT_MAX));
  if (!game.scene->GetGameActorByAID(target)) throw runtime_error("No such actor in sight.");
  game.RequestPlayerAction(static_cast<int>(target), 0);
  if (static_cast<unsigned>(game.scene->player->proceedTargetGid) != target) throw runtime_error("The client refused the target.");
  FinishTarget(game, PT_SKILL);
  return Ok();
}

Json TargetSkillGround(CGameMode& game, const Json& args) {
  if (game.skillUseType != SUT_TO_GROUND) throw runtime_error("No selected skill expects a cell.");
  const int x = Int(args, "x"), y = Int(args, "y");
  if (!game.scene->terrain || !game.scene->terrain->CellAt(x, y)) throw invalid_argument("Cell is outside the current map.");
  CPlayer& player = *game.scene->player;
  player.SendMsg(nullptr, AM_PROCEEDGROUNDSKILL, game.skillId, x, y, 0, 0, 0);
  if (player.gSkillDx != x || player.gSkillDy != y) throw runtime_error("The client refused the cell.");
  FinishTarget(game, PT_GROUNDSKILL);
  return Ok();
}

Json TargetSkillUnit(CGameMode& game, const Json& args) {
  if (game.skillUseType != SUT_TO_SKILL) throw runtime_error("No selected skill expects a skill unit.");
  const auto target = static_cast<std::uint32_t>(Integer(args, "target", 1, UINT_MAX));
  if (!game.scene->GetSkillByAID(target)) throw runtime_error("No such ground skill unit in sight.");
  CPlayer& player = *game.scene->player;
  // GameModeActorPick passes the start of the four adjacent skill selection fields, copied synchronously by CPlayer.
  player.SendMsg(nullptr, AM_PROCEEDTOUCHSKILL, target, reinterpret_cast<std::intptr_t>(&game.skillUseType), 0, 0, 0, 0);
  if (static_cast<unsigned>(player.proceedTargetGid) != target) throw runtime_error("The client refused the unit.");
  FinishTarget(game, PT_TOUCH_SKILL);
  return Ok();
}

Json CancelSkill(CGameMode& game, const Json&) {
  if (!game.skillUseType) throw runtime_error("No skill is awaiting a target.");
  game.SendMsg(MM_CANCEL_USE_SKILL, 0, 0, 0, 0);
  return Ok();
}

Json CancelCast(CGameMode& game, const Json& args) {
  if (!game.scene->player->actorWindows[3]) throw runtime_error("There is no active cast gauge.");
  return Activate(game, SA_CASTCANCEL, args);
}

Json SkillChoices(CGameMode&, const Json&) {
  const auto& prompt = SpellPrompt();
  Json choices(jsoncons::json_array_arg);
  for (int id : prompt.m_skills) choices.push_back(Json(jsoncons::json_object_arg, {{"index", choices.size()}, {"skill", id}, {"name", Utf8(CSkillInfo::DisplayName(id))}}));
  Json result(jsoncons::json_object_arg, {{"source", prompt.m_sourceSkillId}});
  result.insert_or_assign("choices", std::move(choices));
  return result;
}

Json ChooseSkill(CGameMode&, const Json& args) {
  auto& prompt = SpellPrompt();
  prompt.m_selected = Int(args, "index", 0, static_cast<int>(prompt.m_skills.size()) - 1);
  prompt.SendMsg(nullptr, UM_COMMAND, ID_OK, 0, 0, 0);
  return Ok();
}

Json CancelSkillChoice(CGameMode&, const Json&) {
  SpellPrompt().SendMsg(nullptr, UM_COMMAND, ID_CANCEL, 0, 0, 0);
  return Ok();
}

Json SkillText(CGameMode&, const Json& args) { return RespondText(args, false); }
Json CancelSkillText(CGameMode&, const Json& args) { return RespondText(args, true); }

Json WarpChoices(CGameMode&, const Json&) {
  const auto& prompt = WarpPrompt();
  Json choices(jsoncons::json_array_arg);
  for (const auto& map : prompt.m_choices) choices.push_back(Json(jsoncons::json_object_arg, {{"index", choices.size()}, {"map", Utf8(map)}}));
  Json result(jsoncons::json_object_arg, {{"skill", prompt.skillId}});
  result.insert_or_assign("choices", std::move(choices));
  return result;
}

Json ChooseWarp(CGameMode&, const Json& args) {
  auto& prompt = WarpPrompt();
  prompt.m_list->selected = Int(args, "index", 0, static_cast<int>(prompt.m_choices.size()) - 1);
  prompt.SendMsg(nullptr, UM_COMMAND, ID_OK, 0, 0, 0);
  return Ok();
}

Json CancelWarp(CGameMode&, const Json&) {
  WarpPrompt().SendMsg(nullptr, UM_COMMAND, ID_CANCEL, 0, 0, 0);
  return Ok();
}

Json RememberWarp(CGameMode& game, const Json&) {
  game.SendMsg(MM_REMEMBER_WARPPOINT, 0, 0, 0, 0);
  return Ok();
}

Json Shortcuts(CGameMode&, const Json&) {
  Json slots(jsoncons::json_array_arg), quick(jsoncons::json_array_arg);
  for (int bank = 0; bank < 2; ++bank) {
    const auto* entries = bank ? g_session.m_secondaryShortcutSlots : g_session.m_shortcutSlots;
    for (int i = 0; i < 36; ++i) {
      const auto& entry = entries[g_session.RotateShortcut(i, bank)];
      if (entry.itemId) slots.push_back(Json(jsoncons::json_object_arg, {{"bank", bank}, {"slot", i}, {entry.enabled ? "skill" : "item", entry.itemId}, {"level", entry.value}}));
    }
  }
  if (auto* bar = QuickBar()) {
    for (int i = 0; i < 2; ++i) {
      const auto& entry = bar->m_entries[i];
      if (entry.id) quick.push_back(Json(jsoncons::json_object_arg, {{"slot", i}, {entry.skill ? "skill" : "item", entry.id}, {"count", entry.count}}));
    }
  }
  Json result(jsoncons::json_object_arg, {{"active_bank", g_session.GetOption(10)}});
  result.insert_or_assign("slots", std::move(slots));
  result.insert_or_assign("quick_slots", std::move(quick));
  return result;
}

Json ShortcutBank(CGameMode&, const Json& args) {
  const int bank = Int(args, "bank", 0, 1);
  if (bank != g_session.GetOption(10)) ShortcutBar().SendMsg(nullptr, UM_COMMAND, SHORTCUT_BUTTON_BANK, 0, 0, 0);
  if (bank != g_session.GetOption(10)) throw runtime_error("The bank did not change.");
  return Ok();
}

Json RotateShortcuts(CGameMode&, const Json& args) {
  const int rows = Has(args, "rows") ? Int(args, "rows", 1, 3) : 1;
  ShortcutBar().SendMsg(nullptr, UM_ROTATE_SHORTCUT_ROWS, rows, g_session.GetOption(10), 0, 0);
  return Ok();
}

Json UseShortcut(CGameMode& game, const Json& args) {
  const int index = Int(args, "slot", 0, 35);
  auto& bar = ShortcutBar();
  const auto* slot = bar.m_slots[index];
  if (!slot || g_session.GetOption(5) > 0) throw runtime_error("The shortcut bar is unavailable.");
  return ActivateSlot(game, bar, index, slot->itemId, slot->enabled != 0, slot);
}

Json UseQuickSlot(CGameMode& game, const Json& args) {
  const int index = Int(args, "slot", 0, 1);
  auto* bar = QuickBar();
  if (!bar) throw runtime_error("No quick slot window is open.");
  const auto& entry = bar->m_entries[index];
  return ActivateSlot(game, *bar, index, entry.id, entry.skill != 0, nullptr);
}

Json RotatePlayer(CGameMode& game, const Json& args) {
  if (!Has(args, "clockwise")) throw invalid_argument("clockwise is required.");
  if (!game.camera || game.isPlayerDead) throw runtime_error("Cannot turn now.");
  RotatePlayerDirection(Bool(args, "clockwise", false));
  return Ok();
}

Json ChangeDirection(CGameMode& game, const Json& args) {
  const int direction = Int(args, "direction", 0, 7);
  const int head = Has(args, "head") ? Int(args, "head", 0, 2) : 0;
  auto& render = game.scene->player->render;
  if (render.state != ST_STAND && render.state != ST_DAMAGE && render.state != ST_SIT) throw runtime_error("The character cannot turn now.");
  // Inverse of CPlayer::AngleToDirection; the client updates its own pose before sending the change.
  render.angle = static_cast<float>(((direction + 4) % 8) * 45);
  render.curMotion = head;
  game.SendMsg(MM_CHANGE_DIRECTION, direction, head, 0, 0);
  return Ok();
}
}
