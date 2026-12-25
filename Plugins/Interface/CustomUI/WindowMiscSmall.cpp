// The remaining small windows of the group as documents: the older cash shop (WID_NCASHWND, UInCashWnd), the
// context menu of a dropped item (WID_TRANSMENUWND), a note (WID_NOTEWND), the GM limited-sale tool
// (WID_ACCOUNTLIMITEDTOOLWND), the event balloon button (WID_BALLOONOPENBTN), debuff removal (WID_DEBUFFREMOVEWND),
// a full-screen RP image (WID_RPIMAGEWND2), the camera readout (WID_VIEWCAMERAINFOWND), the video player
// (WID_VIDEOWND) and the Lua layout windows (reload scripts, battlefield info, test layer, macro setup, 171).
// Cash shop: the category list (items, 8 per page) and the cart (g_session purchase items), the point field, tabs,
// pages, search, refresh, buy and reset as the window's own commands. Adding and removing go through the game's own
// item drags into the window's DragAndDrop (as dragging between its list and its cart does), so the amount window,
// the bargain stock check and the 8-item limit still apply.
// Video: the movie frame is the game's own drawing (the whole window is the picture), with its skip / pause commands.
#include "Controls.h"

#include "Client/Mode/CGameMode.h"
#include "Client/Mode/ModeDragState.h"
#include "Client/Mode/ModeMgr.h"
#include "Client/Session/Session.h"
#include "Contents/Camera/Camera.h"
#include "Contents/Items/ItemInfo.h"
#include "Contents/World/World.h"
#include "Contents/Tables/MessageTable.h"
#include "Resource/MSGSTRINGID.h"
#include "UI/Buttons/UIBitmapButton.h"
#include "UI/Buttons/UIBalloonOpenBtn.h"
#include "UI/Dialogs/UIAccountLimitedToolWnd.h"
#include "UI/Dialogs/UINoteWnd.h"
#include "UI/Dialogs/UIRPImageWnd2.h"
#include "UI/Dialogs/UITransMenuWnd.h"
#include "UI/Dialogs/UIVideoWnd.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/Shop/UInCash_CallWnd.h"
#include "UI/Skill/UIDebuffRemoveWnd.h"
#include "UI/Text/UIStaticText.h"
#include "UI/Text/UIStaticText_LF.h"
#include "UI/Text/UITextViewer.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

namespace {
  using namespace cui;
  using std::to_string;

  std::string Msg(int id) { return ToUtf8(LookupMessage(id)); }

  class OldCashShop final : public ControlsWindow {
  public:
    OldCashShop() : ControlsWindow(WID_NCASHWND, "oldcashshop", "Cash shop", 560, Command(ID_CLOSE)) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& s = static_cast<UInCashWnd&>(w);
      Hash h;
      for (int v : {s.m_tab, s.m_page, s.m_pageCount, s.m_pointBalance, s.m_cashBalance, s.m_totalPrice}) h.Add(static_cast<std::uint64_t>(v));
      for (const ITEM_INFO& item : s.items) {
        h.Add(item.itemId);
        h.Add(static_cast<std::uint64_t>(item.quantity));
      }
      const int cart = g_session.GetNumPurchaseItems();
      for (int index = 0; index < cart; ++index) {
        const ITEM_INFO item = g_session.GetPurchaseItemInfoBySequence(index);
        h.Add(item.itemId);
        h.Add(static_cast<std::uint64_t>(item.quantity));
      }
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& s = static_cast<UInCashWnd&>(w);
      static const std::pair<int, const char*> kTabs[] = {
        {ID_CASHSHOP_TAB_NEW, "New"},          {ID_CASHSHOP_TAB_POPULAR, "Popular"},   {ID_CASHSHOP_TAB_LIMITED, "Limited"},
        {ID_CASHSHOP_TAB_RENTAL_EQUIP, "Rental"}, {ID_CASHSHOP_TAB_PERMANENT_EQUIP, "Equipment"}, {ID_CASHSHOP_TAB_BUFF, "Buffs"},
        {ID_CASHSHOP_TAB_RECOVERY, "Recovery"}, {ID_CASHSHOP_TAB_ETC, "Etc"},          {ID_CASHSHOP_TAB_BARGAIN, "Bargain"},
        {ID_CASHSHOP_TAB_SEARCH, "Search"},
      };
      c.BeginRow();
      for (int index = 0; index < 10; ++index) c.Tab(kTabs[index].second, s.m_tab == index, Command(kTabs[index].first));
      c.EndRow();
      c.BeginRow();
      c.Field("find", "", "", 40, FieldType::Text, Find());
      c.Button("Search", Find());
      if (s.m_tab == NCASH_BUTTON_TAB_BARGAIN) c.Button("Refresh stock", Command(ID_REFRESH));
      c.EndRow();

