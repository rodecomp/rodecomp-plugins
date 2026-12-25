// The map art isn't a window bitmap. DrawWorld submits the atlas, party faces, search results, dungeon links,
// Kafra and animated ship routes directly to the renderer. Keep those layers and the game's label surface together
// in one Rml element, with the same projection for drawing and picking. The strip above them is entirely RML.
#include "CustomUI.h"

#include "Client/Session/Session.h"
#include "Contents/Navigation/NavigationManager.h"
#include "Render/DeviceContext/DeviceContext.h"
#include "Render/Renderer.h"
#include "UI/Lists/UIComboBoxDefWnd.h"
#include "UI/Navigation/UIRoMapWnd.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

#include <d3d9types.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace {
  // Map primitives are triangle-strip quads with constant colour and depth. Only quads crossing a viewport edge
  // need clipping; interpolate the UVs on those edges (including rotated arrows and diagonal route segments).
  template <class Distance>
  int Clip(const RenderVertex* in, int count, RenderVertex* out, Distance distance) {
    int n = 0;
    for (int i = 0; i < count; ++i) {
      const auto& a = in[i];
      const auto& b = in[(i + 1) % count];
      const float da = distance(a), db = distance(b);
      if (da >= 0) out[n++] = a;
      if ((da < 0 && db > 0) || (da > 0 && db < 0)) {
        const float t = da / (da - db);
        RenderVertex& p = out[n++];
        p = a;
        p.x += (b.x - a.x) * t;
        p.y += (b.y - a.y) * t;
        p.u += (b.u - a.u) * t;
        p.v += (b.v - a.v) * t;
      }
    }
    return n;
  }

  bool ClipQuad(RenderCommand& command, const Rml::Rectanglef& bounds) {
    const auto* v = command.vertices;
    RenderVertex a[8] = {v[0], v[1], v[3], v[2]}, b[8];
    int n = Clip(a, 4, b, [&](const RenderVertex& p) { return p.x - bounds.Left(); });
    n = Clip(b, n, a, [&](const RenderVertex& p) { return bounds.Right() - p.x; });
    n = Clip(a, n, b, [&](const RenderVertex& p) { return p.y - bounds.Top(); });
    n = Clip(b, n, a, [&](const RenderVertex& p) { return bounds.Bottom() - p.y; });
    if (n < 3) return false;
    if (n == 4) {
      command.vertices[0] = a[0];
      command.vertices[1] = a[1];
      command.vertices[2] = a[3];
      command.vertices[3] = a[2];
    } else {
      command.primitiveType = D3DPT_TRIANGLELIST;
      command.vertexCount = (n - 2) * 3;
      auto* out = command.vertices = g_renderer->vertices.Acquire(command.vertexCount);
      for (int k = 2; k < n; ++k) {
        *out++ = a[0];
        *out++ = a[k - 1];
        *out++ = a[k];
      }
    }
    return true;
  }

  // Fractions of the visible rectangle. x,y in MapView are the top left in fractions of the entire image.
  Rml::Vector2f At(Rml::Event& e) {
    auto* viewport = e.GetCurrentElement();
    const auto d = e.GetUnprojectedMouseScreenPos() - viewport->GetAbsoluteOffset();
    const auto size = viewport->GetBox().GetSize();
    return {d.x / size.x, d.y / size.y};
  }

  void Magnify(cui::MapView& view, Rml::DataModelHandle h, int direction, Rml::Vector2f anchor) {
    if (!direction) {
      view.Reset(h);
      return;
    }
    const float next = std::clamp(view.zoom * (direction > 0 ? 1.25f : 0.8f), 1.f, 4.f);
    const float delta = 1.f / view.zoom - 1.f / next;
    cui::Set(h, "panX", view.x, std::clamp(view.x + anchor.x * delta, 0.f, 1.f - 1.f / next));
    cui::Set(h, "panY", view.y, std::clamp(view.y + anchor.y * delta, 0.f, 1.f - 1.f / next));
    cui::Set(h, "zoom", view.zoom, next);
  }

  constexpr int kTop = 18;  // UIRoMapWnd::Paint ends its bar with a two-pixel rule starting at y=16.

  // The game draws the atlas over its full-viewport window (CWorldViewMgr::ScaleToScreen scales every area to
  // viewport width x height - 17). The document is narrower while Navigation is docked beside it, so fit that
  // source rectangle into the element with one scale and centre it: the map keeps its aspect (letterboxed)
  // instead of being squeezed horizontally. Drawing and picking share this mapping.
  struct Source { float x, y, width, height; };
  Source Fit(const UIWindow& w, Rml::Vector2f element) {
    const float width = static_cast<float>(w.geometry.width), height = static_cast<float>(w.geometry.height - kTop);
    if (element.x <= 0 || element.y <= 0 || width <= 0 || height <= 0) return {0, kTop, width, height};
    const float ratio = element.x / element.y;
    if (width / height > ratio) {  // element narrower: grow the source vertically
      const float h = width / ratio;
      return {0, kTop - (h - height) * 0.5f, width, h};
    }
    const float wide = height * ratio;
    return {-(wide - width) * 0.5f, kTop, wide, height};
  }

  class WorldLayer final : public Rml::Element {
  public:
    using Element::Element;
    void OnRender() override {
      UIRoMapWnd* w = g_windowMgr.roMapWnd;
      if (!w || static_cast<size_t>(g_worldViewMgr.currentWorld) >= g_worldViewMgr.worlds.size()) return;
      const auto& rect = w->geometry;
      const auto first = g_renderer->noDepthAlphaQueue.size();
      // Same order as UIWindowMgr::DrawWindows. Crop off the native controls, including when zoomed.
      w->Update(0);
      w->DrawWorld();
      rect.surface->Draw(0, 0, rect.width, rect.height, w->Color());
      // The plane is the viewport scaled by the zoom, so its aspect is the viewport's.
      const Source src = Fit(*w, GetBox().GetSize());
      cui::FitMapLayer(*this, first, src.x, src.y, src.width, src.height);
    }
  };

  struct Choice {
    int index;
    std::string name;
  };

  class WorldMap final : public cui::Window {
  public:
    const char* Key() const override { return "map"; }
    int Id() const override { return WID_ROMAPWND; }
    bool FollowsGame() const override { return true; }

    const char* Markup() const override {
      return R"RML(
<div class="cui-title"><span class="cui-title-text">World map &#183; {{worldName}}</span>
  <div class="cui-title-buttons"><span class="cui-icon-button" data-event-click="close">&#215;</span></div>
</div>
<div class="world-tools">
  <span class="cui-button" data-event-click="chooseWorld" data-class-active="choosing">World &#9662;</span>
  <span class="world-check" data-event-click="labelsToggle" data-class-checked="labels"><span class="world-box"><span class="world-tick"></span></span><span class="world-check-text">Map labels</span></span>
  <div class="world-search" data-if="canSearch"><input type="text" placeholder="Map, NPC or monster" maxlength="60" data-value="query" data-event-keydown="searchKey"/>
    <span class="cui-button" data-event-click="search">Search</span></div>
  <span class="cui-button" data-event-click="navigation" data-if="!navigationOpen">Navigation</span>
  <div class="map-magnify"><span class="cui-icon-button" data-event-click="magnify(-1)" data-class-disabled="zoom == 1">&#8722;</span><span
    class="cui-button" data-event-click="magnify(0)">Fit</span><span class="cui-icon-button" data-event-click="magnify(1)" data-class-disabled="zoom == 4">+</span></div>
</div>
<div class="world-body">
  <div class="map-viewport" data-event-mousescroll="zoomWheel" data-event-mousedown="panBegin" data-event-drag="panMove"
    data-event-mousemove="point" data-event-mouseout="leave" data-event-click="pick" data-event-mouseup="dismiss">
    <world-layer class="map-plane" data-style-left="(0 - panX * zoom * 100) + '%'" data-style-top="(0 - panY * zoom * 100) + '%'"
      data-style-width="zoom * 100 + '%'" data-style-height="zoom * 100 + '%'"/>
  </div>
  <div class="world-choices" data-if="choosing">
    <div class="world-entry" data-for="entry : worlds" data-class-active="entry.index == world" data-event-click="changeWorld(entry.index)">{{entry.name}}</div>
  </div>
  <div class="world-choices" data-if="picking" data-style-left="menuX + 'px'" data-style-top="menuY + 'px'">
    <div class="world-entry" data-for="field : fields" data-event-click="destination(field.index)">{{field.name}}</div>
  </div>
</div>
<div class="world-guide cui-muted">{{hint}}</div>
)RML";
    }

    void Bind(Rml::DataModelConstructor& c) override {
      static Rml::ElementInstancerGeneric<WorldLayer> instancer;
      Rml::Factory::RegisterElementInstancer("world-layer", &instancer);
      m_view.Bind(c);
      auto entry = c.RegisterStruct<Choice>();
      entry.RegisterMember("index", &Choice::index);
      entry.RegisterMember("name", &Choice::name);
      c.RegisterArray<std::vector<Choice>>();
      c.Bind("worlds", &m_worlds);
      c.Bind("world", &m_world);
      c.Bind("worldName", &m_worldName);
      c.Bind("choosing", &m_choosing);
      c.Bind("fields", &m_fields);
      c.Bind("picking", &m_picking);
      c.Bind("menuX", &m_menuX);
      c.Bind("menuY", &m_menuY);
      c.Bind("labels", &m_labels);
      c.Bind("query", &m_query);
      c.Bind("canSearch", &m_canSearch);
      c.Bind("navigationOpen", &m_navigationOpen);
      c.Bind("hint", &m_hint);
      const auto command = [&c](const char* name, int id) {
        c.BindEventCallback(name, [id](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
          cui::Defer([id] {
            if (auto* w = g_windowMgr.roMapWnd) w->SendMsg(nullptr, UM_COMMAND, id, 0, 0, 0);
          });
        });
      };
      command("labelsToggle", ID_STATUS);
      command("navigation", ID_BASE);
      command("close", ID_CLOSE);
      c.BindEventCallback("search", &WorldMap::Search, this);
      c.BindEventCallback("searchKey", &WorldMap::Search, this);
      c.BindEventCallback("chooseWorld", [this](Rml::DataModelHandle h, Rml::Event&, const Rml::VariantList&) {
        cui::Set(h, "picking", m_picking, false);
        cui::Set(h, "choosing", m_choosing, !m_choosing);
      });
      c.BindEventCallback("changeWorld", [this](Rml::DataModelHandle h, Rml::Event&, const Rml::VariantList& args) {
        HideMenu(h);
        if (args.empty()) return;
        const int index = args.front().Get<int>();
        cui::Defer([index] {
          auto* w = g_windowMgr.roMapWnd;
          if (!w || static_cast<size_t>(index) >= g_worldViewMgr.worlds.size()) return;
          w->OnMouseMove(-1, -1);
          w->m_worldCombo->Select(index);
          w->SendMsg(w->m_worldCombo, UM_COMBOBOX_SELECTED, index, 0, 0, 0);
        });
      });
      c.BindEventCallback("point", &WorldMap::Pick, this);
      c.BindEventCallback("pick", &WorldMap::Pick, this);
      c.BindEventCallback("leave", [](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        cui::Defer([] {
          if (auto* w = g_windowMgr.roMapWnd) w->OnMouseMove(-1, -1);
        });
      });
      c.BindEventCallback("dismiss", [this](Rml::DataModelHandle h, Rml::Event& e, const Rml::VariantList&) {
        if (e.GetParameter<int>("button", 0) == 1) {
          HideMenu(h);
          cui::Defer([] {
            if (auto* w = g_windowMgr.roMapWnd) w->OnRBtnUp(0, 0);
          });
        }
      });
      c.BindEventCallback("destination", [this](Rml::DataModelHandle h, Rml::Event&, const Rml::VariantList& args) {
        HideMenu(h);
        if (args.empty()) return;
        const int index = args.front().Get<int>();
        cui::Defer([index, world = m_world, mapIndex = m_mapIndex] {
          auto* w = g_windowMgr.roMapWnd;
          if (!w || g_worldViewMgr.currentWorld != world) return;
          const auto& maps = g_worldViewMgr.CurrentWorld()->maps;
          if (mapIndex >= maps.size() || static_cast<size_t>(index) >= maps[mapIndex]->fields.size()) return;
          // Same state as OnLBtnUp's native popup, but without opening a second, obscured combo box.
          w->selectedMapIndex = mapIndex;
          w->fieldNames.clear();
          for (const auto* field : maps[mapIndex]->fields) w->fieldNames.push_back(field->fieldName);
          w->SendMsg(nullptr, UM_COMBOBOX_SELECTED, index, 0, 0, 0);
        });
      });
    }

    void Update(Rml::DataModelHandle h) override {
      auto* w = g_windowMgr.roMapWnd;
      if (!w) return;
      DockNavigation();
      cui::Set(h, "labels", m_labels, w->m_showLabels != 0);
      cui::Set(h, "canSearch", m_canSearch, !w->m_searchEdit->disabled && w->m_searchEdit->geometry.x >= 0);
      cui::Set(h, "navigationOpen", m_navigationOpen, g_windowMgr.navigationWnd && !g_navigationManager.expandedMap);
      if (m_uid != w->Uid() || m_worlds.size() != g_worldViewMgr.worlds.size()) {
        m_uid = w->Uid();
        m_worlds.clear();
        for (const auto* world : g_worldViewMgr.worlds) {
          m_worlds.push_back({static_cast<int>(m_worlds.size()), cui::ToUtf8(world->name.c_str())});
        }
        h.DirtyVariable("worlds");
        cui::Set(h, "query", m_query, cui::ToUtf8(w->m_searchEdit->text.c_str()));
        m_world = -1;
      }
      if (m_world != g_worldViewMgr.currentWorld) {
        m_view.Reset(h);
        HideMenu(h);
        cui::Set(h, "world", m_world, g_worldViewMgr.currentWorld);
        const bool valid = static_cast<size_t>(m_world) < m_worlds.size();
        cui::Set(h, "worldName", m_worldName, valid ? m_worlds[m_world].name : std::string());
        m_hoverName.clear();
        Hint(h, valid ? "Select a field for directions. Scroll to zoom, drag to pan." : "No world map data available.");
      }
      const auto* selected = w->selectedRecord;
      if (selected && m_hoverName != selected->name) {
        m_hoverName = selected->name;
        Hint(h, cui::ToUtf8(g_session.GetMapDisplayName(m_hoverName.c_str())) + "  (" + cui::ToUtf8(m_hoverName.c_str()) + ")");
      } else if (!selected && !m_hoverName.empty()) {
        m_hoverName.clear();
        Hint(h, "Select a field for directions. Scroll to zoom, drag to pan.");
      }
    }

    void OnHide() override {
      if (m_docked) {
        if (auto* doc = cui::FindDocument("navigation")) doc->SetProperty("left", std::to_string(m_originalX) + "px");
      }
      m_docked = 0;
    }

  private:
    // Navigation is replaced by its own document (WindowNavigation.cpp): the native window is hidden while the
    // documents draw, so dock that document at the right edge and give the map the rest of the width.
    void DockNavigation() {
      const int width = g_renderer->viewport.width;
      auto* nav = g_windowMgr.navigationWnd;
      auto* navDoc = cui::FindDocument("navigation");
      const bool visible = nav && nav->geometry.visible && !g_navigationManager.expandedMap && navDoc;
      const int navWidth = !visible ? 0 : navDoc->IsVisible() ? static_cast<int>(navDoc->GetOffsetWidth()) : nav->geometry.width;
      const int gap = navWidth > 0 ? navWidth + 4 : 0;
      auto* doc = cui::FindDocument(Key());
      if (doc && (m_width != width - gap || !doc->GetLocalProperty(Rml::PropertyId::Width))) {
        m_width = width - gap;
        doc->SetProperty(Rml::PropertyId::Width, Rml::Property(static_cast<float>(m_width), Rml::Unit::PX));
      }
      if (navWidth > 0) {
        const float left = static_cast<float>(width - navWidth);
        if (m_docked != nav->Uid()) {
          m_docked = nav->Uid();
          m_originalX = navDoc->GetAbsoluteLeft();
        }
        if (navDoc->GetAbsoluteLeft() != left) navDoc->SetProperty("left", std::to_string(left) + "px");
        if (navDoc->IsVisible()) navDoc->PullToFront();
      }
    }

    void HideMenu(Rml::DataModelHandle h) {
      cui::Set(h, "choosing", m_choosing, false);
      cui::Set(h, "picking", m_picking, false);
    }

    void Hint(Rml::DataModelHandle h, const std::string& value) { cui::Set(h, "hint", m_hint, value); }

    void Search(Rml::DataModelHandle h, Rml::Event& e, const Rml::VariantList&) {
      if (e.GetId() == Rml::EventId::Keydown) {
        const auto key = e.GetParameter<int>("key_identifier", 0);
        if (key != Rml::Input::KI_RETURN) return;
        e.StopPropagation();
      }
      if (!m_canSearch || m_query.empty()) return;
      HideMenu(h);
      cui::Defer([this, h, query = cui::FromUtf8(m_query)] {
        auto* w = g_windowMgr.roMapWnd;
        if (!w || w->m_searchEdit->disabled || w->m_searchEdit->geometry.x < 0) return;
        g_navigationManager.selectedPath = g_navigationManager.selectedPathNode = -1;
        w->m_searchEdit->SetText(query.c_str());
        w->SendMsg(w->m_searchEdit, UM_COMMAND, ID_SEARCH, 0, 0, 0);
        const int count = g_worldViewMgr.LevelCount();
        Hint(h, count ? "Matching fields: " + std::to_string(count) + "  |  Open Navigation for details." : "No matching fields.");
      });
    }

    void Pick(Rml::DataModelHandle h, Rml::Event& e, const Rml::VariantList&) {
      const bool click = e.GetId() == Rml::EventId::Click;
      if (m_picking || m_choosing) {
        if (click) HideMenu(h);
        return;
      }
      if (click && m_view.panned) return;
      auto* w = g_windowMgr.roMapWnd;
      if (!w || static_cast<size_t>(m_world) >= g_worldViewMgr.worlds.size()) return;
      const auto at = At(e);
      const Source src = Fit(*w, e.GetCurrentElement()->GetBox().GetSize());
      const int x = static_cast<int>(src.x + (m_view.x + at.x / m_view.zoom) * src.width);
      const int y = static_cast<int>(src.y + (m_view.y + at.y / m_view.zoom) * src.height);
      if (click) {
        // A dungeon entrance may represent many floors. Offer the native list at the actual pointer, not at the
        // unzoomed coordinates the game uses to look it up.
        auto* map = g_worldViewMgr.CurrentWorld()->MapAt(m_mapIndex, x, y);
        if (map && !map->fields.empty()) {
          m_fields.clear();
          for (const auto* field : map->fields) {
            const auto& name = field->fieldName.empty() ? field->name : field->fieldName;
            m_fields.push_back({static_cast<int>(m_fields.size()), cui::ToUtf8(name.c_str())});
          }
          h.DirtyVariable("fields");
          const auto size = e.GetCurrentElement()->GetBox().GetSize();
          const float scale = cui::g_settings.scale;
          cui::Set(h, "menuX", m_menuX, std::max(0.f, std::min(at.x * size.x, size.x - 224 * scale)));
          cui::Set(h, "menuY", m_menuY, std::max(0.f, std::min(at.y * size.y, size.y - 224 * scale)));
          cui::Set(h, "picking", m_picking, true);
          return;
        }
      }
      cui::Defer([click, x, y, world = m_world] {
        auto* window = g_windowMgr.roMapWnd;
        if (!window || g_worldViewMgr.currentWorld != world) return;
        window->OnMouseMove(x, y);
        if (click) window->OnLBtnUp(x, y);
      });
    }

    cui::MapView m_view;
    std::vector<Choice> m_worlds, m_fields;
    std::string m_worldName, m_query, m_hint, m_hoverName;
    int m_world = -1, m_width = 0;
    float m_originalX = 0;
    unsigned m_uid = 0, m_docked = 0, m_mapIndex = 0;
    bool m_labels = false, m_choosing = false, m_picking = false, m_canSearch = false, m_navigationOpen = false;
    float m_menuX = 0, m_menuY = 0;
  };
}

