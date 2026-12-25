// SmoothSprites. CRenderObject::DrawSprite (hooked) draws monsters, NPCs, items and other single-sprite actors: it
// reads the action's frame for render.curMotion, which CRenderObject::ProcessMotion sets from the time since the
// motion started (elapsed / 24 ms / speed, truncated); a walking actor's is set by CGameActor::ProcessMotionWithDist
// from the distance it has covered. The detour computes the same position with its fraction, and
// while the fraction is past a step it shows an in-between: for the length of the original call the sprite's image
// table entry and the frame's cell are replaced by a generated image and its position, then put back, so nothing else
// in the game ever sees them. The game draws the in-between like any frame (its own atlas caches the texture).
// CNpc::Render passes IsMonsterClass(job) as `seasonal`, so every monster's call has it set; it only matters (the
// sprite is swapped for a seasonal one) when g_session.guildLeader is 1, and only then is the call left alone.
//
// Only what can be followed exactly is interpolated; everything else keeps the game's animation:
// - game actors (monsters, NPCs, players), whose frame CRenderObject::ProcessMotion chooses; not effects such as
//   emote bubbles, which choose their own;
// - looping motions and one-shot motions, not scripted sequences, frozen or finished motions;
// - frames made of one palette image, unscaled and unrotated, whose next frame is another such image;
// - pairs of images that move into each other (SpriteMorph refuses the rest).
//
// Players (CPc::DrawLayers -> SpriteLayerRenderer::Render -> DrawLayer per body, head and equipment layer) use the
// same images: SpriteLayerRenderer::Render (hooked) chooses one step for the whole character, and DrawLayer (hooked)
// shows each layer's in-between at that step. Layers are tied by per-frame anchors (ResolveCell: the head and
// headgear are offset by the body frame's anchor minus their own); when the body has an in-between, the anchors of the
// drawn frames are moved the same share of the way to the next frame's, so body, head and gear stay together. A layer
// with no in-between of its own (a plain head keeps one image through an attack) has its cells moved the same share,
// or it would slide off the body. A layer whose frame is not the body's (synced headgear with more frames, replaced
// stances) keeps the game's frame. Whether the body has an in-between is asked once per character, not per layer.
// In-betweens are kept per sprite and action until either is unloaded (CSprRes::Unload, CActRes::Unload, hooked): a
// new resource at a freed address never shows an old one's images.
// The game's sprite atlas caches a texture per image address (SpriteAtlas::Find, an entry kept until its page goes
// g_resourceReuseDelay without use). A released in-between's memory must not hold a new in-between while the atlas
// can still find the old address, or the new one is drawn with the old texture: another frame, so the animation jumps.
// The atlas has no per-image removal a plugin can call, so released pairs wait (Retire) until the atlas has expired
// every entry that could point at them, and only then are freed.
#include "SpriteInterpolation.h"

#include "GraphicsCoreApi.h"
#include "OptimizeSwitchApi.h"
#include "SpriteMorph.h"

#include "RoPlugin.h"

#include "Client/Session/Session.h"
#include "Contents/Actors/ActorEnums.h"
#include "Contents/Actors/GameActor.h"
#include "Contents/Actors/GrannyGameActor.h"
#include "Contents/Actors/Pc.h"
#include "Contents/Actors/RenderObject.h"
#include "Contents/Sprites/SpriteLayerDrawing.h"
#include "Contents/Sprites/SpriteLayerOrder.h"
#include "Render/Renderer.h"
#include "Resource/ResourceMgr.h"
#include "Resource/Sprites/ActionResource.h"
#include "Resource/Sprites/SpriteResource.h"

