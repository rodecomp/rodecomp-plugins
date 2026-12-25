// WID_GAMESETTINGSUI is the registered five-page settings window (not the old WID_OPTIONWND). Keep the
// native controls as the source of truth, including pending graphics settings and the native Apply/Reset prompts.
#include "CustomUI.h"

#include "Client/Session/Session.h"
#include "Contents/Configuration/GameSettingsMgr.h"
#include "Contents/Configuration/ServiceOptions.h"
#include "UI/Buttons/UIRadioButton.h"
#include "UI/Dialogs/UITipboxWnd.h"
#include "UI/GameSettings/GameSettingsUI.h"
#include "UI/GameSettings/TalkType.h"
#include "UI/Text/UIStaticTextControl.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

// Import the exe's exported getter instead of instantiating the inline singleton in this DLL.
template <>
CGameSettingsMgr* Singleton<CGameSettingsMgr>::GetInstance();

namespace {
  using GameWindow = CUIGameSettingsUI;

  GameWindow* Native() {
    return static_cast<GameWindow*>(cui::Lookup(WID_GAMESETTINGSUI));
  }

  GameSettingsUI::CUIBasicPage& Basic(GameWindow& window) {
    // Despite its name m_currentPage always points at the basic page. m_tab owns the selection.
    return *static_cast<GameSettingsUI::CUIBasicPage*>(window.m_currentPage);
  }

  // Ranges and selects also issue 'change' while synchronizing from the model. Never feed an update back
  // into the game, e.g. selecting the first resolution while the adapter's list is being rebuilt.
  using Action = void (*)(GameWindow&, int);
  void BindAction(Rml::DataModelConstructor& model, const char* name, Action action, const int* current = nullptr) {
    model.BindEventCallback(name, [action, current](Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList& args) {
      event.StopPropagation();  // an info icon or switch inside a clickable row acts once
      int value = args.empty() ? 0 : args[0].Get<int>();
      if (current) {
        value = event.GetParameter<int>("value", -1);
        if (value < 0 || value == *current) {
          return;
        }
        auto* select = rmlui_dynamic_cast<Rml::ElementFormControlSelect*>(event.GetCurrentElement());
        if (select && !select->IsSelectBoxVisible()) {
          return;
        }
      }
      cui::Defer([action, value] {
        if (GameWindow* window = Native()) {
          action(*window, value);
        }
      });
    });
  }

  void Click(CUIButton* button) {
    if (button->geometry.visible && !button->disabled) {
      button->onClick();
    }
  }

  void Press(CUICheckBox* button) {
    // Radio buttons clear their siblings in OnLBtnDown; the matching up releases the native capture.
    button->OnLBtnDown(0, 0);
    button->OnLBtnUp(0, 0);
  }

  template <typename Group>
  void Toggle(Group* group) {
    Press(group->m_onButton->checked ? group->m_offButton : group->m_onButton);
  }

  struct Choice {
    std::string label;
  };

  struct Choices {
    int selected = -1;
    std::vector<Choice> items;

    template <typename T, typename Label>
    bool Sync(Rml::DataModelHandle model, const char* name, const CUIComboBox<GameSettingsUI::CUIComboItem, T>* combo,
              bool reload, Label label) {
      const auto& list = *combo->listBox;
      reload = reload || items.size() != list.data.size();
      if (!reload && selected == static_cast<int>(list.selected)) {
        return false;
      }
      if (reload) {
        items.clear();
        items.reserve(list.data.size());
        for (const T& entry : list.data) {
          items.push_back({cui::RichText(label(entry))});
        }
      }
      selected = static_cast<int>(list.selected);
      model.DirtyVariable(name);
      return true;
    }
  };

  struct Option {
    int id, tip;
    bool action, inverted, checked;
    std::string title, description;
  };

  class Options final : public cui::Window {
  public:
    const char* Key() const override { return "options"; }
    int Id() const override { return WID_GAMESETTINGSUI; }