      // UInCashWnd::DrawItems: eight per page.
      int index = 0;
      for (const ITEM_INFO& item : s.items) {
        if (index++ < s.m_page * 8 - 8) continue;
        if (index > s.m_page * 8) break;
        c.BeginRow();
        c.Item(item);
        c.Label(ToUtf8(item.DisplayName(0).c_str()) + "  " + to_string(item.price) + " C" +
                (s.m_tab == NCASH_BUTTON_TAB_BARGAIN ? "  (" + to_string(item.quantity) + " left)" : ""));
        c.Button("Add", Drag(item, DRAG_ITEM_STORAGE, 500));
        c.EndRow();
      }
      c.BeginRow();
      c.Button("\xC2\xAB", Command(ID_FIRST_PAGE), s.m_page > 1);
      c.Button("\xE2\x80\xB9", Command(ID_PREV_PAGE), s.m_page > 1);
      c.Label(to_string(s.m_page) + " / " + to_string(s.m_pageCount));
      c.Button("\xE2\x80\xBA", Command(ID_NEXT_PAGE), s.m_page < s.m_pageCount);
      c.Button("\xC2\xBB", Command(ID_LAST_PAGE), s.m_page < s.m_pageCount);
      c.EndRow();

      c.Label("Cart");
      const int cart = g_session.GetNumPurchaseItems();
      for (int i = 0; i < cart; ++i) {
        const ITEM_INFO item = g_session.GetPurchaseItemInfoBySequence(i);
        if (item.itemIndex <= 0) continue;
        c.BeginRow();
        c.Item(item);
        c.Label(ToUtf8(item.DisplayName(0).c_str()) + " x" + to_string(item.quantity));
        c.Button("Remove", Drag(item, DRAG_ITEM_PURCHASE_CART, 100));
        c.EndRow();
      }
      c.Label("Total " + to_string(s.m_totalPrice) + " C   Cash " + to_string(s.m_cashBalance) + "   Points " + to_string(s.m_pointBalance));
      c.Field("points", "Use points", s.m_pointEdit ? ToUtf8(s.m_pointEdit->Text()) : "0", 10, FieldType::Number);
      c.BeginRow();
      c.Button("Buy", [this](UIWindow& target) {
        auto& live = static_cast<UInCashWnd&>(target);
        if (live.m_pointEdit) live.m_pointEdit->SetText(FromUtf8(Value("points")).c_str());
        live.SendMsg(nullptr, UM_COMMAND, ID_BUY, 0, 0, 0);
      }, s.m_totalPrice > 0);
      c.Button("Reset cart", Command(ID_RESET_CART));
      c.EndRow();
    }

  private:
    Action Find() const {
      return [this](UIWindow& w) {
        auto& s = static_cast<UInCashWnd&>(w);
        if (!s.m_searchEdit) return;
        s.m_searchEdit->SetText(FromUtf8(Value("find")).c_str());
        s.SendMsg(nullptr, UM_COMMAND, ID_FIND, 0, 0, 0);
      };
    }

