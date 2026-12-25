// Alt+G opens a helper or one of seven distinct windows. Keep the native tab alive: it owns the
// server requests, saved tab, pending rank changes and the guild emblem upload path.
#include "CustomUI.h"

#include "Client/Application/Launcher.h"
#include "Client/Mode/CGameMode.h"
#include "Client/Mode/GameModeEnums.h"
#include "Client/Mode/ModeDragState.h"
#include "Client/Mode/ModeMessage.h"
#include "Client/Mode/ModeMgr.h"
#include "Client/Replay/Replay.h"
#include "Client/Session/Session.h"
#include "Contents/Actors/PlayerNameDictionary.h"
#include "Contents/Guild/GuildInfo.h"
#include "Contents/Guild/GuildMgr.h"
#include "Contents/Guild/GuildTip.h"
#include "Contents/Skills/SkillId.h"
#include "Contents/Skills/SkillInfo.h"
#include "Contents/Tables/ForbiddenWords.h"
#include "Contents/Tables/MessageTable.h"
#include "File/FileEnumeration.h"
#include "Resource/MSGSTRINGID.h"
#include "Resource/Bitmap/PaletteResource.h"
#include "Resource/ResourceMgr.h"
#include "Resource/Sprites/ActionResource.h"
#include "Resource/Sprites/SpriteResource.h"
#include "Script/LuaScript.h"
#include "UI/Guild/UIGuildHelperWnd.h"
#include "UI/Guild/UIGuildWnd.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"
#include "Utility/Text/TextTokens.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <ctime>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {
  using cui::Set;
  using cui::ToUtf8;
  using Handle = Rml::DataModelHandle;
  using Member = GuildInfo::Member;

  // WID_GUILDWND is an alias only on the initial EnsureWindow. UM_CHANGE_GUILD_TAB replaces
  // the actual window and removes the alias, so always follow the concrete manager pointer.
  int ActiveId() {
    if (g_windowMgr.guildInfoManageWnd) return WID_GUILDINFOMANAGEWND;
    if (g_windowMgr.guildMemberManageWnd) return WID_GUILDMEMBERMANAGEWND;
    if (g_windowMgr.guildPositionManageWnd) return WID_GUILDPOSITIONMANAGEWND;
    if (g_windowMgr.guildSkillWnd) return WID_GUILDSKILLWND;
    if (g_windowMgr.guildBanishedMemberWnd) return WID_GUILDBANISHEDMEMBERWND;
    if (g_windowMgr.guildNoticeWnd) return WID_GUILDNOTICEWND;
    if (g_windowMgr.guildTotalInfoWnd) return WID_GUILDTOTALINFOWND;
    return WID_GUILDHELPERWND;
  }

  bool Allowed(int tab) {
    // UIGuildWnd::SendMsg: skills and overview are always available. Total info can only
    // be opened by the client, not by UM_CHANGE_GUILD_TAB.
    constexpr int mask[] = {0, 1, 2, 0, 16, 128, 0};
    return tab >= GUILD_TAB_INFO && tab <= GUILD_TAB_TOTAL_INFO &&
           (!mask[tab] || (g_guildInfo.guildTabBitmask & mask[tab]));
  }

  bool Self(const Member& m) { return static_cast<unsigned>(m.characterId) == g_session.m_gid; }

  const Member* FindMember(int id) {
    for (const Member& m : g_guildInfo.m_members) {
      if (m.characterId == id && m.accountId) return &m;
    }
    return nullptr;
  }

  // The original Paint calls LookupPlayerName. Some member packets only contain character IDs;
  // the name dictionary queues the lookup and a later packet fills in the name.
  const std::string& MemberName(const Member& m) {
    if (g_playerNameDictionary) {
      const auto& names = g_playerNameDictionary->m_names;
      const auto it = names.find(m.characterId);
      if (it != names.end() && !it->second.name.empty()) return it->second.name;
    }
    return m.name;
  }

  bool Manageable(const Member& m) {
    return !Self(m) && m.accountId && m.positionId != 0 &&
           (g_guildInfo.masterCharacterId ? static_cast<unsigned>(m.characterId) != g_guildInfo.masterCharacterId
                                         : MemberName(m) != g_guildInfo.masterName);
  }

  bool Known(const std::string& name) {
    return !name.empty() && name.find("<NAMELESS>") == std::string::npos && name != LookupMessage(MSI_NAMELESS_USER);
  }

  std::string DisplayName(const std::string& name) {
    std::string text = ToUtf8(name.c_str());
    const auto tag = text.find("<NAMELESS>");
    if (tag != std::string::npos) text.resize(tag);
    return text;
  }

  bool CanParty(const Member& m) {
    if (!m.online || !g_session.partyLeader || Self(m)) return false;
    const auto& name = MemberName(m);
    for (const auto& p : g_session.m_partyMembers) {
      if (p.valid && (p.characterId == static_cast<unsigned>(m.characterId) || p.name == name)) return false;
    }
    return true;
  }

  const std::string& RankName(int id, const std::string& fallback) {
    const auto it = g_guildInfo.m_positions.find(id);
    return it != g_guildInfo.m_positions.end() && !it->second.empty() ? it->second : fallback;
  }

  struct Row {
    int id, kind;
    std::string name, detail;
  };

  struct Person {
    int id, position, level, exp, percent;
    bool online, changed;
    std::string name, rank, job;
    int jobId, sex, hair, hairColor;
  };

  // A member's head, as UIGuildMemberManageWnd::DrawMember draws it: frame 0 of action 0 of the head's act, cell 1,
  // with the hair colour palette. Decoded once per look and shared by every row showing it.
  struct HeadImage {
    int width, height;  // texture size
    float shownWidth, shownHeight;  // drawn size in sprite pixels (half-size sprites draw doubled)
    bool mirrored;
    std::vector<Rml::byte> rgba;
  };

  std::shared_ptr<const HeadImage> HeadPixels(int job, int sex, int head, int palette, bool grey) {
    static std::map<std::array<int, 5>, std::shared_ptr<const HeadImage>> cache;
    const std::array<int, 5> key{job, sex, head, palette, grey};
    if (const auto it = cache.find(key); it != cache.end()) return it->second;
    auto& slot = cache[key];
    auto& resources = ResourceMgr::Instance();
    const auto* action = static_cast<CActRes*>(resources.Load(g_session.GetHeadActName(job, sex, &head).c_str()));
    const auto* sprite = static_cast<CSprRes*>(resources.Load(g_session.GetHeadSprName(job, sex, &head).c_str()));
    if (!action || !sprite) return slot;
    const SpriteFrameCell& cell = action->Frame(0, 0).Cell(1);
    // Truecolour images live only in a game texture; heads use indexed images.
    if (cell.image < 0 || cell.imageType != 0 || static_cast<size_t>(cell.image) >= sprite->images[0].size()) return slot;
    const SpriteRleImage* image = sprite->images[0][cell.image];
    if (!image || !image->runs || image->width <= 0 || image->height <= 0) return slot;
    const std::uint32_t* colors = sprite->palette;
    if (palette != 0) {
      if (const auto* res = static_cast<CPaletteRes*>(resources.Load(g_session.GetHeadPalName(head, job, sex, palette).c_str())))
        colors = res->palette;
    }
    auto out = std::make_shared<HeadImage>();
    out->width = image->width;
    out->height = image->height;
    out->shownWidth = static_cast<float>(image->width * (image->doubleWidth + 1));
    out->shownHeight = static_cast<float>(image->height * (image->doubleHeight + 1));
    out->mirrored = cell.mirrored != 0;
    const int count = image->width * image->height;
    out->rgba.assign(static_cast<size_t>(count) * 4, 0);
    // DecodeSprite's runs: a non-zero byte is a palette index, a zero is followed by a count of transparent pixels.
    // Palettes are ConvertSpritePalette's X1R5G5B5, the high bit marking an opaque colour.
    const std::uint8_t* in = image->runs;
    for (int i = 0; i < count;) {
      const std::uint8_t index = *in++;
      if (!index) {
        i += std::max<int>(*in++, 1);
        continue;
      }
      const std::uint32_t c = colors[index];
      if (c & 0x8000) {
        int r = ((c >> 10) & 31) * 255 / 31, g = ((c >> 5) & 31) * 255 / 31, b = (c & 31) * 255 / 31;
        if (grey) r = g = b = (r * 77 + g * 150 + b * 29) >> 8;
        Rml::byte* p = &out->rgba[static_cast<size_t>(i) * 4];
        p[0] = static_cast<Rml::byte>(r), p[1] = static_cast<Rml::byte>(g), p[2] = static_cast<Rml::byte>(b), p[3] = 255;
      }
      ++i;
    }
    slot = std::move(out);
    return slot;
  }

  // <guild-head job sex hair color online>: the head scaled to fit the content box, centred; dimmed and grey when
  // offline. Without a head (unknown look, missing sprite) only the element's placeholder background shows.
  class GuildHead final : public Rml::Element {
  public:
    using Element::Element;

  protected:
    void OnAttributeChange(const Rml::ElementAttributes& changed) override {
      Element::OnAttributeChange(changed);
      m_lookDirty = true;
    }
    void OnResize() override {
      Element::OnResize();
      m_geometryDirty = true;
    }
    void OnRender() override {
      if (m_lookDirty) Load();
      if (!m_image) return;
      if (m_geometryDirty) Build();
      m_geometry.Render(GetAbsoluteOffset(Rml::BoxArea::Border), m_texture);
    }

  private:
    void Load() {
      m_lookDirty = false;
      m_online = GetAttribute<int>("online", 0) != 0;
      auto image = HeadPixels(GetAttribute<int>("job", 0), GetAttribute<int>("sex", 0), GetAttribute<int>("hair", 0),
                              GetAttribute<int>("color", 0), !m_online);
      if (image == m_image) return;
      m_image = std::move(image);
      m_texture = {};
      m_geometryDirty = true;
      auto* render = GetRenderManager();
      if (!m_image || !render) {
        m_image = nullptr;
        return;
      }
      m_texture = render->MakeCallbackTexture([image = m_image](const Rml::CallbackTextureInterface& t) {
        return t.GenerateTexture(image->rgba, {image->width, image->height});
      });
    }
    void Build() {
      m_geometryDirty = false;
      auto* render = GetRenderManager();
      if (!render) return;
      const Rml::Box& box = GetBox();
      const Rml::Vector2f area = box.GetSize(Rml::BoxArea::Content);
      const float scale = std::min(area.x / m_image->shownWidth, area.y / m_image->shownHeight);
      const Rml::Vector2f size{m_image->shownWidth * scale, m_image->shownHeight * scale};
      const Rml::Vector2f origin = box.GetPosition(Rml::BoxArea::Content) + (area - size) * 0.5f;
      const Rml::byte a = m_online ? 255 : 150;
      Rml::Mesh mesh;
      Rml::MeshUtilities::GenerateQuad(mesh, origin, size, Rml::ColourbPremultiplied(a, a, a, a),
                                       {m_image->mirrored ? 1.f : 0.f, 0.f}, {m_image->mirrored ? 0.f : 1.f, 1.f});
      m_geometry = render->MakeGeometry(std::move(mesh));
    }

    std::shared_ptr<const HeadImage> m_image;
    Rml::CallbackTexture m_texture;
    Rml::Geometry m_geometry;
    bool m_lookDirty = true, m_geometryDirty = true, m_online = false;
  };

  void RegisterGuildHead() {
    static Rml::ElementInstancerGeneric<GuildHead> instancer;
    static const bool registered = (Rml::Factory::RegisterElementInstancer("guild-head", &instancer), true);
    (void)registered;
  }

  struct Rank {
    int id, grade;
    std::string name, tax;
    bool invite, expel, storage;
  };

  struct Ability {
    int id, level, sp;
    bool passive, upgrade;
    std::string name, icon;
  };

  struct Overview {
    std::string name, master, land, subject, notice;
    int level = 0, exp = 0, next = 0, progress = 0, count = 0, capacity = 0, online = 0, average = 0, points = 0;
  };

  struct Selection {
    std::string name, detail;
    bool self = false, online = false, party = false, manage = false, expel = false, known = false;
  };

  class GuildWindow final : public cui::Window {
  public:
    const char* Key() const override { return "guild"; }
    int Id() const override { return ActiveId(); }
    void OnHide() override { m_reset = true; }

    const char* Markup() const override {
      return R"RML(
<handle class="cui-title" move_target="#document"><span class="cui-title-text">Guild<span data-if="tab != -1"> &#183; {{info.name}}</span></span>
  <div class="cui-title-buttons"><span class="cui-icon-button" data-event-click="close">&#215;</span></div></handle>
<div class="cui-tabs" data-if="tab != -1">
  <span class="cui-tab" data-class-selected="tab == 0" data-event-click="page(0)">Overview</span>
  <span class="cui-tab" data-if="allowMembers" data-class-selected="tab == 1" data-event-click="page(1)">Members</span>
  <span class="cui-tab" data-if="allowRanks" data-class-selected="tab == 2" data-event-click="page(2)">Positions</span>
  <span class="cui-tab" data-class-selected="tab == 3" data-event-click="page(3)">Skills</span>
  <span class="cui-tab" data-if="allowBans" data-class-selected="tab == 4" data-event-click="page(4)">Expulsions</span>
  <span class="cui-tab" data-if="allowNotice" data-class-selected="tab == 5" data-event-click="page(5)">Notice</span>
</div>
<div class="cui-content">
  <div data-if="tab == -1">
    <div class="cui-name">You are not in a guild.</div>
    <div class="guild-label">Join by invitation or create a guild</div>
    <div class="guild-line"><input type="text" class="guild-grow" maxlength="23" placeholder="Guild name" data-value="newName"/>
      <span class="cui-button primary" data-event-click="action('create')">Create guild</span>
      <span class="cui-button" data-event-click="action('tips')">Guild help</span></div>
    <div class="cui-list guild-wrap" data-if="showTips" data-rml="tips"></div>
  </div>
  <div data-if="tab != -1 &amp;&amp; !allowed" class="cui-empty">Your position does not have access to this tab.</div>
  <div data-if="allowed &amp;&amp; dialog == ''">
    <div data-if="tab == 0">
      <div class="guild-line">
        <div class="cui-slot" data-if="emblem != ''"><img data-attr-src="emblem"/></div>
        <div class="guild-grow"><div class="cui-name guild-clip">{{info.name}} &#183; Lv {{info.level}}</div>
          <div class="cui-muted guild-clip">Master: {{info.master}}</div></div>
        <span class="cui-button" data-if="master" data-event-click="begin('emblem')">Edit emblem</span>
        <span class="cui-button" data-event-click="action('refresh')">Refresh</span>
      </div>
      <div class="guild-line guild-stats"><div class="guild-grow"><div class="cui-muted">Members</div>{{info.count}} / {{info.capacity}}</div>
        <div class="guild-grow"><div class="cui-muted">Online</div>{{info.online}}</div>
        <div class="guild-grow"><div class="cui-muted">Average level</div>{{info.average}}</div>
        <div class="guild-grow"><div class="cui-muted">Points</div>{{info.points}}</div></div>
      <div class="cui-gauge guild-exp"><div class="cui-gauge-fill" data-style-width="info.progress + '%'"></div>
        <span class="cui-gauge-label">EXP</span><span class="cui-gauge-text">{{info.exp}}<span data-if="info.next > 0"> / {{info.next}} &#183; {{info.progress}}%</span></span></div>
      <div class="cui-list guild-overview">
        <div class="guild-label">Guild notice</div>
        <div class="guild-wrap"><div class="cui-name">{{info.subject}}</div>{{info.notice}}</div>
        <div class="cui-muted" data-if="info.subject == '' &amp;&amp; info.notice == ''">No notice posted.</div>
        <div class="guild-label">Castles</div><div class="guild-wrap">{{info.land}}</div>
        <div class="cui-muted" data-if="castles.size == 0 &amp;&amp; info.land == ''">No castles held.</div>
        <div class="guild-line" data-for="castle : castles"><span class="guild-grow guild-clip">{{castle.name}}</span>
          <span class="cui-button" data-event-click="begin('travel', castle.id)">Travel</span>
          <span class="cui-button" data-event-click="action('investment', castle.id)">Investment</span></div>
        <div class="guild-label">Allies and enemies</div>
        <div class="cui-muted" data-if="relations.size == 0">No relations.</div>
        <div class="guild-line" data-for="rel : relations"><span class="guild-grow guild-clip">{{rel.name}}</span>
          <span class="cui-muted">{{rel.kind == 0 ? 'Allied' : 'Hostile'}}</span>
          <span class="cui-button" data-if="master" data-event-click="begin('end', rel.id, rel.kind)">End relation</span></div>
      </div>
      <div class="guild-line guild-footer"><span class="cui-button primary" data-if="canInvite" data-event-click="begin('invite')">Invite member</span>
        <span class="guild-grow"></span><span class="cui-button danger" data-if="!master" data-event-click="begin('leave')">Leave guild</span>
        <span class="cui-button danger" data-if="master" data-event-click="begin('disband')">Disband guild</span></div>
    </div>
    <div data-if="tab == 1">
      <div class="guild-line guild-toolbar"><span class="guild-grow guild-clip">{{info.online}} online &#183; {{members.size}} members</span>
        <span class="cc-check" data-class-checked="onlineFirst" data-event-click="action('online')"><span class="cc-box"><span class="cc-tick"></span></span><span class="cc-check-text">Online first</span></span>
        <span class="cui-button" data-if="pending == 0" data-event-click="action('refresh')">Refresh</span>
        <span class="cui-button primary" data-if="canInvite" data-event-click="begin('invite')">Invite</span></div>
      <div class="guild-cols guild-header">
        <span class="guild-c-head"></span>
        <span class="guild-c-name" data-event-click="sort(0)">Name{{sortBy == 0 ? arrow : ''}}</span>
        <span class="guild-c-role" data-event-click="sort(1)">Position{{sortBy == 1 ? arrow : ''}}</span>
        <span class="guild-c-job" data-event-click="sort(2)">Class{{sortBy == 2 ? arrow : ''}}</span>
        <span class="guild-c-lv" data-event-click="sort(3)">Lv{{sortBy == 3 ? arrow : ''}}</span>
        <span class="guild-c-share" data-event-click="sort(4)">Share{{sortBy == 4 ? arrow : ''}}</span>
        <span class="guild-c-exp" data-event-click="sort(5)">EXP{{sortBy == 5 ? arrow : ''}}</span>
      </div>
      <div class="cui-list guild-roster">
        <div class="cui-empty" data-if="members.size == 0">No members to display.</div>
        <div class="guild-cols guild-member" data-for="m : members" data-class-selected="m.id == selected" data-class-offline="!m.online" data-event-mousedown="select(m.id)">
          <guild-head class="guild-c-head" data-attr-job="m.jobId" data-attr-sex="m.sex" data-attr-hair="m.hair" data-attr-color="m.hairColor" data-attr-online="m.online ? 1 : 0"/>
          <span class="guild-c-name">{{m.name}}</span>
          <span class="guild-c-role" data-class-changed="m.changed">{{m.rank}}</span>
          <span class="guild-c-job">{{m.job}}</span>
          <span class="guild-c-lv">{{m.level}}</span>
          <span class="guild-c-share">{{m.percent}}%</span>
          <span class="guild-c-exp">{{m.exp}}</span>
        </div>
      </div>
      <div class="guild-footer">
        <div class="guild-line" data-if="pending > 0"><span class="guild-grow">{{pending}} pending position changes</span>
          <span class="cui-button" data-event-click="action('discard')">Discard</span><span class="cui-button primary" data-event-click="action('apply')">Apply changes</span></div>
        <div class="cui-muted" data-if="selected == 0">Select a member to view details and actions.</div>
        <div data-if="selected != 0">
          <div class="guild-wrap"><span class="cui-name">{{person.name}}</span> &#183; {{person.detail}}</div>
          <div data-if="!person.self" class="guild-actions">
            <span class="cui-button" data-if="person.online &amp;&amp; person.known" data-event-click="action('whisper', selected)">Whisper</span>
            <span class="cui-button" data-if="person.party &amp;&amp; person.known" data-event-click="action('party', selected)">Invite to party</span>
            <span class="cui-button" data-if="person.known" data-event-click="action('mail', selected)">RODex</span>
            <span class="cui-button" data-event-click="action('inspect', selected)">Info</span>
            <span class="cui-button" data-if="person.manage" data-event-click="begin('assign', selected)">Position</span>
            <span class="cui-button danger" data-if="person.manage &amp;&amp; pending == 0" data-event-click="begin('transfer', selected)">Transfer</span>
            <span class="cui-button danger" data-if="person.expel" data-event-click="begin('expel', selected)">Expel</span>
          </div>
          <span class="cui-button danger" data-if="person.self &amp;&amp; !master" data-event-click="begin('leave')">Leave guild</span>
        </div>
      </div>
    </div>
)RML"
        R"RML(    <div data-if="tab == 2">
      <div class="guild-line guild-label"><span class="guild-grade">Grade</span><span class="guild-grow">Position</span><span class="guild-right">Invite</span>
        <span class="guild-right">Expel</span><span class="guild-right">Storage</span><span class="guild-tax">Tax %</span></div>
      <div class="cui-list">
        <div class="cui-empty" data-if="ranks.size == 0">No positions to display.</div>
        <div class="guild-line guild-rank" data-for="r : ranks"><span class="guild-grade">{{r.grade}}</span>
          <input type="text" class="guild-grow" data-if="master" data-value="r.name" maxlength="23"/>
          <span class="guild-grow guild-clip" data-if="!master">{{r.name}}</span>
          <span class="guild-right" data-class-enabled="r.invite" data-class-editable="master" data-event-click="r.invite = master ? !r.invite : r.invite">{{r.invite ? 'Yes' : 'No'}}</span>
          <span class="guild-right" data-class-enabled="r.expel" data-class-editable="master" data-event-click="r.expel = master ? !r.expel : r.expel">{{r.expel ? 'Yes' : 'No'}}</span>
          <span class="guild-right" data-class-enabled="r.storage" data-class-editable="master" data-event-click="r.storage = master ? !r.storage : r.storage">{{r.storage ? 'Yes' : 'No'}}</span>
          <input type="text" class="guild-tax" data-if="master" data-value="r.tax" maxlength="2"/>
          <span class="guild-tax" data-if="!master">{{r.tax}}</span></div>
      </div>
      <div class="guild-line guild-footer"><span class="guild-grow cui-muted">EXP contribution: 0 to 50%.</span>
        <span class="cui-button" data-if="master" data-event-click="action('resetRanks')">Reset</span>
        <span class="cui-button primary" data-if="master" data-event-click="action('saveRanks')">Save positions</span>
        <span class="cui-button" data-if="!master" data-event-click="action('refresh')">Refresh</span></div>
    </div>
    <div data-if="tab == 3">
      <div class="guild-line"><span class="guild-grow cui-name">Guild skill points: {{points}}</span><span class="cui-button" data-event-click="action('refresh')">Refresh</span></div>
      <div class="cui-list">
        <div class="cui-empty" data-if="skills.size == 0">No guild skills available.</div>
        <div class="guild-line guild-skill" data-for="s : skills">
          <div class="guild-line guild-grow" data-event-mousedown="skill(s.id, 'press')" data-event-dblclick="skill(s.id, 'use')" data-event-mouseover="hover = s.id" data-event-mouseout="hover = 0">
            <div class="cui-slot"><img data-attr-src="s.icon"/></div>
            <div class="guild-grow"><div class="guild-clip">{{s.name}}</div><div class="cui-muted">Lv {{s.level}} &#183; {{s.passive ? 'Passive' : 'SP ' + s.sp}}</div></div>
          </div>
          <span class="cui-button" data-event-click="skill(s.id, 'info')">Info</span>
          <span class="cui-button" data-if="master &amp;&amp; !s.passive &amp;&amp; s.level > 0" data-event-click="skill(s.id, 'use')">Use</span>
          <span class="cui-button primary" data-if="master &amp;&amp; points > 0 &amp;&amp; s.upgrade" data-event-click="skill(s.id, 'raise')">Level up</span>
        </div>
      </div>
      <div class="cui-muted">Right-click for details. Drag an active skill to the shortcut bar.</div>
    </div>
    <div data-if="tab == 4 || tab == 6">
      <div class="guild-line"><span class="guild-grow cui-name">{{tab == 4 ? 'Expelled members' : 'Guild rankings'}}</span>
        <span class="cui-button" data-if="tab == 4" data-event-click="action('refresh')">Refresh</span></div>
      <div class="cui-list"><div class="cui-empty" data-if="records.size == 0">No records.</div>
        <div class="guild-line guild-record" data-for="rec : records"><span class="guild-person guild-wrap">{{rec.name}}</span><span class="guild-grow guild-wrap cui-muted">{{rec.detail}}</span></div></div>
    </div>
    <div data-if="tab == 5">
      <div class="guild-label">Subject</div>
      <input type="text" class="guild-wide" maxlength="59" data-if="master" data-value="subject"/>
      <div data-if="!master" class="guild-wrap">{{info.subject}}</div>
      <div class="guild-label">Message</div>
      <textarea class="guild-wide" maxlength="119" data-if="master" data-value="notice"></textarea>
      <div data-if="!master" class="guild-wrap">{{info.notice}}</div>
      <div data-if="master" class="guild-line guild-footer"><span class="guild-grow cui-muted">Shared with all guild members.</span>
        <span class="cui-button" data-event-click="action('resetNotice')">Reset</span>
        <span class="cui-button primary" data-event-click="action('publish')">Publish notice</span></div>
    </div>
  </div>
  <div data-if="dialog != ''" class="guild-prompt">
    <div class="cui-name guild-wrap">{{question}}</div><div class="guild-label guild-wrap">{{explanation}}</div>
    <input type="text" class="guild-wide" data-if="needsText" data-value="answer" data-attr-maxlength="answerLimit"/>
    <div class="cui-list guild-picker" data-if="!needsText &amp;&amp; choices.size > 0">
      <div class="guild-choice guild-clip" data-for="choice : choices" data-class-selected="choice.id == picked" data-event-click="picked = choice.id">{{choice.name}}</div></div>
    <div class="guild-line guild-footer"><span class="cui-button" data-event-click="cancel">Cancel</span><span class="guild-grow"></span>
      <span class="cui-button primary" data-if="choices.size == 0 || picked != -1" data-event-click="submit">{{accept}}</span></div>
  </div>
  <div class="guild-message guild-wrap" data-if="message != ''">{{message}}</div>
</div>
)RML";
    }

    void Bind(Rml::DataModelConstructor& c) override {
      RegisterGuildHead();  // before the markup using <guild-head> is parsed
      auto info = c.RegisterStruct<Overview>();
      info.RegisterMember("name", &Overview::name);
      info.RegisterMember("master", &Overview::master);
      info.RegisterMember("land", &Overview::land);
      info.RegisterMember("subject", &Overview::subject);
      info.RegisterMember("notice", &Overview::notice);
      info.RegisterMember("level", &Overview::level);
      info.RegisterMember("exp", &Overview::exp);
      info.RegisterMember("next", &Overview::next);
      info.RegisterMember("progress", &Overview::progress);
      info.RegisterMember("count", &Overview::count);
      info.RegisterMember("capacity", &Overview::capacity);
      info.RegisterMember("online", &Overview::online);
      info.RegisterMember("average", &Overview::average);
      info.RegisterMember("points", &Overview::points);
      auto row = c.RegisterStruct<Row>();
      row.RegisterMember("id", &Row::id);
      row.RegisterMember("kind", &Row::kind);
      row.RegisterMember("name", &Row::name);
      row.RegisterMember("detail", &Row::detail);
      c.RegisterArray<std::vector<Row>>();
      auto member = c.RegisterStruct<Person>();
      member.RegisterMember("id", &Person::id);
      member.RegisterMember("name", &Person::name);
      member.RegisterMember("rank", &Person::rank);
      member.RegisterMember("job", &Person::job);
      member.RegisterMember("level", &Person::level);
      member.RegisterMember("exp", &Person::exp);
      member.RegisterMember("percent", &Person::percent);
      member.RegisterMember("online", &Person::online);
      member.RegisterMember("changed", &Person::changed);
      member.RegisterMember("jobId", &Person::jobId);
      member.RegisterMember("sex", &Person::sex);
      member.RegisterMember("hair", &Person::hair);
      member.RegisterMember("hairColor", &Person::hairColor);
      c.RegisterArray<std::vector<Person>>();
      auto person = c.RegisterStruct<Selection>();
      person.RegisterMember("name", &Selection::name);
      person.RegisterMember("detail", &Selection::detail);
      person.RegisterMember("self", &Selection::self);
      person.RegisterMember("online", &Selection::online);
      person.RegisterMember("party", &Selection::party);
      person.RegisterMember("manage", &Selection::manage);
      person.RegisterMember("expel", &Selection::expel);
      person.RegisterMember("known", &Selection::known);
      auto rank = c.RegisterStruct<Rank>();
      rank.RegisterMember("id", &Rank::id);
      rank.RegisterMember("grade", &Rank::grade);
      rank.RegisterMember("name", &Rank::name);
      rank.RegisterMember("tax", &Rank::tax);
      rank.RegisterMember("invite", &Rank::invite);
      rank.RegisterMember("expel", &Rank::expel);
      rank.RegisterMember("storage", &Rank::storage);
      c.RegisterArray<std::vector<Rank>>();
      auto skill = c.RegisterStruct<Ability>();
      skill.RegisterMember("id", &Ability::id);
      skill.RegisterMember("name", &Ability::name);
      skill.RegisterMember("icon", &Ability::icon);
      skill.RegisterMember("level", &Ability::level);
      skill.RegisterMember("sp", &Ability::sp);
      skill.RegisterMember("passive", &Ability::passive);
      skill.RegisterMember("upgrade", &Ability::upgrade);
      c.RegisterArray<std::vector<Ability>>();
      c.Bind("tab", &m_tab);
      c.Bind("allowed", &m_allowed);
      c.Bind("allowMembers", &m_allowMembers);
      c.Bind("allowRanks", &m_allowRanks);
      c.Bind("allowBans", &m_allowBans);
      c.Bind("allowNotice", &m_allowNotice);
      c.Bind("master", &m_master);
      c.Bind("canInvite", &m_canInvite);
      c.Bind("info", &m_info);
      c.Bind("emblem", &m_emblem);
      c.Bind("relations", &m_relations);
      c.Bind("castles", &m_castles);
      c.Bind("members", &m_members);
      c.Bind("person", &m_person);
      c.Bind("selected", &m_selected);
      c.Bind("sortBy", &m_sort);
      c.Bind("arrow", &m_arrow);
      c.Bind("onlineFirst", &m_onlineFirst);
      c.Bind("pending", &m_pending);
      c.Bind("ranks", &m_ranks);
      c.Bind("skills", &m_skills);
      c.Bind("points", &m_points);
      c.Bind("hover", &m_hover);
      c.Bind("records", &m_records);
      c.Bind("subject", &m_subject);
      c.Bind("notice", &m_notice);
      c.Bind("newName", &m_newName);
      c.Bind("showTips", &m_showTips);
      c.Bind("tips", &m_tips);
      c.Bind("dialog", &m_dialog);
      c.Bind("question", &m_question);
      c.Bind("explanation", &m_explanation);
      c.Bind("needsText", &m_needsText);
      c.Bind("answerLimit", &m_answerLimit);
      c.Bind("answer", &m_answer);
      c.Bind("choices", &m_choices);
      c.Bind("picked", &m_picked);
      c.Bind("accept", &m_accept);
      c.Bind("message", &m_message);
      c.BindEventCallback("close", [](Handle, Rml::Event&, const Rml::VariantList&) {
        cui::Defer([] {
          if (g_windowMgr.GetGuildWindow()) g_windowMgr.CloseWindow(WID_GUILDWND);
          else if (auto* helper = g_windowMgr.guildHelperWnd) helper->SendMsg(nullptr, UM_COMMAND, ID_OK, 0, 0, 0);
        });
      });
      c.BindEventCallback("page", [this](Handle h, Rml::Event&, const Rml::VariantList& args) {
        if (args.empty()) return;
        const int next = args[0].Get<int>();
        if (next == m_tab) { Cancel(h); return; }
        cui::Defer([next] {
          if (UIWindow* w = g_windowMgr.GetGuildWindow(); w && next < GUILD_TAB_TOTAL_INFO && Allowed(next))
            w->SendMsg(nullptr, UM_CHANGE_GUILD_TAB, next, 0, 0, 0);
        });
      });
      c.BindEventCallback("sort", [this](Handle h, Rml::Event&, const Rml::VariantList& args) {
        if (args.empty()) return;
        const int column = args[0].Get<int>();
        m_descending = column == m_sort && !m_descending;
        Set(h, "sortBy", m_sort, column);
        Set(h, "arrow", m_arrow, std::string(m_descending ? " \xE2\x86\x93" : " \xE2\x86\x91"));
        Sort(h);
      });
      c.BindEventCallback("select", [this](Handle h, Rml::Event&, const Rml::VariantList& args) {
        if (!args.empty()) Set(h, "selected", m_selected, args[0].Get<int>());
      });
      c.BindEventCallback("cancel", [this](Handle h, Rml::Event&, const Rml::VariantList&) { Cancel(h); });
      c.BindEventCallback("begin", [this](Handle h, Rml::Event&, const Rml::VariantList& args) {
        if (args.empty()) return;
        const int id = args.size() > 1 ? args[1].Get<int>() : 0;
        const int kind = args.size() > 2 ? args[2].Get<int>() : 0;
        cui::Defer([this, h, op = args[0].Get<std::string>(), id, kind] {
          if (Current() && m_allowed) Begin(h, op, id, kind);
        });
      });
      c.BindEventCallback("submit", [this](Handle h, Rml::Event&, const Rml::VariantList&) {
        cui::Defer([this, h] {
          if (auto* game = g_modeMgr.GetGameMode(); game && Current() && m_allowed && !m_dialog.empty()) Submit(h, *game);
        });
      });
      c.BindEventCallback("action", [this](Handle h, Rml::Event&, const Rml::VariantList& args) {
        if (args.empty()) return;
        const int id = args.size() > 1 ? args[1].Get<int>() : 0;
        cui::Defer([this, h, op = args[0].Get<std::string>(), id] {
          if (auto* game = g_modeMgr.GetGameMode(); game && Current()) Action(h, *game, op, id);
        });
      });
      c.BindEventCallback("skill", [this](Handle, Rml::Event& e, const Rml::VariantList& args) {
        if (args.size() < 2) return;
        const int id = args[0].Get<int>();
        std::string op = args[1].Get<std::string>();
        if (op == "press" && e.GetParameter<int>("button", 0) == 1) op = "info";
        cui::Defer([this, id, op = std::move(op)] {
          if (auto* game = g_modeMgr.GetGameMode(); game && Current() && m_tab == GUILD_TAB_SKILLS) Skill(*game, id, op);
        });
      });
    }

    void Update(Handle h) override {
      const auto& g = g_guildInfo;
      const int id = Id();
      const int tab = id == WID_GUILDHELPERWND ? -1 : id - WID_GUILDINFOMANAGEWND;
      const bool allowed = g.m_guildId && Allowed(tab);
      if (m_reset || m_guildId != g.m_guildId || m_owner != g_session.m_gid || tab != m_tab ||
          m_allowed != allowed || m_master != (g.isMaster != 0)) {
        m_reset = false;
        m_guildId = g.m_guildId;
        m_owner = g_session.m_gid;
        m_listHash = m_infoHash = m_selectionHash = 0;
        m_emblemVersion = -1;
        Cancel(h);
        Set(h, "tab", m_tab, tab);
        Set(h, "allowed", m_allowed, allowed);
        Set(h, "master", m_master, g.isMaster != 0);
        Set(h, "selected", m_selected, 0);
        Set(h, "hover", m_hover, 0);
        Set(h, "newName", m_newName, std::string());
        Set(h, "showTips", m_showTips, false);
        if (tab == GUILD_TAB_NOTICE) {
          // OnCreate focuses an edit control even though its window is hidden by CustomUI.
          cui::Defer([] {
            if (g_windowMgr.guildNoticeWnd && g_windowMgr.hoverWindow && g_windowMgr.hoverWindow->parent == g_windowMgr.guildNoticeWnd)
              g_windowMgr.SetFocus(nullptr);
          });
        }
      }
      if (tab == -1) return;
      Set(h, "allowMembers", m_allowMembers, Allowed(GUILD_TAB_MEMBERS));
      Set(h, "allowRanks", m_allowRanks, Allowed(GUILD_TAB_POSITIONS));
      Set(h, "allowBans", m_allowBans, Allowed(GUILD_TAB_BANISHED));
      Set(h, "allowNotice", m_allowNotice, Allowed(GUILD_TAB_NOTICE));
      Set(h, "canInvite", m_canInvite, g.canInvite != 0);
      OverviewData(h);
      if (!allowed) return;
      switch (tab) {
      case GUILD_TAB_INFO: OverviewLists(h); break;
      case GUILD_TAB_MEMBERS: Members(h); break;
      case GUILD_TAB_POSITIONS: Positions(h); break;
      case GUILD_TAB_SKILLS: Skills(h); break;
      case GUILD_TAB_BANISHED:
      case GUILD_TAB_TOTAL_INFO: Records(h); break;
      }
    }

  private:
    bool Current() const {
      if (m_reset || g_replayAnimationScaling || m_guildId != g_guildInfo.m_guildId || m_owner != g_session.m_gid) return false;
      if (m_tab == -1) return g_windowMgr.guildHelperWnd && !m_guildId;
      return m_guildId && Id() == WID_GUILDINFOMANAGEWND + m_tab && Allowed(m_tab);
    }

    void OverviewData(Handle h) {
      const auto& g = g_guildInfo;
      cui::Hash hash;
      hash.Add(g.guildName); hash.Add(g.masterName); hash.Add(g.manageLand);
      hash.Add(g.subject); hash.Add(g.notice); hash.Add(g.guildLevel); hash.Add(g.exp); hash.Add(g.nextExp);
      // Incremental add/remove packets update the roster without necessarily updating memberCount.
      const int count = g.m_members.empty() ? g.memberCount : static_cast<int>(g.m_members.size());
      hash.Add(count); hash.Add(g.maxMemberCount); hash.Add(g.onlineMemberCount);
      hash.Add(g.memberAverageLevel); hash.Add(g.points);
      if (hash.value != m_infoHash) {
        const bool entering = m_infoHash == 0;
        m_infoHash = hash.value;
        m_info.name = ToUtf8(g.guildName.c_str());
        m_info.master = DisplayName(g.masterName);
        m_info.land = ToUtf8(g.manageLand.c_str());
        m_info.level = g.guildLevel;
        m_info.exp = g.exp;
        m_info.next = g.nextExp;
        m_info.progress = g.nextExp > 0 ? static_cast<int>(std::clamp(100.0 * g.exp / g.nextExp, 0.0, 100.0)) : 0;
        m_info.count = count;
        m_info.capacity = g.maxMemberCount;
        m_info.online = g.onlineMemberCount;
        m_info.average = g.memberAverageLevel;
        m_info.points = g.points;
        const bool editing = !entering && (m_subject != m_info.subject || m_notice != m_info.notice);
        m_info.subject = ToUtf8(g.subject.c_str());
        m_info.notice = ToUtf8(g.notice.c_str());
        if (m_tab == GUILD_TAB_NOTICE && !editing) ResetNotice(h);
        h.DirtyVariable("info");
      }
    }

    void OverviewLists(Handle h) {
      const int version = g_guildMgr ? g_guildMgr->GetEmblemVersion(m_guildId) : 0;
      if (m_emblemVersion != version) {
        m_emblemVersion = version;
        m_emblemFile = version > 0 ? g_guildMgr->GetEmblemFilename(m_guildId) : std::string();
        Set(h, "emblem", m_emblem, std::string());
      }
      // Do not cache a missing RmlUi texture while the game is still fetching this revision.
      if (!m_emblemFile.empty() && m_emblem.empty() && ResourceMgr::Instance().Load(m_emblemFile.c_str())) {
        m_emblem = cui::ResourceSource(m_emblemFile);
        h.DirtyVariable("emblem");
      }
      cui::Hash hash;
      for (const auto& r : g_guildInfo.relatedGuilds) { hash.Add(r.guildId); hash.Add(r.relation); hash.Add(r.name); }
      for (int id : g_guildInfo.agitIds) hash.Add(id);
      if (hash.value == m_listHash) return;
      m_listHash = hash.value;
      m_relations.clear();
      for (const auto& r : g_guildInfo.relatedGuilds) m_relations.push_back({r.guildId, r.relation, ToUtf8(r.name.c_str()), {}});
      m_castles.clear();
      for (int id : g_guildInfo.agitIds) {
        const char* name = nullptr;
        if (g_session.m_hotkeyScript) g_session.m_hotkeyScript->Call("get_agit_name", "d>s", id, &name);
        m_castles.push_back({id, 0, name && *name ? ToUtf8(name) : "Castle " + std::to_string(id), {}});
      }
      h.DirtyVariable("relations");
      h.DirtyVariable("castles");
    }

    void Sort(Handle h) {
      std::sort(m_members.begin(), m_members.end(), [this](const Person& a, const Person& b) {
        if (m_onlineFirst && a.online != b.online) return a.online;
        const Person& x = m_descending ? b : a;
        const Person& y = m_descending ? a : b;
        switch (m_sort) {
        case GUILD_MEMBER_COLUMN_POSITION: if (x.position != y.position) return x.position < y.position; break;
        case GUILD_MEMBER_COLUMN_JOB: if (x.job != y.job) return x.job < y.job; break;
        case GUILD_MEMBER_COLUMN_LEVEL: if (x.level != y.level) return x.level < y.level; break;
        case GUILD_MEMBER_COLUMN_EXP_RATIO: // A member's share is proportional to their contribution.
        case GUILD_MEMBER_COLUMN_EXP: if (x.exp != y.exp) return x.exp < y.exp; break;
        }
        return x.name == y.name ? x.id < y.id : x.name < y.name;
      });
      h.DirtyVariable("members");
    }

    void Members(Handle h) {
      const auto& pending = g_windowMgr.guildMemberManageWnd->membersByCharacterId;
      Set(h, "pending", m_pending, static_cast<int>(pending.size()));
      Set(h, "onlineFirst", m_onlineFirst, g_session.m_guildMemberListSort);
      cui::Hash hash;
      hash.Add(m_onlineFirst);
      for (const auto& [id, change] : pending) { hash.Add(id); hash.Add(change.positionId); }
      for (const auto& [id, name] : g_guildInfo.m_positions) { hash.Add(id); hash.Add(name); }
      const Member* selected = nullptr;
      for (const auto& m : g_guildInfo.m_members) {
        if (m.characterId == m_selected) selected = &m;
        hash.Add(m.characterId); hash.Add(m.accountId); hash.Add(MemberName(m)); hash.Add(m.memo);
        hash.Add(m.positionId); hash.Add(m.positionName); hash.Add(m.job); hash.Add(m.sex);
        hash.Add(m.head); hash.Add(m.headPalette);
        hash.Add(m.level); hash.Add(m.exp); hash.Add(m.online); hash.Add(m.lastOfflineTime);
      }
      if (m_listHash != hash.value) {
        m_listHash = hash.value;
        m_members.clear();
        m_members.reserve(g_guildInfo.m_members.size());
        bool unresolved = false;
        for (const auto& m : g_guildInfo.m_members) {
          const auto& name = MemberName(m);
          const bool known = Known(name);
          if (!known) unresolved = true;
          const auto change = pending.find(m.characterId);
          const bool changed = change != pending.end();
          const int rank = changed ? change->second.positionId : m.positionId;
          const auto& title = RankName(rank, m.positionName);
          m_members.push_back({static_cast<int>(m.characterId), rank, m.level, m.exp, static_cast<int>(std::lround(m.expRatio)), m.online != 0, changed,
                               known ? DisplayName(name) : ToUtf8(LookupMessage(MSI_NAMELESS_USER)), ToUtf8(title.c_str()),
                               ToUtf8(g_session.GetJobName(m.job, m.sex)), m.job, m.sex, m.head, m.headPalette});
        }
        if (unresolved) {
          cui::Defer([this] {
            if (!Current() || !g_playerNameDictionary || m_tab != GUILD_TAB_MEMBERS) return;
            for (const auto& member : g_guildInfo.m_members) {
              if (!Known(member.name) && !g_playerNameDictionary->Contains(member.characterId)) LookupPlayerName(member.characterId);
            }
          });
        }
        Sort(h);
      }
      if (!selected) {
        Set(h, "selected", m_selected, 0);
        m_selectionHash = 0;
        return;
      }
      const bool party = CanParty(*selected);
      hash.Add(m_selected); hash.Add(party); hash.Add(g_guildInfo.canExpel); hash.Add(g_guildInfo.masterCharacterId);
      hash.Add(g_guildInfo.masterName);
      if (hash.value == m_selectionHash) return;
      m_selectionHash = hash.value;
      const auto& name = MemberName(*selected);
      m_person.known = Known(name);
      m_person.name = m_person.known ? DisplayName(name) : ToUtf8(LookupMessage(MSI_NAMELESS_USER));
      m_person.self = Self(*selected);
      m_person.online = selected->online != 0;
      m_person.party = party;
      m_person.manage = m_master && m_person.known && Manageable(*selected);
      m_person.expel = (m_master || g_guildInfo.canExpel) && m_person.known && Manageable(*selected);
      const auto change = pending.find(m_selected);
      const int rank = change == pending.end() ? selected->positionId : change->second.positionId;
      m_person.detail = ToUtf8(g_session.GetJobName(selected->job, selected->sex)) + " Lv " + std::to_string(selected->level) +
                        " / " + ToUtf8(RankName(rank, selected->positionName).c_str());
      if (change != pending.end()) m_person.detail += " (pending)";
      if (!selected->memo.empty()) m_person.detail += " / " + ToUtf8(selected->memo.c_str());
      if (selected->online) {
        m_person.detail += " / Online";
      } else {
        // Rows are single-line; the last time seen moves to the selection.
        char lastSeen[32]{};
        std::tm local{};
        if (selected->lastOfflineTime > 0 && _localtime32_s(&local, &selected->lastOfflineTime) == 0)
          std::strftime(lastSeen, sizeof(lastSeen), "%Y-%m-%d %H:%M", &local);
        m_person.detail += *lastSeen ? std::string(" / Last online ") + lastSeen : std::string(" / Offline");
      }
      h.DirtyVariable("person");
    }

    void Positions(Handle h) {
      cui::Hash hash;
      for (const auto& p : g_guildInfo.positions) {
        hash.Add(p.id); hash.Add(p.positionId); hash.Add(RankName(p.positionId, p.name)); hash.Add(p.tax);
        hash.Add(p.canInvite); hash.Add(p.canExpel); hash.Add(p.canStorage);
      }
      // Only a new authoritative position list replaces edits, never an unrelated guild refresh.
      if (m_listHash == hash.value) return;
      m_listHash = hash.value;
      m_ranks.clear();
      for (const auto& p : g_guildInfo.positions) {
        m_ranks.push_back({p.positionId, p.id, ToUtf8(RankName(p.positionId, p.name).c_str()), std::to_string(p.tax),
                           p.canInvite != 0, p.canExpel != 0, p.canStorage != 0});
      }
      h.DirtyVariable("ranks");
    }

    void Skills(Handle h) {
      Set(h, "points", m_points, g_session.m_guildSkillPoint);
      cui::Hash hash;
      for (const auto& s : g_session.m_additionalSkills) {
        hash.Add(s.id); hash.Add(s.level); hash.Add(s.spCost); hash.Add(s.type); hash.Add(s.available); hash.Add(s.upgradable);
      }
      if (hash.value != m_listHash) {
        m_listHash = hash.value;
        m_skills.clear();
        for (const auto& s : g_session.m_additionalSkills) {
          if (!s.available || (!s.level && !s.upgradable)) continue;
          char path[128];
          g_session.ItemBitmapPath(s.IdName(), path);
          m_skills.push_back({s.id, s.level, static_cast<int>(s.spCost), s.type == SKILLTYPE_PASSIVE, s.upgradable != 0,
                              ToUtf8(s.DisplayName()), cui::ResourceSource(path)});
        }
        h.DirtyVariable("skills");
      }
      if (!m_hover) return;
      for (const auto& skill : m_skills) {
        if (skill.id != m_hover) continue;
        if (m_described != skill.id) {
          m_described = skill.id;
          const char* text = nullptr;
          if (g_session.m_hotkeyScript) g_session.m_hotkeyScript->Call("GetSkillDescript", "ddd>s", g_session.m_job, skill.id, 0, &text);
          m_description = cui::RichText(text);
        }
        cui::Hover(skill.name, m_description);
        break;
      }
    }

    void Records(Handle h) {
      cui::Hash hash;
      if (m_tab == GUILD_TAB_BANISHED) {
        for (const auto& b : g_guildInfo.bannedMembers) { hash.Add(b.name); hash.Add(b.reason); }
      } else {
        for (const auto& r : g_guildInfo.guildList) { hash.Add(r.name); hash.Add(r.level); hash.Add(r.memberCount); hash.Add(r.maxMembers); hash.Add(r.ranking); }
      }
      if (hash.value == m_listHash) return;
      m_listHash = hash.value;
      m_records.clear();
      if (m_tab == GUILD_TAB_BANISHED) {
        for (const auto& b : g_guildInfo.bannedMembers) {
          std::string reason = b.reason;
          if (g_forbiddenWords.Contains(reason.c_str())) g_forbiddenWords.Mask(nullptr, &reason);
          m_records.push_back({0, 0, DisplayName(b.name), reason.empty() ? "No reason given" : ToUtf8(reason.c_str())});
        }
      } else {
        for (const auto& r : g_guildInfo.guildList) {
          m_records.push_back({0, 0, ToUtf8(r.name.c_str()), "Lv " + std::to_string(r.level) + " / " + std::to_string(r.memberCount) +
                               " of " + std::to_string(r.maxMembers) + " members / Rank " + std::to_string(r.ranking)});
        }
      }
      h.DirtyVariable("records");
    }

    void Message(Handle h, const std::string& message) { Set(h, "message", m_message, message); }

    // The client packets limit bytes, not Unicode code points. Reject unrepresentable names too:
    // silently converting one to '?' could send a management action to the wrong character.
    bool Encode(Handle h, const std::string& utf8, size_t limit, std::string& out) {
      out = cui::FromUtf8(utf8);
      if (out.size() > limit) Message(h, "Use at most " + std::to_string(limit) + " bytes in the game's character set.");
      else if (ToUtf8(out.c_str()) != utf8) Message(h, "Some characters cannot be sent in the game's character set.");
      else return true;
      return false;
    }

    void Cancel(Handle h) {
      Set(h, "dialog", m_dialog, std::string());
      Set(h, "answer", m_answer, std::string());
      if (!m_choices.empty()) { m_choices.clear(); h.DirtyVariable("choices"); }
      Message(h, {});
    }

    void Begin(Handle h, const std::string& op, int id, int kind) {
      Cancel(h);
      m_target = id;
      m_kind = kind;
      m_account = 0;
      m_targetName.clear();
      Set(h, "picked", m_picked, -1);
      const auto prompt = [&](const std::string& question, const std::string& detail, const std::string& accept, int limit = 0) {
        Set(h, "question", m_question, question);
        Set(h, "explanation", m_explanation, detail);
        Set(h, "accept", m_accept, accept);
        Set(h, "needsText", m_needsText, limit > 0);
        Set(h, "answerLimit", m_answerLimit, limit);
        Set(h, "dialog", m_dialog, op);
      };
      if (op == "invite" && g_guildInfo.canInvite) {
        prompt("Invite a member", "Character name", "Send invitation", 23);
      } else if (op == "leave" && !g_guildInfo.isMaster) {
        prompt("Leave " + m_info.name + "?", "Reason for leaving (optional)", "Leave guild", g_inlineCharset ? 36 : 39);
      } else if (op == "disband" && g_guildInfo.isMaster) {
        prompt("Disband " + m_info.name + "?", ToUtf8(LookupMessage(MSI_GUILD_STORAGE_WARNING)) + " Type the guild name to confirm.", "Disband guild", 39);
      } else if (op == "emblem" && g_guildInfo.isMaster && g_windowMgr.guildInfoManageWnd) {
        // RefreshEmblemFiles is inlined in the exe. Populate its list in the same order and let
        // UM_COMBOBOX_SELECTED do the game's size checks, resource loading and upload.
        auto& files = g_windowMgr.guildInfoManageWnd->emblemFiles;
        files.clear();
        const std::string directory = std::string(g_applicationDirectory) + "\\emblem\\";
        EnumerateFileNames(files, directory.c_str(), "*.bmp");
        EnumerateFileNames(files, directory.c_str(), "*.gif");
        int index = 0;
        for (const auto& file : files) m_choices.push_back({index++, 0, ToUtf8(file.c_str()), {}});
        h.DirtyVariable("choices");
        if (m_choices.empty()) return Message(h, "Place a 24 x 24 BMP or GIF in the client's emblem folder.");
        prompt("Choose a guild emblem", "24 x 24 BMP or GIF from the emblem folder", "Upload emblem");
      } else if (op == "end" && g_guildInfo.isMaster) {
        for (const auto& r : g_guildInfo.relatedGuilds) {
          if (r.guildId == id && r.relation == kind) {
            prompt(kind ? "End hostility?" : "End alliance?", ToUtf8(r.name.c_str()), "End relation");
            return;
          }
        }
      } else if (op == "travel") {
        for (const auto& c : m_castles) {
          if (c.id != id) continue;
          if (g_session.GetSiegeMode() == 1) return Message(h, ToUtf8(LookupMessage(MSI_GUILD_AGIT_MOVE_FAIL_MAP)));
          int zeny = 0, points = 0;
          auto* lua = g_session.m_hotkeyScript;
          if (!lua || !lua->Call("get_agit_costzeny", "db>d", id, 0, &zeny) || !lua->Call("get_agit_costzeny", "db>d", id, 1, &points))
            return Message(h, "Castle travel costs are unavailable.");
          prompt("Travel to " + c.name + "?", "Cost: " + std::to_string(zeny) + " Zeny / " + std::to_string(points) + " guild points", "Travel");
          return;
        }
      } else if (m_tab == GUILD_TAB_MEMBERS) {
        const auto* member = FindMember(id);
        if (!member || !Manageable(*member) || !Known(MemberName(*member))) return;
        m_account = member->accountId;
        m_targetName = MemberName(*member);
        const std::string name = DisplayName(m_targetName);
        if (op == "expel" && (g_guildInfo.isMaster || g_guildInfo.canExpel)) {
          prompt("Expel " + name + "?", "Reason for expulsion (optional)", "Expel member", g_inlineCharset ? 36 : 39);
        } else if (op == "transfer" && g_guildInfo.isMaster) {
          prompt("Transfer leadership to " + name + "?", "You will lose guild master privileges. Type the character name to confirm.", "Transfer leadership", 23);
        } else if (op == "assign" && g_guildInfo.isMaster) {
          const auto& pending = g_windowMgr.guildMemberManageWnd->membersByCharacterId;
          const auto change = pending.find(id);
          const int current = change == pending.end() ? member->positionId : change->second.positionId;
          for (const auto& [rank, title] : g_guildInfo.m_positions) {
            if (rank <= 0) continue;
            std::string label = title.empty() ? "Position " + std::to_string(rank) : ToUtf8(title.c_str());
            if (rank == current) label += " (current)";
            m_choices.push_back({rank, 0, std::move(label), title});
          }
          h.DirtyVariable("choices");
          if (m_choices.empty()) return Message(h, "No positions available. Refresh the guild member list.");
          prompt("Change position for " + name, "Choose a position, then apply your changes on the Members tab.", "Set position");
        }
      }
    }

    static bool OwnsCastle(int id) {
      const auto& ids = g_guildInfo.agitIds;
      return id > 0 && id <= 255 && std::find(ids.begin(), ids.end(), id) != ids.end();
    }

    void Submit(Handle h, CGameMode& game) {
      auto& g = g_guildInfo;
      std::string value;
      if (m_needsText && !Encode(h, m_answer, m_answerLimit, value)) return;
      if (m_dialog == "invite" && g.canInvite) {
        if (value.empty() || value.find_first_not_of(" \t") == std::string::npos) return Message(h, "Enter a character name.");
        if (value == g_session.DecodePlayerName() || value == g.masterName) return Message(h, "Already in your guild.");
        for (const auto& m : g.m_members) if (value == MemberName(m)) return Message(h, "Already in your guild.");
        game.SendMsg(MM_REQ_JOIN_GUILD2, reinterpret_cast<int>(value.c_str()), 0, 0, 0);
      } else if (m_dialog == "leave" && !g.isMaster &&
                 (g.masterCharacterId ? g.masterCharacterId != g_session.m_gid : g.masterName != g_session.DecodePlayerName())) {
        g_session.m_guildTargetCharacter = static_cast<float>(g_session.m_gid);
        game.SendMsg(MM_REQ_LEAVE_GUILD, reinterpret_cast<int>(value.c_str()), 0, 0, 0);
      } else if (m_dialog == "disband" && g.isMaster) {
        if (value.empty() || value != g.guildName) return Message(h, "The guild name does not match.");
        game.SendMsg(MM_REQ_DISORGANIZE_GUILD, reinterpret_cast<int>(value.c_str()), 0, 0, 0);
      } else if (m_dialog == "emblem" && g.isMaster && g_windowMgr.guildInfoManageWnd) {
        auto* w = g_windowMgr.guildInfoManageWnd;
        if (w->m_guildId != static_cast<unsigned>(m_guildId) || static_cast<size_t>(m_picked) >= m_choices.size() ||
            static_cast<size_t>(m_picked) >= w->emblemFiles.size() || ToUtf8(std::next(w->emblemFiles.begin(), m_picked)->c_str()) != m_choices[m_picked].name)
          return Message(h, "The emblem list changed. Choose the file again.");
        w->SendMsg(nullptr, UM_COMBOBOX_SELECTED, m_picked, 0, 0, 0);
      } else if (m_dialog == "end" && g.isMaster) {
        for (const auto& r : g.relatedGuilds) {
          if (r.guildId == m_target && r.relation == m_kind) {
            game.SendMsg(MM_REQ_DELETE_RELATED_GUILD, m_target, m_kind, 0, 0);
            return Cancel(h);
          }
        }
        return Message(h, "That guild relation no longer exists.");
      } else if (m_dialog == "travel" && OwnsCastle(m_target) && g_session.GetSiegeMode() != 1) {
        game.SendMsg(MM_REQ_MOVE_GUILD_AGIT, m_target, 0, 0, 0);
      } else if (m_account && m_tab == GUILD_TAB_MEMBERS) {
        const auto* member = FindMember(m_target);
        if (!member || member->accountId != m_account || !Manageable(*member) || MemberName(*member) != m_targetName)
          return Message(h, "The member changed. Cancel and select a member again.");
        auto* w = g_windowMgr.guildMemberManageWnd;
        auto& changes = w->membersByCharacterId;
        if (m_dialog == "expel" && (g.isMaster || g.canExpel)) {
          const GuildBanTarget target{m_guildId, m_account, m_target};
          game.SendMsg(MM_REQ_BAN_GUILD, reinterpret_cast<int>(&target), reinterpret_cast<int>(value.c_str()), 0, 0);
        } else if (m_dialog == "transfer" && g.isMaster) {
          if (value != m_targetName) return Message(h, "The character name does not match.");
          if (!changes.empty() || !g.pendingMemberPositions.empty()) return Message(h, "Finish pending position changes first.");
          g.pendingMemberPositions.emplace(m_target, GuildMemberManageEntry{m_account, m_target, 0});
          game.SendMsg(MM_REQ_CHANGE_MEMBERPOS, 0, 0, 0, 0);
        } else if (m_dialog == "assign" && g.isMaster && m_picked > 0) {
          const auto rank = g.m_positions.find(m_picked);
          const auto choice = std::find_if(m_choices.begin(), m_choices.end(), [this](const Row& row) { return row.id == m_picked; });
          if (rank == g.m_positions.end() || choice == m_choices.end() || choice->detail != rank->second)
            return Message(h, "The position list changed. Cancel and select a position again.");
          if (m_picked == member->positionId) changes.erase(m_target);
          else changes[m_target] = {m_account, m_target, m_picked};
        } else return Message(h, "This position or action is no longer available.");
      } else return Message(h, "This action is no longer available.");
      Cancel(h);
    }

    void Action(Handle h, CGameMode& game, const std::string& op, int id) {
      Message(h, {});
      if (m_tab == -1) {
        if (op == "tips") {
          if (m_tips.empty()) {
            if (!g_guildTip.m_bTryLoading) g_guildTip.Load();
            for (const auto& page : g_guildTip.m_tipList) {
              for (const auto& line : page) m_tips += cui::RichText(line.c_str()) + "<br/>";
            }
            if (m_tips.empty()) return Message(h, "No guild help text is installed.");
            h.DirtyVariable("tips");
          }
          Set(h, "showTips", m_showTips, !m_showTips);
        } else if (op == "create") {
          std::string name;
          if (!Encode(h, m_newName, 23, name)) return;
          // MM_REQ_MAKE_GUILD reads the first and last two bytes before checking length.
          if (name.size() < 2 || name.find_first_of(" \t\r\n") != name.npos || name.compare(0, 2, "\xA1\xA1") == 0 ||
              name.compare(name.size() - 2, 2, "\xA1\xA1") == 0 || name.find("<ITEML>") != name.npos || name.find("</ITEML>") != name.npos)
            return Message(h, "Use a guild name of at least two bytes without spaces or item links.");
          game.SendMsg(MM_REQ_MAKE_GUILD, reinterpret_cast<int>(name.c_str()), 0, 0, 0);
        }
      } else if (op == "refresh" && m_tab <= GUILD_TAB_BANISHED) {
        auto& g = g_guildInfo;
        int* flags[] = {&g.infoRequested, &g.membersRequested, &g.positionsRequested, &g.skillsRequested, &g.bansRequested};
        constexpr int menu[] = {GUILD_MENU_INFO, GUILD_MENU_MEMBERS, GUILD_MENU_POSITIONS, GUILD_MENU_SKILLS, GUILD_MENU_EXPULSIONS};
        *flags[m_tab] = 1;
        game.SendMsg(MM_REQ_GUILD_MENU, menu[m_tab], 0, 0, 0);
        if (m_tab == GUILD_TAB_INFO) {
          game.SendMsg(MM_REQ_GUILD_MENUINTERFACE, 0, 0, 0, 0);
          g.membersRequested = 1;
          game.SendMsg(MM_REQ_GUILD_MENU, GUILD_MENU_MEMBERS, 0, 0, 0);
        }
      } else if (op == "investment" && m_tab == GUILD_TAB_INFO && OwnsCastle(id)) {
        game.SendMsg(MM_REQ_AGIT_INVESTMENT, id, 0, 0, 0);
      } else if (m_tab == GUILD_TAB_MEMBERS) {
        auto* w = g_windowMgr.guildMemberManageWnd;
        if (op == "online") w->SendMsg(nullptr, UM_COMMAND, ID_CHECK, 0, 0, 0);
        else if (op == "discard") w->SendMsg(nullptr, UM_REFRESH, 0, 0, 0, 0);
        else if (op == "apply" && g_guildInfo.isMaster && !w->membersByCharacterId.empty()) {
          if (w->m_buttonTime || !g_guildInfo.pendingMemberPositions.empty()) return Message(h, "Wait for the previous changes.");
          for (const auto& [key, change] : w->membersByCharacterId) {
            const auto* m = FindMember(key);
            if (!m || m->accountId != change.accountId || m->characterId != change.characterId || !Manageable(*m) ||
                change.positionId <= 0 || !g_guildInfo.m_positions.count(change.positionId))
              return Message(h, "The member list changed. Discard these changes and select again.");
          }
          w->SendMsg(nullptr, UM_COMMAND, ID_OK, 0, 0, 0);
        } else if (const auto* m = FindMember(id); m && !Self(*m)) {
          const auto& name = MemberName(*m);
          if (op == "inspect") game.SendMsg(MM_REQ_OPEN_MEMBER_INFO, m->accountId, 0, 0, 0);
          else if (!Known(name)) return Message(h, "Waiting for the character name.");
          else if (op == "party" && CanParty(*m)) game.SendMsg(MM_REQ_JOIN_GROUP, reinterpret_cast<int>(name.c_str()), 0, 0, 0);
          else if (op == "mail") game.SendMsg(MM_OPEN_WRITE_RODEX, reinterpret_cast<int>(name.c_str()), 0, 0, 0);
          else if (op == "whisper" && m->online) {
            const char* relation = g_windowMgr.IsFriend(name.c_str()) ? LookupMessage(MSI_FRIEND) : "GuildMember";
            const auto file = g_session.ShortcutFilename(id);
            g_windowMgr.SendNotice(UIM_MAKE_WHISPER_WINDOW, reinterpret_cast<int>(name.c_str()), reinterpret_cast<int>(relation),
                                   reinterpret_cast<int>(file.c_str()), 0, 0);
          }
        }
      } else if (m_tab == GUILD_TAB_POSITIONS && g_guildInfo.isMaster) {
        if (op == "resetRanks") m_listHash = 0;
        else if (op == "saveRanks") SaveRanks(h);
      } else if (m_tab == GUILD_TAB_NOTICE && g_guildInfo.isMaster) {
        if (op == "resetNotice") ResetNotice(h);
        else if (op == "publish") {
          std::string subject, body;
          if (!Encode(h, m_subject, g_inlineCharset ? 56 : 59, subject) || !Encode(h, m_notice, g_inlineCharset ? 116 : 119, body)) return;
          if (g_forbiddenWords.Contains(subject.c_str()) || g_forbiddenWords.Contains(body.c_str())) return Message(h, ToUtf8(LookupMessage(MSI_BAD_SENTANGE)));
          game.SendMsg(MM_GUILD_NOTICE, m_guildId, reinterpret_cast<int>(subject.c_str()), reinterpret_cast<int>(body.c_str()), 0);
          Message(h, "Notice submitted.");
        }
      }
    }

    void ResetNotice(Handle h) {
      Set(h, "subject", m_subject, m_info.subject);
      Set(h, "notice", m_notice, m_info.notice);
    }

    void SaveRanks(Handle h) {
      auto* w = g_windowMgr.guildPositionManageWnd;
      if (w->m_buttonTime || !w->m_positionMap.empty() || !g_guildInfo.pendingPositionChanges.empty())
        return Message(h, "Wait for the previous changes.");
      std::map<int, GuildPositionEntry> changes;
      auto p = g_guildInfo.positions.begin();
      for (const Rank& r : m_ranks) {
        if (p == g_guildInfo.positions.end() || p->positionId != r.id || p->id != r.grade)
          return Message(h, "The position list changed. Reset and try again.");
        int tax = 0;
        const auto end = r.tax.data() + r.tax.size();
        const auto parsed = std::from_chars(r.tax.data(), end, tax);
        if (parsed.ec != std::errc{} || parsed.ptr != end || tax < 0 || tax > 50)
          return Message(h, "Grade " + std::to_string(r.grade) + ": use a whole number from 0 to 50 for EXP tax.");
        if (r.name != ToUtf8(RankName(p->positionId, p->name).c_str()) || tax != p->tax || r.invite != bool(p->canInvite) ||
            r.expel != bool(p->canExpel) || r.storage != bool(p->canStorage)) {
          std::string name;
          if (!Encode(h, r.name, 23, name)) return;
          if (name.empty()) return Message(h, "Enter a position name for grade " + std::to_string(r.grade) + ".");
          auto& changed = changes[r.id];
          changed.id = r.grade;
          changed.positionId = r.id;
          changed.name = std::move(name);
          changed.tax = tax;
          changed.canInvite = r.invite;
          changed.canExpel = r.expel;
          changed.canStorage = r.storage;
        }
        ++p;
      }
      if (changes.empty()) return Message(h, "No position changes.");
      // Commit only after every edited row is valid. The native OK path serializes the whole batch.
      w->m_positionMap.swap(changes);
      w->SendMsg(nullptr, UM_COMMAND, ID_OK, 0, 0, 0);
      Message(h, "Position changes submitted.");
    }

    static void Skill(CGameMode& game, int id, const std::string& op) {
      for (const auto& s : g_session.m_additionalSkills) {
        if (s.id != id || !s.available || id < GD_APPROVAL || id >= GD_LAST) continue;
        if (op == "info") {
          if (UIWindow* w = g_windowMgr.EnsureWindow(WID_SKILLDESCRIBEWND)) w->SendMsg(nullptr, UM_SKILLDESCRIBE, id, 0, 0, 0);
        } else if (op == "raise") {
          if (g_guildInfo.isMaster && s.upgradable && g_session.m_guildSkillPoint > 0 && !game.isReqUpgradeSkillLevel)
            game.SendMsg(MM_UPGRADE_SKILLLEVEL, id, 0, 0, 0);
        } else if (s.level > 0 && s.type != SKILLTYPE_PASSIVE && static_cast<size_t>(id - GD_APPROVAL) < g_session.extendedSkillLevels.size()) {
          int level = g_session.UseLevel(id);
          if (level < 1 || level > s.level) level = s.level;
          if (op == "press") game.BeginDragSkill(DRAG_SKILL, id, s.name, level, -1);
          else if (op == "use" && g_guildInfo.isMaster && !game.IsMenuWindowOpen())
            game.SendMsg(MM_USING_SKILL, reinterpret_cast<int>(&s), level, 0, 0);
        }
        return;
      }
    }

    bool m_reset = true, m_allowed = false, m_master = false, m_canInvite = false;
    bool m_allowMembers = false, m_allowRanks = false, m_allowBans = false, m_allowNotice = false;
    int m_tab = -1, m_guildId = 0, m_emblemVersion = -1;
    unsigned m_owner = 0;
    std::uint64_t m_infoHash = 0, m_listHash = 0, m_selectionHash = 0;
    Overview m_info;
    std::string m_emblem, m_emblemFile, m_subject, m_notice, m_newName, m_tips;
    bool m_showTips = false;
    std::vector<Row> m_relations, m_castles, m_records, m_choices;
    std::vector<Person> m_members;
    Selection m_person;
    int m_selected = 0, m_sort = GUILD_MEMBER_COLUMN_POSITION, m_pending = 0;
    std::string m_arrow = " \xE2\x86\x91";
    bool m_descending = false, m_onlineFirst = false;
    std::vector<Rank> m_ranks;
    std::vector<Ability> m_skills;
    int m_points = 0, m_hover = 0, m_described = 0;
    std::string m_description;
    std::string m_dialog, m_question, m_explanation, m_accept, m_answer, m_message, m_targetName;
    int m_target = 0, m_kind = 0, m_account = 0, m_picked = -1, m_answerLimit = 0;
    bool m_needsText = false;
  };
}