    const char* Markup() const override {
      return R"RML(
<handle class="cui-title" move_target="#document"><span class="cui-title-text">Game settings</span>
  <div class="cui-title-buttons"><span class="cui-icon-button" data-event-click="close">&#215;</span></div></handle>
<div class="cui-tabs">
  <span class="cui-tab" data-class-selected="tab == 0" data-event-click="chooseTab(0)">General</span>
  <span class="cui-tab" data-class-selected="tab == 1" data-event-click="chooseTab(1)">Effects</span>
  <span class="cui-tab" data-class-selected="tab == 2" data-event-click="chooseTab(2)">Controls</span>
  <span class="cui-tab" data-class-selected="tab == 3" data-event-click="chooseTab(3)">Graphics</span>
  <span class="cui-tab" data-class-selected="tab == 4" data-event-click="chooseTab(4)">Other</span>
</div>
<div class="cui-content">
  <div class="option-page" data-if="tab == 0">
    <div class="option-heading">Audio</div>
    <div class="option-row"><span class="option-name">Music</span>
      <input type="range" min="0" max="127" step="1" data-attr-value="music" data-attrif-disabled="musicMuted" data-event-change="setMusic"/>
      <span class="option-volume">{{music}}</span>
      <span class="option-switch" data-class-on="!musicMuted" data-event-click="muteMusic" title="Mute music"><span class="option-knob"></span></span></div>
    <div class="option-row"><span class="option-name">Sound effects</span>
      <input type="range" min="0" max="127" step="1" data-attr-value="sound" data-attrif-disabled="soundMuted" data-event-change="setSound"/>
      <span class="option-volume">{{sound}}</span>
      <span class="option-switch" data-class-on="!soundMuted" data-event-click="muteSound" title="Mute sound effects"><span class="option-knob"></span></span></div>
    <div class="option-heading">Interface and notifications</div>
    <div class="option-row"><span class="option-name">Game skin</span>
      <select data-attr-value="skins.selected" data-event-change="setSkin"><option data-for="entry, n : skins.items" data-attr-value="n"><span data-rml="entry.label"></span></option></select></div>
    <div class="option-row option-switch-row" data-event-click="toggleEmblem"><span class="option-label">Guild emblem frame</span>
      <span class="option-switch" data-class-on="emblem"><span class="option-knob"></span></span></div>
    <div class="option-row option-switch-row" data-event-click="toggleNotices"><span class="option-label">Login and logout notifications</span>
      <span class="option-switch" data-class-on="notices"><span class="option-knob"></span></span></div>
    <div class="option-row option-switch-row" data-event-click="toggleSpam"><span class="option-label">RODEX spam filter</span>
      <span class="option-switch" data-class-on="spamFilter"><span class="option-knob"></span></span></div>
    <div class="option-heading">Performance</div>
    <div class="option-row"><span class="option-label">Process priority</span>
      <span class="cui-button" data-class-selected="priority == 0" data-event-click="setPriority(0)" data-event-mouseover="hint(0)" data-event-mouseout="hint(-1)">Low</span>
      <span class="cui-button" data-class-selected="priority == 1" data-event-click="setPriority(1)" data-event-mouseover="hint(1)" data-event-mouseout="hint(-1)">Normal</span>
      <span class="cui-button" data-class-selected="priority == 2" data-event-click="setPriority(2)" data-event-mouseover="hint(2)" data-event-mouseout="hint(-1)">High</span></div>
  </div>
  <div class="option-page" data-if="tab == 3">
    <div class="option-heading">Display</div>
    <div class="option-row"><span class="option-name">Renderer</span>
      <select data-attr-value="backends.selected" data-event-change="setBackend"><option data-for="entry, n : backends.items" data-attr-value="n"><span data-rml="entry.label"></span></option></select></div>
    <div class="option-row"><span class="option-name">Graphics device</span>
      <select data-attr-value="adapters.selected" data-event-change="setAdapter"><option data-for="entry, n : adapters.items" data-attr-value="n"><span data-rml="entry.label"></span></option></select></div>
    <div class="option-row"><span class="option-name">Resolution</span>
      <select data-attr-value="modes.selected" data-event-change="setMode"><option data-for="entry, n : modes.items" data-attr-value="n"><span data-rml="entry.label"></span></option></select></div>
    <div class="option-row option-switch-row" data-event-click="toggleFullscreen"><span class="option-label">Full screen</span>
      <span class="option-switch" data-class-on="fullscreen"><span class="option-knob"></span></span></div>
    <div class="option-heading">Quality</div>
    <div class="option-row"><span class="option-label">Sprites</span>
      <span class="cui-button" data-class-selected="sprites == 0" data-event-click="setSprites(0)">Low</span>
      <span class="cui-button" data-class-selected="sprites == 1" data-event-click="setSprites(1)">Medium</span>
      <span class="cui-button" data-class-selected="sprites == 2" data-event-click="setSprites(2)">High</span></div>
    <div class="option-row"><span class="option-label">Textures</span>
      <span class="cui-button" data-class-selected="textures == 0" data-event-click="setTextures(0)">Low</span>
      <span class="cui-button" data-class-selected="textures == 1" data-event-click="setTextures(1)">Medium</span>
      <span class="cui-button" data-class-selected="textures == 2" data-event-click="setTextures(2)">High</span></div>
    <div class="option-row option-switch-row" data-event-click="toggleFiltering"><span class="option-label">Trilinear filtering</span>
      <span class="option-switch" data-class-on="filtering"><span class="option-knob"></span></span></div>
  </div>
  <div class="cui-list option-list" data-if="tab != 0 &amp;&amp; tab != 3">
    <div class="cui-muted" data-if="entries.size == 0">No settings available on this tab.</div>
    <div class="option-row option-switch-row" data-for="entry : entries" data-event-click="invoke(entry.id)"
      data-event-mouseover="hint(entry.id)" data-event-mouseout="hint(-1)">
      <div class="option-label"><div class="option-title" data-rml="entry.title"></div><div class="cui-muted" data-rml="entry.description"></div></div>
      <span class="option-info" data-if="entry.tip > 0" data-event-click="help(entry.tip)">i</span>
      <span class="cui-button" data-if="entry.action">Run</span>
      <span class="option-switch" data-if="!entry.action" data-class-on="entry.checked"><span class="option-knob"></span></span>
    </div>
  </div>
  <div class="option-row option-footer">
    <span class="cui-button" data-if="tab != 3" data-event-click="reset">Reset to defaults</span>
    <span class="option-label cui-muted">{{tab == 3 ? (restart ? 'Applying restarts the game.' : 'Apply to save graphics changes.') : 'Changes take effect immediately.'}}</span>
    <span class="cui-button selected" data-if="canApply" data-event-click="apply">Apply</span>
    <span class="cui-button" data-event-click="close">Close</span>
  </div>
</div>
)RML";
    }

