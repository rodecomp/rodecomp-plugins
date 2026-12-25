// Achievements (WID_ACHIEVEMENTWND) and the achievement tracker (WID_ACHTRACINGWND) as documents.
// The window: the tab tree of UIAchievementWnd::CreateTab (UIAchWnd.cpp:219) selected with SelectTab, the "all" and
// "incomplete" filter of UIAchUpperWnd (its buttons' UM_COMMAND ID_RADIOBTN), the list UIAchListWnd::SetAchievements
// builds, and the selected entry as UIAchViewWnd::UpdateInfo shows it: description, objectives with progress, rewards,
// the reward button (ID_RECEIVE_ACHIEVEMENT_REWARD) and pinning to the tracker (CSession::ToggleTrackedAchievement, as
// UIAchListWnd::SendMsg). The summary tab shows the per-category completion and the two latest achievements.
// The tracker: g_session.trackedAchievements as UIAchTracingWnd::Paint lists it, expanded or folded, with the game's
// UM_TEXT_LBTN_UP commands (ID_TOGGLE_TRACKED_ACHIEVEMENT, ID_OPEN_TRACKED_ACHIEVEMENT).
#include "Controls.h"

#include "Client/Session/Session.h"
#include "Contents/Achievement/AchievementMgr.h"
#include "Contents/Tables/MessageTable.h"
#include "Resource/MSGSTRINGID.h"
#include "UI/Achievement/UIAchWnd.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"
#include "Utility/Text/FormatString.h"

#include <algorithm>

namespace {
  using namespace cui;
  using Rml::StringUtilities::EncodeRml;
  using std::to_string;

  std::string Msg(int id) { return ToUtf8(LookupMessage(id)); }

  // The tab tree as UIAchievementWnd::CreateTab labels it: group (sub -1 is the group itself), then its subs.
  struct TabEntry {
    int group, sub, message;
  };
  constexpr TabEntry kTabs[] = {
    {0, -1, MSI_ACHIEVEMENT_TAB_SUMMARY},
    {1, -1, MSI_ACHIEVEMENT_TAB_GENERAL},  {1, 0, MSI_ACHIEVEMENT_TAB_GENERAL_CHARACTER},
    {1, 1, MSI_ACHIEVEMENT_TAB_GENERAL_ACTION}, {1, 2, MSI_ACHIEVEMENT_TAB_GENERAL_REST},
    {2, -1, MSI_ACHIEVEMENT_TAB_ADVENTURE}, {2, 0, MSI_ACHIEVEMENT_TAB_ADVENTURE_RUNEMIDGARTS},
    {2, 1, MSI_ACHIEVEMENT_TAB_ADVENTURE_SCHWARZWALD}, {2, 2, MSI_ACHIEVEMENT_TAB_ADVENTURE_ARUNAFELTZ},
    {2, 3, MSI_ACHIEVEMENT_TAB_ADVENTURE_ANOTHERWORLD}, {2, 4, MSI_ACHIEVEMENT_TAB_ADVENTURE_LOCALIZING},
    {2, 5, MSI_ACHIEVEMENT_TAB_ADVENTURE_DUNGEON},
    {3, -1, MSI_ACHIEVEMENT_TAB_BATTLE}, {3, 0, MSI_ACHIEVEMENT_TAB_BATTLE_PVP}, {3, 1, MSI_ACHIEVEMENT_TAB_BATTLE_TRAINING},
    {4, -1, MSI_ACHIEVEMENT_TAB_QUEST}, {4, 0, MSI_ACHIEVEMENT_TAB_QUEST_EPISODE}, {4, 1, MSI_ACHIEVEMENT_TAB_QUEST_GENERAL},
    {5, -1, MSI_ACHIEVEMENT_TAB_MEMORIAL}, {5, 0, MSI_ACHIEVEMENT_TAB_MEMORIAL_MIDGARD},
    {5, 1, MSI_ACHIEVEMENT_TAB_MEMORIAL_ANOTHERWORLD}, {5, 2, MSI_ACHIEVEMENT_TAB_MEMORIAL_REST},
    {6, -1, MSI_ACHIEVEMENT_TAB_ACHIEVEMENT},
  };