// DrawMiniMap, DrawWorld and the window surface draw all issue RSF_ALPHA | RSF_NO_DEPTH quads from this frame's
// primitive pool. Transform only that newly appended range, never cached window commands or earlier scene geometry.
void cui::FitMapLayer(Rml::Element& canvas, std::size_t first, float x, float y, float width, float height) {
  auto& queue = g_renderer->noDepthAlphaQueue;
  const auto pos = canvas.GetAbsoluteOffset();
  const auto size = canvas.GetBox().GetSize();
  if (width <= 0 || height <= 0 || size.x <= 0 || size.y <= 0) {
    g_renderer->noDepthAlphaQueue.resize(first);  // nothing visible to fit into
    return;
  }
  const float sx = size.x / width, sy = size.y / height;
  const auto scissor = static_cast<Rml::Rectanglef>(canvas.GetRenderManager()->GetScissorRegion());
  const auto bounds = Rml::Rectanglef::FromPositionSize(pos, size).IntersectIfValid(scissor);
  size_t next = first;
  for (size_t i = first; i < queue.size(); ++i) {
    auto& command = *queue[i].primitive;
    if (command.vertexCount != 4 || command.indices || command.primitiveType != D3DPT_TRIANGLESTRIP) {
      if (next != i) queue[next] = queue[i];
      ++next;
      continue;
    }
    int outside = 0, common = 15;
    for (int k = 0; k < 4; ++k) {
      auto& p = command.vertices[k];
      p.x = pos.x + (p.x - x) * sx;
      p.y = pos.y + (p.y - y) * sy;
      const int mask = (p.x < bounds.Left()) | ((p.x > bounds.Right()) << 1) | ((p.y < bounds.Top()) << 2) | ((p.y > bounds.Bottom()) << 3);
      outside |= mask;
      common &= mask;
    }
    if (common || (outside && !ClipQuad(command, bounds))) continue;
    if (next != i) queue[next] = queue[i];
    ++next;
  }
  queue.resize(next);
}