    // UInCashWnd::OnLBtnDown starts the drag (m_selected marks list vs cart); DragAndDrop at x decides the target
    // (x > 444: the cart, x < 445: the list).
    static Action Drag(const ITEM_INFO& item, int source, int x) {
      return [item, source, x](UIWindow& w) {
        auto& s = static_cast<UInCashWnd&>(w);
        CGameMode* mode = g_modeMgr.GetGameMode();
        if (!mode) return;
        if (source == DRAG_ITEM_STORAGE) {
          if (s.m_selected < 0) s.m_selected = ~s.m_selected;
          s.m_dragTab = item.bindOnEquip;
        } else if (s.m_selected >= 0) {
          s.m_selected = ~s.m_selected;
        }
        mode->BeginDragItem(source, item, 1, -1);
        s.DragAndDrop(x, 100, reinterpret_cast<std::intptr_t>(&mode->drag));
      };
    }
  };

  class DropMenu final : public ControlsWindow {
  public:
    DropMenu() : ControlsWindow(WID_TRANSMENUWND, "dropmenu", "", 160) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      Hash h;
      for (const TransMenuItem& item : static_cast<UITransMenuWnd&>(w).m_items) {
        h.Add(std::string(item.text));
        h.Add(item.enabled);
      }
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      // UITransMenuWnd::OnLBtnDown: an enabled entry sends UM_MENU_SELECTED with its command.
      for (const TransMenuItem& item : static_cast<UITransMenuWnd&>(w).m_items)
        c.Button(ToUtf8(item.text), Message(UM_MENU_SELECTED, item.command), item.enabled);
    }
  };

  class Note final : public ControlsWindow {
  public:
    Note() : ControlsWindow(WID_NOTEWND, "note", "Note", 360, Command(ID_CLOSE)) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& n = static_cast<UINoteWnd&>(w);
      Hash h;
      if (n.m_scroll && n.m_scroll->m_text) h.Add(n.m_scroll->m_text->m_text);
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& n = static_cast<UINoteWnd&>(w);
      if (n.m_scroll && n.m_scroll->m_text) c.Rich(RichText(n.m_scroll->m_text->m_text.c_str()));
      c.Button("Close", Command(ID_CLOSE));
    }
  };

  class LimitedTool final : public ControlsWindow {
  public:
    LimitedTool() : ControlsWindow(WID_ACCOUNTLIMITEDTOOLWND, "limitedtool", "Limited sale tool", 420, Close(WID_ACCOUNTLIMITEDTOOLWND)) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& t = static_cast<UIAccountLimitedToolWnd&>(w);
      Hash h;
      if (t.m_accountIdText) h.Add(t.m_accountIdText->text);
      if (t.m_viewer) h.Add(t.m_viewer->lines.size());
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& t = static_cast<UIAccountLimitedToolWnd&>(w);
      // UIAccountLimitedToolWnd::Paint's labels for its fifteen edit boxes (name, count, start Y/M/D h:m, end Y/M/D h:m,
      // rent days/hours/minutes).
      static const char* const kFields[15] = {"Item name", "Count", "Start year", "Start month", "Start day", "Start hour", "Start minute",
                                              "End year", "End month", "End day", "End hour", "End minute", "Rent", "Rent hours", "Rent minutes"};
      if (t.m_accountIdText) c.Label(Msg(MSI_ACCOUNT_LIMITED_TOOL_DB_NUMBER) + " " + ToUtf8(t.m_accountIdText->text.c_str()));
      for (int index = 0; index < 15; ++index) {
        if (!t.m_edits[index]) continue;
        c.Field("f" + to_string(index), kFields[index], ToUtf8(t.m_edits[index]->Text()), t.m_edits[index]->maximum,
                index == 0 ? FieldType::Text : FieldType::Number);
      }
      c.BeginRow();
      c.Button("Search", Run(ID_SEARCH));
      c.Button("Add item", Run(ID_ADD_ITEM));
      c.Button("Delete item", Run(ID_DELETE));
      c.EndRow();
      if (t.m_viewer) {
        std::string log;
        for (const std::string& line : t.m_viewer->lines) {
          if (!log.empty()) log += "<br/>";
          log += RichText(line.c_str());
        }
        if (!log.empty()) c.Rich(log);
      }
    }

  private:
    // The fields go into the window's own edit boxes, then its button's command runs its checks and request.
    Action Run(int command) const {
      return [this, command](UIWindow& w) {
        auto& t = static_cast<UIAccountLimitedToolWnd&>(w);
        for (int index = 0; index < 15; ++index)
          if (t.m_edits[index]) t.m_edits[index]->SetText(FromUtf8(Value("f" + to_string(index))).c_str());
        t.SendMsg(nullptr, UM_COMMAND, command, 0, 0, 0);
      };
    }
  };

  class BalloonButton final : public ControlsWindow {
  public:
    BalloonButton() : ControlsWindow(WID_BALLOONOPENBTN, "balloonbutton", "", 60) {}

    void Build(Controls& c, UIWindow&) override { c.Button("\xF0\x9F\x92\xAC", Command(ID_OPEN_BALLOON)); }
  };

  class DebuffRemove final : public ControlsWindow {
  public:
    DebuffRemove() : ControlsWindow(WID_DEBUFFREMOVEWND, "debuffremove", "", 200) {}

    void Build(Controls& c, UIWindow&) override { c.Button(Msg(MSI_DEBUFF_REMOVE), Command(ID_OK)); }
  };

  class RpImage final : public ControlsWindow {
  public:
    RpImage() : ControlsWindow(WID_RPIMAGEWND2, "rpimage", "", 0) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& r = static_cast<UIRPImageWnd2&>(w);
      Hash h;
      h.Add(r.m_imageName);
      h.Add(r.m_drawImage);
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& r = static_cast<UIRPImageWnd2&>(w);
      if (r.m_drawImage == 1 && !r.m_imageName.empty()) c.Image(ResourceSource(r.m_imageName));
    }
  };

  class CameraInfo final : public ControlsWindow {
  public:
    CameraInfo() : ControlsWindow(WID_VIEWCAMERAINFOWND, "camerainfo", "Camera", 200) {}

    std::uint64_t Stamp(UIWindow&) const override {
      CGameMode* mode = g_modeMgr.GetGameMode();
      if (!mode || !mode->camera) return 0;
      Hash h;
      h.Add(static_cast<std::uint64_t>(mode->camera->camera.distance * 1000));
      h.Add(static_cast<std::uint64_t>(mode->camera->camera.yaw * 1000));
      h.Add(static_cast<std::uint64_t>(mode->camera->camera.pitch * 1000));
      return h.value;
    }

    void Build(Controls& c, UIWindow&) override {
      CGameMode* mode = g_modeMgr.GetGameMode();
      if (!mode || !mode->scene || !mode->scene->player || !mode->camera) return;
      char text[64];
      std::snprintf(text, sizeof(text), "range : %4.3f", mode->camera->camera.distance);
      c.Label(text);
      std::snprintf(text, sizeof(text), "rotation : %4.3f", mode->camera->camera.yaw);
      c.Label(text);
      std::snprintf(text, sizeof(text), "latitude : %4.3f", mode->camera->camera.pitch);
      c.Label(text);
    }
  };

  class Video final : public ControlsWindow {
  public:
    Video() : ControlsWindow(WID_VIDEOWND, "video", "", 0) {}

    void Build(Controls& c, UIWindow& w) override {
      c.NativeArea(w, 0, 0, w.geometry.width, w.geometry.height);
      c.BeginRow();
      c.Button("Pause / play", Message(UM_TOGGLE_VIDEO_PAUSE));
      c.Button("Skip", Message(UM_CLOSE));
      c.EndRow();
    }
  };

  // UIWindowMgr::CreateLayoutWindow's windows: their size and place come from the Lua GetWindowInfo; they have no
  // game content beyond their frame, so the document is the frame with the close the game's Esc gives them.
  class LayoutWindow final : public ControlsWindow {
  public:
    LayoutWindow(int id, const char* key, const char* title) : ControlsWindow(id, key, title, 300, Close(id)) {}

    void Build(Controls& c, UIWindow& w) override {
      for (UIWindow* child : w.m_children) {
        if (!child->geometry.visible) continue;
        if (auto* text = dynamic_cast<UIStaticText*>(child); text && !text->text.empty()) c.Label(ToUtf8(text->text.c_str()));
      }
    }
  };
}