    void Bind(Rml::DataModelConstructor& c) override {
      if (auto item = c.RegisterStruct<Choice>()) {
        item.RegisterMember("label", &Choice::label);
      }
      c.RegisterArray<std::vector<Choice>>();
      if (auto choices = c.RegisterStruct<Choices>()) {
        choices.RegisterMember("selected", &Choices::selected);
        choices.RegisterMember("items", &Choices::items);
      }
      if (auto option = c.RegisterStruct<Option>()) {
        option.RegisterMember("id", &Option::id);
        option.RegisterMember("tip", &Option::tip);
        option.RegisterMember("action", &Option::action);
        option.RegisterMember("checked", &Option::checked);
        option.RegisterMember("title", &Option::title);
        option.RegisterMember("description", &Option::description);
      }
      c.RegisterArray<std::vector<Option>>();
      c.Bind("tab", &m_tab);
      c.Bind("entries", &m_entries);
      c.Bind("music", &m_music);
      c.Bind("sound", &m_sound);
      c.Bind("musicMuted", &m_musicMuted);
      c.Bind("soundMuted", &m_soundMuted);
      c.Bind("skins", &m_skins);
      c.Bind("emblem", &m_emblem);
      c.Bind("notices", &m_notices);
      c.Bind("spamFilter", &m_spamFilter);
      c.Bind("priority", &m_priority);
      c.Bind("backends", &m_backends);
      c.Bind("adapters", &m_adapters);
      c.Bind("modes", &m_modes);
      c.Bind("sprites", &m_sprites);
      c.Bind("textures", &m_textures);
      c.Bind("fullscreen", &m_fullscreen);
      c.Bind("filtering", &m_filtering);
      c.Bind("canApply", &m_canApply);
      c.Bind("restart", &m_restart);
      BindAction(c, "chooseTab", [](GameWindow& w, int index) { w.m_tab->SelectIndex(index); });
      BindAction(c, "close", [](GameWindow& w, int) { Click(w.m_closeButton); });
      BindAction(c, "reset", [](GameWindow& w, int) { Click(w.m_resetButton); });
      BindAction(c, "apply", [](GameWindow& w, int) { Click(w.m_applyButton); });
      BindAction(c, "setMusic", [](GameWindow& w, int v) { Basic(w).m_sound->m_bgmSlider->SetPosition(v); }, &m_music);
      BindAction(c, "setSound", [](GameWindow& w, int v) { Basic(w).m_sound->m_effectSlider->SetPosition(v); }, &m_sound);
      BindAction(c, "muteMusic", [](GameWindow& w, int) { Press(Basic(w).m_sound->m_bgmMute); });
      BindAction(c, "muteSound", [](GameWindow& w, int) { Press(Basic(w).m_sound->m_effectMute); });
      BindAction(c, "setSkin", [](GameWindow& w, int n) { Basic(w).m_skin->m_combo->listBox->SelectIndex(n); }, &m_skins.selected);
      BindAction(c, "toggleEmblem", [](GameWindow& w, int) { Toggle(Basic(w).m_emblem); });
      BindAction(c, "toggleNotices", [](GameWindow& w, int) { Toggle(Basic(w).m_logInOut); });
      BindAction(c, "toggleSpam", [](GameWindow& w, int) {
        auto* group = Basic(w).m_rodexSpam;
        auto* button = g_session.m_rodexSpamFilter ? group->m_offButton : group->m_onButton;
        button->onSelect(button);  // the server reply refreshes the radio buttons
      });
      BindAction(c, "setPriority", [](GameWindow& w, int n) {
        auto* group = Basic(w).m_processPriority;
        Press(n == 0 ? group->m_idleButton : n == 1 ? group->m_normalButton : group->m_highButton);
      });
      BindAction(c, "setBackend", [](GameWindow& w, int n) {
        w.m_graphicsPage->m_graphicsApi->m_combo->listBox->SelectIndex(n);
      }, &m_backends.selected);
      BindAction(c, "setAdapter", [](GameWindow& w, int n) {
        w.m_graphicsPage->m_graphics->m_adapterCombo->listBox->SelectIndex(n);
      }, &m_adapters.selected);
      BindAction(c, "setMode", [](GameWindow& w, int n) {
        w.m_graphicsPage->m_graphics->m_modeCombo->listBox->SelectIndex(n);
      }, &m_modes.selected);
      BindAction(c, "setSprites", [](GameWindow& w, int n) { w.m_graphicsPage->m_spriteDetailLevel->m_slider->SetPosition(n); });
      BindAction(c, "setTextures", [](GameWindow& w, int n) { w.m_graphicsPage->m_textureDetailLevel->m_slider->SetPosition(n); });
      BindAction(c, "toggleFullscreen", [](GameWindow& w, int) { Toggle(w.m_graphicsPage->m_fullscreen); });
      BindAction(c, "toggleFiltering", [](GameWindow& w, int) { Toggle(w.m_graphicsPage->m_trilinear); });
      BindAction(c, "invoke", [](GameWindow& w, int id) {
        auto* settings = CGameSettingsMgr::GetInstance();
        const auto option = settings->FindOption(id);
        if (!option || (*option)->tab != w.m_tab->current->geometry.id) {
          return;
        }
        if ((*option)->type == 0) {
          // CUIOptionItem::OnCheck inverts the same options as BindOption, so a click always flips the raw bit.
          settings->SetOption(id, !ServiceOptions::Get(id), false);
          if (auto* window = Native()) {
            window->RefreshOption(id);
          }
        } else if ((*option)->type == 1) {
          settings->RunFunction(id);
        }
      });
      BindAction(c, "help", [](GameWindow&, int tip) {
        if (tip > 0) {
          if (auto* window = static_cast<UITipboxWnd*>(g_windowMgr.EnsureWindow(WID_TIPBOXWND))) {
            window->ShowTip(tip);
          }
        }
      });
      c.BindEventCallback("hint", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args) {
        m_hovered = args.empty() ? -1 : args[0].Get<int>();
      });
    }

    void Update(Rml::DataModelHandle model) override {
      GameWindow& w = *Native();
      const int tab = w.m_tab->current->geometry.id;
      const bool changed = w.Uid() != m_uid || tab != m_tab;
      if (changed) {
        m_uid = w.Uid();
        m_hovered = -1;
        m_hint = -1;
        cui::Set(model, "tab", m_tab, tab);
      }
      cui::Set(model, "canApply", m_canApply, w.m_applyButton->geometry.visible != 0);
      if (tab == 0) {
        UpdateGeneral(model, Basic(w), changed);
      } else if (tab == 3) {
        UpdateGraphics(model, *w.m_graphicsPage, changed);
      } else {
        UpdateList(model, changed);
      }
      if (m_hovered != m_hint) {
        m_hint = m_hovered;
        UpdateHint(w);
      }
      if (m_hint >= 0 && !m_hintBody.empty()) {
        cui::Hover(m_hintTitle, m_hintBody);
      }
    }

  private:
    void UpdateGeneral(Rml::DataModelHandle model, GameSettingsUI::CUIBasicPage& page, bool reload) {
      cui::Set(model, "music", m_music, page.m_sound->m_bgmSlider->position);
      cui::Set(model, "sound", m_sound, page.m_sound->m_effectSlider->position);
      cui::Set(model, "musicMuted", m_musicMuted, page.m_sound->m_bgmMute->checked);
      cui::Set(model, "soundMuted", m_soundMuted, page.m_sound->m_effectMute->checked);
      cui::Set(model, "emblem", m_emblem, page.m_emblem->m_onButton->checked);
      cui::Set(model, "notices", m_notices, page.m_logInOut->m_onButton->checked);
      cui::Set(model, "spamFilter", m_spamFilter, !g_session.m_rodexSpamFilter);  // the server acknowledges "accept all"
      auto* priority = page.m_processPriority;
      cui::Set(model, "priority", m_priority, priority->m_idleButton->checked ? 0 : priority->m_normalButton->checked ? 1 : 2);
      m_skins.Sync(model, "skins", page.m_skin->m_combo, reload, [](const std::string& s) { return s.c_str(); });
    }

    void UpdateGraphics(Rml::DataModelHandle model, GameSettingsUI::CUIGraphicsPage& page, bool reload) {
      const bool backend = m_backends.Sync(model, "backends", page.m_graphicsApi->m_combo, reload,
                                           [](const RenderBackend& b) { return b.name.c_str(); });
      const bool adapter = m_adapters.Sync(model, "adapters", page.m_graphics->m_adapterCombo, backend,
                                           [](const RenderAdapter& a) { return a.description.c_str(); });
      m_modes.Sync(model, "modes", page.m_graphics->m_modeCombo, adapter, [](const DisplayMode& m) { return m.description.c_str(); });
      cui::Set(model, "sprites", m_sprites, page.m_spriteDetailLevel->m_slider->position);
      cui::Set(model, "textures", m_textures, page.m_textureDetailLevel->m_slider->position);
      cui::Set(model, "fullscreen", m_fullscreen, page.m_fullscreen->m_onButton->checked);
      cui::Set(model, "filtering", m_filtering, page.m_trilinear->m_onButton->checked);
      cui::Set(model, "restart", m_restart, m_canApply && page.IsModified());
    }

    void UpdateList(Rml::DataModelHandle model, bool reload) {
      // Native list items are recycled when scrolling. Read the same script table as LoadOptions instead
      // of just the first screen of controls. Only the service bits need polling while this page is open.
      if (reload) {
        m_entries.clear();
        for (const auto& option : CGameSettingsMgr::GetInstance()->options) {
          if (option.tab == m_tab) {
            m_entries.push_back({option.id, option.tipBoxId, option.type == 1, IsServiceOption(option.id), false,
                                 cui::RichText(option.title.c_str()), cui::RichText(option.description.c_str())});
          }
        }
      }
      bool dirty = reload;
      for (Option& option : m_entries) {
        if (!option.action) {
          const bool checked = option.inverted != ServiceOptions::Get(option.id);
          if (checked != option.checked) {
            option.checked = checked;
            dirty = true;
          }
        }
      }
      if (dirty) {
        model.DirtyVariable("entries");
      }
    }

    void UpdateHint(GameWindow& w) {
      m_hintBody.clear();
      if (m_hint < 0) {
        return;
      }
      if (m_tab == 0) {
        auto* group = Basic(w).m_processPriority;
        const auto* label = m_hint == 0 ? group->m_idleText : m_hint == 1 ? group->m_normalText : group->m_highText;
        m_hintTitle = cui::ToUtf8(label->text.c_str());
        m_hintBody = cui::RichText(label->tooltip.c_str());
      } else if (m_tab != 3) {
        const auto entry = CGameSettingsMgr::GetInstance()->FindOption(m_hint);
        if (!entry) {
          return;
        }
        m_hintTitle = cui::ToUtf8((*entry)->title.c_str());
        const auto hotkey = g_optionHotkeys.find(static_cast<TALKTYPE>(m_hint));
        if (hotkey != g_optionHotkeys.end()) {
          auto* page = static_cast<GameSettingsUI::CUIListPage*>(w.m_tab->current->page);
          m_hintBody = cui::RichText(page->GetHotkeyText(1, hotkey->second).c_str());
        }
        if (m_hintBody.empty()) {
          m_hintBody = cui::RichText((*entry)->tooltip.c_str());
        }
      }
    }

    std::uint32_t m_uid = 0;
    int m_tab = -1, m_hovered = -1, m_hint = -1;
    std::string m_hintTitle, m_hintBody;
    std::vector<Option> m_entries;
    Choices m_skins, m_backends, m_adapters, m_modes;
    int m_music = 0, m_sound = 0, m_priority = 0, m_sprites = 0, m_textures = 0;
    bool m_musicMuted = false, m_soundMuted = false, m_emblem = false, m_notices = false, m_spamFilter = false;
    bool m_fullscreen = false, m_filtering = false, m_canApply = false, m_restart = false;
  };
}