void cui::MapView::Reset(Rml::DataModelHandle h) {
  Set(h, "panX", x, 0.f);
  Set(h, "panY", y, 0.f);
  Set(h, "zoom", zoom, 1.f);
  panned = false;
}

void cui::MapView::Bind(Rml::DataModelConstructor& c) {
  c.Bind("zoom", &zoom);
  c.Bind("panX", &x);
  c.Bind("panY", &y);
  c.BindEventCallback("magnify", [this](Rml::DataModelHandle h, Rml::Event&, const Rml::VariantList& args) {
    if (!args.empty()) Magnify(*this, h, args.front().Get<int>(), {0.5f, 0.5f});
  });
  c.BindEventCallback("zoomWheel", [this](Rml::DataModelHandle h, Rml::Event& e, const Rml::VariantList&) {
    e.StopPropagation();
    const float delta = e.GetParameter<float>("wheel_delta_y", 0);
    if (delta) Magnify(*this, h, delta < 0 ? 1 : -1, At(e));
  });
  c.BindEventCallback("panBegin", [this](Rml::DataModelHandle, Rml::Event& e, const Rml::VariantList&) {
    if (e.GetParameter<int>("button", 0) != 0) return;
    press = e.GetUnprojectedMouseScreenPos();
    start = {x, y};
    panned = false;
  });
  c.BindEventCallback("panMove", [this](Rml::DataModelHandle h, Rml::Event& e, const Rml::VariantList&) {
    const auto delta = e.GetUnprojectedMouseScreenPos() - press;
    if (!panned && delta.SquaredMagnitude() < 16 * g_settings.scale * g_settings.scale) return;
    panned = true;
    if (zoom == 1) return;
    const auto size = e.GetCurrentElement()->GetBox().GetSize();
    Set(h, "panX", x, std::clamp(start.x - delta.x / (size.x * zoom), 0.f, 1.f - 1.f / zoom));
    Set(h, "panY", y, std::clamp(start.y - delta.y / (size.y * zoom), 0.f, 1.f - 1.f / zoom));
  });
}

