// The emote list (WID_CASHEMOTIONLISTWND) and pet evolution (WID_PETEVOLUTIONWND) as documents.
// Emotes: the packs of g_cashEmotionMgr in the game's tabs (basic, purchased, not purchased). A click plays the
// emote with the game's CCashEmotionAction_Play (dice and yut roll there, MM_REQ_EMOTION); "Use in macro" writes its
// name into the emotion macro or chat box, as the game's basic list does (CCashEmotionAction_Register). Buying a
// pack selects it (UM_TOGGLEPUSH) and runs the window's own ID_CASHEMOTION_BUY (Basic Skill, price, confirmation).
// Pet evolution: the materials g_petEvolutionMgr lists for the pair UM_SET_PET_EVOLUTION_MATERIALS set; evolve is the
// window's own ID_OK (material and accessory checks, packet).
#include "Controls.h"

#include "Client/Session/Session.h"
#include "Contents/CashEmotion/CashEmotionActions.h"
#include "Contents/CashEmotion/CashEmotionMgr.h"
#include "Contents/Items/ItemInfo.h"
#include "Contents/Pet/PetEvolutionMgr.h"
#include "Contents/Tables/MessageTable.h"
#include "Resource/MSGSTRINGID.h"
#include "UI/CashEmotion/UICashEmotionListWnd.h"
#include "UI/Chat/UINewChatWnd.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/Emotion/UIEmotionWnd.h"
#include "UI/Status/UIPetEvolutionWnd.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

#include <algorithm>

namespace {
  using namespace cui;
  using std::to_string;

  // UICashEmotionWnd.cpp's tab values (no header declares them).
  enum EmoteTab : char { kBasic = 1, kPurchased = 2, kUnpurchased = 3, kSearch = 4 };

  class Emotes final : public ControlsWindow {
  public:
    Emotes() : ControlsWindow(WID_CASHEMOTIONLISTWND, "emotes", "Emotes", 420, Command(ID_CLOSE)) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& list = static_cast<UICashEmotionListWnd&>(w);
      Hash h;
      h.Add(static_cast<std::uint64_t>(list.m_tab));
      h.Add(static_cast<std::uint64_t>(m_pack));
      h.Add(static_cast<std::uint64_t>(g_cashEmotionMgr->selectedPackId));
      for (int id : g_cashEmotionMgr->m_ownedPacks) h.Add(static_cast<std::uint64_t>(id));
      for (int id : g_cashEmotionMgr->m_unownedPacks) h.Add(static_cast<std::uint64_t>(id));
      h.Add(static_cast<std::uint64_t>(g_session.GetInventoryItemCount(g_cashEmotionMgr->purchaseItemId)));
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& list = static_cast<UICashEmotionListWnd&>(w);
      CCashEmotionMgr& mgr = *g_cashEmotionMgr;
      // Tabs: the window's own SetTab (it refreshes its lists and the buy button).
      c.BeginRow();
      const std::pair<char, const char*> tabs[] = {{kBasic, "Basic"}, {kPurchased, "Owned"}, {kUnpurchased, "Shop"}};
      for (const auto& [tab, label] : tabs) {
        c.Tab(label, list.m_tab == tab, [this, tab = tab](UIWindow& target) {
          m_pack = 0;
          static_cast<UICashEmotionListWnd&>(target).SetTab(tab);
        });
      }
      c.Button("Chat macros", Command(ID_CASHEMOTION_SHORTCUT));
      c.EndRow();

      if (list.m_tab == kBasic) {
        Pack(c, mgr.BasePackId(), mgr.FindBaseEmotions(nullptr));
        return;
      }
      const bool owned = list.m_tab == kPurchased;
      const std::vector<int> packs = owned ? mgr.SortOwnedPacks(nullptr) : mgr.SortUnownedPacks(nullptr);
      if (packs.empty()) {
        c.Label(owned ? "No emote packs owned yet." : "No emote packs on sale.");
        return;
      }
      if (!std::count(packs.begin(), packs.end(), m_pack)) m_pack = packs.front();
      c.BeginList();
      for (const int pack : packs) {
        const char* title = mgr.GetPackTitle(pack);
        std::string label = title ? ToUtf8(title) : "Pack " + to_string(pack);
        if (!owned) {
          const int price = mgr.GetPackPrice(pack);
          label += price == 0 ? "  (free)" : "  (" + to_string(price) + ")";
        }
        c.Row(label, pack == m_pack, [this, pack](UIWindow&) { m_pack = pack; Refresh(); });
      }
      c.EndList();
      Pack(c, m_pack, mgr.GetPackEmotions(m_pack));
      if (!owned) {
        ITEM_INFO payment;
        payment.SetItemId(mgr.purchaseItemId);
        payment.identified = 1;
        c.Label("Owned " + ToUtf8(payment.DisplayName(0).c_str()) + ": " + to_string(g_session.GetInventoryItemCount(mgr.purchaseItemId)));
        c.Button("Buy pack", [pack = m_pack](UIWindow& target) {
          target.SendMsg(nullptr, UM_TOGGLEPUSH, pack, 0, 0, 0);
          target.SendMsg(nullptr, UM_COMMAND, ID_CASHEMOTION_BUY, 0, 0, 0);
        }, mgr.IsPackAvailable(mgr.GetServerTime(), m_pack));
      }
    }

