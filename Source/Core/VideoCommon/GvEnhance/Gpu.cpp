// Copyright (c) 2026 Skitzelles - part of Dolphin for Game Vault. Licensed like the rest of Dolphin
// SPDX-License-Identifier: GPL-2.0-or-later
//
// The AI model on the graphics chip: 34 convolutions as compute shaders, one picture piece at a time.

#include "VideoCommon/GvEnhance/Engine.h"

#include <windows.h>

#include <d3d12.h>
#include <wrl/client.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "VideoCommon/GvEnhance/Shaders.h"

using Microsoft::WRL::ComPtr;

namespace GvEnhance
{
static double NowMs()
{
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

static std::string Failed(const char* what, HRESULT hr)
{
  char b[160];
  std::snprintf(b, sizeof(b), "%s (0x%08x)", what, unsigned(hr));
  return b;
}

static float HalfToFloat(u16 h)
{
  const u32 sign = u32(h & 0x8000) << 16, e = (h >> 10) & 31, m = h & 1023;
  if (e == 0)
    return (sign ? -1.f : 1.f) * std::ldexp(float(m), -24);
  const u32 bits = sign | ((e + 112) << 23) | (m << 13);
  float f;
  std::memcpy(&f, &bits, 4);
  return f;
}

struct Gpu::Impl
{
  ComPtr<ID3D12Device> dev;
  ComPtr<ID3D12RootSignature> root;
  ComPtr<ID3D12PipelineState> conv, last;
  ComPtr<ID3D12Resource> weights_up, weights, in_up, src, feature[2], out, back;
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12CommandAllocator> alloc;
  ComPtr<ID3D12GraphicsCommandList> list;
  ComPtr<ID3D12Fence> fence;
  HANDLE event = nullptr;
  u64 fence_value = 0, memory = 0;
  float* in_map = nullptr;
  u8* back_map = nullptr;
  bool first = true;
  int shader_model = 0;

  ComPtr<ID3D12Resource> Buffer(u64 size, D3D12_HEAP_TYPE type)
  {
    D3D12_HEAP_PROPERTIES hp = {};
    hp.Type = type;
    D3D12_RESOURCE_DESC d = {};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = size;
    d.Height = d.DepthOrArraySize = d.MipLevels = 1;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (type == D3D12_HEAP_TYPE_DEFAULT)
      d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
    if (type == D3D12_HEAP_TYPE_UPLOAD)
      state = D3D12_RESOURCE_STATE_GENERIC_READ;
    else if (type == D3D12_HEAP_TYPE_READBACK)
      state = D3D12_RESOURCE_STATE_COPY_DEST;
    ComPtr<ID3D12Resource> r;
    dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(&r));
    memory += size;
    return r;
  }

  void Change(ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b)
  {
    D3D12_RESOURCE_BARRIER x = {};
    x.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, a, b};
    list->ResourceBarrier(1, &x);
  }

  ~Impl()
  {
    // work still running may not lose its buffers
    if (queue && fence && event && SUCCEEDED(queue->Signal(fence.Get(), ++fence_value)) &&
        SUCCEEDED(fence->SetEventOnCompletion(fence_value, event)))
    {
      WaitForSingleObject(event, 5000);
    }
    if (event)
      CloseHandle(event);
  }
};

Gpu::Gpu() : m(std::make_unique<Impl>())
{
}

Gpu::~Gpu() = default;