#include <windows.h>
#include <timeapi.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace enhanced {
  namespace {
    constexpr int kBuildsPerFrame = 4;  // new pairs prepared per rendered frame: a crowd fills in over a few frames

    struct Step {
      SpriteRleImage image;             // what the game draws; runs point into `runs`
      std::vector<std::uint8_t> runs;
      int x, y;                         // the frame cell's position for this image
    };

    // The in-betweens of one pair of frames; `valid` false: the pair keeps the game's animation.
    struct Pair {
      bool valid = false;
      Step steps[kMorphSteps];
    };

    struct Key {
      const CSprRes* sprite;
      const CActRes* action;
      std::uint32_t frames;  // animation << 16 | frame; the next frame follows from the motion type
      int cell;              // the frame's cell that is interpolated
      bool looping;
      bool operator==(const Key& other) const {
        return sprite == other.sprite && action == other.action && frames == other.frames && cell == other.cell && looping == other.looping;
      }
    };
    struct KeyHash {
      std::size_t operator()(const Key& key) const {
        return std::hash<const void*>()(key.sprite) * 31u ^ std::hash<const void*>()(key.action) * 17u ^ key.frames * 2u ^
               static_cast<std::size_t>(key.cell) * 7u ^ (key.looping ? 1u : 0u);
      }
    };

    std::unordered_map<Key, std::unique_ptr<Pair>, KeyHash> g_pairs;

    // Released pairs, with the time they were last drawable: freed once the atlas has had time to expire them.
    struct Retired {
      std::unique_ptr<Pair> pair;
      DWORD since;
    };
    std::vector<Retired> g_retired;

    // Frees retired pairs the atlas can no longer find: a page whose image went unused for g_resourceReuseDelay is
    // expired by the next SpriteAtlas::ClearExpired, so twice that is safely past it.
    void FreeRetired() {
      const DWORD now = timeGetTime();
      std::erase_if(g_retired, [now](const Retired& retired) { return now - retired.since > 2 * g_resourceReuseDelay; });
    }

    // Releases the pairs `doomed` selects: no longer shown, but kept in memory until FreeRetired.
    template <class Doomed>
    void Retire(Doomed doomed) {
      const DWORD now = timeGetTime();
      for (auto it = g_pairs.begin(); it != g_pairs.end();) {
        if (!doomed(it->first)) { ++it; continue; }
        if (it->second->valid) g_retired.push_back({std::move(it->second), now});
        it = g_pairs.erase(it);
      }
    }

    unsigned g_frame;
    int g_builtThisFrame;

    void (CRenderObject::*g_drawSprite)(int, bool, float);
    void (CSprRes::*g_unload)();
    void (CActRes::*g_unloadAction)();
    void (SpriteLayerRenderer::*g_renderLayers)(const float*, int, char);
    void (SpriteLayerRenderer::*g_drawLayer)(int, int, const ActionFrame*, SpriteLayerResources, int, int, bool);

    // The player being drawn by SpriteLayerRenderer::Render and the step all its layers show (-1: none).
    const CPc* g_layerPc;
    int g_layerNext = -1;
    int g_layerStep = -1;
    // Whether the body of g_layerPc has an in-between at this step: -1 not asked yet (layerViews is filled inside the
    // original Render), else 0/1. Asked once per character instead of once per layer.
    int g_layerBody = -1;

    // A cell this can interpolate from or to: an unscaled, unrotated palette image.
    const SpriteFrameCell* PlainCell(const CSprRes& sprite, const ActionFrame& frame, unsigned index) {
      if (index >= frame.cells.size() || static_cast<int>(index) >= frame.cellCount) return nullptr;
      const SpriteFrameCell& cell = frame.cells[index];
      if (cell.imageType != 0 || cell.image < 0 || static_cast<std::size_t>(cell.image) >= sprite.images[0].size()) return nullptr;
      if (cell.scaleX != 1.0f || cell.scaleY != 1.0f || cell.rotation != 0) return nullptr;
      const SpriteRleImage* image = sprite.images[0][cell.image];
      return image && image->runs && !image->surface && image->width > 0 && image->height > 0 && !image->doubleWidth && !image->doubleHeight ? &cell : nullptr;
    }

    // The game's sprite colours as SpriteMorph compares them: palette entries are A1R5G5B5 (ConvertSpritePalette),
    // with 1057 for the transparent magenta.
    void Colours(const std::uint32_t* palette, std::uint32_t* argb) {
      for (int i = 0; i < 256; ++i) {
        const std::uint32_t c = palette[i];
        argb[i] = i == 0 || c == 1057 ? 0u : 0xFF000000u | (((c >> 10) & 31u) << 19) | (((c >> 5) & 31u) << 11) | ((c & 31u) << 3);
      }
    }

    std::unique_ptr<Pair> Build(const CSprRes& sprite, const SpriteFrameCell& from, const SpriteFrameCell& to) {
      auto pair = std::make_unique<Pair>();
      const SpriteRleImage& a = *sprite.images[0][from.image];
      const SpriteRleImage& b = *sprite.images[0][to.image];
      // A mirrored cell is drawn flipped around its position: both frames must be drawn the same way.
      if (&a == &b || (from.mirrored & 1) != (to.mirrored & 1) || from.color != to.color) return pair;
      std::vector<std::uint8_t> pixelsA(static_cast<std::size_t>(a.width) * a.height), pixelsB(static_cast<std::size_t>(b.width) * b.height);
      DecodeSpriteRuns(a.runs, a.width, a.height, pixelsA.data());
      DecodeSpriteRuns(b.runs, b.width, b.height, pixelsB.data());
      std::uint32_t colours[256];
      Colours(sprite.palette, colours);
      // Cells are placed by their top-left corner (CRenderObject::PrepareSprite; CActRes::ReCalcClipXY made x and y
      // that corner). A mirrored cell's image runs leftwards from x + width, so its corner moves the other way.
      const bool mirrored = (from.mirrored & 1) != 0;
      const int dx = mirrored ? (from.x + a.width) - (to.x + b.width) : to.x - from.x;
      MorphInput input{a.width, a.height, pixelsA.data(), b.width, b.height, pixelsB.data(), dx, to.y - from.y, colours};
      MorphResult result;
      if (!BuildMorph(input, result)) return pair;
      for (int i = 0; i < kMorphSteps; ++i) {
        Step& step = pair->steps[i];
        step.runs = EncodeSpriteRuns(result.steps[i].data(), result.width * result.height);
        step.image.width = static_cast<std::int16_t>(result.width);
        step.image.height = static_cast<std::int16_t>(result.height);
        step.image.runs = step.runs.data();
        step.x = mirrored ? from.x + a.width - result.x - result.width : from.x + result.x;
        step.y = from.y + result.y;
      }
      pair->valid = true;
      return pair;
    }

    // The pair for `cell` of frame `current` of `animation` and the same cell of frame `next`: cached, or built
    // within this frame's budget; null when there is none (yet) and the game's frame is shown.
    const Pair* FindPair(CSprRes& sprite, const CActRes& action, unsigned animation, unsigned current, int next, unsigned cellIndex, bool looping) {
      if (animation >= 0x10000u || current >= 0x10000u) return nullptr;
      const std::vector<ActionFrame>& frames = action.Animation(animation).frames;
      const SpriteFrameCell* from = current < frames.size() ? PlainCell(sprite, frames[current], cellIndex) : nullptr;
      const SpriteFrameCell* to = from && static_cast<unsigned>(next) < frames.size() ? PlainCell(sprite, frames[next], cellIndex) : nullptr;
      if (!to) return nullptr;
      const Key key{&sprite, &action, animation << 16 | current, static_cast<int>(cellIndex), looping};
      auto found = g_pairs.find(key);
      if (found == g_pairs.end()) {
        if (g_frame != g_renderer->frame) {
          g_frame = g_renderer->frame;
          g_builtThisFrame = 0;
        }
        if (g_builtThisFrame >= kBuildsPerFrame) return nullptr;
        if (g_builtThisFrame == 0) FreeRetired();
        ++g_builtThisFrame;
        found = g_pairs.emplace(key, Build(sprite, *from, *to)).first;
      }
      return found->second->valid ? found->second.get() : nullptr;
    }

    // For the length of one call: the cell shows step `step` of `pair`. The image is put in the sprite's own table so
    // the game's atlas (keyed by image and palette) caches its texture like any other frame's.
    class ShowStep {
    public:
      ShowStep(CSprRes& sprite, const SpriteFrameCell& cell, const Step& step)
          : cell_(const_cast<SpriteFrameCell&>(cell)), slot_(sprite.images[0][cell.image]), savedCell_(cell), savedImage_(slot_) {
        slot_ = const_cast<SpriteRleImage*>(&step.image);
        cell_.x = step.x;
        cell_.y = step.y;
      }
      ~ShowStep() {
        cell_ = savedCell_;
        slot_ = savedImage_;
      }
      ShowStep(const ShowStep&) = delete;
      ShowStep& operator=(const ShowStep&) = delete;

    private:
      SpriteFrameCell& cell_;
      SpriteRleImage*& slot_;
      const SpriteFrameCell savedCell_;
      SpriteRleImage* const savedImage_;
    };

    // Whether objects of `object`'s class are 2D game actors (see NextFrame). A class's answer never changes, and
    // objects of one class share its virtual table: the two dynamic_casts run once per class instead of per sprite.
    bool SpriteActor(const CRenderObject& object) {
      static std::unordered_map<const void*, bool> s_kinds;
      // A crowd is drawn class after class: the last answer is kept in front of the table.
      static const void* s_lastVtable;
      static bool s_lastActor;
      const void* vtable = *reinterpret_cast<const void* const*>(&object);
      const bool optimized = OptimizeSwitch_Enabled();
      if (optimized && vtable == s_lastVtable) return s_lastActor;
      const auto found = s_kinds.find(vtable);
      if (found != s_kinds.end()) {
        s_lastVtable = vtable, s_lastActor = found->second;
        return found->second;
      }
      const bool actor = dynamic_cast<const CGameActor*>(&object) && !dynamic_cast<const C3dGrannyGameActor*>(&object) &&
                         !dynamic_cast<const CGrannyPc*>(&object);
      s_kinds.emplace(vtable, actor);
      s_lastVtable = vtable, s_lastActor = actor;
      return actor;
    }

    // Where `object`'s motion is between its current frame and the next: the next frame's index (or -1) and how far,
    // 0..1. The same clock and arithmetic as CRenderObject::ProcessMotion, which chose render.curMotion.
    int NextFrame(const CRenderObject& object, const CActRes& action, float& fraction) {
      // Only game actors (monsters, NPCs, players) take their frame from CRenderObject::ProcessMotion or
      // CGameActor::ProcessMotionWithDist. Effects choose theirs in their own OnProcess: an emote bubble
      // (CMsgEffect::OnProcess, MET_EMOTION) plays its frames once with the same clock, so it would match it while its
      // frames are unrelated drawings and its last frame is not followed by the first. The 3D actors override
      // ProcessMotion.
      if (!SpriteActor(object)) return -1;
      const auto* actor = static_cast<const CGameActor*>(&object);
      const RenderObjectState& r = object.render;
      if (r.animationSequenceActive != 0 || r.timedSequenceActive != 0 || r.frameSequenceActive != 0) return -1;
      if (r.isMotionFinished || r.isMotionFreezed || !(r.speed > 0.0f)) return -1;
      if (r.motionType != MT_LOOP && r.motionType != MT_ONETIME) return -1;
      const int count = action.FrameCount(r.previousAnimation);
      if (count < 2) return -1;
      // A walking actor's frame comes from the distance it has covered (CGameActor::ProcessMotionWithDist), not
      // the clock: checked first, as the clock's frame can match it by chance and would give a wrong fraction.
      float position = -1.0f;
      int whole = -1;
      const bool walking = r.motionType == MT_LOOP && r.state == ST_MOVE && actor->isNeverAnimation == 0;
      if (walking) {
        position = actor->dist * 0.37f * 4.0f / r.speed;
        whole = static_cast<int>(position);
      }
      if (!(position >= 0.0f) || whole % count != r.curMotion) {
        position = static_cast<float>(static_cast<double>(timeGetTime() - r.motionStartTime) / 24.0) / r.speed;
        whole = static_cast<int>(position);
        if (!(position >= 0.0f)) return -1;
        if (whole % count != r.curMotion) {
          // The clock passed into the next frame after ProcessMotion chose this one: stay on the last in-between.
          // Showing the frame itself would step the animation back for one image.
          if (walking || whole == 0 || (whole - 1) % count != r.curMotion) return -1;  // set some other way
          position = std::nextafter(static_cast<float>(whole), 0.0f);
          --whole;
        }
      }
      fraction = position - static_cast<float>(whole);
      if (r.curMotion + 1 < count) return r.curMotion + 1;
      return r.motionType == MT_LOOP ? 0 : -1;
    }

    // The step shown for a fraction: -1 the frame itself, else an in-between.
    int StepFor(int next, float fraction) {
      return next < 0 ? -1 : static_cast<int>(fraction * (kMorphSteps + 1)) - 1;
    }

    struct RenderObjectHook : CRenderObject {
      void DrawSpriteDetour(int argument, bool seasonal, float offset) {
        CSprRes* sprite = this->render.sprite;
        CActRes* action = this->render.action;
        float fraction = 0.0f;
        // `seasonal` is true for every monster (CNpc::Render passes IsMonsterClass): it only swaps the sprite for a
        // guild leader's seasonal costume, the one case where render.sprite/action are not what gets drawn.
        const bool swapped = seasonal && g_session.guildLeader == 1;
        const int next = g_smoothSprites && GraphicsCore_InWorldRender() && !swapped && sprite && action
                           ? NextFrame(*this, *action, fraction) : -1;
        const int step = StepFor(next, fraction);
        if (step < 0) {
          (this->*g_drawSprite)(argument, seasonal, offset);
          return;
        }
        const unsigned animation = static_cast<unsigned>(this->render.previousAnimation);
        const unsigned current = static_cast<unsigned>(this->render.curMotion);
        // DrawSprite draws every cell of the frame: only single-cell frames can be replaced as a whole.
        const std::vector<ActionFrame>& frames = action->Animation(animation).frames;
        const Pair* pair = current < frames.size() && frames[current].cellCount == 1
                             ? FindPair(*sprite, *action, animation, current, next, 0, this->render.motionType == MT_LOOP)
                             : nullptr;
        if (!pair) {
          (this->*g_drawSprite)(argument, seasonal, offset);
          return;
        }
        const ShowStep shown(*sprite, frames[current].cells[0], pair->steps[step]);
        (this->*g_drawSprite)(argument, seasonal, offset);
      }
    };

    // Moves anchor 0 of up to a few frames `share` of the way to the next frame's for one call, then puts them back.
    class MoveAnchors {
    public:
      void Add(const CActRes* action, unsigned animation, unsigned current, unsigned next, float share) {
        if (!action || count_ == kMax || animation >= action->animations.size()) return;
        const std::vector<ActionFrame>& frames = action->Animation(animation).frames;
        if (current >= frames.size() || next >= frames.size()) return;
        ActionFrame& from = const_cast<ActionFrame&>(frames[current]);
        const ActionFrame& to = frames[next];
        if (from.anchorCount <= 0 || to.anchorCount <= 0 || from.anchors.empty() || to.anchors.empty()) return;
        if (from.anchors[0].attachmentId != to.anchors[0].attachmentId) return;
        ActionAnchor& anchor = from.anchors[0];
        for (int i = 0; i < count_; ++i) {
          if (saved_[i].anchor == &anchor) return;
        }
        saved_[count_++] = {&anchor, anchor};
        anchor.x = static_cast<std::int32_t>(std::lround(anchor.x + (to.anchors[0].x - anchor.x) * share));
        anchor.y = static_cast<std::int32_t>(std::lround(anchor.y + (to.anchors[0].y - anchor.y) * share));
      }
      ~MoveAnchors() {
        while (count_ > 0) {
          --count_;
          *saved_[count_].anchor = saved_[count_].value;
        }
      }

    private:
      static constexpr int kMax = 3;
      struct Saved {
        ActionAnchor* anchor;
        ActionAnchor value;
      };
      Saved saved_[kMax];
      int count_ = 0;
    };

    // Moves the cells of one frame `share` of the way to the same cells of the next frame for one call, then puts
    // them back. Only cells showing the same image in both frames move: an image that changes keeps its place.
    class MoveCells {
    public:
      MoveCells(const CActRes& action, unsigned animation, unsigned current, unsigned next, float share) {
        if (animation >= action.animations.size()) return;
        const std::vector<ActionFrame>& frames = action.Animation(animation).frames;
        if (current >= frames.size() || next >= frames.size()) return;
        ActionFrame& from = const_cast<ActionFrame&>(frames[current]);
        const ActionFrame& to = frames[next];
        const std::size_t count = std::min({from.cells.size(), to.cells.size(), static_cast<std::size_t>(kMax)});
        for (std::size_t i = 0; i < count; ++i) {
          SpriteFrameCell& cell = from.cells[i];
          const SpriteFrameCell& target = to.cells[i];
          if (cell.image != target.image || cell.imageType != target.imageType || (cell.mirrored & 1) != (target.mirrored & 1)) continue;
          saved_[count_++] = {&cell, cell.x, cell.y};
          cell.x = static_cast<std::int32_t>(std::lround(cell.x + (target.x - cell.x) * share));
          cell.y = static_cast<std::int32_t>(std::lround(cell.y + (target.y - cell.y) * share));
        }
      }
      ~MoveCells() {
        while (count_ > 0) {
          --count_;
          saved_[count_].cell->x = saved_[count_].x;
          saved_[count_].cell->y = saved_[count_].y;
        }
      }
      MoveCells(const MoveCells&) = delete;
      MoveCells& operator=(const MoveCells&) = delete;

    private:
      static constexpr std::size_t kMax = 4;
      struct Saved {
        SpriteFrameCell* cell;
        std::int32_t x, y;
      };
      Saved saved_[kMax];
      std::size_t count_ = 0;
    };

    struct LayerHook : SpriteLayerRenderer {
      // One step for the whole character, chosen from the motion that set render.curMotion (render.action's count).
      void RenderDetour(const float* matrix, int blendMode, char blendVariant) {
        const CPc* pc = this->pc;
        float fraction = 0.0f;
        const int next = g_smoothSprites && GraphicsCore_InWorldRender() && pc && pc->render.action
                           ? NextFrame(*pc, *pc->render.action, fraction) : -1;
        const int step = StepFor(next, fraction);
        if (step < 0) {
          (this->*g_renderLayers)(matrix, blendMode, blendVariant);
          return;
        }
        g_layerPc = pc;
        g_layerNext = next;
        g_layerStep = step;
        g_layerBody = -1;
        (this->*g_renderLayers)(matrix, blendMode, blendVariant);
        g_layerPc = nullptr;
        g_layerNext = -1;
        g_layerStep = -1;
        g_layerBody = -1;
      }

      void DrawLayerDetour(int index, int layer, const ActionFrame* frame, SpriteLayerResources resources, int animation, int frameIndex, bool replaced) {
        CPc* pc = this->pc;
        CSprRes* sprite = resources.sprite;
        const CActRes* action = resources.action;
        if (g_layerStep < 0 || pc != g_layerPc || replaced || !frame || !sprite || !action) {
          (this->*g_drawLayer)(index, layer, frame, resources, animation, frameIndex, replaced);
          return;
        }
        // Only the layer's own frame for render.curMotion (not a synced or substituted one) has a known next frame,
        // and only when the layer has as many frames as the motion that is followed.
        const unsigned anim = static_cast<unsigned>(pc->render.previousAnimation);
        const unsigned current = static_cast<unsigned>(pc->render.curMotion);
        const unsigned next = static_cast<unsigned>(g_layerNext);
        if (anim >= action->animations.size() || action->FrameCount(anim) != pc->render.action->FrameCount(anim) ||
            &action->Frame(anim, current) != frame) {
          (this->*g_drawLayer)(index, layer, frame, resources, animation, frameIndex, replaced);
          return;
        }
        // Every layer is placed from the body frame's anchor, so the anchors move only when the body itself gets an
        // in-between: if it keeps its frame (too big a pose change), every layer keeps its own frame's anchors too,
        // or the head is placed half way to the next frame on a body that did not move.
        if (g_layerBody < 0) {
          const auto body = this->layers.find(SPRITE_LAYER_BODY);
          const auto view = this->layerViews.find(SPRITE_LAYER_BODY);
          const unsigned bodyCell = view != this->layerViews.end() && g_session.IsSpecialMonsterJob(view->second) ? 1u : 0u;
          g_layerBody = body != this->layers.end() && body->second.sprite && body->second.action &&
                        FindPair(*body->second.sprite, *body->second.action, anim, current, g_layerNext, bodyCell, pc->render.motionType == MT_LOOP);
        }
        if (g_layerBody == 0) {
          (this->*g_drawLayer)(index, layer, frame, resources, animation, frameIndex, replaced);
          return;
        }
        const float share = static_cast<float>(g_layerStep + 1) / (kMorphSteps + 1);
        // ResolveCell offsets a layer by the body frame's anchor (GetEquipAction(0) for the head, (1) for the rest)
        // minus the layer's own: all three move the same share so the offset is the in-between one.
        MoveAnchors anchors;
        anchors.Add(action, anim, current, next, share);
        anchors.Add(static_cast<const CActRes*>(pc->GetEquipAction(0)), anim, current, next, share);
        anchors.Add(static_cast<const CActRes*>(pc->GetEquipAction(1)), anim, current, next, share);
        // The cell DrawLayer draws: GetSlotLayer gives 1 for the head (and for every layer of a special monster
        // costume), 0 otherwise; the shield draws them all.
        const unsigned cellIndex = layer == SPRITE_LAYER_HEAD || g_session.IsSpecialMonsterJob(this->layerViews[layer]) ? 1u : 0u;
        const bool whole = layer != SPRITE_LAYER_SHIELD || frame->cellCount == 1;
        const Pair* pair = whole ? FindPair(*sprite, *action, anim, current, g_layerNext, cellIndex, pc->render.motionType == MT_LOOP) : nullptr;
        if (pair) {
          const ShowStep shown(*sprite, frame->cells[cellIndex], pair->steps[g_layerStep]);
          (this->*g_drawLayer)(index, layer, frame, resources, animation, frameIndex, replaced);
          return;
        }
        // No in-between for this layer (a plain head keeps one image across an attack): it keeps its image, but the
        // game places it at its cell position plus the body anchor minus its own, and the anchors have moved, so its
        // cells move the same share towards the next frame's or it slides off the body.
        const MoveCells cells(*action, anim, current, next, share);
        (this->*g_drawLayer)(index, layer, frame, resources, animation, frameIndex, replaced);
      }
    };

    struct SpriteHook : CSprRes {
      // The sprite's images are about to be deleted: an in-between left in the game's atlas would be looked up by
      // an address that can be reused, so its pairs go with it (the atlas entry expires unused, as any frame's).
      void UnloadDetour() {
        Retire([this](const Key& key) { return key.sprite == this; });
        (this->*g_unload)();
      }
    };

    struct ActionHook : CActRes {
      // Same for an action: pairs are keyed by its address and its frames' cells, which a new action there would not
      // share.
      void UnloadDetour() {
        Retire([this](const Key& key) { return key.action == this; });
        (this->*g_unloadAction)();
      }
    };
  }

  // Leaving a map (GraphicsCore cleanup): the pairs are retired.
  void ForgetSpriteInterpolation() {
    Retire([](const Key&) { return true; });
  }

  // The plugin is unloaded: nothing can wait, so the atlas is emptied, as the game does at every mode change
  // (CGameMode / CLoginMode), and every in-between freed. Its textures are made again from the game's own images.
  void ReleaseSpriteInterpolation() {
    if (g_renderer) g_renderer->atlas.Clear();
    g_pairs.clear();
    g_retired.clear();
  }

  bool InstallSpriteInterpolation(const RoHostApi* host) {
    return ro::Hook(host, &CRenderObject::DrawSprite, &RenderObjectHook::DrawSpriteDetour, g_drawSprite, kName) &&
           ro::Hook(host, &SpriteLayerRenderer::Render, &LayerHook::RenderDetour, g_renderLayers, kName) &&
           ro::Hook(host, &SpriteLayerRenderer::DrawLayer, &LayerHook::DrawLayerDetour, g_drawLayer, kName) &&
           ro::HookVirtual<&CSprRes::Unload>(host, &SpriteHook::UnloadDetour, g_unload, kName) &&
           ro::HookVirtual<&CActRes::Unload>(host, &ActionHook::UnloadDetour, g_unloadAction, kName);
  }
}
