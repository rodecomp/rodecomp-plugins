// RendererCore's scaling passes (Upscaling.h) on the drawing thread. They use the game's existing root signature,
// descriptor ring and command stream. No readback, command-list handoff or wait for the GPU on a cache miss.
// The filters are RendererCore/ScaleShaders.h's in HLSL, shared with DirectX 9 (UpscalingDX9.cpp): change both.
namespace {
  const char scaleShader[] = R"hlsl(
Texture2D<float4> src : register(t0);
Texture2D<float4> aux : register(t1);
cbuffer Bounds : register(b0) { int2 extent; };
bool4 Bit(uint4 v, uint bit) { return (v & bit) != 0; }
int2 Third(int2 p) { return p / 3; }
float4 Read(int2 p) { return src.Load(int3(clamp(p, 0, extent - 1), 0)); }
float4 Other(int2 p) { return aux.Load(int3(clamp(p, 0, extent - 1), 0)); }
float4 Fullscreen(uint id : SV_VertexID) : SV_Position {
  return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0, 1);
}
)hlsl"
#include "../RendererCore/Xbrz.h"
#include "../RendererCore/ScaleFX.h"
R"hlsl(
#ifdef PASS
float4 Main(float4 pos : SV_Position) : SV_Target { return PASS(int2(pos.xy)); }
#endif
)hlsl";
}

bool DeviceDX12::PrepareScaler(SpriteScaler scaler) {
  const bool xbr = scaler == SpriteScaler::Xbrz;
  const auto first = unsigned(xbr ? ScalePass::XbrCorners : ScalePass::Metric);
  const auto last = unsigned(xbr ? ScalePass::XbrOutput : ScalePass::ScaleOutput);
  if (m_scalePso[last]) return true;
  ComPtr<ID3DBlob> vs;
  if (FAILED(Compile("Fullscreen", "vs_5_0", nullptr, vs, scaleShader, sizeof(scaleShader)-1))) return false;
  D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = {};
  desc.pRootSignature = m_rootSignature.Get();
  desc.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
  FillPipelineState(keyTextureTarget, desc);
  constexpr const char* names[] = {"XbrCorners", "XbrOutput", "Metric", "Strength", "Junctions", "Tags", "ScaleOutput"};
  for (unsigned i = first; i <= last; ++i) {
    const D3D_SHADER_MACRO defines[] = {{"PASS", names[i]}, {nullptr, nullptr}};
    ComPtr<ID3DBlob> ps;
    if (FAILED(Compile("Main", "ps_5_0", defines, ps, scaleShader, sizeof(scaleShader)-1))) return false;
    desc.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    if (FAILED(m_device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&m_scalePso[i])))) return false;
  }
  return true;
}

// Leaves two descriptors for the following classic draw. Never flush in the middle of an instance batch.
bool DeviceDX12::RoomForPasses(unsigned passes) { return m_gpuSrvUsed + 2 * passes + 2 <= gpuSrvPerFrame; }

GpuResource* DeviceDX12::CreateScaleTarget(UINT w, UINT h) {
  auto texture = std::make_unique<DX12Texture>();
  return CreateTexture(w, h, true, *texture) ? texture.release() : nullptr;
}

void DeviceDX12::ReleaseScaleTarget(GpuResource* resource) {
  auto* texture = static_cast<DX12Texture*>(resource);
  ReleaseTexture(*texture);
  delete texture;
}

void DeviceDX12::RunScalePass(ScalePass pass, GpuResource& inputResource, GpuResource& secondResource,
                              GpuResource& outputResource, UINT w, UINT h, UINT sourceWidth, UINT sourceHeight) {
  auto& input = static_cast<DX12Texture&>(inputResource);
  auto& second = static_cast<DX12Texture&>(secondResource);
  auto& output = static_cast<DX12Texture&>(outputResource);
  OpConstants bounds = {};
  bounds.values[0] = sourceWidth;
  bounds.values[1] = sourceHeight;
  Record(bounds);
  Record(OpTopology{OpType::Topology, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST});
  Transition(input, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
  Transition(second, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
  Transition(output, D3D12_RESOURCE_STATE_RENDER_TARGET);
  const UINT base = transientSrvBase + m_frame * gpuSrvPerFrame + m_gpuSrvUsed;
  m_gpuSrvUsed += 2;
  OpCopyDescriptors copy;
  copy.count = 2;
  copy.step = m_srvSize;
  copy.destination = m_gpuSrvHeap->GetCPUDescriptorHandleForHeapStart();
  copy.destination.ptr += SIZE_T(base) * m_srvSize;
  const auto cpu = m_cpuSrvHeap->GetCPUDescriptorHandleForHeapStart();
  copy.sources[0].ptr = cpu.ptr + SIZE_T(input.srv) * m_srvSize;
  copy.sources[1].ptr = cpu.ptr + SIZE_T(second.srv) * m_srvSize;
  Record(copy);
  OpTable table;
  table.table = m_gpuSrvHeap->GetGPUDescriptorHandleForHeapStart();
  table.table.ptr += UINT64(base) * m_srvSize;
  Record(table);
  auto rtv = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
  rtv.ptr += SIZE_T(output.rtv) * m_rtvSize;
  Record(OpTargets{OpType::Targets, FALSE, rtv, {}});
  Record(OpViewport{OpType::Viewport, w, h});
  Record(OpPipeline{OpType::Pipeline, m_scalePso[unsigned(pass)].Get()});
  Record(OpDraw{OpType::Draw, 3, 0});
  m_rebind = true;
}

// The enlarged page, ready to be sampled, with the device's own state bound again.
DX12Texture* DeviceDX12::ScaledSprite(DX12Texture& source) {
  if (&source == &m_white) return nullptr;
  auto* page = static_cast<DX12Texture*>(m_scaling.Page(source));
  if (page) Transition(*page, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
  Rebind();
  return page;
}