  bool HasRewardIds(const AchievementRewardIds& reward) { return reward.itemId > 0 || reward.titleId > 0 || reward.buffId > 0; }

  class Achievements final : public ControlsWindow {
  public:
    Achievements() : ControlsWindow(WID_ACHIEVEMENTWND, "achievements", "Achievements", 640, Command(ID_CLOSE)) {}

    static int Selected(const UIAchievementWnd& w) {
      const UIAchListWnd* list = w.list;
      if (!list || list->selectedIndex < 0 || static_cast<unsigned>(list->selectedIndex) >= list->ids.size()) return -1;
      return list->ids[list->selectedIndex];
    }

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& ach = static_cast<UIAchievementWnd&>(w);
      Hash h;
      for (int v : {ach.group, ach.sub, ach.upper ? ach.upper->selected : -1, Selected(ach), g_session.achievementScore,
                    static_cast<int>(g_session.achievementLevel), g_session.achievementCompleted, g_session.achievementTotal})
        h.Add(static_cast<std::uint64_t>(v));
      if (ach.list) for (int id : ach.list->ids) {
        const SessionRecord6144 r = g_session.FindAchievementRecord(id);
        h.Add(static_cast<std::uint64_t>(id));
        h.Add(r.completed + 2u * r.rewarded + 4u * g_session.HasTrackedAchievement(id));
        for (auto o : r.objectives) h.Add(o);
      }
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& ach = static_cast<UIAchievementWnd&>(w);
      Header(c);

      c.Raw("<div class='ach-body'><div class='ach-side'>");
      // Category sidebar: UIAchTab::NotifySelection sends UM_TAB (group, -1) for a group and (group, sub) for a sub.
      for (const TabEntry& t : kTabs) {
        const int group = t.group, sub = t.sub;
        if (sub == -1) {
          const bool on = ach.group == group;
          std::string label = EncodeRml(Msg(t.message));
          if (group != 0) {
            label += " <span class='cui-muted'>" + to_string(g_achievementMgr->GetCompletedCount(group, -1)) + "/" +
                     to_string(g_achievementMgr->GetAchievementCount(group, -1)) + "</span>";
          }
          c.Raw("<div class='ach-group" + std::string(on ? " selected'" : "'") +
                c.On("click", [group](UIWindow& target) { target.SendMsg(nullptr, UM_TAB, group, -1, 0, 0); }) + ">" + label + "</div>");
        } else if (ach.group == group) {
          c.Raw("<div class='ach-sub" + std::string(ach.sub == sub ? " selected'" : "'") +
                c.On("click", [group, sub](UIWindow& target) { target.SendMsg(nullptr, UM_TAB, group, sub, 0, 0); }) + ">" +
                EncodeRml(Msg(t.message)) + "</div>");
        }
      }
      c.Raw("</div><div class='ach-main'>");

      if (ach.group == 0) {
        Summary(c);
      } else {
        List(c, ach);
      }
      c.Raw("</div></div>");
    }

  private:
    static std::string Bar(int current, int maximum) {
      const long long pct = maximum > 0 ? std::clamp(current * 100LL / maximum, 0LL, 100LL) : 0LL;
      return "<div class='ach-bar'><div class='ach-fill' style='width:" + to_string(pct) + "%;'></div></div>";
    }

    static std::string Icon(const AchievementInfo& info) {
      return "<img class='ach-icon' src=\"" +
             EncodeRml(ResourceSource("\xC0\xAF\xC0\xFA\xC0\xCE\xC5\xCD\xC6\xE4\xC0\xCC\xBD\xBA\\achievement_re\\icon_" + info.iconName + ".bmp")) +
             "\"/>";
    }