std::unique_ptr<cui::Window> cui::MakeGuild() {
  return std::make_unique<GuildWindow>();
}

std::string cui::GuildSheet() {
  return R"RCSS(
.cui-guild { width: 588dp; }
.cui-guild .cui-tab { padding: 0 11dp; }
.cui-guild .cui-button { margin: 0; white-space: nowrap; }
.cui-guild .cui-button.primary, .cui-guild .guild-choice.selected, .cui-guild .guild-member.selected { background-color: #ACCENT66; }
.cui-guild .cui-button.primary:hover { background-color: #ACCENT; }
.cui-guild .cui-button.danger:hover { background-color: #bd444466; }
.cui-guild .guild-line, .cui-guild .guild-actions { display: flex; align-items: center; gap: 5dp; min-height: 32dp; }
.cui-guild .guild-actions { flex-wrap: wrap; margin-top: 5dp; }
.cui-guild .guild-grow { flex: 1 1 0dp; min-width: 0dp; }
.cui-guild .guild-clip { white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }
.cui-guild .guild-wrap { white-space: pre-wrap; word-break: break-word; line-height: 18dp; }
.cui-guild .guild-label { color: #MUTED; font-size: 12dp; margin: 8dp 0 4dp; }
.cui-guild .guild-footer { border-top: 1dp #BORDER; margin-top: 6dp; padding-top: 6dp; }
.cui-guild .guild-stats { background-color: #TITLE; margin: 7dp 0; padding: 5dp 10dp; border-radius: 5dp; }
.cui-guild .guild-exp .cui-gauge-fill { background-color: #ACCENT; }
.cui-guild .guild-overview { height: 194dp; }
/* Members: one toolbar row, then a table whose header and rows share the same column boxes. The roster always shows
   its scrollbar (12dp + 2dp margin, Theme.cpp) and the header reserves the same width, so the columns line up. */
.cui-guild .guild-toolbar { flex-wrap: nowrap; }
.cui-guild .guild-toolbar .cc-check { flex: 0 0 auto; margin: 0; }
.cui-guild .guild-toolbar .cc-check-text { flex: 0 0 auto; white-space: nowrap; }
.cui-guild .guild-cols { display: flex; flex-wrap: nowrap; align-items: center; }
.cui-guild .guild-cols span { display: block; box-sizing: border-box; min-width: 0dp; padding: 0 5dp;
    white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }
.cui-guild .guild-c-head { display: block; flex: 0 0 28dp; width: 28dp; height: 28dp; margin: 0 4dp; padding: 0; }
.cui-guild .guild-c-name { flex: 1.4 1 0dp; }
.cui-guild .guild-c-role, .cui-guild .guild-c-job { flex: 1 1 0dp; }
.cui-guild .guild-c-lv { flex: 0 0 38dp; text-align: right; }
.cui-guild .guild-c-share { flex: 0 0 52dp; text-align: right; }
.cui-guild .guild-c-exp { flex: 0 0 84dp; text-align: right; }
.cui-guild .guild-header { height: 28dp; padding-right: 14dp; font-size: 12dp; color: #MUTED; border-bottom: 1dp #BORDER; }
.cui-guild .guild-header span { cursor: pointer; line-height: 28dp; }
.cui-guild .guild-header .guild-c-head { height: 0dp; cursor: default; }
.cui-guild .guild-header span:hover, .cui-guild .guild-member:hover, .cui-guild .guild-skill:hover,
.cui-guild .guild-rank:hover, .cui-guild .guild-choice:hover { background-color: #HOVER; }
.cui-guild .guild-header .guild-c-head:hover { background-color: transparent; }
.cui-guild .guild-roster { height: 232dp; overflow-y: scroll; }
.cui-guild .guild-member { height: 36dp; border-bottom: 1dp #BORDER; cursor: pointer; font-size: 12dp; }
.cui-guild .guild-member guild-head { background-color: #TRACK; border-radius: 4dp; }
.cui-guild .guild-member.offline { color: #MUTED; }
.cui-guild .changed { color: #ACCENT; font-weight: bold; }
.cui-guild .guild-person { flex: 1.4 1 0dp; min-width: 0dp; padding-left: 4dp; }
.cui-guild .guild-grade, .cui-guild .guild-tax { width: 48dp; text-align: center; }
.cui-guild .guild-right { width: 60dp; text-align: center; line-height: 28dp; border-radius: 4dp; }
.cui-guild .guild-label.guild-line { padding-right: 8dp; }
.cui-guild .guild-right.editable { cursor: pointer; background-color: #HOVER; }
.cui-guild .guild-right.enabled { background-color: #ACCENT66; }
.cui-guild .guild-right.editable:hover { background-color: #ACCENT; }
.cui-guild .guild-skill, .cui-guild .guild-record { min-height: 42dp; padding: 2dp 4dp; border-bottom: 1dp #BORDER; }
.cui-guild .guild-skill .guild-line { cursor: pointer; }
.cui-guild .guild-prompt { padding: 10dp 4dp; }
.cui-guild .guild-picker { height: 200dp; }
.cui-guild .guild-choice { line-height: 30dp; padding: 0 8dp; cursor: pointer; border-radius: 4dp; }
.cui-guild .guild-message { background-color: #TITLE; padding: 6dp; margin-top: 5dp; border-left: 3dp #ACCENT; }
.cui-guild input, .cui-guild textarea { display: inline-block; box-sizing: border-box; height: 28dp; padding: 4dp 6dp;
    border: 1dp #BORDER; background-color: #TRACK; color: #TEXT; caret-color: #TEXT; border-radius: 4dp; line-height: 18dp; }
.cui-guild .guild-wide { width: 100%; }
.cui-guild textarea { height: 128dp; }
.cui-guild input:focus, .cui-guild textarea:focus { border-color: #ACCENT; }
)RCSS";
}