bool Gpu::Init(std::string* error)
{
  const auto fail = [&](const char* what, HRESULT hr) {
    *error = Failed(what, hr);
    return false;
  };
  HMODULE dll = LoadLibraryExW(L"d3d12.dll", nullptr, 0);
  if (!dll)
    return fail("no Direct3D 12", HRESULT_FROM_WIN32(GetLastError()));
  const auto create = reinterpret_cast<PFN_D3D12_CREATE_DEVICE>(GetProcAddress(dll, "D3D12CreateDevice"));
  const auto serialize =
      reinterpret_cast<PFN_D3D12_SERIALIZE_ROOT_SIGNATURE>(GetProcAddress(dll, "D3D12SerializeRootSignature"));
  if (!create || !serialize)
    return fail("Direct3D 12 is incomplete", E_NOINTERFACE);
  HRESULT hr = create(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m->dev));
  if (FAILED(hr))
    return fail("Direct3D 12 device", hr);
  D3D12_FEATURE_DATA_SHADER_MODEL sm = {D3D_SHADER_MODEL(0x66)};
  if (SUCCEEDED(m->dev->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm))))
    m->shader_model = sm.HighestShaderModel;

  D3D12_ROOT_PARAMETER rp[4] = {};
  rp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  rp[0].Constants.Num32BitValues = 8;
  rp[1].ParameterType = rp[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
  rp[2].Descriptor.ShaderRegister = 1;
  rp[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
  const D3D12_ROOT_SIGNATURE_DESC rs = {4, rp};
  ComPtr<ID3DBlob> blob, err;
  hr = serialize(&rs, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err);
  if (SUCCEEDED(hr))
    hr = m->dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&m->root));
  if (FAILED(hr))
    return fail("root signature", hr);
  D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {};
  pd.pRootSignature = m->root.Get();
  pd.CS = {g_gv_conv, sizeof(g_gv_conv)};
  hr = m->dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&m->conv));
  pd.CS = {g_gv_final, sizeof(g_gv_final)};
  if (SUCCEEDED(hr))
    hr = m->dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&m->last));
  if (FAILED(hr))
    return fail("shader", hr);

  const u64 wbytes = k_model_floats * 4, px = u64(kTile) * kTile;
  m->weights_up = m->Buffer(wbytes, D3D12_HEAP_TYPE_UPLOAD);
  m->weights = m->Buffer(wbytes, D3D12_HEAP_TYPE_DEFAULT);
  m->in_up = m->Buffer(px * 16, D3D12_HEAP_TYPE_UPLOAD);
  m->src = m->Buffer(px * 16, D3D12_HEAP_TYPE_DEFAULT);
  m->feature[0] = m->Buffer(px * 256, D3D12_HEAP_TYPE_DEFAULT);
  m->feature[1] = m->Buffer(px * 256, D3D12_HEAP_TYPE_DEFAULT);
  m->out = m->Buffer(px * 64, D3D12_HEAP_TYPE_DEFAULT);
  m->back = m->Buffer(px * 64, D3D12_HEAP_TYPE_READBACK);
  if (!m->weights_up || !m->weights || !m->in_up || !m->src || !m->feature[0] || !m->feature[1] || !m->out ||
      !m->back)
  {
    return fail("not enough graphics memory", E_OUTOFMEMORY);
  }
  float* w = nullptr;
  if (FAILED(hr = m->weights_up->Map(0, nullptr, reinterpret_cast<void**>(&w))))
    return fail("map", hr);
  const u16* half = reinterpret_cast<const u16*>(k_model);
  for (size_t i = 0; i < k_model_floats; i++)
    w[i] = HalfToFloat(half[i]);
  m->weights_up->Unmap(0, nullptr);
  if (FAILED(hr = m->in_up->Map(0, nullptr, reinterpret_cast<void**>(&m->in_map))) ||
      FAILED(hr = m->back->Map(0, nullptr, reinterpret_cast<void**>(&m->back_map))))
  {
    return fail("map", hr);
  }
  D3D12_COMMAND_QUEUE_DESC qd = {};
  qd.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
  if (FAILED(hr = m->dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&m->queue))) ||
      FAILED(hr = m->dev->CreateCommandAllocator(qd.Type, IID_PPV_ARGS(&m->alloc))) ||
      FAILED(hr = m->dev->CreateCommandList(0, qd.Type, m->alloc.Get(), nullptr, IID_PPV_ARGS(&m->list))) ||
      FAILED(hr = m->dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m->fence))))
  {
    return fail("command queue", hr);
  }
  m->event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  return m->event != nullptr;
}

std::string Gpu::Describe() const
{
  char b[160];
  std::snprintf(b, sizeof(b), "Direct3D 12 compute, shader model %d.%d, %.0f MB of graphics memory",
                m->shader_model >> 4, m->shader_model & 15, double(m->memory) / 1048576.0);
  return b;
}