    // Level badge, progress to the next grade, score and completed totals (UIAchUpperWnd's gauges).
    static void Header(Controls& c) {
      c.Raw("<div class='ach-head'><div class='ach-level'><span class='ach-level-num'>" + to_string(g_session.achievementLevel) +
            "</span><span class='ach-level-cap'>LEVEL</span></div><div class='ach-head-main'><div class='ach-head-line'><span>" +
            EncodeRml(Msg(MSI_ACHIEVEMENT_NEXT_GRADE)) + "</span><span>" + to_string(g_session.achievementCompleted) + " / " +
            to_string(g_session.achievementTotal) + "</span></div><div class='ach-progress'>" +
            Bar(g_session.achievementCompleted, g_session.achievementTotal) + "</div></div>");
      int done = 0, total = 0;
      for (const TabEntry& t : kTabs) {
        if (t.sub != -1 || t.group == 0) continue;
        done += g_achievementMgr->GetCompletedCount(t.group, -1);
        total += g_achievementMgr->GetAchievementCount(t.group, -1);
      }
      c.Raw("<div class='ach-stat'><span class='ach-stat-num'>" + Grouped(g_session.achievementScore) +
            "</span><span class='ach-stat-cap'>Points</span></div><div class='ach-stat'><span class='ach-stat-num'>" + to_string(done) +
            "/" + to_string(total) + "</span><span class='ach-stat-cap'>Completed</span></div></div>");
    }

    static void List(Controls& c, UIAchievementWnd& ach) {
      // "All" / "Incomplete": the upper window's radio buttons (UIAchUpperWnd::SendMsg ID_RADIOBTN).
      if (UIAchUpperWnd* upper = ach.upper) {
        c.Raw("<div class='ach-filter'><span class='ach-filter-title'>" + EncodeRml(ToUtf8(upper->title.c_str())) +
              " <span class='cui-muted'>" + to_string(upper->completedCount) + "/" + to_string(upper->achievementCount) + "</span></span>");
        for (int index = 0; index < 2; ++index) {
          c.Raw("<span class='ach-pill" + std::string(upper->selected == index ? " selected'" : "'") + c.On("click", [index](UIWindow& target) {
            auto& live = static_cast<UIAchievementWnd&>(target);
            if (live.upper && live.upper->buttons[index]) live.upper->SendMsg(live.upper->buttons[index], UM_COMMAND, ID_RADIOBTN, 0, 0, 0);
          }) + ">" + EncodeRml(Msg(index == 0 ? MSI_THE_WHOLE : MSI_INCOMPLETE)) + "</span>");
        }
        c.Raw("</div>");
      }

      const int selected = Selected(ach);
      if (!ach.list || ach.list->ids.empty()) {
        c.Raw("<div class='cui-empty'>No achievements here.</div>");
        return;
      }
      for (unsigned index = 0; index < ach.list->ids.size(); ++index) {
        const int id = ach.list->ids[index];
        const auto found = ach.achievements.find(id);
        if (found == ach.achievements.end()) continue;
        const AchievementInfo& info = found->second;
        const SessionRecord6144 record = g_session.FindAchievementRecord(id);
        const bool done = record.completed != 0;
        std::string cls = "ach-card";
        if (done) cls += " done";
        if (id == selected) cls += " selected";
        const int row = static_cast<int>(index);
        c.Raw("<div class='" + cls + "'" + c.On("click", [row](UIWindow& target) {
          auto& live = static_cast<UIAchievementWnd&>(target);
          if (live.list) live.list->SelectAchievement(row);
        }) + ">" + Icon(info) + "<div class='ach-card-main'><div class='ach-card-top'><span class='ach-title'>" +
              EncodeRml(ToUtf8(info.title.c_str())) + "</span><span class='ach-points'>" + to_string(info.points) + " pts</span></div>");
        c.Raw("<div class='ach-desc'>" + RichText(info.summaryText.empty() ? info.description.c_str() : info.summaryText.c_str()) + "</div>");

        // Overall progress: objectives done (count mode sums the counters).
        int current = 0, target = 0;
        for (unsigned o = 0; o < info.rewards.size() && o < 10; ++o) {
          const int value = static_cast<int>(record.objectives[o]);
          if (info.progressMode == 1) {
            current += std::min(value, info.rewards[o].targetCount);
            target += info.rewards[o].targetCount;
          } else {
            current += value > 0;
            ++target;
          }
        }
        if (done) current = target;
        if (target > 0) c.Raw("<div class='ach-progress'>" + Bar(current, target) + "<span>" + to_string(current) + " / " + to_string(target) + "</span></div>");

        c.Raw("<div class='ach-tags'>");
        if (done) c.Raw("<span class='ach-tag gold'>" + to_string(record.year) + "." + to_string(record.month) + "." + to_string(record.day) + "</span>");
        if (HasRewardIds(info.reward)) {
          if (record.rewarded) c.Raw("<span class='ach-tag'>Reward claimed</span>");
          else if (done) c.Raw("<span class='ach-tag claim'>Reward ready</span>");
          else c.Raw("<span class='ach-tag'>Reward</span>");
        }
        if (g_session.HasTrackedAchievement(id)) c.Raw("<span class='ach-tag'>Tracked</span>");
        c.Raw("</div>");
        if (id == selected) Detail(c, id, info, record);
        c.Raw("</div></div>");
      }
    }