  private:
    void Pack(Controls& c, int pack, const std::vector<int>& emotions) {
      const bool playable = pack == g_cashEmotionMgr->BasePackId() || g_cashEmotionMgr->IsOwnedPack(pack);
      c.BeginRow();
      for (const int emotion : emotions) {
        const char* name = g_cashEmotionMgr->GetEmotionName(pack, emotion);
        const std::string label = name ? ToUtf8(name) : to_string(emotion);
        c.Button(label, [pack, emotion](UIWindow&) {
          CCashEmotionAction_Play play;
          play.Execute(pack, emotion);
        }, playable);
      }
      c.EndRow();
      if (!playable) return;
      // CCashEmotionAction_Register::Execute (the exe has no destructor to use the class with): the emote's name into
      // the hovered macro field or the chat box.
      c.Rich("<span class='cui-muted'>Use in macro or chat:</span>");
      c.BeginRow();
      for (const int emotion : emotions) {
        const char* name = g_cashEmotionMgr->GetEmotionName(pack, emotion);
        c.Button(name ? ToUtf8(name) : to_string(emotion), [pack, emotion](UIWindow&) {
          const char* text = g_cashEmotionMgr->GetEmotionName(pack, emotion);
          if (!text) return;
          if (auto* macros = g_windowMgr.emotionWnd) {
            macros->SetMacroText(text, -1);
          } else if (auto* chat = ChatWindow(); chat && chat->m_chatEdit) {
            chat->m_chatEdit->SetText(text);
            chat->m_chatEdit->Invalidate();
          }
        });
      }
      c.EndRow();
    }

    int m_pack = 0;
  };

  class PetEvolution final : public ControlsWindow {
  public:
    PetEvolution() : ControlsWindow(WID_PETEVOLUTIONWND, "petevolution", "Pet evolution", 340, Command(ID_CLOSE)) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& evo = static_cast<UIPetEvolutionWnd&>(w);
      Hash h;
      h.Add(static_cast<std::uint64_t>(evo.m_petEggId));
      h.Add(static_cast<std::uint64_t>(evo.m_evolvedEggId));
      h.Add(static_cast<std::uint64_t>(g_session.petAccessory));
      for (const auto& [item, count] : evo.m_materials) {
        h.Add(static_cast<std::uint64_t>(item));
        h.Add(static_cast<std::uint64_t>(count));
        h.Add(static_cast<std::uint64_t>(g_session.LookupClientItem(item, 1).quantity));
      }
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& evo = static_cast<UIPetEvolutionWnd&>(w);
      auto petName = [](int egg) {
        const char* name = g_session.GetPetString(g_session.GetPetJobByEggItem(egg));
        return name ? ToUtf8(name) : std::string();
      };
      auto egg = [&c](int id) {
        ITEM_INFO item;
        item.SetItemId(id);
        item.identified = 1;
        c.Item(item);
      };
      c.BeginRow();
      egg(evo.m_petEggId);
      c.Label(petName(evo.m_petEggId) + "  \xE2\x86\x92  " + petName(evo.m_evolvedEggId));
      egg(evo.m_evolvedEggId);
      c.EndRow();
      c.Label("Materials");
      bool ready = true;
      for (const auto& [id, count] : evo.m_materials) {
        ITEM_INFO item;
        item.SetItemId(id);
        item.identified = 1;
        const int owned = g_session.LookupClientItem(id, 1).quantity;
        ready = ready && owned >= count;
        c.BeginRow();
        c.Item(item);
        c.Label(ToUtf8(item.DisplayName(0).c_str()) + "  " + to_string(owned) + " / " + to_string(count));
        c.EndRow();
      }
      if (g_session.petAccessory != 0) c.Label(ToUtf8(LookupMessage(MSI_PET_EVOLUTION_FAIL_PET_ACC_OFF)));
      c.BeginRow();
      c.Button("Evolve", Command(ID_OK), ready && g_session.petAccessory == 0);
      c.Button("Cancel", Command(ID_CANCEL));
      c.EndRow();
    }
  };
}

namespace cui {
  std::unique_ptr<Window> MakeEmotes() { return std::make_unique<Emotes>(); }
  std::unique_ptr<Window> MakePetEvolution() { return std::make_unique<PetEvolution>(); }
}
