// Book (WID_BOOKWND), blocked-player log (WID_PROHIBITLISTWND) and pet taming (WID_PETTAMINGDECEIVEWND) as documents
// (the chat-tab message filter is in WindowChat.cpp).
// Book: the page UIBookWnd::SendMsg UM_READBOOK put in its viewer, with the game's own ID_PREVIEW / ID_NEXTVIEW /
// ID_CLOSE (closing saves the bookmark, ID_BOOKMARK).
// Blocked log: g_session.m_prohibitionLog entries for the window's account (UIProhibitListWnd::Paint), and the manner
// commands of its menu, sent as the menu's UM_COMBOBOX_SELECTED (the window checks who may use them).
// Taming: UIPetTamingDeceiveWnd's slot machine is a sprite animation: its own drawing in the document; the stop click
// is its OnLBtnDown (MM_PETDECEIVE_SHOOT once).
#include "Controls.h"

#include "Client/Session/Session.h"
#include "Contents/Tables/MessageTable.h"
#include "Resource/MSGSTRINGID.h"
#include "UI/Dialogs/UIBookWnd.h"
#include "UI/Dialogs/UIProhibitListWnd.h"
#include "UI/Status/UIPetTamingDeceiveWnd.h"
#include "UI/Text/UITextViewer.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/WindowId.h"

#include <cstring>

namespace {
  using namespace cui;
  using std::to_string;

  class Book final : public ControlsWindow {
  public:
    Book() : ControlsWindow(WID_BOOKWND, "book", "Book", 420, Command(ID_CLOSE)) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& book = static_cast<UIBookWnd&>(w);
      Hash h;
      h.Add(std::string(book.m_bookName));
      h.Add(static_cast<std::uint64_t>(book.m_page));
      h.Add(static_cast<std::uint64_t>(book.m_pageCount));
      if (book.m_viewer) h.Add(static_cast<std::uint64_t>(book.m_viewer->lines.size()));
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& book = static_cast<UIBookWnd&>(w);
      c.Rich("<b>" + Rml::StringUtilities::EncodeRml(ToUtf8(book.m_bookName)) + "</b>");
      std::string page;
      if (book.m_viewer) {
        for (const std::string& line : book.m_viewer->lines) {
          if (!page.empty()) page += "<br/>";
          page += RichText(line.c_str());
        }
      }
      c.Rich(page);
      c.BeginRow();
      c.Button("\xE2\x80\xB9 Previous", Command(ID_PREVIEW), book.m_page > 1);
      c.Label(to_string(book.m_page) + " / " + to_string(book.m_pageCount));
      c.Button("Next \xE2\x80\xBA", Command(ID_NEXTVIEW), book.m_page < book.m_pageCount);
      c.EndRow();
    }
  };

  class BlockedLog final : public ControlsWindow {
  public:
    BlockedLog() : ControlsWindow(WID_PROHIBITLISTWND, "blockedlog", "Blocked list", 460, Command(ID_CLOSE)) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      Hash h;
      h.Add(static_cast<UIProhibitListWnd&>(w).m_aid);
      h.Add(static_cast<std::uint64_t>(g_session.m_prohibitionLog.size()));
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      const std::uint32_t aid = static_cast<UIProhibitListWnd&>(w).m_aid;
      bool first = true;
      for (const ProhibitionLogEntry& entry : g_session.m_prohibitionLog) {
        if (std::strcmp(entry.serverName, g_session.m_serverName.c_str()) != 0 || entry.aid != aid) continue;
        if (first) {
          c.Label("AID " + to_string(entry.aid) + "   " + ToUtf8(entry.name) + "   " + ToUtf8(entry.serverName));
          first = false;
        }
        const int date = static_cast<int>(entry.date), time = static_cast<int>(entry.time);
        c.Label(to_string(entry.minutes) + " min   " + to_string(date >> 16 & 0xFFFF) + "-" + to_string(date >> 8 & 0xFF) + "-" +
                to_string(date & 0xFF) + " " + to_string(time >> 16 & 0xFF) + ":" + to_string(time >> 8 & 0xFF) + ":" + to_string(time & 0xFF));
      }
      if (first) c.Label("No entries.");
      c.BeginRow();
      c.Button(ToUtf8(LookupMessage(MSI_APPEND_PROHIBIT)), Message(UM_COMBOBOX_SELECTED, PROHIBIT_ACTION_DECREASE_MANNER));
      c.Button(ToUtf8(LookupMessage(MSI_ERASE_PROHIBIT)), Message(UM_COMBOBOX_SELECTED, PROHIBIT_ACTION_CLEAR_MANNER));
      c.Button(ToUtf8(LookupMessage(MSI_REDUCE_PROHIBIT)), Message(UM_COMBOBOX_SELECTED, PROHIBIT_ACTION_INCREASE_MANNER));
      c.EndRow();
    }
  };

  class PetTaming final : public ControlsWindow {
  public:
    PetTaming() : ControlsWindow(WID_PETTAMINGDECEIVEWND, "pettaming", "Taming", 0) {}

    std::uint64_t Stamp(UIWindow& w) const override { return static_cast<UIPetTamingDeceiveWnd&>(w).m_started; }

    void Build(Controls& c, UIWindow& w) override {
      auto& taming = static_cast<UIPetTamingDeceiveWnd&>(w);
      c.Native(w, 0);
      c.Button(taming.m_started ? "Rolling..." : "Stop", [](UIWindow& target) { target.OnLBtnDown(0, 0); }, !taming.m_started);
    }
  };
}

namespace cui {
  std::unique_ptr<Window> MakeBook() { return std::make_unique<Book>(); }
  std::unique_ptr<Window> MakeBlockedLog() { return std::make_unique<BlockedLog>(); }
  std::unique_ptr<Window> MakePetTaming() { return std::make_unique<PetTaming>(); }
}