namespace cui {
  std::unique_ptr<Window> MakeOldCashShop() { return std::make_unique<OldCashShop>(); }
  std::unique_ptr<Window> MakeDropMenu() { return std::make_unique<DropMenu>(); }
  std::unique_ptr<Window> MakeNote() { return std::make_unique<Note>(); }
  std::unique_ptr<Window> MakeLimitedTool() { return std::make_unique<LimitedTool>(); }
  std::unique_ptr<Window> MakeBalloonButton() { return std::make_unique<BalloonButton>(); }
  std::unique_ptr<Window> MakeDebuffRemove() { return std::make_unique<DebuffRemove>(); }
  std::unique_ptr<Window> MakeRpImage() { return std::make_unique<RpImage>(); }
  std::unique_ptr<Window> MakeCameraInfo() { return std::make_unique<CameraInfo>(); }
  std::unique_ptr<Window> MakeVideo() { return std::make_unique<Video>(); }
  std::unique_ptr<Window> MakeReloadScripts() { return std::make_unique<LayoutWindow>(WID_RELOADLUASCRIPTWND, "reloadscripts", "Reload scripts"); }
  std::unique_ptr<Window> MakeBattlefieldDescribe() { return std::make_unique<LayoutWindow>(WID_BATTLEFIELD_DESCRIBEWND, "battlefielddescribe", "Battlefield"); }
  std::unique_ptr<Window> MakeBattlefieldStatus() { return std::make_unique<LayoutWindow>(WID_BATTLEFIELD_STATUSWND, "battlefieldstatus", "Battlefield status"); }
  std::unique_ptr<Window> MakeBattlefieldHelp() { return std::make_unique<LayoutWindow>(WID_BATTLEFIELD_HELPWND, "battlefieldhelp", "Battlefield help"); }
  std::unique_ptr<Window> MakeLayout171() { return std::make_unique<LayoutWindow>(WID_UNKNOWN_171, "layout171", "Window"); }
  std::unique_ptr<Window> MakeTestLayer() { return std::make_unique<LayoutWindow>(WID_SHOWINFO_TESTLAYER, "testlayer", "Info"); }
  std::unique_ptr<Window> MakeMacroSetup() { return std::make_unique<LayoutWindow>(WID_EXMACRO_SETUPWND, "macrosetup", "Macro setup"); }
}