std::unique_ptr<cui::Window> cui::MakeMap() { return std::make_unique<WorldMap>(); }

std::string cui::MapSheet() {
  return R"(
.cui-map { display: flex; flex-direction: column; width: 100vw; height: 100vh; border-width: 0; border-radius: 0; background-color: #TITLE; }
.cui-map .cui-title { cursor: auto; border-radius: 0; }
.world-tools, .world-search, .map-magnify { display: flex; align-items: center; flex-wrap: wrap; }
.world-tools { flex-shrink: 0; padding: 5dp 6dp 2dp; }
.world-search { flex: 1; min-width: 196dp; }
.world-search input, .local-editor input { display: inline-block; flex: 1; min-width: 80dp; height: 24dp; margin: 0 4dp 3dp 0;
  padding: 1dp 6dp; border: 1dp #BORDER; border-radius: 4dp; background-color: #TRACK; color: #TEXT; line-height: 24dp; }
.world-search input:focus, .local-editor input:focus { border-color: #ACCENT; }
.map-magnify .cui-icon-button { margin: 0 2dp 3dp; background-color: #HOVER; }
.world-check { display: flex; flex: 0 0 auto; align-items: center; height: 28dp; padding: 0 8dp; margin: 0 4dp 3dp 0; border-radius: 4dp; cursor: pointer; }
/* A bare text node in a flex item gets no width in RmlUi and is drawn over the next item. */
.world-check-text { display: block; flex: 0 0 auto; white-space: nowrap; }
.world-tools .map-magnify { margin-left: auto; }
.world-check:hover { background-color: #ACCENT11; }
.world-box { display: block; width: 16dp; height: 16dp; margin-right: 7dp; border: 1.5dp #MUTED; border-radius: 4dp; background-color: #TRACK; }
.world-check.checked .world-box { background-color: #ACCENT; border-color: #ACCENT; }
.world-tick { display: none; width: 4dp; height: 8dp; margin: 1dp 0 0 4.5dp; border-right: 2dp #PANEL; border-bottom: 2dp #PANEL; transform: rotate(45deg); }
.world-check.checked .world-tick { display: block; }
.world-tools .active, .world-entry.active { background-color: #ACCENT; color: #ffffff; }
.world-body { position: relative; flex: 1; min-height: 130dp; overflow: hidden; background-color: #TRACK; }
.map-viewport { position: absolute; top: 0; left: 0; right: 0; bottom: 0; overflow: hidden; clip: always; drag: drag; cursor: pointer; }
.map-plane { display: block; position: absolute; pointer-events: none; }
.world-choices { position: absolute; left: 5dp; top: 0; width: 208dp; max-width: 94%; max-height: 208dp; overflow-y: auto;
  background-color: #TITLE; border: 1dp #BORDER; padding: 4dp; border-radius: 5dp; }
.world-entry { padding: 6dp 8dp; cursor: pointer; }
.world-entry:hover { background-color: #ACCENT88; }
.world-guide { padding: 0 10dp; line-height: 24dp; height: 24dp; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }
)";
}
