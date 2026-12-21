// d3d12.h's C interface (CINTERFACE): the Vtbl structs give each method's slot as offsetof / sizeof(void*).
#define CINTERFACE
#include <d3d12.h>
#include <cstddef>
#include "d3d12slots.h"

namespace gowvr::d3d {

#define GOWVR_SLOT(vt, m) (int)(offsetof(vt, m) / sizeof(void*))

const D3d12Slots& Slots() {
    static const D3d12Slots s = {
        GOWVR_SLOT(ID3D12GraphicsCommandList4Vtbl, Reset),
        GOWVR_SLOT(ID3D12GraphicsCommandList4Vtbl, Close),
        GOWVR_SLOT(ID3D12GraphicsCommandList4Vtbl, ClearState),
        GOWVR_SLOT(ID3D12GraphicsCommandList4Vtbl, DrawInstanced),
        GOWVR_SLOT(ID3D12GraphicsCommandList4Vtbl, DrawIndexedInstanced),
        GOWVR_SLOT(ID3D12GraphicsCommandList4Vtbl, SetPipelineState),
        GOWVR_SLOT(ID3D12GraphicsCommandList4Vtbl, SetGraphicsRootSignature),
        GOWVR_SLOT(ID3D12GraphicsCommandList4Vtbl, SetGraphicsRootDescriptorTable),
        GOWVR_SLOT(ID3D12GraphicsCommandList4Vtbl, SetGraphicsRootConstantBufferView),
        GOWVR_SLOT(ID3D12GraphicsCommandList4Vtbl, SetGraphicsRoot32BitConstants),
        GOWVR_SLOT(ID3D12GraphicsCommandList4Vtbl, OMSetRenderTargets),
        GOWVR_SLOT(ID3D12GraphicsCommandList4Vtbl, ClearRenderTargetView),
        GOWVR_SLOT(ID3D12GraphicsCommandList4Vtbl, ExecuteIndirect),
        GOWVR_SLOT(ID3D12GraphicsCommandList4Vtbl, BeginRenderPass),
        GOWVR_SLOT(ID3D12GraphicsCommandList4Vtbl, EndRenderPass),
        GOWVR_SLOT(ID3D12GraphicsCommandList4Vtbl, CopyResource),
        GOWVR_SLOT(ID3D12GraphicsCommandList4Vtbl, CopyTextureRegion),
        GOWVR_SLOT(ID3D12GraphicsCommandList4Vtbl, ResourceBarrier),
        GOWVR_SLOT(ID3D12Device4Vtbl, CreateCommandList),
        GOWVR_SLOT(ID3D12Device4Vtbl, CreateCommandList1),
        GOWVR_SLOT(ID3D12Device4Vtbl, CreateRenderTargetView),
        GOWVR_SLOT(ID3D12Device4Vtbl, CreateConstantBufferView),
        GOWVR_SLOT(ID3D12Device4Vtbl, CreateDescriptorHeap),
        GOWVR_SLOT(ID3D12Device4Vtbl, CopyDescriptors),
        GOWVR_SLOT(ID3D12Device4Vtbl, CopyDescriptorsSimple),
        GOWVR_SLOT(ID3D12Device4Vtbl, CreateCommittedResource),
        GOWVR_SLOT(ID3D12Device4Vtbl, CreatePlacedResource),
        GOWVR_SLOT(ID3D12Device4Vtbl, CreateCommittedResource1),
        GOWVR_SLOT(ID3D12Device4Vtbl, GetDescriptorHandleIncrementSize),
        GOWVR_SLOT(ID3D12ResourceVtbl, Map),
        GOWVR_SLOT(ID3D12ResourceVtbl, GetDesc),
        GOWVR_SLOT(ID3D12ResourceVtbl, GetGPUVirtualAddress),
        GOWVR_SLOT(ID3D12DescriptorHeapVtbl, GetDesc),
        GOWVR_SLOT(ID3D12DescriptorHeapVtbl, GetCPUDescriptorHandleForHeapStart),
        GOWVR_SLOT(ID3D12DescriptorHeapVtbl, GetGPUDescriptorHandleForHeapStart),
        GOWVR_SLOT(ID3D12GraphicsCommandList5Vtbl, RSSetShadingRate),
        GOWVR_SLOT(ID3D12GraphicsCommandList5Vtbl, RSSetShadingRateImage),
    };
    return s;
}

}  // namespace gowvr::d3d