    // UIAchViewWnd::UpdateInfo: description, objectives with progress, rewards, the reward button, pinning.
    static void Detail(Controls& c, int id, const AchievementInfo& info, const SessionRecord6144& record) {
      c.Raw("<div class='ach-detail'>");
      if (!info.summaryText.empty()) c.Raw("<div class='ach-desc'>" + RichText(info.description.c_str()) + "</div>");
      for (unsigned index = 0; index < info.rewards.size() && index < 10; ++index) {
        const AchievementReward& objective = info.rewards[index];
        const int progress = static_cast<int>(record.objectives[index]);
        const bool met = record.completed || (info.progressMode == 1 ? progress >= objective.targetCount : progress > 0);
        c.Raw("<div class='ach-objective'><span class='ach-objective-text" + std::string(met ? " done'>" : "'>") +
              EncodeRml(ToUtf8(objective.text.c_str())) + "</span>");
        if (info.progressMode == 1) {
          c.Raw(Bar(progress, objective.targetCount) + "<span>" + to_string(std::min(progress, objective.targetCount)) + " / " +
                to_string(objective.targetCount) + "</span>");
        }
        c.Raw("</div>");
      }
      if (HasRewardIds(info.reward)) {
        c.Raw("<div class='ach-section'>Reward</div><div class='ach-reward'>");
        if (info.reward.itemId > 0) {
          ITEM_INFO item;
          item.itemId = to_string(info.reward.itemId);
          item.identified = 1;
          c.Item(item);
          c.Raw("<span class='ach-objective-text'>" + EncodeRml(ToUtf8(item.DisplayName(0).c_str())) + "</span>");
        }
        if (info.reward.titleId > 0)
          c.Raw("<span class='ach-tag gold'>" + EncodeRml("Title: " + ToUtf8(g_session.GetJobTitleString(info.reward.titleId).c_str())) + "</span>");
        if (info.reward.buffId > 0) c.Raw("<span class='ach-tag gold'>Buff</span>");
        c.Raw("</div>");
      }
      c.BeginRow();
      // The button is shown while unclaimed and enabled once completed.
      if (HasRewardIds(info.reward) && !record.rewarded) {
        c.Button("Claim reward", [](UIWindow& target) {
          auto& live = static_cast<UIAchievementWnd&>(target);
          if (live.view) live.view->SendMsg(nullptr, UM_COMMAND, ID_RECEIVE_ACHIEVEMENT_REWARD, 0, 0, 0);
        }, record.completed == 1);
      }
      c.Button(g_session.HasTrackedAchievement(id) ? "Unpin" : "Pin to tracker", [id](UIWindow&) {
        if (g_session.ToggleTrackedAchievement(id)) {
          if (UIWindow* tracker = g_windowMgr.EnsureWindow(WID_ACHTRACINGWND)) tracker->Invalidate();
        }
      });
      c.EndRow();
      c.Raw("</div>");
    }

