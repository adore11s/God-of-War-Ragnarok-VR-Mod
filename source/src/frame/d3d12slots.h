#pragma once
// vtable slot numbers of the D3D12 interfaces the mod patches, taken from d3d12.h's own C interface (d3d12slots.cpp:
// offsetof into the Vtbl structs) - no hand-counted indices.

namespace gowvr::d3d {

struct D3d12Slots {
    // ID3D12GraphicsCommandList4
    int listReset, listClose, listClearState, listDrawInstanced, listDrawIndexedInstanced, listSetPipelineState,
        listSetGraphicsRootSignature, listSetGraphicsRootDescriptorTable, listSetGraphicsRootConstantBufferView,
        listSetGraphicsRoot32BitConstants, listOMSetRenderTargets, listClearRenderTargetView, listExecuteIndirect,
        listBeginRenderPass, listEndRenderPass, listCopyResource, listCopyTextureRegion, listResourceBarrier;
    // ID3D12Device4
    int devCreateCommandList, devCreateCommandList1, devCreateRenderTargetView, devCreateConstantBufferView,
        devCreateDescriptorHeap, devCopyDescriptors, devCopyDescriptorsSimple, devCreateCommittedResource,
        devCreatePlacedResource, devCreateCommittedResource1, devGetDescriptorHandleIncrementSize;
    // ID3D12Resource / ID3D12DescriptorHeap
    int resMap, resGetDesc, resGetGPUVirtualAddress, heapGetDesc, heapGetCpuStart, heapGetGpuStart;
    // ID3D12GraphicsCommandList5 (variable rate shading - stereo/foveated12)
    int listRSSetShadingRate, listRSSetShadingRateImage;
};
const D3d12Slots& Slots();

}  // namespace gowvr::d3d