std::unique_ptr<cui::Window> cui::MakeOptions() {
  return std::make_unique<Options>();
}

std::string cui::OptionsSheet() {
  return R"(
.cui-options { width: 456dp; }
.cui-options .cui-tabs { display: flex; flex-wrap: wrap; }
.cui-options .cui-tab { flex: 1; text-align: center; padding: 6dp 7dp; font-size: 12dp; }
.cui-options .option-page { min-height: 330dp; }
.cui-options .option-heading { color: #MUTED; font-size: 12dp; font-weight: bold; line-height: 26dp; border-bottom: 1dp #BORDER; margin-bottom: 3dp; }
.cui-options .option-row { display: flex; align-items: center; gap: 5dp; min-height: 34dp; }
.cui-options .option-name { width: 116dp; }
.cui-options .option-label { flex: 1; min-width: 0; word-break: break-word; }
.cui-options .cui-button { min-width: 49dp; padding: 0 8dp; margin: 0; line-height: 27dp; font-size: 12dp; text-align: center; }
.cui-options .cui-button.selected { background-color: #ACCENT66; }
.cui-options .cui-button.selected:hover { background-color: #ACCENT; color: #ffffff; }
.cui-options .option-volume { width: 32dp; text-align: center; }
.cui-options input { display: inline-block; flex: 1; min-width: 0; height: 22dp; cursor: pointer; }
.cui-options input:disabled { opacity: 0.4; }
.cui-options input slidertrack { height: 12dp; margin-top: 5dp; border-radius: 6dp; background-color: #TRACK; }
.cui-options input sliderprogress { background-color: #ACCENT; border-radius: 6dp; }
.cui-options input sliderbar { width: 16dp; height: 22dp; border-radius: 5dp; background-color: #TEXT; }
.cui-options input sliderarrowdec, .cui-options input sliderarrowinc { width: 0; height: 0; }
.cui-options select { display: inline-block; flex: 1; min-width: 0; height: 27dp; line-height: 27dp; padding: 0 7dp; background-color: #TRACK; border-radius: 4dp; cursor: pointer; }
.cui-options selectvalue { display: block; width: 90%; height: 27dp; white-space: nowrap; text-overflow: ellipsis; }
.cui-options selectarrow { width: 0; height: 0; margin: 11dp 7dp 0 0; border-width: 6dp 5dp 0 5dp; border-color: #MUTED transparent transparent transparent; }
.cui-options selectbox { display: block; max-height: 180dp; background-color: #TITLE; border: 1dp #BORDER; border-radius: 4dp; }
.cui-options option { padding: 0 6dp; line-height: 27dp; word-break: break-word; }
.cui-options option:checked { background-color: #ACCENT66; }
.cui-options option:hover { background-color: #ACCENT; color: #ffffff; }
.cui-options .option-list { height: 330dp; margin: 0; }
.cui-options .option-list .option-row { border-bottom: 1dp #BORDER; padding: 6dp 4dp; }
.cui-options .option-list .option-row:hover { background-color: #HOVER; }
.cui-options .option-title { font-weight: bold; }
/* Toggle switch: pill track, sliding knob, accent when on. The whole row toggles (Fitts); the switch sits at the
   right edge of every row so the eye scans one column (common region, proximity). */
.cui-options .option-switch-row { cursor: pointer; border-radius: 4dp; }
.cui-options .option-switch-row:hover { background-color: #HOVER; }
.cui-options .option-switch { display: block; position: relative; flex: 0 0 40dp; width: 40dp; height: 22dp; margin-left: 8dp;
                              border-radius: 11dp; background-color: #TRACK; border: 1dp #BORDER; cursor: pointer;
                              transition: background-color 0.12s; }
.cui-options .option-switch.on { background-color: #ACCENT; border-color: #ACCENT; }
.cui-options .option-knob { display: block; position: absolute; left: 2dp; top: 2dp; width: 16dp; height: 16dp; border-radius: 8dp;
                            background-color: #TEXT; transition: left 0.12s cubic-out; }
.cui-options .option-switch.on .option-knob { left: 20dp; background-color: #ffffff; }
.cui-options .option-info { display: block; flex: 0 0 20dp; width: 20dp; height: 20dp; line-height: 18dp; border-radius: 10dp;
                            border: 1dp #MUTED; color: #MUTED; text-align: center; font-size: 12dp; font-weight: bold; font-style: italic; }
.cui-options .option-info:hover { border-color: #ACCENT; color: #TEXT; background-color: #ACCENT44; }
.cui-options .option-footer { padding-top: 6dp; margin-top: 6dp; border-top: 1dp #BORDER; }
.cui-options .option-footer .cui-muted { text-align: center; }
)";
}