    static void Summary(Controls& c) {
      c.Raw("<div class='ach-section'>" + EncodeRml(Msg(MSI_ACHIEVEMENT_TAB_TOTAL)) + "</div><div class='ach-group-grid'>");
      for (const TabEntry& t : kTabs) {
        if (t.sub != -1 || t.group == 0) continue;
        const int group = t.group;
        const int done = g_achievementMgr->GetCompletedCount(group, -1), total = g_achievementMgr->GetAchievementCount(group, -1);
        c.Raw("<div class='ach-group-card" + std::string(total > 0 && done >= total ? " done'" : "'") +
              c.On("click", [group](UIWindow& target) { target.SendMsg(nullptr, UM_TAB, group, -1, 0, 0); }) + "><div class='ach-card-top'><span class='ach-title'>" +
              EncodeRml(Msg(t.message)) + "</span><span class='cui-muted'>" + to_string(done) + " / " + to_string(total) +
              "</span></div><div class='ach-progress'>" + Bar(done, total) + "</div></div>");
      }
      c.Raw("</div>");
      int second = 0, first = 0;
      g_session.FindLatestCompletedAchievements(&second, &first);
      c.Raw("<div class='ach-section'>" + EncodeRml(Msg(MSI_ACHIEVEMENT_RECENT_ACHIEVEMENT)) + "</div>");
      bool any = false;
      for (const int id : {first, second}) {
        AchievementInfo info;
        if (!g_achievementMgr->GetAchievement(info, id)) continue;
        any = true;
        c.Raw("<div class='ach-card done'" +
              c.On("click", [id](UIWindow& target) { static_cast<UIAchievementWnd&>(target).SelectAchievement(id); }) + ">" + Icon(info) +
              "<div class='ach-card-main'><div class='ach-card-top'><span class='ach-title'>" + EncodeRml(ToUtf8(info.title.c_str())) +
              "</span><span class='ach-points'>" + to_string(info.points) + " pts</span></div><div class='ach-desc'>" +
              RichText(info.summaryText.empty() ? info.description.c_str() : info.summaryText.c_str()) + "</div></div></div>");
      }
      if (!any) c.Raw("<div class='cui-empty'>No achievement completed yet.</div>");
    }
  };

  class AchievementTracker final : public ControlsWindow {
  public:
    AchievementTracker() : ControlsWindow(WID_ACHTRACINGWND, "achievementtracker", "Tracked achievements", 300, Close(WID_ACHTRACINGWND)) {}

    std::uint64_t Stamp(UIWindow&) const override {
      Hash h;
      for (const auto& e : g_session.trackedAchievements) {
        h.Add(static_cast<std::uint64_t>(e.id));
        h.Add(e.expanded + 2u * e.completed);
        h.Add(e.title);
        for (const auto& condition : e.objectives) {
          h.Add(condition.text);
          h.Add(condition.completed);
        }
      }
      return h.value;
    }

    void Build(Controls& c, UIWindow&) override {
      if (g_session.trackedAchievements.empty()) {
        c.Label("Pin achievements in the achievement window to follow them here.");
        return;
      }
      // UIAchTracingWnd::Paint: unfinished entries first, then completed ones.
      for (int pass = 0; pass < 2; ++pass) {
        for (const auto& e : g_session.trackedAchievements) {
          if ((e.completed == 1) != (pass == 1)) continue;
          const int id = e.id;
          c.BeginRow();
          std::string label = "\xE2\x97\x8F [" + ToUtf8(e.title.c_str()) + "]";
          if (!e.expanded) label += " (+" + to_string(e.objectives.size()) + ")";
          c.Button(label, Message(UM_TEXT_LBTN_UP, ID_TOGGLE_TRACKED_ACHIEVEMENT, id));
          c.Button("Open", Message(UM_TEXT_LBTN_UP, ID_OPEN_TRACKED_ACHIEVEMENT, id));
          c.EndRow();
          if (e.expanded) {
            for (const auto& condition : e.objectives)
              c.Label((condition.completed ? "\xE2\x9C\x93 " : "\xE2\x80\xA2 ") + ToUtf8(condition.text.c_str()));
          }
        }
      }
    }
  };
}

namespace cui {
  std::unique_ptr<Window> MakeAchievements() { return std::make_unique<Achievements>(); }
  std::unique_ptr<Window> MakeAchievementTracker() { return std::make_unique<AchievementTracker>(); }
}