bool Gpu::Run(const u8* rgb, u32 W, u32 H, u8* rgba_out, double* ms, std::string* error)
{
  const u32 n = W * H;
  for (u32 i = 0; i < n; i++)
  {
    for (u32 c = 0; c < 3; c++)
      m->in_map[i * 4 + c] = float(rgb[i * 3 + c]) / 255.f;
    m->in_map[i * 4 + 3] = 0;
  }
  constexpr auto C = D3D12_RESOURCE_STATE_COMMON, R = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                 U = D3D12_RESOURCE_STATE_UNORDERED_ACCESS, CD = D3D12_RESOURCE_STATE_COPY_DEST,
                 CS = D3D12_RESOURCE_STATE_COPY_SOURCE;
  auto* cl = m->list.Get();
  if (m->first)
  {
    m->Change(m->weights.Get(), C, CD);
    cl->CopyBufferRegion(m->weights.Get(), 0, m->weights_up.Get(), 0, k_model_floats * 4);
    m->Change(m->weights.Get(), CD, R);
    m->first = false;
  }
  else
  {
    m->alloc->Reset();
    cl->Reset(m->alloc.Get(), nullptr);
  }
  m->Change(m->src.Get(), C, CD);
  cl->CopyBufferRegion(m->src.Get(), 0, m->in_up.Get(), 0, u64(n) * 16);
  m->Change(m->src.Get(), CD, R);
  cl->SetComputeRootSignature(m->root.Get());
  cl->SetPipelineState(m->conv.Get());
  cl->SetComputeRootShaderResourceView(1, m->weights->GetGPUVirtualAddress());
  u32 off = 0;
  ID3D12Resource* cur = m->src.Get();
  for (u32 c = 0; c < k_model_conv_count; c++)
  {
    const u32 I = k_model_convs[c][0], O = k_model_convs[c][1];
    u32 k[8] = {W, H, I, O, 0, off, off + O * 9 * I * 4, off + O * 9 * I * 4 + O};
    off = k[7] + O;
    ID3D12Resource* dst = m->feature[c & 1].Get();
    m->Change(dst, C, U);
    cl->SetComputeRootShaderResourceView(2, cur->GetGPUVirtualAddress());
    cl->SetComputeRootUnorderedAccessView(3, dst->GetGPUVirtualAddress());
    for (k[4] = 0; k[4] < O; k[4] += 4)
    {
      cl->SetComputeRoot32BitConstants(0, 8, k, 0);
      cl->Dispatch((W + 7) / 8, (H + 7) / 8, 1);
    }
    m->Change(dst, U, R);
    if (c)
      m->Change(cur, R, C);
    cur = dst;
  }
  m->Change(m->out.Get(), C, U);
  cl->SetPipelineState(m->last.Get());
  cl->SetComputeRootShaderResourceView(1, m->src->GetGPUVirtualAddress());
  cl->SetComputeRootShaderResourceView(2, cur->GetGPUVirtualAddress());
  cl->SetComputeRootUnorderedAccessView(3, m->out->GetGPUVirtualAddress());
  cl->Dispatch((W + 7) / 8, (H + 7) / 8, 1);
  m->Change(cur, R, C);
  m->Change(m->src.Get(), R, C);
  m->Change(m->out.Get(), U, CS);
  cl->CopyBufferRegion(m->back.Get(), 0, m->out.Get(), 0, u64(n) * 64);
  m->Change(m->out.Get(), CS, C);
  HRESULT hr = cl->Close();
  if (FAILED(hr))
  {
    *error = Failed("command list", hr);
    return false;
  }
  const double t = NowMs();
  ID3D12CommandList* lists[] = {cl};
  m->queue->ExecuteCommandLists(1, lists);
  m->queue->Signal(m->fence.Get(), ++m->fence_value);
  m->fence->SetEventOnCompletion(m->fence_value, m->event);
  const DWORD wait = WaitForSingleObject(m->event, 20000);
  hr = m->dev->GetDeviceRemovedReason();
  if (FAILED(hr) || wait != WAIT_OBJECT_0)
  {
    char b[160];
    std::snprintf(b, sizeof(b), "the graphics chip gave up on a %ux%u piece after %.0f ms (0x%08x)", W, H, NowMs() - t,
                  unsigned(hr));
    *error = b;
    return false;
  }
  if (ms)
    *ms = NowMs() - t;
  std::memcpy(rgba_out, m->back_map, size_t(n) * 64);
  return true;
}
}  // namespace GvEnhance
