#include "WorldSubmit.h"

#include "Settings.h"
#include "WorldFrame.h"

#include "RoPlugin.h"

#include "Render/Renderer.h"
#include "Render/Primitives/RenderPrimitive.h"

namespace enhanced {
  namespace {
    void (*g_water)(CRenderer&, RenderCommand*, int);
    HMODULE g_waterOwner;
    void (*g_spriteDepth)(CRenderer&, RenderCommand*, int);
    HMODULE g_spriteDepthOwner;
    struct Contact { float x, y, z; bool valid; } contact;
    void (CRenderer::*g_submit)(RenderCommand*, int);

    struct RendererHook : CRenderer {
      void SubmitDetour(RenderCommand* command, int flags) {
        if (GraphicsCore_InWorldRender()) {
          if (g_spriteDepth && command->vertexCount == 4) {
            const Contact previous = contact;
            contact.valid = false;
            g_spriteDepth(*this, command, flags);
            if (g_shadows.submit) g_shadows.submit(command, flags);
            contact = previous;
          } else if (g_shadows.submit) {
            g_shadows.submit(command, flags);
          }
          if (g_water) g_water(*this, command, flags);
        }
        (this->*g_submit)(command, flags);
      }
    };
  }

  bool GraphicsCore_RegisterWater(void (*submit)(CRenderer&, RenderCommand*, int)) {
    if (g_water || !submit) return false;
    g_water = submit;
    g_waterOwner = Caller(_ReturnAddress());
    return true;
  }

  bool GraphicsCore_RegisterSpriteDepth(void (*submit)(CRenderer&, RenderCommand*, int)) {
    if (g_spriteDepth || !submit) return false;
    g_spriteDepth = submit;
    g_spriteDepthOwner = Caller(_ReturnAddress());
    return true;
  }

  void GraphicsCore_SetSpriteContact(float x, float y, float z) {
    contact = {x, y, z, true};
  }

  bool GraphicsCore_GetSpriteContact(float xyz[3]) {
    if (!contact.valid) return false;
    xyz[0] = contact.x;
    xyz[1] = contact.y;
    xyz[2] = contact.z;
    return true;
  }

  void RemoveWorldSubmit(HMODULE owner) {
    if (g_spriteDepthOwner == owner) {
      g_spriteDepth = nullptr;
      g_spriteDepthOwner = nullptr;
    }
    if (g_waterOwner != owner) return;
    g_water = nullptr;
    g_waterOwner = nullptr;
  }

  bool InstallWorldSubmit(const RoHostApi* host) {
    return ro::Hook(host, &CRenderer::Submit, &RendererHook::SubmitDetour, g_submit, kName);
  }
}
