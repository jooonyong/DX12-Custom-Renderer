#include "Renderer.h"
#include "Camera.h"
#include "Texture.h"
#include "Material.h"
#include "GeometryGenerator.h"
#include "AccelerationStructure.h"
#include <algorithm>
#include <filesystem>
#include <numeric>

Renderer::Renderer() = default;
Renderer::~Renderer()
{
	GBufferWorker.Stop();
	ShadowWorker.Stop();

	if (CommandQueue.GetNativeCommandQueue())
	{
		CommandQueue.WaitForIdle();
	}

	for (int i = 0; i < BufferCount; i++)
	{
		if (Frame[i].ObjectConstantBuffer)
		{
			Frame[i].ObjectConstantBuffer->Unmap(0, nullptr);
			Frame[i].ObjectConstantBufferMappedData = nullptr;
		}
		if (Frame[i].SceneConstantBuffer)
		{
			Frame[i].SceneConstantBuffer->Unmap(0, nullptr);
			Frame[i].SceneConstantBufferMappedData = nullptr;
		}
		if (Frame[i].DirLgtConstantBuffer)
		{
			Frame[i].DirLgtConstantBuffer->Unmap(0, nullptr);
			Frame[i].DirLgtConstantBufferMappedData = nullptr;
		}
		if (Frame[i].PointLgtConstantBuffer)
		{
			Frame[i].PointLgtConstantBuffer->Unmap(0, nullptr);
			Frame[i].PointLgtConstantBufferMappedData = nullptr;
		}
		if (Frame[i].ShadowPassConstantBuffer)
		{
			Frame[i].ShadowPassConstantBuffer->Unmap(0, nullptr);
			Frame[i].ShadowPassMappedData = nullptr;
		}
		if (Frame[i].DeferredPassConstantBuffer)
		{
			Frame[i].DeferredPassConstantBuffer->Unmap(0, nullptr);
			Frame[i].DeferredPassMappedData = nullptr;
		}
		if (Frame[i].ReflectionAccumulationConstantBuffer)
		{
			Frame[i].ReflectionAccumulationConstantBuffer->Unmap(0, nullptr);
			Frame[i].ReflectionAccumulationMappedData = nullptr;
		}
		if (Frame[i].PointShadowFaceConstantBuffer)
		{
			Frame[i].PointShadowFaceConstantBuffer->Unmap(0, nullptr);
			Frame[i].PointShadowFaceMappedData = nullptr;
		}

	}
	if (DepthBuffer)
	{
		DepthBuffer = nullptr;
	}
	if (DSVHeap)
	{
		DSVHeap = nullptr;
	}
}

bool Renderer::Initialize(HWND Hwnd, UINT Width, UINT Height)
{
	QueryPerformanceFrequency(&RecordingTimerFrequency);
	RecordingTimingLog.open("RecordingTimingLog.csv", std::ios::app);
	if (!RecordingTimingLog.is_open())
	{
		return false;
	}
	if (std::filesystem::file_size("RecordingTimingLog.csv") == 0)
	{
		RecordingTimingLog << "Mode,AverageMs,MinMs,MaxMs,MedianMs,GBufferPass,ShadowPass,MainRecordingTime,WorkerWait\n";
	}
	
	RecordingTimeSamples.resize(600);
	GBufferTimeSamples.resize(600);
	ShadowTimeSamples.resize(600);	
	MainTimeSamples.resize(600);

	if (!Device.Initialize())
	{
		return false;
	}
	if (!CommandQueue.Initialize(&Device))
	{
		return false;
	}

	if (!InitializeGpuTimestampResources())
	{
		return false;
	}
	for (int i = 0; i < BufferCount; i++)
	{
		//GPU Timestamp Readback버퍼용 ReadbackHeap 생성
		D3D12_HEAP_PROPERTIES HeapProp = {};
		HeapProp.Type = D3D12_HEAP_TYPE_READBACK;
		HeapProp.VisibleNodeMask = 1;

		D3D12_RESOURCE_DESC ResourceDesc = {};
		ResourceDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		ResourceDesc.Width = sizeof(uint64_t) * 8;
		ResourceDesc.Height = 1;
		ResourceDesc.DepthOrArraySize = 1;
		ResourceDesc.MipLevels = 1;
		ResourceDesc.Format = DXGI_FORMAT_UNKNOWN;
		ResourceDesc.SampleDesc = { 1, 0 };
		ResourceDesc.Alignment = 0;
		ResourceDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		ResourceDesc.Flags = D3D12_RESOURCE_FLAG_NONE;

		Device.GetDevice()->CreateCommittedResource(&HeapProp, D3D12_HEAP_FLAG_NONE, &ResourceDesc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
			IID_PPV_ARGS(&Frame[i].GPUTimeStampBuffer));

		if (!CreatePassCommandResources(Frame[i].GBufferPassCommand))
		{
			return false;
		}
		if (!CreatePassCommandResources(Frame[i].ShadowPassCommand))
		{
			return false;
		}

		if (FAILED(Device.GetDevice()->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&Frame[i].CommandAllocator))))
		{
			return false;
		}
		UINT ObjectConstantStride = (sizeof(ObjectConstant) + 255) & ~255;
		//Object ConstantBuffer용 UploadHeap
		CreateMappedConstantBuffer(ObjectConstantStride * MaxRenderObjects, Frame[i].ObjectConstantBuffer, reinterpret_cast<void**>(&Frame[i].ObjectConstantBufferMappedData));
		//SceneConstantBuffer용 UploadHeap생성
		CreateMappedConstantBuffer(sizeof(SceneConstant), Frame[i].SceneConstantBuffer, &Frame[i].SceneConstantBufferMappedData);
		//DirectionalLight ConstantBuffer용 UploadHeap
		CreateMappedConstantBuffer(sizeof(DirectionalLightConstant), Frame[i].DirLgtConstantBuffer, &Frame[i].DirLgtConstantBufferMappedData);
		//PointLight ConstantBuffer UploadHeap
		CreateMappedConstantBuffer(sizeof(PointLightConstant), Frame[i].PointLgtConstantBuffer, &Frame[i].PointLgtConstantBufferMappedData);
		//ShadowPassConstant ConstantBuffer용 UploadHeap
		CreateMappedConstantBuffer(sizeof(ShadowPassConstant), Frame[i].ShadowPassConstantBuffer, &Frame[i].ShadowPassMappedData);
		//DeferredLighting ConstantBuffer
		CreateMappedConstantBuffer(sizeof(DeferredPassConstant), Frame[i].DeferredPassConstantBuffer, &Frame[i].DeferredPassMappedData);
		//ReflectionAccumulation ConstantBuffer
		CreateMappedConstantBuffer(sizeof(ReflectionAccumulationConstant), Frame[i].ReflectionAccumulationConstantBuffer, &Frame[i].ReflectionAccumulationMappedData);
		//CubeShadowMap Face ConstantBuffer
		CreateMappedConstantBuffer(PointShadowFaceStride * PointShadowFaceCount, Frame[i].PointShadowFaceConstantBuffer, reinterpret_cast<void**>(&Frame[i].PointShadowFaceMappedData));
	}
	//CommandList는 1개만 있어도 됨
	if (!CommandContext.Initialize(&Device, Frame[0].CommandAllocator.Get()))
	{
		return false;
	}
	if (!SwapChain.Initialize(&Device, &CommandQueue, Hwnd, Width, Height))
	{
		return false;
	}
	if (!ResourceUploader.Initialize(&Device, &CommandQueue, &CommandContext, Frame[0].CommandAllocator.Get()))
	{
		return false;
	}
	if (!SRVDescriptorAllocator.Initialize(&Device, 256))
	{
		return false;
	}
	if (!MipDescriptorAllocator.Initialize(&Device, 4096))
	{
		return false;
	}
	for (int i = 0; i < BufferCount; i++)
	{
		if (!CreatePointLightBuffer(Frame[i]))
		{
			return false;
		}
	}
	if(!StartRecordingWorkers())
	{
		return false;
	}

	UpdateShadowViewport(2048, 2048);
	UpdateViewport(Width, Height);

	if (!CreateGBuffers(Width, Height))
	{
		return false;
	}
	if (!CreateDepthBuffer())
	{
		return false;
	}
	if (!CreateShadowMap())
	{
		return false;
	}
	if (!CreatePointLightShadowMap())
	{
		return false;
	}
	if (!CreateSceneColor(Width, Height))
	{
		return false;
	}
	if (!CreateSSRSceneColor(Width, Height))
	{
		return false;
	}
	if (!CreateShaders())
	{
		return false;
	}
	if (!CreateGBufferRootSignature())
	{
		return false;
	}
	if (!CreateGBufferPipelineState())
	{
		return false;
	}
	if (!CreateShadowRootSignature())
	{
		return false;
	}
	if (!CreateShadowPipelineState())
	{
		return false;
	}

	if (!CreateDeferredLightingRootSignature())
	{
		return false;
	}
	if (!CreateDeferredLightingPipelineState())
	{
		return false;
	}
	if (!CreateSSRRootSignature())
	{
		return false;
	}
	if (!CreateSSRPipelineState())
	{
		return false;
	}
	if (!CreateMipRootSignature())
	{
		return false;
	}
	if (!CreateMipPipelineState())
	{
		return false;
	}
	if (!CreateToneMappingRootSignature())
	{
		return false;
	}
	if (!CreateToneMappingPipelineState())
	{
		return false;
	}
	if (!ResourceUploader.Begin())
	{
		return false;
	}

	ImageData WhiteImage;
	WhiteImage.Width = 1;
	WhiteImage.Height = 1;
	WhiteImage.Pixels = { 255, 255, 255, 255 };

	DefaultWhiteTexture = CreateTexture(WhiteImage, TextureColorSpace::SRGB);
	if (!DefaultWhiteTexture)
	{
		return false;
	}

	ImageData BlueImage;
	BlueImage.Width = 1;
	BlueImage.Height = 1;
	BlueImage.Pixels = { 128,128,255,255 };

	DefaultNormalTexture = CreateTexture(BlueImage, TextureColorSpace::Linear);
	if (!DefaultNormalTexture)
	{
		return false;
	}

	DirectX::XMFLOAT4 BaseColor = { 1.0f,1.0f,1.0f,1.0f };
	DefaultMaterial = std::make_shared<Material>(DefaultWhiteTexture, DefaultWhiteTexture, DefaultNormalTexture, BaseColor, 0.3f, 0.0f, 0, 1.0f);
	if (DefaultMaterial)
	{
		DefaultMaterial->InitializeGPU(Device.GetDevice(), BufferCount);
	}
	if (!ResourceUploader.End())
	{
		return false;
	}

	TLAS = std::make_unique<TopLevelAccelerationStructure>();
	if (!CreateRaytracingOutputBuffer(Width, Height))
	{
		return false;
	}
	if (!CreateRaytracedShadowMap(Width, Height))
	{
		return false;
	}
	if (!CreateRaytracedReflection(Width, Height))
	{
		return false;
	}
	if (!CreateReflectionHistoryTexture(Width, Height))
	{
		return false;
	}
	if (!CreateDepthHistoryTexture(Width, Height))
	{
		return false;
	}
	if (!CreateNormalHistoryTexture(Width, Height))
	{
		return false;
	}
	if (!CreateRaytracingGlobalRootSignature())
	{
		return false;
	}
	if (!CreateLocalRootSignature())
	{
		return false;
	}
	if (!CreateReflectionAccumulationRootSignature())
	{
		return false;
	}
	if (!CreateReflectionAccumulationPipelineState())
	{
		return false;
	}
	if (!CreateRaytracingStateObject())
	{
		return false;
	}
	if (!CreateShaderBindingTable())
	{
		return false;
	}
	return true;
}

void Renderer::RenderGBufferPass(ID3D12GraphicsCommandList* CommandList, std::vector<DrawCommand>& DrawCommands, FrameResource& Frame, UINT FrameIndex)
{
	LARGE_INTEGER PassStart{};
	LARGE_INTEGER PassEnd{};

	QueryPerformanceCounter(&PassStart);

	CommandList->SetPipelineState(GBufferPipelineState.Get());
	CommandList->SetGraphicsRootSignature(GBufferRootSignature.Get());

	ID3D12DescriptorHeap* DescriptorHeaps[] = { SRVDescriptorAllocator.GetHeap() };
	CommandList->SetDescriptorHeaps(1, DescriptorHeaps);
	
	CommandList->RSSetViewports(1, &Viewport);
	CommandList->RSSetScissorRects(1, &ScissorRect);

	DSV = DSVHeap->GetCPUDescriptorHandleForHeapStart();
	CommandList->OMSetRenderTargets(4, &GBufferARTV, TRUE, &DSV);

	CommandList->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

	CommandList->ClearDepthStencilView(DSV, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);

	float ClearColor[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
	CommandList->ClearRenderTargetView(GBufferARTV, ClearColor, 0, nullptr);
	CommandList->ClearRenderTargetView(GBufferBRTV, ClearColor, 0, nullptr);
	CommandList->ClearRenderTargetView(GBufferCRTV, ClearColor, 0, nullptr);
	CommandList->ClearRenderTargetView(GBufferVelocityRTV, ClearColor, 0, nullptr);

	CommandList->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	
	for (auto& Command : DrawCommands)
	{
		const D3D12_VERTEX_BUFFER_VIEW& VBView = Command.Mesh->GetVertexBufferView();
		const D3D12_INDEX_BUFFER_VIEW& IBView = Command.Mesh->GetIndexBufferView();

		CommandList->IASetVertexBuffers(0, 1, &VBView);
		CommandList->IASetIndexBuffer(&IBView);

		uint64_t Stride = Command.ObjectIndex * ((sizeof(ObjectConstant) + 255) & ~255);
		CommandList->SetGraphicsRootConstantBufferView(0, Frame.ObjectConstantBuffer->GetGPUVirtualAddress() + Stride); //b0
		CommandList->SetGraphicsRootConstantBufferView(1, Frame.SceneConstantBuffer->GetGPUVirtualAddress()); //b1

		CommandList->SetGraphicsRootDescriptorTable(2, Command.Material->GetAlbedoTexture()->GetSRV().GPU); //t0
		CommandList->SetGraphicsRootDescriptorTable(4, Command.Material->GetMetallicRoughnessTexture()->GetSRV().GPU); //t1
		CommandList->SetGraphicsRootDescriptorTable(5, Command.Material->GetNormalTexture()->GetSRV().GPU); //t2
		CommandList->SetGraphicsRootConstantBufferView(3, Command.Material->GetConstantBufferGPUAddress(FrameIndex)); //b2

		CommandList->DrawIndexedInstanced(Command.IndexCount, 1, Command.IndexStart, 0, 0);
	}

	QueryPerformanceCounter(&PassEnd);

	GBufferRecordingTime = static_cast<double>(PassEnd.QuadPart - PassStart.QuadPart) * 1000.0 / static_cast<double>(RecordingTimerFrequency.QuadPart);
}

void Renderer::RenderShadowPass(ID3D12GraphicsCommandList* CommandList,std::vector<DrawCommand>& DrawCommands, FrameResource& Frame, UINT FrameIndex)
{
	LARGE_INTEGER PassStart{};
	LARGE_INTEGER PassEnd{};

	QueryPerformanceCounter(&PassStart);
	
	ID3D12DescriptorHeap* DescriptorHeaps[] = {SRVDescriptorAllocator.GetHeap()};

	CommandList->SetPipelineState(ShadowPipelineState.Get());
	CommandList->SetGraphicsRootSignature(ShadowRootSignature.Get());

	CommandList->RSSetViewports(1, &ShadowViewport);
	CommandList->RSSetScissorRects(1, &ShadowScissorRect);

	CommandList->SetDescriptorHeaps(_countof(DescriptorHeaps), DescriptorHeaps);

	//RenderTarget를 사용하지 않고 DepthBuffer만 사용하기 때문에 RenderTarget은 nullptr로 설정
	CommandList->OMSetRenderTargets(0, nullptr, FALSE, &ShadowDSV);
	CommandList->ClearDepthStencilView(ShadowDSV, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);

	CommandList->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	CommandList->SetGraphicsRootConstantBufferView(1, Frame.ShadowPassConstantBuffer->GetGPUVirtualAddress());

	for (auto& Command : DrawCommands)
	{
		const D3D12_VERTEX_BUFFER_VIEW& VBView = Command.Mesh->GetVertexBufferView();
		const D3D12_INDEX_BUFFER_VIEW& IBView = Command.Mesh->GetIndexBufferView();

		CommandList->IASetVertexBuffers(0, 1, &VBView);
		CommandList->IASetIndexBuffer(&IBView);

		uint64_t Stride = Command.ObjectIndex * ((sizeof(ObjectConstant) + 255) & ~255);
		CommandList->SetGraphicsRootConstantBufferView(0, Frame.ObjectConstantBuffer->GetGPUVirtualAddress() + Stride);
		CommandList->SetGraphicsRootDescriptorTable(2, Command.Material->GetAlbedoTexture()->GetSRV().GPU);
		CommandList->SetGraphicsRootConstantBufferView(3, Command.Material->GetConstantBufferGPUAddress(FrameIndex));

		CommandList->DrawIndexedInstanced(Command.IndexCount, 1, Command.IndexStart, 0, 0);
	}

	QueryPerformanceCounter(&PassEnd);
	ShadowRecordingTime = static_cast<double>(PassEnd.QuadPart - PassStart.QuadPart) * 1000.0 / static_cast<double>(RecordingTimerFrequency.QuadPart);
}

void Renderer::RenderPointShadowPass(ID3D12GraphicsCommandList* CommandList, std::vector<DrawCommand>& DrawCommands, FrameResource& Frame, UINT FrameIndex)
{
	constexpr UINT ShadowSize = 1024;

	D3D12_VIEWPORT Viewport{};
	Viewport.TopLeftX = 0.0f;
	Viewport.TopLeftY = 0.0f;
	Viewport.Width = static_cast<float>(ShadowSize);
	Viewport.Height = static_cast<float>(ShadowSize);
	Viewport.MinDepth = 0.0f;
	Viewport.MaxDepth = 1.0f;

	D3D12_RECT Scissor{};
	Scissor.left = 0;
	Scissor.top = 0;
	Scissor.right = ShadowSize;
	Scissor.bottom = ShadowSize;

	CommandList->SetPipelineState(ShadowPipelineState.Get());

	CommandList->SetGraphicsRootSignature(ShadowRootSignature.Get());

	CommandList->RSSetViewports(1, &Viewport);
	CommandList->RSSetScissorRects(1, &Scissor);

	CommandList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

	ID3D12DescriptorHeap* DescriptorHeaps[] = { SRVDescriptorAllocator.GetHeap() };

	CommandList->SetDescriptorHeaps(_countof(DescriptorHeaps),DescriptorHeaps);

	constexpr UINT ObjectStride = (sizeof(ObjectConstant) + 255) & ~255;

	const D3D12_GPU_VIRTUAL_ADDRESS ObjectBufferAddress = Frame.ObjectConstantBuffer->GetGPUVirtualAddress();
	const D3D12_GPU_VIRTUAL_ADDRESS FaceBufferAddress = Frame.PointShadowFaceConstantBuffer->GetGPUVirtualAddress();

	for (UINT Face = 0; Face < PointShadowFaceCount; ++Face)
	{
		// 1. Face별 DSV 선택
		D3D12_CPU_DESCRIPTOR_HANDLE DSV = PointLightShadowDSV[Face];
		CommandList->OMSetRenderTargets(0, nullptr, FALSE, &DSV);

		// 2. Depth 초기화
		CommandList->ClearDepthStencilView(DSV, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);

		// 3. 해당 Face의 ViewProjection CBV
		CommandList->SetGraphicsRootConstantBufferView(1, FaceBufferAddress + Face * PointShadowFaceStride);

		// 4. Scene의 모든 Mesh 렌더링
		for (const DrawCommand& Draw : DrawCommands)
		{
			const auto& VBView = Draw.Mesh->GetVertexBufferView();
			const auto& IBView = Draw.Mesh->GetIndexBufferView();

			CommandList->IASetVertexBuffers(0, 1, &VBView);
			CommandList->IASetIndexBuffer(&IBView);

			// Object World Matrix
			CommandList->SetGraphicsRootConstantBufferView(0, ObjectBufferAddress + Draw.ObjectIndex * ObjectStride);
			CommandList->SetGraphicsRootDescriptorTable(2, Draw.Material->GetAlbedoTexture()->GetSRV().GPU);
			CommandList->SetGraphicsRootConstantBufferView(3, Draw.Material->GetConstantBufferGPUAddress(FrameIndex));
			CommandList->DrawIndexedInstanced(Draw.IndexCount, 1, Draw.IndexStart, 0, 0);
		}
	}
}

void Renderer::RenderDeferredLightingPass(ID3D12GraphicsCommandList* CommandList, FrameResource& Frame, const D3D12DescriptorHandle* ReflectionInputSRV)
{
	ID3D12Resource* CurrentBackBuffer = SwapChain.GetCurrentBackBuffer();
	UINT32 CurrentIndex = SwapChain.GetBackBufferIndex();

	CommandList->SetPipelineState(DeferredLightingPipelineState.Get());
	CommandList->SetGraphicsRootSignature(DeferredLightingRootSignature.Get());

	ID3D12DescriptorHeap* DescriptorHeaps[] = { SRVDescriptorAllocator.GetHeap() };
	CommandList->SetDescriptorHeaps(1, DescriptorHeaps);

	CommandList->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	CommandList->RSSetViewports(1, &Viewport);
	CommandList->RSSetScissorRects(1, &ScissorRect);

	CommandList->OMSetRenderTargets(1, &SceneColorRTV, FALSE, nullptr);

	CommandList->SetGraphicsRootDescriptorTable(0, GBufferDescriptorTable.GPU); //t0(GBufferA), t1(GBufferB), t2, t3(Depth)
	CommandList->SetGraphicsRootConstantBufferView(1, Frame.DeferredPassConstantBuffer->GetGPUVirtualAddress()); //b0
	CommandList->SetGraphicsRootConstantBufferView(2, Frame.DirLgtConstantBuffer->GetGPUVirtualAddress()); //b1
	CommandList->SetGraphicsRootConstantBufferView(3, Frame.ShadowPassConstantBuffer->GetGPUVirtualAddress()); //b2
	if (CurrentRenderMode == RenderMode::E_Raster)
	{
		CommandList->SetGraphicsRootDescriptorTable(4, ShadowSRV.GPU); //t4(ShadowTexture)
		CommandList->SetGraphicsRoot32BitConstant(5, 0, 0);
	}
	else if (CurrentRenderMode == RenderMode::E_Hybrid)
	{
		CommandList->SetGraphicsRootDescriptorTable(4, RaytracedShadowSRV.GPU); //t4
		CommandList->SetGraphicsRoot32BitConstant(5, 1, 0); //b3
	}

	auto ReflectionHandle = ReflectionInputSRV ? ReflectionInputSRV->GPU : RaytracedReflectionSRV.GPU;
	CommandList->SetGraphicsRootDescriptorTable(6, ReflectionHandle); //t5
	CommandList->SetGraphicsRootConstantBufferView(7, Frame.PointLgtConstantBuffer->GetGPUVirtualAddress()); //b4
	CommandList->SetGraphicsRootDescriptorTable(8, PointLightShadowSRV.GPU); //t6	
	CommandList->SetGraphicsRootDescriptorTable(9, Frame.PointLgtSRV.GPU); //t7
	CommandList->DrawInstanced(3, 1, 0, 0);
}

void Renderer::RenderSSRPass(ID3D12GraphicsCommandList* CommandList, FrameResource& Frame)
{
	CommandList->SetPipelineState(SSRPipelineState.Get());
	CommandList->SetGraphicsRootSignature(SSRRootSignature.Get());

	ID3D12DescriptorHeap* Heaps[] = {SRVDescriptorAllocator.GetHeap()};
	CommandList->SetDescriptorHeaps(1, Heaps);

	CommandList->RSSetViewports(1, &Viewport);
	CommandList->RSSetScissorRects(1, &ScissorRect);

	CommandList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

	CommandList->OMSetRenderTargets(1, &SSRSceneColorRTV, FALSE, nullptr);

	CommandList->SetGraphicsRootDescriptorTable(0, SceneColorSRV.GPU);
	CommandList->SetGraphicsRootDescriptorTable(1, GBufferDescriptorTable.GPU);
	CommandList->SetGraphicsRootConstantBufferView(2, Frame.DeferredPassConstantBuffer->GetGPUVirtualAddress());

	CommandList->DrawInstanced(3, 1, 0, 0);
}

void Renderer::RenderToneMapping(ID3D12GraphicsCommandList* CommandList, FrameResource& Frame, D3D12DescriptorHandle& InputSRV)
{
	ID3D12Resource* CurrentBackBuffer = SwapChain.GetCurrentBackBuffer();
	UINT32 CurrentIndex = SwapChain.GetBackBufferIndex();

	D3D12_RESOURCE_BARRIER Barrier{};
	Barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	Barrier.Transition.pResource = CurrentBackBuffer;
	Barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
	Barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
	Barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;

	CommandList->ResourceBarrier(1, &Barrier);

	float ClearColor[4] = { 0.0f, 0.2f, 0.4f, 1.0f };
	CommandList->ClearRenderTargetView(SwapChain.GetCurrentRTV(), ClearColor, 0, nullptr);

	CommandList->SetPipelineState(ToneMappingPipelineState.Get());
	CommandList->SetGraphicsRootSignature(ToneMappingRootSignature.Get());

	CommandList->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	CommandList->RSSetViewports(1, &Viewport);
	CommandList->RSSetScissorRects(1, &ScissorRect);

	D3D12_CPU_DESCRIPTOR_HANDLE RTV = SwapChain.GetCurrentRTV();
	CommandList->OMSetRenderTargets(1, &RTV, false, nullptr);

	ID3D12DescriptorHeap* DescriptorHeaps[] = { SRVDescriptorAllocator.GetHeap()};

	CommandList->SetDescriptorHeaps(1, DescriptorHeaps);

	Exposure = 0.75f;
	CommandList->SetGraphicsRootDescriptorTable(0, InputSRV.GPU);
	CommandList->SetGraphicsRoot32BitConstants(1, 1, &Exposure, 0);
	CommandList->DrawInstanced(3, 1, 0, 0);

	Barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
	Barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;

	CommandList->ResourceBarrier(1, &Barrier);
}

void Renderer::RenderRaytracingPass(ID3D12GraphicsCommandList4* CommandList, FrameResource& Frame)
{
	UINT32 CurrentIndex = SwapChain.GetBackBufferIndex();

	CommandList->SetPipelineState1(RaytracingStateObject.Get());
	CommandList->SetComputeRootSignature(RaytracingGlobalRootSignature.Get());
	
	ID3D12DescriptorHeap* DescriptorHeaps[] = { SRVDescriptorAllocator.GetHeap() };	
	CommandList->SetDescriptorHeaps(_countof(DescriptorHeaps), DescriptorHeaps);

	CommandList->SetComputeRootDescriptorTable(0, RaytracingTLASSRV.GPU); //t0 TLAS SRV
	CommandList->SetComputeRootDescriptorTable(1, RaytracingOutputUAV.GPU); //u0 Output UAV
	CommandList->SetComputeRootConstantBufferView(2, Frame.DeferredPassConstantBuffer->GetGPUVirtualAddress()); //b0 CameraData constantBuffer
	CommandList->SetComputeRootConstantBufferView(3, Frame.DirLgtConstantBuffer->GetGPUVirtualAddress()); //b1 DirectionalLight constantBuffer

	D3D12_DISPATCH_RAYS_DESC DispatchDesc{};
	DispatchDesc.RayGenerationShaderRecord.StartAddress = RayGenShaderTable->GetGPUVirtualAddress();
	DispatchDesc.RayGenerationShaderRecord.SizeInBytes = D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES;

	DispatchDesc.MissShaderTable.StartAddress = MissShaderTable->GetGPUVirtualAddress();
	DispatchDesc.MissShaderTable.SizeInBytes = D3D12_RAYTRACING_SHADER_TABLE_BYTE_ALIGNMENT;
	DispatchDesc.MissShaderTable.StrideInBytes = D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES;
	
	DispatchDesc.HitGroupTable.StartAddress = HitGroupShaderTable[CurrentIndex]->GetGPUVirtualAddress();
	DispatchDesc.HitGroupTable.SizeInBytes = HitGroupRecordSize * HitGroupRecordCount;
	DispatchDesc.HitGroupTable.StrideInBytes = HitGroupRecordSize;

	DispatchDesc.Width = Width;
	DispatchDesc.Height = Height;
	DispatchDesc.Depth = 1;

	CommandList->DispatchRays(&DispatchDesc);
}

void Renderer::RenderRaytracedShadowPass(ID3D12GraphicsCommandList4* CommandList, FrameResource& Frame)
{
	UINT32 CurrentIndex = SwapChain.GetBackBufferIndex();
	
	CommandList->SetPipelineState1(RaytracingStateObject.Get());
	CommandList->SetComputeRootSignature(RaytracingGlobalRootSignature.Get());

	ID3D12DescriptorHeap* DescriptorHeaps[] = { SRVDescriptorAllocator.GetHeap() };
	CommandList->SetDescriptorHeaps(_countof(DescriptorHeaps), DescriptorHeaps);

	CommandList->SetComputeRootDescriptorTable(0, RaytracingTLASSRV.GPU); //t0 TLAS SRV
	CommandList->SetComputeRootConstantBufferView(2, Frame.DeferredPassConstantBuffer->GetGPUVirtualAddress()); //b0 CameraData constantBuffer
	CommandList->SetComputeRootConstantBufferView(3, Frame.DirLgtConstantBuffer->GetGPUVirtualAddress()); //b1 DirectionalLight constantBuffer
	CommandList->SetComputeRootDescriptorTable(4, GBufferDescriptorTable.GPU); //Hybrid GBufferABC, SceneDepth t6~t9
	CommandList->SetComputeRootDescriptorTable(5, RaytracedShadowUAV.GPU);

	D3D12_DISPATCH_RAYS_DESC DispatchDesc{};
	DispatchDesc.RayGenerationShaderRecord.StartAddress = ShadowRayGenShaderTable->GetGPUVirtualAddress();
	DispatchDesc.RayGenerationShaderRecord.SizeInBytes = D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES;

	DispatchDesc.MissShaderTable.StartAddress = MissShaderTable->GetGPUVirtualAddress();
	DispatchDesc.MissShaderTable.SizeInBytes = D3D12_RAYTRACING_SHADER_TABLE_BYTE_ALIGNMENT;
	DispatchDesc.MissShaderTable.StrideInBytes = D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES;

	DispatchDesc.HitGroupTable.StartAddress = HitGroupShaderTable[CurrentIndex]->GetGPUVirtualAddress();
	DispatchDesc.HitGroupTable.SizeInBytes = HitGroupRecordSize * HitGroupRecordCount;
	DispatchDesc.HitGroupTable.StrideInBytes = HitGroupRecordSize;

	DispatchDesc.Width = Width;
	DispatchDesc.Height = Height;
	DispatchDesc.Depth = 1;

	CommandList->DispatchRays(&DispatchDesc);
}

void Renderer::RenderRaytracedReflectionPass(ID3D12GraphicsCommandList4* CommandList, FrameResource& Frame)
{
	UINT32 CurrentIndex = SwapChain.GetBackBufferIndex();

	CommandList->SetPipelineState1(RaytracingStateObject.Get());
	CommandList->SetComputeRootSignature(RaytracingGlobalRootSignature.Get());

	ID3D12DescriptorHeap* DescriptorHeaps[] = { SRVDescriptorAllocator.GetHeap() };
	CommandList->SetDescriptorHeaps(_countof(DescriptorHeaps), DescriptorHeaps);

	CommandList->SetComputeRootDescriptorTable(0, RaytracingTLASSRV.GPU);
	CommandList->SetComputeRootConstantBufferView(2, Frame.DeferredPassConstantBuffer->GetGPUVirtualAddress()); //b0 CameraData constantBuffer
	CommandList->SetComputeRootConstantBufferView(3, Frame.DirLgtConstantBuffer->GetGPUVirtualAddress()); //DirectionalLight ConstantBuffer
	CommandList->SetComputeRootDescriptorTable(4, GBufferDescriptorTable.GPU); //Hybrid GBufferABC, SceneDepth t6~t9
	CommandList->SetComputeRootDescriptorTable(6, RaytracedReflectionUAV.GPU);

	ReflectionSampleFrameIndex++;

	D3D12_DISPATCH_RAYS_DESC DispatchDesc{};
	DispatchDesc.RayGenerationShaderRecord.StartAddress = ReflectionRayGenShaderTable->GetGPUVirtualAddress();
	DispatchDesc.RayGenerationShaderRecord.SizeInBytes = D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES;

	DispatchDesc.MissShaderTable.StartAddress = MissShaderTable->GetGPUVirtualAddress();
	DispatchDesc.MissShaderTable.SizeInBytes = D3D12_RAYTRACING_SHADER_TABLE_BYTE_ALIGNMENT;
	DispatchDesc.MissShaderTable.StrideInBytes = D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES;

	DispatchDesc.HitGroupTable.StartAddress = HitGroupShaderTable[CurrentIndex]->GetGPUVirtualAddress();
	DispatchDesc.HitGroupTable.SizeInBytes = HitGroupRecordSize * HitGroupRecordCount;
	DispatchDesc.HitGroupTable.StrideInBytes = HitGroupRecordSize;

	DispatchDesc.Width = Width;
	DispatchDesc.Height = Height;
	DispatchDesc.Depth = 1;

	CommandList->DispatchRays(&DispatchDesc);
}

void Renderer::RenderReflectionAccumulationPass(ID3D12GraphicsCommandList* CommandList, FrameResource& Frame, const D3D12DescriptorHandle& PreviousHistorySRV, const D3D12DescriptorHandle& OutputHistoryUAV, const D3D12DescriptorHandle& PrevDepthSRV, const D3D12DescriptorHandle& PrevNormalSRV)
{
	ReflectionAccumulationConstant RAConstant{};
	RAConstant.Width = Width;
	RAConstant.Height = Height;
	RAConstant.HistoryFrameCount = ReflectionHistoryFrameCount;

	memcpy(Frame.ReflectionAccumulationMappedData, &RAConstant, sizeof(RAConstant));

	CommandList->SetPipelineState(ReflectionAccumulationPipelineState.Get());
	CommandList->SetComputeRootSignature(ReflectionAccumulationRootSignature.Get());

	ID3D12DescriptorHeap* DescriptorHeaps[] = { SRVDescriptorAllocator.GetHeap() };
	CommandList->SetDescriptorHeaps(_countof(DescriptorHeaps), DescriptorHeaps);

	CommandList->SetComputeRootDescriptorTable(0, RaytracedReflectionSRV.GPU);
	CommandList->SetComputeRootDescriptorTable(1, PreviousHistorySRV.GPU);
	CommandList->SetComputeRootDescriptorTable(2, OutputHistoryUAV.GPU);
	CommandList->SetComputeRootConstantBufferView(3, Frame.ReflectionAccumulationConstantBuffer->GetGPUVirtualAddress());
	CommandList->SetComputeRootDescriptorTable(4, SRVDescriptorAllocator.GetGPUHandle(GBufferDescriptorTable, 1));
	CommandList->SetComputeRootDescriptorTable(5, SRVDescriptorAllocator.GetGPUHandle(GBufferDescriptorTable, 3));
	CommandList->SetComputeRootConstantBufferView(6, Frame.DeferredPassConstantBuffer->GetGPUVirtualAddress());
	CommandList->SetComputeRootDescriptorTable(7, SRVDescriptorAllocator.GetGPUHandle(GBufferDescriptorTable, 4));
	CommandList->SetComputeRootDescriptorTable(8, PrevDepthSRV.GPU);
	CommandList->SetComputeRootDescriptorTable(9, PrevNormalSRV.GPU);

	CommandList->Dispatch((Width + 7) / 8, (Height + 7) / 8, 1);
}

void Renderer::RenderFrame(const Scene& MainScene, const Camera& MainCamera)
{
	UINT32 CurrentIndex = SwapChain.GetBackBufferIndex();
	FrameResource& CurrentFrame = Frame[CurrentIndex];

	if (CurrentFrame.FenceValue != 0)
	{
		CommandQueue.WaitForFence(CurrentFrame.FenceValue);
	}

	double GBufferGpuTime = 0.0;
	double ShadowGpuTime = 0.0;
	double DeferredGpuTime = 0.0;
	double ToneMappingGpuTime = 0.0;
	if (CurrentFrame.bGpuTimeStampPending)
	{
		if(ReadRasterGPUTimeStamp(CurrentFrame, GBufferGpuTime, ShadowGpuTime, DeferredGpuTime, ToneMappingGpuTime))
		{
			OutputDebugStringA(("GBuffer GPU Time: " + std::to_string(GBufferGpuTime) + " ms\n").c_str());
			OutputDebugStringA(("Shadow GPU Time: " + std::to_string(ShadowGpuTime) + " ms\n").c_str());
			OutputDebugStringA(("Deferred GPU Time: " + std::to_string(DeferredGpuTime) + " ms\n").c_str());
			OutputDebugStringA(("ToneMapping GPU Time: " + std::to_string(ToneMappingGpuTime) + " ms\n").c_str());
			OutputDebugStringA("----------------------------------\n");
		}
		else
		{
			OutputDebugStringA("Failed to read GPU timestamp.\n");
		}
	}

	auto& Objects = MainScene.GetRenderObjects();
	if (Objects.size() > MaxRenderObjects)
	{
		return;
	}
	
	auto& GBufferPassCommand = CurrentFrame.GBufferPassCommand;
	auto& ShadowPassCommand = CurrentFrame.ShadowPassCommand;

	GBufferPassCommand.Context.Reset(GBufferPassCommand.Allocator.Get());
	ShadowPassCommand.Context.Reset(ShadowPassCommand.Allocator.Get());
	CommandContext.Reset(CurrentFrame.CommandAllocator.Get());

	std::vector<DrawCommand> DrawCommands;
	BuildDrawCommand(MainScene, DrawCommands);

	for (int i = 0; i < Objects.size(); i++)
	{
		//ObjectConstantBuffer Data세팅
		ObjectConstant ObjectConstantData;
		DirectX::XMMATRIX World = DirectX::XMLoadFloat4x4(&Objects[i].World);
		DirectX::XMMATRIX WorldInverseTranspose = XMMatrixInverse(nullptr, World);
		
		auto It = PreviousWorldMatrices.find(Objects[i].ObjectID);
		DirectX::XMMATRIX PreviousWorld = World;

		if (It != PreviousWorldMatrices.end())
		{
			// 이전 프레임에도 존재했던 오브젝트
			PreviousWorld = DirectX::XMLoadFloat4x4(&It->second);
			ObjectConstantData.ObjectHistoryValid = 1.0f;
		}
		else
		{
			// 이번 프레임에 처음 등장한 오브젝트
			PreviousWorld = World;
			ObjectConstantData.ObjectHistoryValid = 0.0f;
		}
		DirectX::XMStoreFloat4x4(&ObjectConstantData.WorldMatrix, DirectX::XMMatrixTranspose(World));
		DirectX::XMStoreFloat4x4(&ObjectConstantData.WorldInverseTranspose, DirectX::XMMatrixTranspose(WorldInverseTranspose));
		DirectX::XMStoreFloat4x4(&ObjectConstantData.PrevWorldMatrix, DirectX::XMMatrixTranspose(PreviousWorld));

		memcpy(CurrentFrame.ObjectConstantBufferMappedData + i * ((sizeof(ObjectConstant) + 255) & ~255), &ObjectConstantData, sizeof(ObjectConstant));
}
	//Angle += 0.001f;
	DirectX::XMMATRIX View = MainCamera.GetViewMatrix();
	DirectX::XMMATRIX Projection = MainCamera.GetProjectionMatrix();
	DirectX::XMMATRIX ViewProjection = DirectX::XMMatrixMultiply(View, Projection);
	DirectX::XMMATRIX PreviousViewProjection = bPrevReflectionViewProjection ? DirectX::XMLoadFloat4x4(&PreviousReflectionViewProjection) : ViewProjection;
	
	SceneConstant SceneConstantData;
	
	DirectX::XMStoreFloat4x4(&SceneConstantData.ViewMatrix, DirectX::XMMatrixTranspose(View));
	DirectX::XMStoreFloat4x4(&SceneConstantData.ProjectionMatrix, DirectX::XMMatrixTranspose(Projection));
	DirectX::XMStoreFloat4x4(&SceneConstantData.PreviousViewProjection, DirectX::XMMatrixTranspose(PreviousViewProjection));

	SceneConstantData.CameraPosition = MainCamera.GetPosition();
	SceneConstantData.HistoryValid = bPrevReflectionViewProjection ? 1.0f : 0.0f;
	SceneConstantData.RenderTargetSize = { static_cast<float>(Width), static_cast<float>(Height) };

	memcpy(CurrentFrame.SceneConstantBufferMappedData, &SceneConstantData, sizeof(SceneConstant));
	memcpy(CurrentFrame.DirLgtConstantBufferMappedData, &DirLgtData, sizeof(DirectionalLightConstant));
	
	UpdateShadowPassConstant(CurrentFrame);

	PointLightConstant PointLgtData;

	const auto& PointLights = MainScene.GetPointLights();
	const size_t LightCount = min(PointLights.size(), static_cast<size_t>(MaxPointLights));
	PointLgtData.NumLights = LightCount;
	
	memcpy(CurrentFrame.PointLgtConstantBufferMappedData, &PointLgtData, sizeof(PointLightConstant));

	PointLightGPU* MappedLights = static_cast<PointLightGPU*>(CurrentFrame.PointLgtBufferMappedData);
	for (size_t i = 0; i < LightCount; i++)
	{
		const PointLight& Source = PointLights[i];

		MappedLights[i].Position = Source.Position;
		MappedLights[i].Range = Source.Range;
		MappedLights[i].Color = Source.Color;
		MappedLights[i].Intensity = Source.Intensity;
	}

	bool bUsePointLight = !PointLights.empty() && PointLights[0].Range > 0.1f;
	if (bUsePointLight)
	{
		UpdatePointShadowFaceConstants(CurrentFrame, PointLights[0]);
	}

	DeferredPassConstant InverseViewData;
	DirectX::XMMATRIX InverseViewProjection = DirectX::XMMatrixInverse(nullptr, ViewProjection);
	DirectX::XMStoreFloat4x4(&InverseViewData.InverseViewMatrix, XMMatrixTranspose(InverseViewProjection));
	InverseViewData.CameraPosition = MainCamera.GetPosition();
	InverseViewData.SampleFrameIndex = ReflectionSampleFrameIndex;
	DirectX::XMStoreFloat4x4(&InverseViewData.ViewProjectionMatrix, XMMatrixTranspose(ViewProjection));

	memcpy(CurrentFrame.DeferredPassMappedData, &InverseViewData, sizeof(DeferredPassConstant));

	//if (CurrentRenderMode == RenderMode::E_Hybrid)
	//{
	//	UpdateReflectionHistory(ViewProjection);
	//}

	ID3D12Resource* PrevHistory = ReflectionHistoryWriteIndex == 0 ? ReflectionHistory1.Get() : ReflectionHistory2.Get();
	ID3D12Resource* OutputHistory = ReflectionHistoryWriteIndex == 0 ? ReflectionHistory2.Get() : ReflectionHistory1.Get();

	D3D12DescriptorHandle PrevSRV = ReflectionHistoryWriteIndex == 0 ? ReflectionHistorySRV1 : ReflectionHistorySRV2;
	D3D12DescriptorHandle OutputSRV = ReflectionHistoryWriteIndex == 0 ? ReflectionHistorySRV2 : ReflectionHistorySRV1;
	D3D12DescriptorHandle OutputUAV = ReflectionHistoryWriteIndex == 0 ? ReflectionHistoryUAV2 : ReflectionHistoryUAV1;

	const UINT PrevDepthIndex = ReflectionHistoryWriteIndex;
	const UINT OutputDepthIndex = 1 - ReflectionHistoryWriteIndex;

	ID3D12Resource* PrevDepth = DepthHistory[PrevDepthIndex].Get();
	ID3D12Resource* OutputDepth = DepthHistory[OutputDepthIndex].Get();
	D3D12DescriptorHandle PrevDepthSRV = DepthHistorySRV[PrevDepthIndex];

	ID3D12Resource* PrevNormal = NormalHistory[PrevDepthIndex].Get();
	ID3D12Resource* OutputNormal = NormalHistory[OutputDepthIndex].Get();
	D3D12DescriptorHandle PrevNormalSRV = NormalHistorySRV[PrevDepthIndex];

	DefaultMaterial->UpdateGPU(CurrentIndex);
	for (auto& Object : Objects)
	{
		for (auto Material : Object.Model->Materials)
		{
			Material->UpdateGPU(CurrentIndex);
		}
	}
	if (!TLAS->IsBuilt())
	{
		if (!TLAS->BuildTLAS(&Device, &CommandContext, MainScene))
		{
			return;
		}
		if (!CreateRaytracingDescriptors())
		{
			return;
		}
		for (UINT i = 0; i < BufferCount; i++)
		{
			if (!CreateHitShaderTable(MainScene, i))
			{
				return;
			}
		}
		
	}
	UINT StartIndex = CurrentIndex * 8;
	UINT EndIndex = StartIndex + 1;

	if (CurrentRenderMode == RenderMode::E_Raster)
	{
		Graph.AddPass("GBufferPass",
			{
				{ GBufferA.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, RenderGraphAccess::Write},
				{ GBufferB.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, RenderGraphAccess::Write},
				{ GBufferC.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, RenderGraphAccess::Write},
				{ GBufferVelocity.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, RenderGraphAccess::Write},
				{ DepthBuffer.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, RenderGraphAccess::Write}
			},
			[&](ID3D12GraphicsCommandList* CommandList)
			{
				CommandList->EndQuery(GPUTimeStampQueryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, StartIndex);
				Renderer::RenderGBufferPass(CommandList, DrawCommands, CurrentFrame, CurrentIndex);
				CommandList->EndQuery(GPUTimeStampQueryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, EndIndex);
				CommandList->ResolveQueryData(GPUTimeStampQueryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, StartIndex, 2, CurrentFrame.GPUTimeStampBuffer.Get(), 0);
			}
		);
		Graph.AddPass("ShadowPass",
			{
				{ ShadowDepthTexture.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, RenderGraphAccess::Write}
			},
			[&](ID3D12GraphicsCommandList* CommandList)
			{
				CommandList->EndQuery(GPUTimeStampQueryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, StartIndex + 2);
				Renderer::RenderShadowPass(CommandList, DrawCommands, CurrentFrame, CurrentIndex);
				CommandList->EndQuery(GPUTimeStampQueryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, EndIndex + 2);
				CommandList->ResolveQueryData(GPUTimeStampQueryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, StartIndex + 2, 2, CurrentFrame.GPUTimeStampBuffer.Get(), sizeof(uint64_t) * 2);
			}
		);
		if (bUsePointLight)
		{
			Graph.AddPass("PointLightShadowPass",
				{
					{ PointLightShadowDepthTexture.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, RenderGraphAccess::Write}
				},
				[&](ID3D12GraphicsCommandList* CommandList)
				{
					//CommandList->EndQuery(GPUTimeStampQueryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, StartIndex + 2);
					Renderer::RenderPointShadowPass(CommandList, DrawCommands, CurrentFrame, CurrentIndex);
					//CommandList->EndQuery(GPUTimeStampQueryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, EndIndex + 2);
					//CommandList->ResolveQueryData(GPUTimeStampQueryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, StartIndex + 2, 2, CurrentFrame.GPUTimeStampBuffer.Get(), sizeof(uint64_t) * 2);
				}
			);
		}
		Graph.AddPass("DeferredLightingPass",
			{
				{ GBufferA.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, RenderGraphAccess::Read},
				{ GBufferB.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, RenderGraphAccess::Read},
				{ GBufferC.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, RenderGraphAccess::Read},
				{ DepthBuffer.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, RenderGraphAccess::Read},
				{ ShadowDepthTexture.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, RenderGraphAccess::Read},
				{ PointLightShadowDepthTexture.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, RenderGraphAccess::Read},
				{ SceneColor.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, RenderGraphAccess::Write}
			},
			[&](ID3D12GraphicsCommandList* CommandList)
			{
				CommandList->EndQuery(GPUTimeStampQueryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, StartIndex + 4);
				Renderer::RenderDeferredLightingPass(CommandList, CurrentFrame);
				CommandList->EndQuery(GPUTimeStampQueryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, EndIndex + 4);
				CommandList->ResolveQueryData(GPUTimeStampQueryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, StartIndex + 4, 2, CurrentFrame.GPUTimeStampBuffer.Get(), sizeof(uint64_t) * 4);
			}
		);
		Graph.AddPass("SSRCompositePass",
			{
				{ GBufferA.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, RenderGraphAccess::Read},
				{ GBufferB.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, RenderGraphAccess::Read},
				{ GBufferC.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, RenderGraphAccess::Read},
				{ DepthBuffer.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, RenderGraphAccess::Read},
				{ SceneColor.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, RenderGraphAccess::Read},
				{ SSRSceneColor.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, RenderGraphAccess::Write }
			},
			[&](ID3D12GraphicsCommandList* CommandList)
			{
				Renderer::RenderSSRPass(CommandList, CurrentFrame);
			}
		);
	}
	else if (CurrentRenderMode == RenderMode::E_Hybrid)
	{
		Graph.AddPass("GBufferPass",
			{
				{ GBufferA.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, RenderGraphAccess::Write},
				{ GBufferB.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, RenderGraphAccess::Write},
				{ GBufferC.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, RenderGraphAccess::Write},
				{ GBufferVelocity.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, RenderGraphAccess::Write},
				{ DepthBuffer.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, RenderGraphAccess::Write}
			},
			[&](ID3D12GraphicsCommandList* CommandList)
			{
				Renderer::RenderGBufferPass(CommandList, DrawCommands, CurrentFrame, CurrentIndex);
			}
		);
		Graph.AddPass("RaytracedShadow",
			{
				{ DepthBuffer.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, RenderGraphAccess::Read},
				{ RaytracedShadowMask.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, RenderGraphAccess::Write}
			},
			[&](ID3D12GraphicsCommandList* CommandList)
			{	
				ID3D12GraphicsCommandList4* RaytracingCommandList = static_cast<ID3D12GraphicsCommandList4*>(CommandList);
				Renderer::RenderRaytracedShadowPass(RaytracingCommandList, CurrentFrame);
			});
		Graph.AddPass("RaytracedReflectionPass",
			{
				{ DepthBuffer.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, RenderGraphAccess::Read},
				{ GBufferA.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, RenderGraphAccess::Read},
				{ GBufferB.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, RenderGraphAccess::Read},
				{ GBufferC.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, RenderGraphAccess::Read},
				{ RaytracedReflection.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, RenderGraphAccess::Write}
			},
			[&](ID3D12GraphicsCommandList* CommandList)
			{
				ID3D12GraphicsCommandList4* RaytracingCommandList = static_cast<ID3D12GraphicsCommandList4*>(CommandList);
				Renderer::RenderRaytracedReflectionPass(RaytracingCommandList, CurrentFrame);
			}
		);
		Graph.AddPass("ReflectionAccumulationPass",
			{
				{ RaytracedReflection.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, RenderGraphAccess::Read},
				{ GBufferB.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, RenderGraphAccess::Read},
				{ DepthBuffer.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, RenderGraphAccess::Read},
				{ GBufferVelocity.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, RenderGraphAccess::Read},
				{ PrevHistory, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, RenderGraphAccess::Read},
				{ OutputHistory, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, RenderGraphAccess::Write},
				{ PrevDepth, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, RenderGraphAccess::Read},
				{ PrevNormal, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, RenderGraphAccess::Read}
			},
			[&, PrevSRV, OutputUAV, PrevDepthSRV, PrevNormalSRV](ID3D12GraphicsCommandList* CommandList)
			{
				ID3D12GraphicsCommandList4* RaytracingCommandList = static_cast<ID3D12GraphicsCommandList4*>(CommandList);
				Renderer::RenderReflectionAccumulationPass(RaytracingCommandList, CurrentFrame, PrevSRV, OutputUAV, PrevDepthSRV, PrevNormalSRV);
			}
		);
		Graph.AddPass("DepthHistoryCopyPass",
			{
				{ DepthBuffer.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, RenderGraphAccess::Read },
				{ OutputDepth, D3D12_RESOURCE_STATE_COPY_DEST, RenderGraphAccess::Write }
			},
			[&, OutputDepth](ID3D12GraphicsCommandList* CommandList)
			{
				CommandList->CopyResource(OutputDepth, DepthBuffer.Get());
			}
		);
		Graph.AddPass("NormalHistoryCopyPass",
			{
				{ GBufferB.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, RenderGraphAccess::Read },
				{ OutputNormal, D3D12_RESOURCE_STATE_COPY_DEST, RenderGraphAccess::Write }
			},
			[&, OutputNormal](ID3D12GraphicsCommandList* CommandList)
			{
				CommandList->CopyResource(OutputNormal, GBufferB.Get());
			}
		);
		Graph.AddPass("DeferredLightingPass",
			{
				{ GBufferA.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, RenderGraphAccess::Read},
				{ GBufferB.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, RenderGraphAccess::Read},
				{ GBufferC.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, RenderGraphAccess::Read},
				{ DepthBuffer.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, RenderGraphAccess::Read},
				{ RaytracedShadowMask.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, RenderGraphAccess::Read},
				{ OutputHistory, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, RenderGraphAccess::Read},
				{ SceneColor.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, RenderGraphAccess::Write}
			},
			[&, OutputSRV](ID3D12GraphicsCommandList* CommandList)
			{
				Renderer::RenderDeferredLightingPass(CommandList, CurrentFrame, &OutputSRV);
			}
		);
	}
	else if (CurrentRenderMode == RenderMode::E_Raytracing)
	{
		Graph.AddPass("RaytracingPass",
			{
				{ RaytracingOutput.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, RenderGraphAccess::Write}
			},
			[&](ID3D12GraphicsCommandList* CommandList)
			{
				ID3D12GraphicsCommandList4* RaytracingCommandList = static_cast<ID3D12GraphicsCommandList4*>(CommandList);
				Renderer::RenderRaytracingPass(RaytracingCommandList, CurrentFrame);
			}
		);
		Graph.AddPass("CopyRaytracingOutput",
			{
				{ RaytracingOutput.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, RenderGraphAccess::Read},
				{ SceneColor.Get(), D3D12_RESOURCE_STATE_COPY_DEST, RenderGraphAccess::Write}
			},
			[&](ID3D12GraphicsCommandList* CommandList)
			{
				CommandList->CopyResource(SceneColor.Get(), RaytracingOutput.Get());
			}
		);
	}
	
	const bool bRaster = CurrentRenderMode == RenderMode::E_Raster;

	ID3D12Resource* ToneMapInput = bRaster ? SSRSceneColor.Get() : SceneColor.Get();
	D3D12DescriptorHandle ToneMapInputSRV = bRaster ? SSRSceneColorSRV : SceneColorSRV;

	Graph.AddPass("ToneMapping",
		{
			{ ToneMapInput, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, RenderGraphAccess::Read}
		},
		[&](ID3D12GraphicsCommandList* CommandList)
		{
			CommandList->EndQuery(GPUTimeStampQueryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, StartIndex + 6);
			Renderer::RenderToneMapping(CommandList, CurrentFrame, ToneMapInputSRV);
			CommandList->EndQuery(GPUTimeStampQueryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, EndIndex + 6);
			CommandList->ResolveQueryData(GPUTimeStampQueryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, StartIndex + 6, 2, CurrentFrame.GPUTimeStampBuffer.Get(), sizeof(uint64_t) * 6);
		}
	);

	Graph.Compile();

	bool bGBufferSubmitted = false;
	bool bShadowSubmitted = false;
	std::exception_ptr RecordingError = nullptr;
	constexpr bool bParallelRecording = true;

	LARGE_INTEGER RecordingStart{};
	LARGE_INTEGER RecordingEnd{};

	double GBufferTime = 0.0;
	double ShadowTime = 0.0;
	MainRecordingTime = 0.0;

	QueryPerformanceCounter(&RecordingStart);
	try {
		Graph.Execute([&](const RenderGraphPass& Pass)->ID3D12GraphicsCommandList* {
			if (Pass.Name == "GBufferPass")
			{
				return CurrentFrame.GBufferPassCommand.Context.GetCommandList();
			}
			else if (Pass.Name == "ShadowPass")
			{
				return CurrentFrame.ShadowPassCommand.Context.GetCommandList();
			}
			return CommandContext.GetCommandList();
			},
			[&](const RenderGraphPass& Pass,
				ID3D12GraphicsCommandList* CommandList)
			{
				if(!bParallelRecording)
				{
					LARGE_INTEGER MainRecordingStart{};
					LARGE_INTEGER MainRecordingEnd{};
					
					QueryPerformanceCounter(&MainRecordingStart);
					Pass.Execute(CommandList);
					QueryPerformanceCounter(&MainRecordingEnd);

					GBufferTime = this->GBufferRecordingTime;
					ShadowTime = this->ShadowRecordingTime;	
					if(Pass.Name != "GBufferPass" && Pass.Name != "ShadowPass")
					{
						MainRecordingTime += static_cast<double>(MainRecordingEnd.QuadPart - MainRecordingStart.QuadPart) * 1000.0 / static_cast<double>(RecordingTimerFrequency.QuadPart);
					}
					
					return;
				}
				auto Job = [this, Execute = Pass.Execute, CommandList]()
					{
						Execute(CommandList);
					};
				// GBufferPass → GBufferWorker.Submit()
				// ShadowPass  → ShadowWorker.Submit()
				// 나머지      → 이 자리에서 Pass.Execute(CommandList)
				if (Pass.Name == "GBufferPass")
				{
					if (!GBufferWorker.Submit(std::move(Job)))
					{
						throw std::runtime_error("Failed to submit GBuffer recording job.");
					}
					bGBufferSubmitted = true;
					return;
				}
				else if (Pass.Name == "ShadowPass")
				{
					if (!ShadowWorker.Submit(std::move(Job)))
					{
						throw std::runtime_error("Failed to submit ShadowBuffer recording job.");
					}
					bShadowSubmitted = true;
					return;
				}
				else {
					LARGE_INTEGER MainRecordingStart{};
					LARGE_INTEGER MainRecordingEnd{};
					QueryPerformanceCounter(&MainRecordingStart);
					Pass.Execute(CommandList);
					QueryPerformanceCounter(&MainRecordingEnd);
					MainRecordingTime += static_cast<double>(MainRecordingEnd.QuadPart - MainRecordingStart.QuadPart) * 1000.0 / static_cast<double>(RecordingTimerFrequency.QuadPart);
				}
			},
			StateTracker);
	}
	catch (...) {
		RecordingError = std::current_exception();
	}

	LARGE_INTEGER WaitStart{};
	LARGE_INTEGER WaitEnd{};
	QueryPerformanceCounter(&WaitStart);
	if (bGBufferSubmitted)
	{
		try {
			GBufferWorker.Wait();
			GBufferTime = this->GBufferRecordingTime;
		}
		catch (...) {
			if (!RecordingError)
			{
				RecordingError = std::current_exception();
			}
		}
	}

	if (bShadowSubmitted)
	{
		try {
			ShadowWorker.Wait();
			ShadowTime = this->ShadowRecordingTime;
		}
		catch (...) {
			if (!RecordingError)
			{
				RecordingError = std::current_exception();
			}
		}
	}
	QueryPerformanceCounter(&WaitEnd);
	double WaitingMs = static_cast<double>(WaitEnd.QuadPart - WaitStart.QuadPart) * 1000.0 / static_cast<double>(RecordingTimerFrequency.QuadPart);

	// 제출한 Worker 작업을 모두 기다린 뒤 오류 전달
	if (RecordingError)
	{
		std::rethrow_exception(RecordingError);
	}

	CommandContext.Close();
	CurrentFrame.GBufferPassCommand.Context.Close();
	CurrentFrame.ShadowPassCommand.Context.Close();

	QueryPerformanceCounter(&RecordingEnd);
	
	double RecordingMS = static_cast<double>(RecordingEnd.QuadPart - RecordingStart.QuadPart) * 1000.0 / static_cast<double>(RecordingTimerFrequency.QuadPart);
	RecordingTimeSampleCount++;
	if ( RecordingTimeSampleCount > 120  && RecordingTimeSampleCount <= 720)
	{
		RecordingTimeSamples[RecordingTimeSampleCount - 121] = RecordingMS;
		GBufferTimeSamples[RecordingTimeSampleCount - 121] = GBufferTime;
		ShadowTimeSamples[RecordingTimeSampleCount - 121] = ShadowTime;
		MainTimeSamples[RecordingTimeSampleCount - 121] = MainRecordingTime;

		RecordingTimeSumMs += RecordingMS;
		WaitingTimeSumMs += WaitingMs;
		bRecording = true;
	}
	if (RecordingTimeSampleCount >= 720 && bRecording)
	{
		double AverageRecordingTime = RecordingTimeSumMs / static_cast<double>(RecordingTimeSampleCount - 120.0);
		double AverageGBufferTime = std::accumulate(GBufferTimeSamples.begin(), GBufferTimeSamples.end(), 0.0) / static_cast<double>(GBufferTimeSamples.size());
		double AverageShadowTime = std::accumulate(ShadowTimeSamples.begin(), ShadowTimeSamples.end(), 0.0) / static_cast<double>(ShadowTimeSamples.size());
		double AverageMainTime = std::accumulate(MainTimeSamples.begin(), MainTimeSamples.end(), 0.0) / static_cast<double>(MainTimeSamples.size());
		double AverageWaitingTime = WaitingTimeSumMs / static_cast<double>(RecordingTimeSampleCount - 120.0);

		sort(RecordingTimeSamples.begin(), RecordingTimeSamples.end());
		double MinRecordingTime = RecordingTimeSamples.front();
		double MaxRecordingTime = RecordingTimeSamples.back();
		double MedianRecordingTime = (RecordingTimeSamples[RecordingTimeSamples.size() / 2] + RecordingTimeSamples[RecordingTimeSamples.size() / 2 + 1]) / 2.0;
		
		RecordingTimingLog
			<< (bParallelRecording ? "Parallel" : "Sequential") << ','
			<< AverageRecordingTime << ','
			<< MinRecordingTime << ','
			<< MaxRecordingTime << ','
			<< MedianRecordingTime << ','
			<< AverageGBufferTime << ','
			<< AverageShadowTime << ','
			<< AverageMainTime << ','
			<< AverageWaitingTime << '\n';

		bRecording = false;
	}
	ID3D12CommandList* Lists[] =
	{
		GBufferPassCommand.Context.GetCommandList(),
		ShadowPassCommand.Context.GetCommandList(),
		CommandContext.GetCommandList()
	};
	CommandQueue.Execute(Lists, _countof(Lists));

	if (CurrentRenderMode == RenderMode::E_Hybrid)
	{
		if (ReflectionHistoryFrameCount < 64)
		{
			ReflectionHistoryFrameCount++;
		}
		ReflectionHistoryWriteIndex = 1 - ReflectionHistoryWriteIndex;
	}

	SwapChain.Present();
	PresentedFrameCount.fetch_add(1);

	Graph.Reset();

	UINT64 FenceValue = CommandQueue.Signal();
	if (FenceValue == 0)
	{
		return;
	}
	CurrentFrame.FenceValue = FenceValue;
	CurrentFrame.bGpuTimeStampPending = (CurrentRenderMode == RenderMode::E_Raster);
	
	PreviousWorldMatrices.clear();
	PreviousWorldMatrices.reserve(Objects.size());
	
	for (const RenderObject& Object : Objects)
	{
		PreviousWorldMatrices.emplace(Object.ObjectID, Object.World);
	}

	// 다음 프레임을 위해 PreviousViewProjection 갱신
	if (CurrentRenderMode == RenderMode::E_Hybrid)
	{
		DirectX::XMStoreFloat4x4(&PreviousReflectionViewProjection,	ViewProjection);
		bPrevReflectionViewProjection = true;
	}
}

bool Renderer::CreatePassCommandResources(PassCommandResources& Resources)
{
	HRESULT Result = Device.GetDevice()->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&Resources.Allocator));
	if (FAILED(Result))
	{
		return false;
	}

	if (!Resources.Context.Initialize(&Device, Resources.Allocator.Get()))
	{
		return false;
	}
	return true;
}

bool Renderer::CreateMainRootSignature()
{
	D3D12_DESCRIPTOR_RANGE SRVRange{};
	SRVRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	SRVRange.RegisterSpace = 0;
	SRVRange.NumDescriptors = 1;
	SRVRange.BaseShaderRegister = 0; //t0
	SRVRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	D3D12_DESCRIPTOR_RANGE MRRange{};
	MRRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	MRRange.RegisterSpace = 0;
	MRRange.NumDescriptors = 1;
	MRRange.BaseShaderRegister = 1; //t1
	MRRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	D3D12_DESCRIPTOR_RANGE NormalMapRange{};
	NormalMapRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	NormalMapRange.RegisterSpace = 0;
	NormalMapRange.NumDescriptors = 1;
	NormalMapRange.BaseShaderRegister = 2; //t2
	NormalMapRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	D3D12_DESCRIPTOR_RANGE ShadowMapRange{};
	ShadowMapRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	ShadowMapRange.RegisterSpace = 0;
	ShadowMapRange.NumDescriptors = 1;
	ShadowMapRange.BaseShaderRegister = 3; //t3
	ShadowMapRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	D3D12_ROOT_PARAMETER RootParameters[8]{};
	//Transform ConstantBuffer
	RootParameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
	RootParameters[0].Descriptor.ShaderRegister = 0; // b0
	RootParameters[0].Descriptor.RegisterSpace = 0;
	RootParameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

	//AlbedoTexture DescriptorTable
	RootParameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParameters[1].DescriptorTable.NumDescriptorRanges = 1;
	RootParameters[1].DescriptorTable.pDescriptorRanges = &SRVRange;
	RootParameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	//Material ConstantBuffer
	RootParameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
	RootParameters[2].Descriptor.ShaderRegister = 1; // b1
	RootParameters[2].Descriptor.RegisterSpace = 0;
	RootParameters[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	//DirectionalLight ConstantBuffer;
	RootParameters[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
	RootParameters[3].Descriptor.ShaderRegister = 2; // b2
	RootParameters[3].Descriptor.RegisterSpace = 0;
	RootParameters[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	//MRTexture DescriptorTable
	RootParameters[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParameters[4].DescriptorTable.NumDescriptorRanges = 1;
	RootParameters[4].DescriptorTable.pDescriptorRanges = &MRRange;
	RootParameters[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	//NormalMap Texture
	RootParameters[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParameters[5].DescriptorTable.NumDescriptorRanges = 1;
	RootParameters[5].DescriptorTable.pDescriptorRanges = &NormalMapRange;
	RootParameters[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	//DirectionalLight view matrix ConstantBuffer;
	RootParameters[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
	RootParameters[6].Descriptor.ShaderRegister = 3; // b3
	RootParameters[6].Descriptor.RegisterSpace = 0;
	RootParameters[6].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;

	//ShadowMap Texture
	RootParameters[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParameters[7].DescriptorTable.NumDescriptorRanges = 1;
	RootParameters[7].DescriptorTable.pDescriptorRanges = &ShadowMapRange;
	RootParameters[7].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	D3D12_STATIC_SAMPLER_DESC SamplerDesc[2]{};
	//MainPass Sampler
	SamplerDesc[0].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
	SamplerDesc[0].AddressU = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
	SamplerDesc[0].AddressV = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
	SamplerDesc[0].AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
	SamplerDesc[0].MipLODBias = 0.0f;
	SamplerDesc[0].MaxAnisotropy = 1;
	SamplerDesc[0].ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
	SamplerDesc[0].BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_BLACK;
	SamplerDesc[0].MinLOD = 0.0f;
	SamplerDesc[0].MaxLOD = D3D12_FLOAT32_MAX;
	SamplerDesc[0].ShaderRegister = 0; ///s0
	SamplerDesc[0].RegisterSpace = 0;
	SamplerDesc[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	//ShadowMap용 Sampler
	SamplerDesc[1].Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
	SamplerDesc[1].AddressU = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
	SamplerDesc[1].AddressV = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
	SamplerDesc[1].AddressW = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
	SamplerDesc[1].MipLODBias = 0.0f;
	SamplerDesc[1].MaxAnisotropy = 1;
	SamplerDesc[1].ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
	SamplerDesc[1].BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_WHITE;  //sampling범위밖을 depth = 1로 설정해서 범위 밖은 그림자가 안생기게함
	SamplerDesc[1].MinLOD = 0.0f;	
	SamplerDesc[1].MaxLOD = D3D12_FLOAT32_MAX;	
	SamplerDesc[1].ShaderRegister = 1; //s1
	SamplerDesc[1].RegisterSpace = 0;
	SamplerDesc[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	D3D12_ROOT_SIGNATURE_DESC RootDesc;
	RootDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
	RootDesc.NumParameters = 8;
	RootDesc.NumStaticSamplers = 2;
	RootDesc.pParameters = RootParameters;
	RootDesc.pStaticSamplers = SamplerDesc;

	ID3DBlob* SerializedRootSignature;
	ID3DBlob* ErrorBlob;
	if (FAILED(D3D12SerializeRootSignature(&RootDesc, D3D_ROOT_SIGNATURE_VERSION_1_0, &SerializedRootSignature, &ErrorBlob)))
	{
		if (ErrorBlob)
		{
			OutputDebugStringA(static_cast<const char*>(ErrorBlob->GetBufferPointer()));
		}
		return false;
	}

	if (FAILED(Device.GetDevice()->CreateRootSignature(0, SerializedRootSignature->GetBufferPointer(), SerializedRootSignature->GetBufferSize(), IID_PPV_ARGS(&MainRootSignature))))
	{
		return false;
	}

	return true;
}

bool Renderer::CreateShadowRootSignature()
{
	D3D12_DESCRIPTOR_RANGE SRVRange{};
	SRVRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	SRVRange.RegisterSpace = 0;
	SRVRange.NumDescriptors = 1;
	SRVRange.BaseShaderRegister = 0; //t0
	SRVRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	D3D12_ROOT_PARAMETER RootParameters[4]{};
	//ShadowObject ConstantBuffer
	RootParameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
	RootParameters[0].Descriptor.ShaderRegister = 0; // b0
	RootParameters[0].Descriptor.RegisterSpace = 0;
	RootParameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;

	//ShadowPass ConstantBuffer
	RootParameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
	RootParameters[1].Descriptor.ShaderRegister = 1; // b1
	RootParameters[1].Descriptor.RegisterSpace = 0;
	RootParameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;

	//AlbedoTexture SRV
	RootParameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParameters[2].DescriptorTable.NumDescriptorRanges = 1;
	RootParameters[2].DescriptorTable.pDescriptorRanges = &SRVRange;
	RootParameters[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	//Material ConstantBuffer
	RootParameters[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
	RootParameters[3].Descriptor.ShaderRegister = 2;
	RootParameters[3].Descriptor.RegisterSpace = 0;
	RootParameters[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	D3D12_STATIC_SAMPLER_DESC SamplerDesc{};
	SamplerDesc.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
	SamplerDesc.AddressU = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
	SamplerDesc.AddressV = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
	SamplerDesc.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
	SamplerDesc.MipLODBias = 0.0f;
	SamplerDesc.MaxAnisotropy = 1;
	SamplerDesc.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
	SamplerDesc.BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_BLACK;
	SamplerDesc.MinLOD = 0.0f;
	SamplerDesc.MaxLOD = D3D12_FLOAT32_MAX;
	SamplerDesc.ShaderRegister = 0; ///s0
	SamplerDesc.RegisterSpace = 0;
	SamplerDesc.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	D3D12_ROOT_SIGNATURE_DESC RootDesc{};
	RootDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
	RootDesc.NumParameters = _countof(RootParameters);
	RootDesc.NumStaticSamplers = 1;
	RootDesc.pParameters = RootParameters;
	RootDesc.pStaticSamplers = &SamplerDesc;

	ID3DBlob* SerializedRootSignature;
	ID3DBlob* ErrorBlob;
	if (FAILED(D3D12SerializeRootSignature(&RootDesc, D3D_ROOT_SIGNATURE_VERSION_1_0, &SerializedRootSignature, &ErrorBlob)))
	{
		if (ErrorBlob)
		{
			OutputDebugStringA(static_cast<const char*>(ErrorBlob->GetBufferPointer()));
		}
		return false;
	}

	if (FAILED(Device.GetDevice()->CreateRootSignature(0, SerializedRootSignature->GetBufferPointer(), SerializedRootSignature->GetBufferSize(), IID_PPV_ARGS(&ShadowRootSignature))))
	{
		return false;
	}

	return true;
}

bool Renderer::CreateShadowPipelineState()
{
	D3D12_SHADER_BYTECODE VS;
	D3D12_SHADER_BYTECODE PS;
	VS.pShaderBytecode = ShadowVertexShader->GetBufferPointer();
	VS.BytecodeLength = ShadowVertexShader->GetBufferSize();

	PS.pShaderBytecode = ShadowPixelShader->GetBufferPointer();
	PS.BytecodeLength = ShadowPixelShader->GetBufferSize();

	D3D12_INPUT_ELEMENT_DESC InputLayout[] = {
		{
			"POSITION",
			0,
			DXGI_FORMAT_R32G32B32_FLOAT,
			0,
			0,
			D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,
			0
		},
		{
			"TEXCOORD",
			0,
			DXGI_FORMAT_R32G32_FLOAT,
			0,
			28,
			D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,
			0
		}
	};

	D3D12_GRAPHICS_PIPELINE_STATE_DESC PipelineStateDesc{};
	PipelineStateDesc.pRootSignature = ShadowRootSignature.Get();
	PipelineStateDesc.VS = VS;
	PipelineStateDesc.PS = PS;
	PipelineStateDesc.InputLayout.NumElements = 2;
	PipelineStateDesc.InputLayout.pInputElementDescs = InputLayout;
	PipelineStateDesc.NodeMask = 0;
	PipelineStateDesc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;
	PipelineStateDesc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
	PipelineStateDesc.RasterizerState.MultisampleEnable = false;
	PipelineStateDesc.RasterizerState.DepthClipEnable = TRUE;
	PipelineStateDesc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
	PipelineStateDesc.BlendState.RenderTarget[0].BlendEnable = FALSE;
	PipelineStateDesc.BlendState.RenderTarget[0].LogicOpEnable = FALSE;
	PipelineStateDesc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
	PipelineStateDesc.DepthStencilState.DepthEnable = true;
	PipelineStateDesc.DepthStencilState.StencilEnable = false;
	PipelineStateDesc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
	PipelineStateDesc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
	PipelineStateDesc.DSVFormat = DXGI_FORMAT_D32_FLOAT;
	PipelineStateDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
	PipelineStateDesc.NumRenderTargets = 0;
	PipelineStateDesc.SampleDesc.Count = 1;
	PipelineStateDesc.SampleDesc.Quality = 0;
	PipelineStateDesc.SampleMask = UINT_MAX;

	if (FAILED(Device.GetDevice()->CreateGraphicsPipelineState(&PipelineStateDesc, IID_PPV_ARGS(&ShadowPipelineState))))
	{
		return false;
	}
	return true;
}

bool Renderer::CreateGBufferRootSignature()
{
	D3D12_DESCRIPTOR_RANGE SRVRange{};
	SRVRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	SRVRange.RegisterSpace = 0;
	SRVRange.NumDescriptors = 1;
	SRVRange.BaseShaderRegister = 0; //t0
	SRVRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	D3D12_DESCRIPTOR_RANGE MRRange{};
	MRRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	MRRange.RegisterSpace = 0;
	MRRange.NumDescriptors = 1;
	MRRange.BaseShaderRegister = 1; //t1
	MRRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	D3D12_DESCRIPTOR_RANGE NormalMapRange{};
	NormalMapRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	NormalMapRange.RegisterSpace = 0;
	NormalMapRange.NumDescriptors = 1;
	NormalMapRange.BaseShaderRegister = 2; //t2
	NormalMapRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	D3D12_ROOT_PARAMETER RootParameters[6]{};
	//Transform ConstantBuffer ->Object ConstantBuffer
	RootParameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
	RootParameters[0].Descriptor.ShaderRegister = 0; // b0
	RootParameters[0].Descriptor.RegisterSpace = 0;
	RootParameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
	//SceneConstantBuffer
	RootParameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
	RootParameters[1].Descriptor.ShaderRegister = 1; // b1
	RootParameters[1].Descriptor.RegisterSpace = 0;
	RootParameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
	//AlbedoTexture DescriptorTable
	RootParameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParameters[2].DescriptorTable.NumDescriptorRanges = 1;
	RootParameters[2].DescriptorTable.pDescriptorRanges = &SRVRange;
	RootParameters[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	//Material ConstantBuffer
	RootParameters[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
	RootParameters[3].Descriptor.ShaderRegister = 2; // b2
	RootParameters[3].Descriptor.RegisterSpace = 0;
	RootParameters[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	//MRTexture DescriptorTable
	RootParameters[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParameters[4].DescriptorTable.NumDescriptorRanges = 1;
	RootParameters[4].DescriptorTable.pDescriptorRanges = &MRRange;
	RootParameters[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	//NormalMap Texture
	RootParameters[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParameters[5].DescriptorTable.NumDescriptorRanges = 1;
	RootParameters[5].DescriptorTable.pDescriptorRanges = &NormalMapRange;
	RootParameters[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	D3D12_STATIC_SAMPLER_DESC SamplerDesc{};
	//GBuffer Sampler
	SamplerDesc.Filter = D3D12_FILTER_ANISOTROPIC;
	SamplerDesc.AddressU = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
	SamplerDesc.AddressV = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
	SamplerDesc.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
	SamplerDesc.MipLODBias = 0.0f;
	SamplerDesc.MaxAnisotropy = 8;
	SamplerDesc.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
	SamplerDesc.BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_BLACK;
	SamplerDesc.MinLOD = 0.0f;
	SamplerDesc.MaxLOD = D3D12_FLOAT32_MAX;
	SamplerDesc.ShaderRegister = 0; ///s0
	SamplerDesc.RegisterSpace = 0;
	SamplerDesc.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;


	D3D12_ROOT_SIGNATURE_DESC RootDesc;
	RootDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
	RootDesc.NumParameters = _countof(RootParameters);
	RootDesc.NumStaticSamplers = 1;
	RootDesc.pParameters = RootParameters;
	RootDesc.pStaticSamplers = &SamplerDesc;

	ID3DBlob* SerializedRootSignature;
	ID3DBlob* ErrorBlob;
	if (FAILED(D3D12SerializeRootSignature(&RootDesc, D3D_ROOT_SIGNATURE_VERSION_1_0, &SerializedRootSignature, &ErrorBlob)))
	{
		if (ErrorBlob)
		{
			OutputDebugStringA(static_cast<const char*>(ErrorBlob->GetBufferPointer()));
		}
		return false;
	}

	if (FAILED(Device.GetDevice()->CreateRootSignature(0, SerializedRootSignature->GetBufferPointer(), SerializedRootSignature->GetBufferSize(), IID_PPV_ARGS(&GBufferRootSignature))))
	{
		return false;
	}

	return true;
}

bool Renderer::CreateGBufferPipelineState()
{
	D3D12_SHADER_BYTECODE VS;
	D3D12_SHADER_BYTECODE PS;
	VS.pShaderBytecode = GBufferVertexShader->GetBufferPointer();
	VS.BytecodeLength = GBufferVertexShader->GetBufferSize();

	PS.pShaderBytecode = GBufferPixelShader->GetBufferPointer();
	PS.BytecodeLength = GBufferPixelShader->GetBufferSize();

	D3D12_INPUT_ELEMENT_DESC InputLayout[] = {
		{
			"POSITION",
			0,
			DXGI_FORMAT_R32G32B32_FLOAT,
			0,
			0,
			D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,
			0
		},
		{
			"COLOR",
			0,
			DXGI_FORMAT_R32G32B32A32_FLOAT,
			0,
			12,
			D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,
			0
		},
		{
			"TEXCOORD",
			0,
			DXGI_FORMAT_R32G32_FLOAT,
			0,
			28,
			D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,
			0
		},
		{
			"NORMAL",
			0,
			DXGI_FORMAT_R32G32B32_FLOAT,
			0,
			36,
			D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,
			0
		},
		{
			"TANGENT",
			0,
			DXGI_FORMAT_R32G32B32A32_FLOAT,
			0,
			48,
			D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,
			0
		}
	};

	D3D12_GRAPHICS_PIPELINE_STATE_DESC PipelineStateDesc{};
	PipelineStateDesc.pRootSignature = GBufferRootSignature.Get();
	PipelineStateDesc.VS = VS;
	PipelineStateDesc.PS = PS;
	PipelineStateDesc.InputLayout.NumElements = 5;
	PipelineStateDesc.InputLayout.pInputElementDescs = InputLayout;
	PipelineStateDesc.NodeMask = 0;
	PipelineStateDesc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;
	PipelineStateDesc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
	PipelineStateDesc.RasterizerState.MultisampleEnable = false;
	PipelineStateDesc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
	PipelineStateDesc.RasterizerState.DepthClipEnable = TRUE;
	PipelineStateDesc.BlendState.RenderTarget[0].BlendEnable = FALSE;
	PipelineStateDesc.BlendState.RenderTarget[0].LogicOpEnable = FALSE;
	PipelineStateDesc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
	PipelineStateDesc.DepthStencilState.DepthEnable = true;
	PipelineStateDesc.DepthStencilState.StencilEnable = false;
	PipelineStateDesc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
	PipelineStateDesc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
	PipelineStateDesc.DSVFormat = DXGI_FORMAT_D32_FLOAT;
	PipelineStateDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
	PipelineStateDesc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
	PipelineStateDesc.RTVFormats[1] = DXGI_FORMAT_R16G16B16A16_FLOAT;
	PipelineStateDesc.RTVFormats[2] = DXGI_FORMAT_R8G8B8A8_UNORM;
	PipelineStateDesc.RTVFormats[3] = DXGI_FORMAT_R16G16B16A16_FLOAT;
	PipelineStateDesc.NumRenderTargets = 4;
	PipelineStateDesc.SampleDesc.Count = 1;
	PipelineStateDesc.SampleDesc.Quality = 0;
	PipelineStateDesc.SampleMask = UINT_MAX;

	if (FAILED(Device.GetDevice()->CreateGraphicsPipelineState(&PipelineStateDesc, IID_PPV_ARGS(&GBufferPipelineState))))
	{
		return false;
	}
	return true;
}

bool Renderer::CreateDeferredLightingRootSignature()
{
	D3D12_DESCRIPTOR_RANGE SRVRange{};
	SRVRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	SRVRange.RegisterSpace = 0;
	SRVRange.NumDescriptors = 4;
	SRVRange.BaseShaderRegister = 0; //t0 ~ t3
	SRVRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	D3D12_DESCRIPTOR_RANGE ShadowRange{};
	ShadowRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	ShadowRange.RegisterSpace = 0;
	ShadowRange.NumDescriptors = 1;
	ShadowRange.BaseShaderRegister = 4; //t4 
	ShadowRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	D3D12_DESCRIPTOR_RANGE ReflectionRange{};
	ReflectionRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	ReflectionRange.RegisterSpace = 0;
	ReflectionRange.NumDescriptors = 1;
	ReflectionRange.BaseShaderRegister = 5; //t5
	ReflectionRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	D3D12_DESCRIPTOR_RANGE PointShadowRange{};
	PointShadowRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	PointShadowRange.RegisterSpace = 0;
	PointShadowRange.NumDescriptors = 1;
	PointShadowRange.BaseShaderRegister = 6; //t6
	PointShadowRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	D3D12_DESCRIPTOR_RANGE PointLightBufferRange{};
	PointLightBufferRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	PointLightBufferRange.RegisterSpace = 0;
	PointLightBufferRange.NumDescriptors = 1;
	PointLightBufferRange.BaseShaderRegister = 7; //t7
	PointLightBufferRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	D3D12_ROOT_PARAMETER RootParams[10]{};
	RootParams[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParams[0].DescriptorTable.NumDescriptorRanges = 1;
	RootParams[0].DescriptorTable.pDescriptorRanges = &SRVRange;
	RootParams[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
	
	RootParams[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
	RootParams[1].Descriptor.RegisterSpace = 0;
	RootParams[1].Descriptor.ShaderRegister = 0; //b0
	RootParams[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	RootParams[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
	RootParams[2].Descriptor.RegisterSpace = 0;
	RootParams[2].Descriptor.ShaderRegister = 1; //b1
	RootParams[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	RootParams[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
	RootParams[3].Descriptor.RegisterSpace = 0;
	RootParams[3].Descriptor.ShaderRegister = 2; //b2
	RootParams[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	RootParams[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParams[4].DescriptorTable.NumDescriptorRanges = 1;
	RootParams[4].DescriptorTable.pDescriptorRanges = &ShadowRange;
	RootParams[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	RootParams[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
	RootParams[5].Constants.RegisterSpace = 0;
	RootParams[5].Constants.ShaderRegister = 3; //b3
	RootParams[5].Constants.Num32BitValues = 1;
	RootParams[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	RootParams[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParams[6].DescriptorTable.NumDescriptorRanges = 1;
	RootParams[6].DescriptorTable.pDescriptorRanges = &ReflectionRange;
	RootParams[6].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	RootParams[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
	RootParams[7].Descriptor.RegisterSpace = 0;
	RootParams[7].Descriptor.ShaderRegister = 4; //b4
	RootParams[7].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	RootParams[8].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParams[8].DescriptorTable.NumDescriptorRanges = 1;
	RootParams[8].DescriptorTable.pDescriptorRanges = &PointShadowRange; //t6
	RootParams[8].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	RootParams[9].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParams[9].DescriptorTable.NumDescriptorRanges = 1;
	RootParams[9].DescriptorTable.pDescriptorRanges = &PointLightBufferRange; //t7
	RootParams[9].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	D3D12_STATIC_SAMPLER_DESC GBufferSamplerDesc{};
	//GBuffer Sampler
	GBufferSamplerDesc.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
	GBufferSamplerDesc.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
	GBufferSamplerDesc.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
	GBufferSamplerDesc.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
	GBufferSamplerDesc.MipLODBias = 0.0f;
	GBufferSamplerDesc.MaxAnisotropy = 1;
	GBufferSamplerDesc.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
	GBufferSamplerDesc.BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_BLACK;
	GBufferSamplerDesc.MinLOD = 0.0f;
	GBufferSamplerDesc.MaxLOD = D3D12_FLOAT32_MAX;
	GBufferSamplerDesc.ShaderRegister = 0; ///s0
	GBufferSamplerDesc.RegisterSpace = 0;
	GBufferSamplerDesc.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	D3D12_STATIC_SAMPLER_DESC ShadowSamplerDesc{};
	//Shadow Sampler
	ShadowSamplerDesc.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
	ShadowSamplerDesc.AddressU = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
	ShadowSamplerDesc.AddressV = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
	ShadowSamplerDesc.AddressW = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
	ShadowSamplerDesc.MipLODBias = 0.0f;
	ShadowSamplerDesc.MaxAnisotropy = 1;
	ShadowSamplerDesc.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
	ShadowSamplerDesc.BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_WHITE;
	ShadowSamplerDesc.MinLOD = 0.0f;
	ShadowSamplerDesc.MaxLOD = D3D12_FLOAT32_MAX;
	ShadowSamplerDesc.ShaderRegister = 1; ///s1
	ShadowSamplerDesc.RegisterSpace = 0;
	ShadowSamplerDesc.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	D3D12_STATIC_SAMPLER_DESC SamplerDesc[2]{ GBufferSamplerDesc, ShadowSamplerDesc };

	D3D12_ROOT_SIGNATURE_DESC RootDesc{};
	RootDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
	RootDesc.NumParameters = _countof(RootParams);
	RootDesc.NumStaticSamplers = 2;
	RootDesc.pParameters = RootParams;
	RootDesc.pStaticSamplers = SamplerDesc;

	Microsoft::WRL::ComPtr<ID3DBlob> SerializedRootSignature;
	Microsoft::WRL::ComPtr<ID3DBlob> ErrorBlob;
	if (FAILED(D3D12SerializeRootSignature(&RootDesc, D3D_ROOT_SIGNATURE_VERSION_1_0, &SerializedRootSignature, &ErrorBlob)))
	{
		if (ErrorBlob)
		{
			OutputDebugStringA(static_cast<const char*>(ErrorBlob->GetBufferPointer()));
		}
		return false;
	}

	if (FAILED(Device.GetDevice()->CreateRootSignature(0, SerializedRootSignature->GetBufferPointer(), SerializedRootSignature->GetBufferSize(), IID_PPV_ARGS(&DeferredLightingRootSignature))))
	{
		return false;
	}

	return true;
}

bool Renderer::CreateDeferredLightingPipelineState()
{
	D3D12_SHADER_BYTECODE VS;
	D3D12_SHADER_BYTECODE PS;
	VS.pShaderBytecode = DeferredLightingVertexShader->GetBufferPointer();
	VS.BytecodeLength = DeferredLightingVertexShader->GetBufferSize();

	PS.pShaderBytecode = DeferredLightingPixelShader->GetBufferPointer();
	PS.BytecodeLength = DeferredLightingPixelShader->GetBufferSize();

	D3D12_GRAPHICS_PIPELINE_STATE_DESC PipelineStateDesc{};
	PipelineStateDesc.pRootSignature = DeferredLightingRootSignature.Get();
	PipelineStateDesc.VS = VS;
	PipelineStateDesc.PS = PS;
	PipelineStateDesc.InputLayout.NumElements = 0;
	PipelineStateDesc.InputLayout.pInputElementDescs = nullptr;
	PipelineStateDesc.NodeMask = 0;
	PipelineStateDesc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;
	PipelineStateDesc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
	PipelineStateDesc.RasterizerState.MultisampleEnable = false;
	PipelineStateDesc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
	PipelineStateDesc.RasterizerState.DepthClipEnable = TRUE;
	PipelineStateDesc.BlendState.RenderTarget[0].BlendEnable = FALSE;
	PipelineStateDesc.BlendState.RenderTarget[0].LogicOpEnable = FALSE;
	PipelineStateDesc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
	PipelineStateDesc.DepthStencilState.DepthEnable = false;
	PipelineStateDesc.DepthStencilState.StencilEnable = false;
	PipelineStateDesc.DSVFormat = DXGI_FORMAT_UNKNOWN;
	PipelineStateDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
	PipelineStateDesc.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
	PipelineStateDesc.NumRenderTargets = 1;
	PipelineStateDesc.SampleDesc.Count = 1;
	PipelineStateDesc.SampleDesc.Quality = 0;
	PipelineStateDesc.SampleMask = UINT_MAX;

	if (FAILED(Device.GetDevice()->CreateGraphicsPipelineState(&PipelineStateDesc, IID_PPV_ARGS(&DeferredLightingPipelineState))))
	{
		return false;
	}
	return true;
}

bool Renderer::CreateSSRRootSignature()
{
	D3D12_DESCRIPTOR_RANGE SceneColorRange{};
	SceneColorRange.NumDescriptors = 1;
	SceneColorRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	SceneColorRange.RegisterSpace = 0;
	SceneColorRange.BaseShaderRegister = 0; //t0 SceneColor texture
	SceneColorRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	D3D12_DESCRIPTOR_RANGE GBufferRange{};
	GBufferRange.NumDescriptors = 4;
	GBufferRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	GBufferRange.RegisterSpace = 0;
	GBufferRange.BaseShaderRegister = 1; //t1 Normal texture
	GBufferRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	D3D12_ROOT_PARAMETER RootParams[3]{};

	RootParams[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParams[0].DescriptorTable.NumDescriptorRanges = 1;
	RootParams[0].DescriptorTable.pDescriptorRanges = &SceneColorRange;
	RootParams[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	RootParams[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParams[1].DescriptorTable.NumDescriptorRanges = 1;
	RootParams[1].DescriptorTable.pDescriptorRanges = &GBufferRange;
	RootParams[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	RootParams[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
	RootParams[2].Constants.RegisterSpace = 0;
	RootParams[2].Constants.ShaderRegister = 0; //b0
	RootParams[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	D3D12_STATIC_SAMPLER_DESC SamplerDesc[2]{};
	for (int i = 0; i < 2; i++)
	{
		SamplerDesc[i].Filter = i == 0 ? D3D12_FILTER_MIN_MAG_MIP_POINT : D3D12_FILTER_MIN_MAG_MIP_LINEAR;
		SamplerDesc[i].AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
		SamplerDesc[i].AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
		SamplerDesc[i].AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
		SamplerDesc[i].MipLODBias = 0.0f;
		SamplerDesc[i].MaxAnisotropy = 1;
		SamplerDesc[i].ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
		SamplerDesc[i].BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_BLACK;
		SamplerDesc[i].MinLOD = 0.0f;
		SamplerDesc[i].MaxLOD = D3D12_FLOAT32_MAX;
		SamplerDesc[i].ShaderRegister = i; ///s0, s1
		SamplerDesc[i].RegisterSpace = 0;
		SamplerDesc[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
	}

	D3D12_ROOT_SIGNATURE_DESC RootDesc{};
	RootDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
	RootDesc.NumParameters = 3;
	RootDesc.NumStaticSamplers = 2;
	RootDesc.pParameters = RootParams;
	RootDesc.pStaticSamplers = SamplerDesc;

	Microsoft::WRL::ComPtr<ID3DBlob> SerializedRootSignature;
	Microsoft::WRL::ComPtr<ID3DBlob> ErrorBlob;
	if (FAILED(D3D12SerializeRootSignature(&RootDesc, D3D_ROOT_SIGNATURE_VERSION_1_0, &SerializedRootSignature, &ErrorBlob)))
	{
		if (ErrorBlob)
		{
			OutputDebugStringA(static_cast<const char*>(ErrorBlob->GetBufferPointer()));
		}
		return false;
	}

	if (FAILED(Device.GetDevice()->CreateRootSignature(0, SerializedRootSignature->GetBufferPointer(), SerializedRootSignature->GetBufferSize(), IID_PPV_ARGS(&SSRRootSignature))))
	{
		return false;
	}

	return true;
}

bool Renderer::CreateSSRPipelineState()
{
	D3D12_SHADER_BYTECODE VS;
	D3D12_SHADER_BYTECODE PS;
	VS.pShaderBytecode = SSRVertexShader->GetBufferPointer();
	VS.BytecodeLength = SSRVertexShader->GetBufferSize();

	PS.pShaderBytecode = SSRPixelShader->GetBufferPointer();
	PS.BytecodeLength = SSRPixelShader->GetBufferSize();

	D3D12_GRAPHICS_PIPELINE_STATE_DESC PipelineStateDesc{};
	PipelineStateDesc.pRootSignature = SSRRootSignature.Get();
	PipelineStateDesc.VS = VS;
	PipelineStateDesc.PS = PS;
	PipelineStateDesc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
	PipelineStateDesc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
	PipelineStateDesc.RasterizerState.DepthClipEnable = TRUE;

	PipelineStateDesc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;

	PipelineStateDesc.DepthStencilState.DepthEnable = FALSE;
	PipelineStateDesc.DepthStencilState.StencilEnable = FALSE;

	PipelineStateDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;

	PipelineStateDesc.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
	PipelineStateDesc.NumRenderTargets = 1;

	PipelineStateDesc.SampleDesc.Count = 1;
	PipelineStateDesc.SampleMask = UINT_MAX;

	HRESULT Result = Device.GetDevice()->CreateGraphicsPipelineState(&PipelineStateDesc, IID_PPV_ARGS(&SSRPipelineState));
	if (FAILED(Result))
	{
		return false;
	}

	return true;
}

bool Renderer::CreateMipRootSignature()
{
	D3D12_DESCRIPTOR_RANGE Ranges[2]{};
	Ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	Ranges[0].NumDescriptors = 1;
	Ranges[0].BaseShaderRegister = 0;
	Ranges[0].RegisterSpace = 0;
	Ranges[0].OffsetInDescriptorsFromTableStart = 0;

	Ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
	Ranges[1].NumDescriptors = 1;
	Ranges[1].BaseShaderRegister = 0;
	Ranges[1].RegisterSpace = 0;
	Ranges[1].OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	D3D12_ROOT_PARAMETER RootParameter[2]{};
	RootParameter[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParameter[0].DescriptorTable.NumDescriptorRanges = 2;
	RootParameter[0].DescriptorTable.pDescriptorRanges = Ranges;
	RootParameter[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

	RootParameter[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
	RootParameter[1].Constants.RegisterSpace = 0;
	RootParameter[1].Constants.ShaderRegister = 0;
	RootParameter[1].Constants.Num32BitValues = 1;
	RootParameter[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

	D3D12_ROOT_SIGNATURE_DESC RootDesc{};
	RootDesc.NumParameters = _countof(RootParameter);
	RootDesc.pParameters = RootParameter;
	RootDesc.NumStaticSamplers = 0;
	RootDesc.pStaticSamplers = nullptr;
	RootDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

	Microsoft::WRL::ComPtr<ID3DBlob> Serialized;
	Microsoft::WRL::ComPtr<ID3DBlob> Error;

	if (FAILED(D3D12SerializeRootSignature(&RootDesc, D3D_ROOT_SIGNATURE_VERSION_1_0, &Serialized, &Error)))
	{
		if (Error)
		{
			OutputDebugStringA(static_cast<const char*>(Error->GetBufferPointer()));
		}

		return false;
	}

	if (FAILED(Device.GetDevice()->CreateRootSignature(0, Serialized->GetBufferPointer(), Serialized->GetBufferSize(), IID_PPV_ARGS(&MipRootSignature))))
	{
		return false;
	}

	return true;
}

bool Renderer::CreateMipPipelineState()
{
	D3D12_COMPUTE_PIPELINE_STATE_DESC CSDesc{};
	CSDesc.pRootSignature = MipRootSignature.Get();
	CSDesc.CS.pShaderBytecode = MipComputeShader->GetBufferPointer();
	CSDesc.CS.BytecodeLength = MipComputeShader->GetBufferSize();
	CSDesc.NodeMask = 0;
	CSDesc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;

	HRESULT Result = Device.GetDevice()->CreateComputePipelineState(&CSDesc, IID_PPV_ARGS(&MipPipelineState));
	if (FAILED(Result))
	{
		return false;
	}
	return true;
}

bool Renderer::CreateToneMappingRootSignature()
{
	D3D12_DESCRIPTOR_RANGE SRVRange{};
	SRVRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	SRVRange.RegisterSpace = 0;
	SRVRange.NumDescriptors = 1;
	SRVRange.BaseShaderRegister = 0; //t0
	SRVRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	D3D12_ROOT_PARAMETER RootParam[2]{};
	RootParam[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParam[0].DescriptorTable.NumDescriptorRanges = 1;
	RootParam[0].DescriptorTable.pDescriptorRanges = &SRVRange;
	RootParam[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	RootParam[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
	RootParam[1].Constants.RegisterSpace = 0;
	RootParam[1].Constants.ShaderRegister = 0;
	RootParam[1].Constants.Num32BitValues = 1;
	RootParam[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	D3D12_STATIC_SAMPLER_DESC SamplerDesc{};
	SamplerDesc.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
	SamplerDesc.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
	SamplerDesc.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
	SamplerDesc.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
	SamplerDesc.MipLODBias = 0.0f;
	SamplerDesc.MaxAnisotropy = 1;
	SamplerDesc.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
	SamplerDesc.BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_BLACK;
	SamplerDesc.MinLOD = 0.0f;
	SamplerDesc.MaxLOD = D3D12_FLOAT32_MAX;
	SamplerDesc.ShaderRegister = 0; ///s0
	SamplerDesc.RegisterSpace = 0;
	SamplerDesc.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	D3D12_ROOT_SIGNATURE_DESC RootDesc{};
	RootDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
	RootDesc.NumParameters = 2;
	RootDesc.NumStaticSamplers = 1;
	RootDesc.pParameters = RootParam;
	RootDesc.pStaticSamplers = &SamplerDesc;

	Microsoft::WRL::ComPtr<ID3DBlob> SerializedRootSignature;
	Microsoft::WRL::ComPtr<ID3DBlob> ErrorBlob;
	if (FAILED(D3D12SerializeRootSignature(&RootDesc, D3D_ROOT_SIGNATURE_VERSION_1_0, &SerializedRootSignature, &ErrorBlob)))
	{
		if (ErrorBlob)
		{
			OutputDebugStringA(static_cast<const char*>(ErrorBlob->GetBufferPointer()));
		}
		return false;
	}

	if (FAILED(Device.GetDevice()->CreateRootSignature(0, SerializedRootSignature->GetBufferPointer(), SerializedRootSignature->GetBufferSize(), IID_PPV_ARGS(&ToneMappingRootSignature))))
	{
		return false;
	}

	return true;
}

bool Renderer::CreateToneMappingPipelineState()
{
	D3D12_SHADER_BYTECODE VS;
	D3D12_SHADER_BYTECODE PS;
	VS.pShaderBytecode = ToneMappingVertexShader->GetBufferPointer();
	VS.BytecodeLength = ToneMappingVertexShader->GetBufferSize();

	PS.pShaderBytecode = ToneMappingPixelShader->GetBufferPointer();
	PS.BytecodeLength = ToneMappingPixelShader->GetBufferSize();

	D3D12_GRAPHICS_PIPELINE_STATE_DESC PipelineStateDesc{};
	PipelineStateDesc.pRootSignature = ToneMappingRootSignature.Get();
	PipelineStateDesc.VS = VS;
	PipelineStateDesc.PS = PS;
	PipelineStateDesc.InputLayout.NumElements = 0;
	PipelineStateDesc.InputLayout.pInputElementDescs = nullptr;
	PipelineStateDesc.NodeMask = 0;
	PipelineStateDesc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;
	PipelineStateDesc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
	PipelineStateDesc.RasterizerState.MultisampleEnable = false;
	PipelineStateDesc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
	PipelineStateDesc.RasterizerState.DepthClipEnable = TRUE;
	PipelineStateDesc.BlendState.RenderTarget[0].BlendEnable = FALSE;
	PipelineStateDesc.BlendState.RenderTarget[0].LogicOpEnable = FALSE;
	PipelineStateDesc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
	PipelineStateDesc.DepthStencilState.DepthEnable = false;
	PipelineStateDesc.DepthStencilState.StencilEnable = false;
	PipelineStateDesc.DSVFormat = DXGI_FORMAT_UNKNOWN;
	PipelineStateDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
	PipelineStateDesc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
	PipelineStateDesc.NumRenderTargets = 1;
	PipelineStateDesc.SampleDesc.Count = 1;
	PipelineStateDesc.SampleDesc.Quality = 0;
	PipelineStateDesc.SampleMask = UINT_MAX;

	if (FAILED(Device.GetDevice()->CreateGraphicsPipelineState(&PipelineStateDesc, IID_PPV_ARGS(&ToneMappingPipelineState))))
	{
		return false;
	}
	return true;
}

bool Renderer::CreateReflectionAccumulationRootSignature()
{
	D3D12_DESCRIPTOR_RANGE ReflectionTextureRange{};
	ReflectionTextureRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	ReflectionTextureRange.NumDescriptors = 1;
	ReflectionTextureRange.BaseShaderRegister = 0;
	ReflectionTextureRange.RegisterSpace = 0;
	ReflectionTextureRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	D3D12_DESCRIPTOR_RANGE PrevTextureRange{};
	PrevTextureRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	PrevTextureRange.NumDescriptors = 1;
	PrevTextureRange.BaseShaderRegister = 1;
	PrevTextureRange.RegisterSpace = 0;
	PrevTextureRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	D3D12_DESCRIPTOR_RANGE OutTextureRange{};
	OutTextureRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
	OutTextureRange.NumDescriptors = 1;
	OutTextureRange.BaseShaderRegister = 0;
	OutTextureRange.RegisterSpace = 0;
	OutTextureRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	D3D12_DESCRIPTOR_RANGE NormalRange{};
	NormalRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	NormalRange.NumDescriptors = 1;
	NormalRange.BaseShaderRegister = 2;
	NormalRange.RegisterSpace = 0;
	NormalRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	D3D12_DESCRIPTOR_RANGE DepthRange{};
	DepthRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	DepthRange.NumDescriptors = 1;
	DepthRange.BaseShaderRegister = 3;
	DepthRange.RegisterSpace = 0;
	DepthRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	D3D12_DESCRIPTOR_RANGE VelocityRange{};
	VelocityRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	VelocityRange.NumDescriptors = 1;
	VelocityRange.BaseShaderRegister = 4;
	VelocityRange.RegisterSpace = 0;
	VelocityRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	D3D12_DESCRIPTOR_RANGE PrevDepthRange{};
	PrevDepthRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	PrevDepthRange.NumDescriptors = 1;
	PrevDepthRange.BaseShaderRegister = 5;
	PrevDepthRange.RegisterSpace = 0;
	PrevDepthRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	D3D12_DESCRIPTOR_RANGE PrevNormalRange{};
	PrevNormalRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	PrevNormalRange.NumDescriptors = 1;
	PrevNormalRange.BaseShaderRegister = 6;
	PrevNormalRange.RegisterSpace = 0;
	PrevNormalRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	D3D12_ROOT_PARAMETER RootParam[10]{};
	RootParam[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParam[0].DescriptorTable.NumDescriptorRanges = 1;
	RootParam[0].DescriptorTable.pDescriptorRanges = &ReflectionTextureRange; //t0 ReflectionTexture;
	RootParam[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

	RootParam[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParam[1].DescriptorTable.NumDescriptorRanges = 1;
	RootParam[1].DescriptorTable.pDescriptorRanges = &PrevTextureRange; //t1
	RootParam[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

	RootParam[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParam[2].DescriptorTable.NumDescriptorRanges = 1;
	RootParam[2].DescriptorTable.pDescriptorRanges = &OutTextureRange; //u0 History Output
	RootParam[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

	RootParam[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
	RootParam[3].Descriptor.RegisterSpace = 0;
	RootParam[3].Descriptor.ShaderRegister = 0; //b0 AccumulationConstants
	RootParam[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

	RootParam[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParam[4].DescriptorTable.NumDescriptorRanges = 1;
	RootParam[4].DescriptorTable.pDescriptorRanges = &NormalRange; //t2 NormalGBuffer
	RootParam[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

	RootParam[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParam[5].DescriptorTable.NumDescriptorRanges = 1;
	RootParam[5].DescriptorTable.pDescriptorRanges = &DepthRange; //t3 SceneDepthGBuffer
	RootParam[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

	RootParam[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
	RootParam[6].Descriptor.RegisterSpace = 0;
	RootParam[6].Descriptor.ShaderRegister = 1;
	RootParam[6].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

	RootParam[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParam[7].DescriptorTable.NumDescriptorRanges = 1;
	RootParam[7].DescriptorTable.pDescriptorRanges = &VelocityRange; //t4 GBufferVelocity
	RootParam[7].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

	RootParam[8].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParam[8].DescriptorTable.NumDescriptorRanges = 1;
	RootParam[8].DescriptorTable.pDescriptorRanges = &PrevDepthRange; //t4 GBufferVelocity
	RootParam[8].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

	RootParam[9].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParam[9].DescriptorTable.NumDescriptorRanges = 1;
	RootParam[9].DescriptorTable.pDescriptorRanges = &PrevNormalRange;
	RootParam[9].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

	D3D12_STATIC_SAMPLER_DESC SamplerDesc{};
	SamplerDesc.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
	SamplerDesc.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
	SamplerDesc.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
	SamplerDesc.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
	SamplerDesc.MipLODBias = 0.0f;
	SamplerDesc.MaxAnisotropy = 1;
	SamplerDesc.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
	SamplerDesc.BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_BLACK;
	SamplerDesc.MinLOD = 0.0f;
	SamplerDesc.MaxLOD = D3D12_FLOAT32_MAX;
	SamplerDesc.ShaderRegister = 0; //s0
	SamplerDesc.RegisterSpace = 0;
	SamplerDesc.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

	D3D12_STATIC_SAMPLER_DESC Samplers[2]{};
	Samplers[0] = SamplerDesc;
	Samplers[1] = SamplerDesc;
	Samplers[1].Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
	Samplers[1].ShaderRegister = 1; //s1

	D3D12_ROOT_SIGNATURE_DESC RootDesc{};
	RootDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;
	RootDesc.NumParameters = _countof(RootParam);
	RootDesc.NumStaticSamplers = _countof(Samplers);
	RootDesc.pParameters = RootParam;
	RootDesc.pStaticSamplers = Samplers;

	Microsoft::WRL::ComPtr<ID3DBlob> SerializedRootSignature;
	Microsoft::WRL::ComPtr<ID3DBlob> ErrorBlob;
	if (FAILED(D3D12SerializeRootSignature(&RootDesc, D3D_ROOT_SIGNATURE_VERSION_1_0, &SerializedRootSignature, &ErrorBlob)))
	{
		if (ErrorBlob)
		{
			OutputDebugStringA(static_cast<const char*>(ErrorBlob->GetBufferPointer()));
		}
		return false;
	}

	if (FAILED(Device.GetDevice()->CreateRootSignature(0, SerializedRootSignature->GetBufferPointer(), SerializedRootSignature->GetBufferSize(), IID_PPV_ARGS(&ReflectionAccumulationRootSignature))))
	{
		return false;
	}

	return true;
}

bool Renderer::CreateReflectionAccumulationPipelineState()
{
	D3D12_COMPUTE_PIPELINE_STATE_DESC CSDesc{};
	CSDesc.pRootSignature = ReflectionAccumulationRootSignature.Get();
	CSDesc.CS.pShaderBytecode = ReflectionAccumulationComputeShader->GetBufferPointer();
	CSDesc.CS.BytecodeLength = ReflectionAccumulationComputeShader->GetBufferSize();
	CSDesc.NodeMask = 0;
	CSDesc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;

	HRESULT Result = Device.GetDevice()->CreateComputePipelineState(&CSDesc, IID_PPV_ARGS(&ReflectionAccumulationPipelineState));
	if (FAILED(Result))
	{
		return false;
	}
	return true;
}

bool Renderer::CreateShaders()
{
	//MainShader
	MainVertexShader = CompileShader(L"Triangle.hlsl", L"VSMain", L"vs_6_0");
	if (!MainVertexShader)
	{
		return false;
	}

	MainPixelShader = CompileShader(L"Triangle.hlsl", L"PSMain", L"ps_6_0");
	if (!MainPixelShader)
	{
		return false;
	}

	//Shadow Shader
	ShadowVertexShader = CompileShader(L"ShadowShader.hlsl", L"VSMain", L"vs_6_0");
	if (!ShadowVertexShader)
	{
		return false;
	}

	ShadowPixelShader = CompileShader(L"ShadowShader.hlsl", L"PSMain", L"ps_6_0");
	if (!ShadowPixelShader)
	{
		return false;
	}

	//GBufferShader
	GBufferVertexShader = CompileShader(L"GBufferShader.hlsl", L"VSMain", L"vs_6_0");
	if (!GBufferVertexShader)
	{
		return false;
	}
	GBufferPixelShader = CompileShader(L"GBufferShader.hlsl", L"PSMain", L"ps_6_0");
	if (!GBufferPixelShader)
	{
		return false;
	}

	DeferredLightingVertexShader = CompileShader(L"DeferredLighting.hlsl", L"VSMain", L"vs_6_0");
	if (!DeferredLightingVertexShader)
	{
		return false;
	}
	DeferredLightingPixelShader = CompileShader(L"DeferredLighting.hlsl", L"PSMain", L"ps_6_0");
	if (!DeferredLightingPixelShader)
	{
		return false;
	}

	SSRVertexShader = CompileShader(L"SSRComposite.hlsl", L"VSMain", L"vs_6_0");
	if (!SSRVertexShader)
	{
		return false;
	}
	SSRPixelShader = CompileShader(L"SSRComposite.hlsl", L"PSMain", L"ps_6_0");
	if (!SSRPixelShader)
	{
		return false;
	}
	MipComputeShader = CompileShader(L"GenerateMipShader.hlsl", L"CSMain", L"cs_6_0");
	if (!MipComputeShader)
	{
		return false;
	}

	ToneMappingVertexShader = CompileShader(L"ToneMapping.hlsl", L"VSMain", L"vs_6_0");
	if (!ToneMappingVertexShader)
	{
		return false;
	}
	ToneMappingPixelShader = CompileShader(L"ToneMapping.hlsl", L"PSMain", L"ps_6_0");
	if (!ToneMappingPixelShader)
	{
		return false;
	}
	if (!CompileRaytracingShader(L"Raytracing.hlsl", RaytracingLibrary))
	{
		return false;
	}
	ReflectionAccumulationComputeShader = CompileShader(L"ReflectionAccumulation.hlsl", L"CSMain", L"cs_6_0");
	if (!ReflectionAccumulationComputeShader)
	{
		return false;
	}
	return true;
}

Microsoft::WRL::ComPtr<IDxcBlob> Renderer::CompileShader(const wchar_t* FilePath, const wchar_t* EntryPoint, const wchar_t* TargetProfile)
{
	Microsoft::WRL::ComPtr<IDxcUtils> Utils;
	Microsoft::WRL::ComPtr<IDxcCompiler3> Compilers;
	Microsoft::WRL::ComPtr<IDxcBlobEncoding> SourceBlob;

	if (FAILED(DxcCreateInstance(CLSID_DxcUtils, IID_PPV_ARGS(&Utils))))
	{
		return nullptr;
	}
	if (FAILED(DxcCreateInstance(CLSID_DxcCompiler, IID_PPV_ARGS(&Compilers))))
	{
		return nullptr;
	}
	if (FAILED(Utils->LoadFile(FilePath, nullptr, &SourceBlob)))
	{
		return nullptr;
	}

	DxcBuffer Source{};
	Source.Ptr = SourceBlob->GetBufferPointer();
	Source.Size = SourceBlob->GetBufferSize();
	Source.Encoding = DXC_CP_UTF8;

	LPCWSTR Arguments[] =
	{
		L"-E", EntryPoint,
		L"-T", TargetProfile,
		L"-Zi",
		L"-Qembed_debug"
	};

	Microsoft::WRL::ComPtr<IDxcIncludeHandler> IncludeHandler;
	if (FAILED(Utils->CreateDefaultIncludeHandler(&IncludeHandler)))
	{
		return nullptr;
	}

	Microsoft::WRL::ComPtr<IDxcResult> Result;
	if (FAILED(Compilers->Compile(&Source, Arguments, _countof(Arguments), IncludeHandler.Get(), IID_PPV_ARGS(&Result))))
	{
		return nullptr;
	}

	Microsoft::WRL::ComPtr<IDxcBlobUtf8> Errors;

	Result->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&Errors), nullptr);
	if (Errors && Errors->GetStringLength() > 0)
	{
		OutputDebugStringA(Errors->GetStringPointer());
	}

	HRESULT CompileStatus;
	Result->GetStatus(&CompileStatus);
	if (FAILED(CompileStatus))
	{
		return nullptr;
	}

	Microsoft::WRL::ComPtr<IDxcBlob> ShaderBlob;

	if (FAILED(Result->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&ShaderBlob), nullptr)))
	{
		return nullptr;
	}
	return ShaderBlob;
}

bool Renderer::CompileRaytracingShader(const wchar_t* FilePath, Microsoft::WRL::ComPtr<IDxcBlob>& OutShaderBlob)
{
	Microsoft::WRL::ComPtr<IDxcUtils> Utils;
	Microsoft::WRL::ComPtr<IDxcCompiler3> Compiler;
	Microsoft::WRL::ComPtr<IDxcBlobEncoding> SourceBlob;

	if (FAILED(DxcCreateInstance(CLSID_DxcUtils, IID_PPV_ARGS(&Utils))))
	{
		return false;
	}
	if (FAILED(DxcCreateInstance(CLSID_DxcCompiler, IID_PPV_ARGS(&Compiler))))
	{
		return false;
	}
	if (FAILED(Utils->LoadFile(FilePath, nullptr, &SourceBlob)))
	{
		return false;
	}

	DxcBuffer Source{};
	Source.Ptr = SourceBlob->GetBufferPointer();
	Source.Size = SourceBlob->GetBufferSize();
	Source.Encoding = DXC_CP_UTF8;

	LPCWSTR Arguments[] =
	{
		L"-T", L"lib_6_3",
		L"-Zi",
		L"-Qembed_debug"
	};

	Microsoft::WRL::ComPtr<IDxcIncludeHandler> IncludeHandler;
	if (FAILED(Utils->CreateDefaultIncludeHandler(&IncludeHandler)))
	{
		return false;
	}

	Microsoft::WRL::ComPtr<IDxcResult> Result;
	if (FAILED(Compiler->Compile(&Source, Arguments, _countof(Arguments), IncludeHandler.Get(), IID_PPV_ARGS(&Result))))
	{
		return false;
	}

	Microsoft::WRL::ComPtr<IDxcBlobUtf8> Errors;

	Result->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&Errors), nullptr);
	if (Errors && Errors->GetStringLength() > 0)
	{
		OutputDebugStringA(Errors->GetStringPointer());
	}

	HRESULT CompileStatus;
	Result->GetStatus(&CompileStatus);
	if (FAILED(CompileStatus))
	{
		return false;
	}

	if (FAILED(Result->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&OutShaderBlob), nullptr)))
	{
		return false;
	}
	return true;
}

bool Renderer::CreateMainPipelineState()
{
	D3D12_SHADER_BYTECODE VS;
	D3D12_SHADER_BYTECODE PS;
	VS.pShaderBytecode = MainVertexShader->GetBufferPointer();
	VS.BytecodeLength = MainVertexShader->GetBufferSize();

	PS.pShaderBytecode = MainPixelShader->GetBufferPointer();
	PS.BytecodeLength = MainPixelShader->GetBufferSize();

	D3D12_INPUT_ELEMENT_DESC InputLayout[] = {
		{
			"POSITION",
			0,
			DXGI_FORMAT_R32G32B32_FLOAT,
			0,
			0,
			D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,
			0
		},
		{
			"COLOR",
			0,
			DXGI_FORMAT_R32G32B32A32_FLOAT,
			0,
			12,
			D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,
			0
		},
		{
			"TEXCOORD",
			0,
			DXGI_FORMAT_R32G32_FLOAT,
			0,
			28,
			D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,
			0
		},
		{
			"NORMAL",
			0,
			DXGI_FORMAT_R32G32B32_FLOAT,
			0,
			36,
			D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,
			0
		},
		{
			"Tangent",
			0,
			DXGI_FORMAT_R32G32B32A32_FLOAT,
			0,
			48,
			D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,
			0
		}
	};

	D3D12_GRAPHICS_PIPELINE_STATE_DESC PipelineStateDesc{};
	PipelineStateDesc.pRootSignature = MainRootSignature.Get();
	PipelineStateDesc.VS = VS;
	PipelineStateDesc.PS = PS;
	PipelineStateDesc.InputLayout.NumElements = 5;
	PipelineStateDesc.InputLayout.pInputElementDescs = InputLayout;
	PipelineStateDesc.NodeMask = 0;
	PipelineStateDesc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;
	PipelineStateDesc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
	PipelineStateDesc.RasterizerState.MultisampleEnable = false;
	PipelineStateDesc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
	PipelineStateDesc.BlendState.RenderTarget[0].BlendEnable = FALSE;
	PipelineStateDesc.BlendState.RenderTarget[0].LogicOpEnable = FALSE;
	PipelineStateDesc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
	PipelineStateDesc.DepthStencilState.DepthEnable = true;
	PipelineStateDesc.DepthStencilState.StencilEnable = false;
	PipelineStateDesc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
	PipelineStateDesc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
	PipelineStateDesc.DSVFormat = DXGI_FORMAT_D32_FLOAT;
	PipelineStateDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
	PipelineStateDesc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
	PipelineStateDesc.NumRenderTargets = 1;
	PipelineStateDesc.SampleDesc.Count = 1;
	PipelineStateDesc.SampleDesc.Quality = 0;
	PipelineStateDesc.SampleMask = UINT_MAX;

	if (FAILED(Device.GetDevice()->CreateGraphicsPipelineState(&PipelineStateDesc, IID_PPV_ARGS(&MainPipelineState))))
	{
		return false;
	}
	return true;
}

bool Renderer::CreateDepthBuffer()
{
	D3D12_DESCRIPTOR_HEAP_DESC DSVHeapDesc{};
	DSVHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
	DSVHeapDesc.NumDescriptors = 1;
	DSVHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;

	if (FAILED(Device.GetDevice()->CreateDescriptorHeap(&DSVHeapDesc, IID_PPV_ARGS(&DSVHeap))))
	{
		return false;
	}

	D3D12_RESOURCE_DESC DepthBufferDesc{};
	DepthBufferDesc.Width = Width;
	DepthBufferDesc.Height = Height;
	DepthBufferDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	DepthBufferDesc.Format = DXGI_FORMAT_R32_TYPELESS;
	DepthBufferDesc.MipLevels = 1;
	DepthBufferDesc.Alignment = 0;
	DepthBufferDesc.DepthOrArraySize = 1;
	DepthBufferDesc.SampleDesc.Count = 1;
	DepthBufferDesc.SampleDesc.Quality = 0;
	DepthBufferDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
	DepthBufferDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;

	D3D12_CLEAR_VALUE ClearValue{};
	ClearValue.Format = DXGI_FORMAT_D32_FLOAT;
	ClearValue.DepthStencil.Depth = 1.0f;
	ClearValue.DepthStencil.Stencil = 0;

	D3D12_HEAP_PROPERTIES DepthBufferHeapProperties{};
	DepthBufferHeapProperties.Type = D3D12_HEAP_TYPE_DEFAULT;

	HRESULT Result = Device.GetDevice()->CreateCommittedResource(&DepthBufferHeapProperties, D3D12_HEAP_FLAG_NONE,
		&DepthBufferDesc, D3D12_RESOURCE_STATE_DEPTH_WRITE, &ClearValue, IID_PPV_ARGS(&DepthBuffer));
	if (FAILED(Result))
	{
		return false;
	}

	StateTracker.RegisterResource(DepthBuffer.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE);

	D3D12_DEPTH_STENCIL_VIEW_DESC DSVWriteDesc{};
	DSVWriteDesc.Format = DXGI_FORMAT_D32_FLOAT;
	DSVWriteDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
	DSVWriteDesc.Texture2D.MipSlice = 0;
	DSVWriteDesc.Flags = D3D12_DSV_FLAG_NONE;

	DSV = DSVHeap->GetCPUDescriptorHandleForHeapStart();
	Device.GetDevice()->CreateDepthStencilView(DepthBuffer.Get(), &DSVWriteDesc, DSV);

	D3D12_SHADER_RESOURCE_VIEW_DESC DepthSRVDesc{};
	DepthSRVDesc.Format = DXGI_FORMAT_R32_FLOAT;
	DepthSRVDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
	DepthSRVDesc.Texture2D.MipLevels = 1;
	DepthSRVDesc.Texture2D.MostDetailedMip = 0;
	DepthSRVDesc.Texture2D.ResourceMinLODClamp = 0.0f;
	DepthSRVDesc.Texture2D.PlaneSlice = 0;
	DepthSRVDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;

	D3D12_CPU_DESCRIPTOR_HANDLE DepthDescHandle = SRVDescriptorAllocator.GetCPUHandle(GBufferDescriptorTable, 3);
	Device.GetDevice()->CreateShaderResourceView(DepthBuffer.Get(), &DepthSRVDesc, DepthDescHandle);

	return true;
}

bool Renderer::CreateShadowMap()
{
	D3D12_RESOURCE_DESC ShadowTextureDesc{};
	ShadowTextureDesc.Width = 2048;
	ShadowTextureDesc.Height = 2048;
	ShadowTextureDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	ShadowTextureDesc.Format = DXGI_FORMAT_R32_TYPELESS;
	ShadowTextureDesc.MipLevels = 1;
	ShadowTextureDesc.DepthOrArraySize = 1;
	ShadowTextureDesc.SampleDesc = { 1,0 };
	ShadowTextureDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
	ShadowTextureDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;

	D3D12_CLEAR_VALUE ClearValue{};
	ClearValue.DepthStencil.Depth = 1.0f;
	ClearValue.DepthStencil.Stencil = 0;
	ClearValue.Format = DXGI_FORMAT_D32_FLOAT;

	D3D12_HEAP_PROPERTIES HeapProperties{};
	HeapProperties.Type = D3D12_HEAP_TYPE_DEFAULT;

	HRESULT Result = Device.GetDevice()->CreateCommittedResource(&HeapProperties, D3D12_HEAP_FLAG_NONE,
		&ShadowTextureDesc, D3D12_RESOURCE_STATE_DEPTH_WRITE, &ClearValue, IID_PPV_ARGS(&ShadowDepthTexture));
	if (FAILED(Result))
	{
		return false;
	}

	//프로파일용 텍스쳐 이름 설정
	ShadowDepthTexture->SetName(L"ShadowDepthTexture");	

	StateTracker.RegisterResource(ShadowDepthTexture.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE);

	D3D12_DESCRIPTOR_HEAP_DESC DSVHeapDesc{};
	DSVHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
	DSVHeapDesc.NumDescriptors = 1;
	DSVHeapDesc.NodeMask = 0;
	DSVHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;

	Result = Device.GetDevice()->CreateDescriptorHeap(&DSVHeapDesc, IID_PPV_ARGS(&ShadowDSVHeap));
	if (FAILED(Result))
	{
		return false;
	}

	D3D12_DEPTH_STENCIL_VIEW_DESC DSVDesc{};
	DSVDesc.Format = DXGI_FORMAT_D32_FLOAT;
	DSVDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
	DSVDesc.Texture2D.MipSlice = 0;
	DSVDesc.Flags = D3D12_DSV_FLAG_NONE;

	ShadowDSV = ShadowDSVHeap->GetCPUDescriptorHandleForHeapStart();
	Device.GetDevice()->CreateDepthStencilView(ShadowDepthTexture.Get(), &DSVDesc, ShadowDSV);

	ShadowSRV = SRVDescriptorAllocator.Allocate(1);
	
	D3D12_SHADER_RESOURCE_VIEW_DESC ShadowSRVDesc{};
	ShadowSRVDesc.Format = DXGI_FORMAT_R32_FLOAT;
	ShadowSRVDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	ShadowSRVDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
	ShadowSRVDesc.Texture2D.MostDetailedMip = 0;
	ShadowSRVDesc.Texture2D.MipLevels = 1;
	ShadowSRVDesc.Texture2D.PlaneSlice = 0;
	ShadowSRVDesc.Texture2D.ResourceMinLODClamp = 0.0f;

	Device.GetDevice()->CreateShaderResourceView(ShadowDepthTexture.Get(), &ShadowSRVDesc, ShadowSRV.CPU);
	return true;
}

bool Renderer::CreateGBuffers(uint32_t Width, uint32_t Height)
{
	//BaseColor
	D3D12_RESOURCE_DESC GBufferADesc{};
	GBufferADesc.Width = Width;
	GBufferADesc.Height = Height;
	GBufferADesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	GBufferADesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	GBufferADesc.MipLevels = 1;
	GBufferADesc.DepthOrArraySize = 1;
	GBufferADesc.SampleDesc = { 1,0 };
	GBufferADesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
	GBufferADesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

	D3D12_RESOURCE_DESC GBufferBDesc{};
	GBufferBDesc = GBufferADesc;
	GBufferBDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;

	D3D12_HEAP_PROPERTIES HeapProperties{};
	HeapProperties.Type = D3D12_HEAP_TYPE_DEFAULT;

	D3D12_CLEAR_VALUE ClearValue{};
	ClearValue.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	ClearValue.Color[0] = 0.0f; // R
	ClearValue.Color[1] = 0.0f; // G
	ClearValue.Color[2] = 0.0f; // B
	ClearValue.Color[3] = 1.0f; // A

	D3D12_CLEAR_VALUE ClearValueNormal{};
	ClearValueNormal.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
	ClearValueNormal.Color[0] = 0.0f; // R
	ClearValueNormal.Color[1] = 0.0f; // G
	ClearValueNormal.Color[2] = 0.0f; // B
	ClearValueNormal.Color[3] = 1.0f; // A

	HRESULT Result1 = Device.GetDevice()->CreateCommittedResource(&HeapProperties, D3D12_HEAP_FLAG_NONE, &GBufferADesc, D3D12_RESOURCE_STATE_RENDER_TARGET,
		&ClearValue, IID_PPV_ARGS(&GBufferA));
	HRESULT Result2 = Device.GetDevice()->CreateCommittedResource(&HeapProperties, D3D12_HEAP_FLAG_NONE, &GBufferBDesc, D3D12_RESOURCE_STATE_RENDER_TARGET,
		&ClearValueNormal, IID_PPV_ARGS(&GBufferB));
	HRESULT Result3 = Device.GetDevice()->CreateCommittedResource(&HeapProperties, D3D12_HEAP_FLAG_NONE, &GBufferADesc, D3D12_RESOURCE_STATE_RENDER_TARGET,
		&ClearValue, IID_PPV_ARGS(&GBufferC));
	HRESULT Result4 = Device.GetDevice()->CreateCommittedResource(&HeapProperties, D3D12_HEAP_FLAG_NONE, &GBufferBDesc, D3D12_RESOURCE_STATE_RENDER_TARGET,
		&ClearValueNormal, IID_PPV_ARGS(&GBufferVelocity));

	if (FAILED(Result1) || FAILED(Result2) || FAILED(Result3) || FAILED(Result4))
	{
		return false;
	}

	StateTracker.RegisterResource(GBufferA.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET);
	StateTracker.RegisterResource(GBufferB.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET);
	StateTracker.RegisterResource(GBufferC.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET);
	StateTracker.RegisterResource(GBufferVelocity.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET);
	
	//RTV Descriptor용 DescriptorHeap 생성
	D3D12_DESCRIPTOR_HEAP_DESC GBufferDescHeapDesc{};
	GBufferDescHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
	GBufferDescHeapDesc.NumDescriptors = 4;
	GBufferDescHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;

	HRESULT Result = Device.GetDevice()->CreateDescriptorHeap(&GBufferDescHeapDesc, IID_PPV_ARGS(&GBufferRTVDescriptorHeap));
	if (FAILED(Result))
	{
		return false;
	}
	D3D12_RENDER_TARGET_VIEW_DESC RTVADesc{};
	RTVADesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	RTVADesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;

	D3D12_RENDER_TARGET_VIEW_DESC RTVBDesc{};
	RTVBDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
	RTVBDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
	
	D3D12_RENDER_TARGET_VIEW_DESC RTVCDesc{};
	RTVCDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	RTVCDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;

	UINT RTVDescriptorSize = Device.GetDevice()->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
	GBufferARTV.ptr = GBufferRTVDescriptorHeap->GetCPUDescriptorHandleForHeapStart().ptr;
	GBufferBRTV.ptr = GBufferARTV.ptr + static_cast<SIZE_T>(RTVDescriptorSize);
	GBufferCRTV.ptr = GBufferARTV.ptr + static_cast<SIZE_T>(RTVDescriptorSize * 2);
	GBufferVelocityRTV.ptr = GBufferARTV.ptr + static_cast<SIZE_T>(RTVDescriptorSize * 3);

	Device.GetDevice()->CreateRenderTargetView(GBufferA.Get(), &RTVADesc, GBufferARTV);
	Device.GetDevice()->CreateRenderTargetView(GBufferB.Get(), &RTVBDesc, GBufferBRTV);
	Device.GetDevice()->CreateRenderTargetView(GBufferC.Get(), &RTVCDesc, GBufferCRTV);
	Device.GetDevice()->CreateRenderTargetView(GBufferVelocity.Get(), &RTVBDesc, GBufferVelocityRTV);

	D3D12_SHADER_RESOURCE_VIEW_DESC GBufferASRVDesc{};
	GBufferASRVDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	GBufferASRVDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	GBufferASRVDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
	GBufferASRVDesc.Texture2D.MostDetailedMip = 0;
	GBufferASRVDesc.Texture2D.MipLevels = 1;

	D3D12_SHADER_RESOURCE_VIEW_DESC GBufferBSRVDesc{};
	GBufferBSRVDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
	GBufferBSRVDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	GBufferBSRVDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
	GBufferBSRVDesc.Texture2D.MostDetailedMip = 0;
	GBufferBSRVDesc.Texture2D.MipLevels = 1;

	GBufferDescriptorTable = SRVDescriptorAllocator.Allocate(4);
	D3D12DescriptorHandle GBufferVelocitySRV = SRVDescriptorAllocator.Allocate(1);

	Device.GetDevice()->CreateShaderResourceView(GBufferA.Get(), &GBufferASRVDesc, SRVDescriptorAllocator.GetCPUHandle(GBufferDescriptorTable, 0));
	Device.GetDevice()->CreateShaderResourceView(GBufferB.Get(), &GBufferBSRVDesc, SRVDescriptorAllocator.GetCPUHandle(GBufferDescriptorTable, 1));
	Device.GetDevice()->CreateShaderResourceView(GBufferC.Get(), &GBufferASRVDesc, SRVDescriptorAllocator.GetCPUHandle(GBufferDescriptorTable, 2));
	Device.GetDevice()->CreateShaderResourceView(GBufferVelocity.Get(), &GBufferBSRVDesc, GBufferVelocitySRV.CPU);

	return true;
}

bool Renderer::CreateSSRSceneColor(uint32_t Width, uint32_t Height)
{
	D3D12_RESOURCE_DESC SceneColorDesc = SceneColor->GetDesc();
	SceneColorDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

	D3D12_CLEAR_VALUE ClearValue{};
	ClearValue.Format = SceneColorDesc.Format;
	ClearValue.Color[3] = 1.0f;

	D3D12_HEAP_PROPERTIES HeapProp{};
	HeapProp.Type = D3D12_HEAP_TYPE_DEFAULT;

	HRESULT Result = Device.GetDevice()->CreateCommittedResource(&HeapProp, D3D12_HEAP_FLAG_NONE, &SceneColorDesc, D3D12_RESOURCE_STATE_RENDER_TARGET,
		&ClearValue, IID_PPV_ARGS(&SSRSceneColor));
	if (FAILED(Result))
	{
		return false;
	}

	StateTracker.RegisterResource(SSRSceneColor.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET);

	// RTV Heap
	D3D12_DESCRIPTOR_HEAP_DESC HeapDesc{};
	HeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
	HeapDesc.NumDescriptors = 1;

	Result = Device.GetDevice()->CreateDescriptorHeap(&HeapDesc, IID_PPV_ARGS(&SSRRTVHeap));
	if (FAILED(Result))
	{
		return false;
	}

	D3D12_RENDER_TARGET_VIEW_DESC RTVDesc{};
	RTVDesc.Format = SceneColorDesc.Format;
	RTVDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;

	SSRSceneColorRTV = SSRRTVHeap->GetCPUDescriptorHandleForHeapStart();
	Device.GetDevice()->CreateRenderTargetView(SSRSceneColor.Get(), &RTVDesc, SSRSceneColorRTV);

	SSRSceneColorSRV = SRVDescriptorAllocator.Allocate(1);

	if (!SSRSceneColorSRV.IsValid())
	{
		return false;
	}
	D3D12_SHADER_RESOURCE_VIEW_DESC SRVDesc{};
	SRVDesc.Format = SceneColorDesc.Format;
	SRVDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
	SRVDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	SRVDesc.Texture2D.MipLevels = 1;

	Device.GetDevice()->CreateShaderResourceView(SSRSceneColor.Get(), &SRVDesc, SSRSceneColorSRV.CPU);
	return true;
}

bool Renderer::CreateSceneColor(uint32_t Width, uint32_t Height)
{
	D3D12_RESOURCE_DESC SceneColorDesc{};
	SceneColorDesc.Width = Width;
	SceneColorDesc.Height = Height;
	SceneColorDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	SceneColorDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
	SceneColorDesc.MipLevels = 1;
	SceneColorDesc.DepthOrArraySize = 1;
	SceneColorDesc.SampleDesc = { 1,0 };
	SceneColorDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
	SceneColorDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
	
	D3D12_HEAP_PROPERTIES HeapProp{};
	HeapProp.Type = D3D12_HEAP_TYPE_DEFAULT;

	D3D12_CLEAR_VALUE ClearValue{};
	ClearValue.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
	ClearValue.Color[0] = 0.0f;
	ClearValue.Color[1] = 0.0f;
	ClearValue.Color[2] = 0.0f;
	ClearValue.Color[3] = 1.0f;

	HRESULT Result = Device.GetDevice()->CreateCommittedResource(&HeapProp, D3D12_HEAP_FLAG_NONE, &SceneColorDesc,
		D3D12_RESOURCE_STATE_RENDER_TARGET, &ClearValue, IID_PPV_ARGS(&SceneColor));
	if (FAILED(Result))
	{
		return false;
	}

	StateTracker.RegisterResource(SceneColor.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET);

	D3D12_DESCRIPTOR_HEAP_DESC RTVHeapDesc{};
	RTVHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
	RTVHeapDesc.NumDescriptors = 1;
	RTVHeapDesc.NodeMask = 0;
	RTVHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;

	Result = Device.GetDevice()->CreateDescriptorHeap(&RTVHeapDesc, IID_PPV_ARGS(&SceneColorRTVHeap));
	if (FAILED(Result))
	{
		return false;
	}
	SceneColorRTV = SceneColorRTVHeap->GetCPUDescriptorHandleForHeapStart();

	D3D12_RENDER_TARGET_VIEW_DESC RTVDesc{};
	RTVDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
	RTVDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;

	Device.GetDevice()->CreateRenderTargetView(SceneColor.Get(), &RTVDesc, SceneColorRTV);

	D3D12_SHADER_RESOURCE_VIEW_DESC SRVDesc{};
	SRVDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
	SRVDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	SRVDesc.Texture2D.MipLevels = 1;
	SRVDesc.Texture2D.MostDetailedMip = 0;
	SRVDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;

	SceneColorSRV = SRVDescriptorAllocator.Allocate(1);
	Device.GetDevice()->CreateShaderResourceView(SceneColor.Get(), &SRVDesc, SceneColorSRV.CPU);
	
	return true;
}

bool Renderer::CreateMappedConstantBuffer(uint64_t DataSize, Microsoft::WRL::ComPtr<ID3D12Resource>& OutResource, void** OutMappedData)
{
	const uint64_t BufferSize = (DataSize + 255) & ~255;
	Microsoft::WRL::ComPtr<ID3D12Resource> ConstantBuffer;
	
	D3D12_RESOURCE_DESC CBDesc{};
	CBDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	CBDesc.Width = BufferSize;
	CBDesc.Height = 1;
	CBDesc.MipLevels = 1;
	CBDesc.DepthOrArraySize = 1;
	CBDesc.SampleDesc.Count = 1;
	CBDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

	D3D12_DESCRIPTOR_HEAP_DESC CBHeapDesc{};
	CBHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
	CBHeapDesc.NodeMask = 0;
	CBHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;

	D3D12_HEAP_PROPERTIES HeapProp{};
	HeapProp.Type = D3D12_HEAP_TYPE_UPLOAD;

	HRESULT Result = Device.GetDevice()->CreateCommittedResource(&HeapProp, D3D12_HEAP_FLAG_NONE, &CBDesc, D3D12_RESOURCE_STATE_GENERIC_READ,
		nullptr, IID_PPV_ARGS(&OutResource));
	if (FAILED(Result))
	{
		OutResource->Release();
		return false;
	}

	Result = OutResource->Map(0, nullptr, OutMappedData);
	if (FAILED(Result))
	{
		return false;
	}
	return true;
}

bool Renderer::CreatePointLightBuffer(FrameResource& Frame)
{
	const UINT64 BufferSize = sizeof(PointLightGPU) * MaxPointLights;

	D3D12_HEAP_PROPERTIES HeapProps{};
	HeapProps.Type = D3D12_HEAP_TYPE_UPLOAD;

	D3D12_RESOURCE_DESC Desc{};
	Desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	Desc.Width = BufferSize;
	Desc.Height = 1;
	Desc.DepthOrArraySize = 1;
	Desc.MipLevels = 1;
	Desc.Format = DXGI_FORMAT_UNKNOWN;
	Desc.SampleDesc.Count = 1;
	Desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	Desc.Flags = D3D12_RESOURCE_FLAG_NONE;

	HRESULT Result = Device.GetDevice()->CreateCommittedResource(&HeapProps, D3D12_HEAP_FLAG_NONE, &Desc,
		D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,IID_PPV_ARGS(&Frame.PointLgtBuffer));

	if (FAILED(Result))
	{
		return false;
	}

	D3D12_RANGE ReadRange{ 0, 0 };
	Result = Frame.PointLgtBuffer->Map(0, &ReadRange, &Frame.PointLgtBufferMappedData);

	if (FAILED(Result))
	{
		return false;
	}

	Frame.PointLgtSRV = SRVDescriptorAllocator.Allocate(1);
	if (!Frame.PointLgtSRV.IsValid())
	{
		return false;
	}

	D3D12_SHADER_RESOURCE_VIEW_DESC SRVDesc{};
	SRVDesc.Format = DXGI_FORMAT_UNKNOWN;
	SRVDesc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
	SRVDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	SRVDesc.Buffer.FirstElement = 0;
	SRVDesc.Buffer.NumElements = MaxPointLights;
	SRVDesc.Buffer.StructureByteStride = sizeof(PointLightGPU);
	SRVDesc.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_NONE;

	Device.GetDevice()->CreateShaderResourceView(Frame.PointLgtBuffer.Get(), &SRVDesc, Frame.PointLgtSRV.CPU);

	return true;
}

bool Renderer::GenerateMipmaps(ID3D12Resource* Resource, TextureColorSpace ColorSpace)
{
	const D3D12_RESOURCE_DESC TextureDesc = Resource->GetDesc();
	const UINT MipCount = TextureDesc.MipLevels;
	if (MipCount <= 1)
	{
		return true;
	}

	const UINT DescriptorCount = (MipCount - 1) * 2;
	D3D12DescriptorHandle MipDescriptors = MipDescriptorAllocator.Allocate(DescriptorCount);
	if (!MipDescriptors.IsValid())
	{
		return false;
	}

	ID3D12GraphicsCommandList* CommandList = CommandContext.GetCommandList();
	ID3D12DescriptorHeap* DescriptorHeaps[] ={ MipDescriptorAllocator.GetHeap() };

	CommandList->SetDescriptorHeaps(_countof(DescriptorHeaps), DescriptorHeaps);

	CommandList->SetComputeRootSignature(MipRootSignature.Get());
	CommandList->SetPipelineState(MipPipelineState.Get());

	const UINT IsSRGB = ColorSpace == TextureColorSpace::SRGB ? 1u : 0u;

	CommandList->SetComputeRoot32BitConstant(1, IsSRGB, 0);
	const D3D12_RESOURCE_STATES ShaderReadState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
	
	for (UINT MipIndex = 0; MipIndex + 1 < MipCount; MipIndex++)
	{
		D3D12_SHADER_RESOURCE_VIEW_DESC SRVDesc{};
		SRVDesc.Format = ColorSpace == TextureColorSpace::SRGB ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
		SRVDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
		SRVDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		SRVDesc.Texture2D.MostDetailedMip = MipIndex;
		SRVDesc.Texture2D.MipLevels = 1;

		D3D12_UNORDERED_ACCESS_VIEW_DESC UAVDesc{};
		UAVDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		UAVDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
		UAVDesc.Texture2D.MipSlice = MipIndex + 1;

		UINT SRVOffset = MipIndex * 2;
		UINT UAVOffset = MipIndex * 2 + 1;

		D3D12_CPU_DESCRIPTOR_HANDLE SRVHandle = MipDescriptorAllocator.GetCPUHandle(MipDescriptors, SRVOffset);
		D3D12_CPU_DESCRIPTOR_HANDLE UAVHandle = MipDescriptorAllocator.GetCPUHandle(MipDescriptors, UAVOffset);

		Device.GetDevice()->CreateShaderResourceView(Resource, &SRVDesc, SRVHandle);
		Device.GetDevice()->CreateUnorderedAccessView(Resource, nullptr, &UAVDesc, UAVHandle);

		D3D12_RESOURCE_BARRIER Barrier{};
		Barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		Barrier.Transition.pResource = Resource;
		Barrier.Transition.Subresource = MipIndex + 1;
		Barrier.Transition.StateBefore = ShaderReadState;
		Barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

		CommandList->ResourceBarrier(1, &Barrier);

		D3D12_GPU_DESCRIPTOR_HANDLE GPUHandle = MipDescriptorAllocator.GetGPUHandle(MipDescriptors, SRVOffset);

		CommandList->SetComputeRootDescriptorTable(0, GPUHandle);
		
		const UINT DstMipIndex = MipIndex + 1;
		const UINT DstWidth = max(1u, static_cast<UINT>(TextureDesc.Width) >> DstMipIndex);
		const UINT DstHeight = max(1u, TextureDesc.Height >> DstMipIndex);

		const UINT GroupCountX = (DstWidth + 7) / 8;
		const UINT GroupCountY = (DstHeight + 7) / 8;

		CommandList->Dispatch(GroupCountX, GroupCountY, 1);

		Barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
		Barrier.Transition.StateAfter = ShaderReadState;

		CommandList->ResourceBarrier(1, &Barrier);
	}

	return true;
}

std::shared_ptr<Texture> Renderer::CreateTexture(const ImageData& Image, TextureColorSpace ColorSpace)
{
	Microsoft::WRL::ComPtr<ID3D12Resource> TextureResource;
	if (!ResourceUploader.UploadTexture(Image.Pixels.data(), Image.Width, Image.Height, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, TextureResource))
	{
		return nullptr;
	}

	if (TextureResource->GetDesc().MipLevels > 1)
	{
		if (!GenerateMipmaps(TextureResource.Get(), ColorSpace))
		{
			return nullptr;
		}
	}

	D3D12DescriptorHandle TextureSRV = SRVDescriptorAllocator.Allocate(1);

	D3D12_SHADER_RESOURCE_VIEW_DESC SRVDesc{};
	SRVDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	if (ColorSpace == TextureColorSpace::SRGB)
	{
		SRVDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
	}
	SRVDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	SRVDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
	SRVDesc.Texture2D.MipLevels = TextureResource->GetDesc().MipLevels;;

	Device.GetDevice()->CreateShaderResourceView(TextureResource.Get(), &SRVDesc, TextureSRV.CPU);

	return std::make_shared<Texture>(std::move(TextureResource), TextureSRV, Image.Width, Image.Height, DXGI_FORMAT_R8G8B8A8_UNORM);
}

std::unique_ptr<Mesh> Renderer::CreateMesh(const MeshData& Data)
{
	Microsoft::WRL::ComPtr<ID3D12Resource> LocalVertexBuffer;
	Microsoft::WRL::ComPtr<ID3D12Resource> LocalIndexBuffer;

	const UINT VertexBufferSize = Data.Vertices.size() * sizeof(Vertex);
	const UINT IndexBufferSize = Data.Indices.size() * sizeof(uint32_t);

	ResourceUploader.UploadBuffer(Data.Vertices.data(), VertexBufferSize, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, LocalVertexBuffer);
	ResourceUploader.UploadBuffer(Data.Indices.data(), IndexBufferSize, D3D12_RESOURCE_STATE_INDEX_BUFFER | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, LocalIndexBuffer);

	return std::make_unique<Mesh>(std::move(LocalVertexBuffer), VertexBufferSize, sizeof(Vertex),
		std::move(LocalIndexBuffer), IndexBufferSize, static_cast<UINT>(Data.Indices.size()));
}


void Renderer::UpdateShadowPassConstant(FrameResource& Frame)
{
	using namespace DirectX;

	XMVECTOR LightDir = XMVector3Normalize(XMVectorSet(DirLgtData.Direction.x, DirLgtData.Direction.y, DirLgtData.Direction.z, 0.0f));
	XMVECTOR SceneCenter = XMVectorSet(0.0f, 0.0f, 0.0f, 1.0f);

	const float LightDistance = 20.0f;
	XMVECTOR LightPosition = SceneCenter - LightDir * LightDistance;

	XMVECTOR Up = XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);
	XMMATRIX LightViewMatrix = XMMatrixLookAtLH(LightPosition, SceneCenter, Up);
	XMMATRIX LightProjectionMatrix = XMMatrixOrthographicLH(20.0f, 20.0f, 0.1f, 100.0f);

	XMMATRIX LightViewProjection = LightViewMatrix * LightProjectionMatrix;

	ShadowPassConstant Data{};
	XMStoreFloat4x4(&Data.LightViewProjectionMatrix, XMMatrixTranspose(LightViewProjection));
	memcpy(Frame.ShadowPassMappedData, &Data, sizeof(Data));
}

void Renderer::UpdatePointShadowFaceConstants(FrameResource& Frame, const PointLight& Light)
{
	using namespace DirectX;

	constexpr float NearZ = 0.1f;
	if (Light.Range <= NearZ)
	{
		return;
	}
	
	XMVECTOR LightPosition = XMLoadFloat3(&Light.Position);

	// Cube Map의 6개 방향
	const XMVECTOR Directions[6] =
	{
		XMVectorSet(1,  0,  0, 0), // +X
		XMVectorSet(-1,  0,  0, 0), // -X
		XMVectorSet(0,  1,  0, 0), // +Y
		XMVectorSet(0, -1,  0, 0), // -Y
		XMVectorSet(0,  0,  1, 0), // +Z
		XMVectorSet(0,  0, -1, 0)  // -Z
	};

	const XMVECTOR UpVectors[6] =
	{
		XMVectorSet(0, 1,  0, 0),
		XMVectorSet(0, 1,  0, 0),
		XMVectorSet(0, 0, -1, 0),
		XMVectorSet(0, 0,  1, 0),
		XMVectorSet(0, 1,  0, 0),
		XMVectorSet(0, 1,  0, 0)
	};

	XMMATRIX ProjectionMatrix = XMMatrixPerspectiveFovLH(XM_PIDIV2, 1.0f, NearZ, Light.Range);
	for (int i = 0; i < PointShadowFaceCount; i++)
	{
		XMVECTOR Target = XMVectorAdd(LightPosition, Directions[i]);
		XMMATRIX View = XMMatrixLookAtLH(LightPosition, Target, UpVectors[i]);
		XMMATRIX ViewProjection = View * ProjectionMatrix;

		PointShadowFaceConstant Data{};

		XMStoreFloat4x4(&Data.LightViewProjectionMatrix, XMMatrixTranspose(ViewProjection));

		uint8_t* Destination = Frame.PointShadowFaceMappedData + i * PointShadowFaceStride;

		memcpy(Destination,	&Data, sizeof(Data));
	}
}


void Renderer::UpdateShadowViewport(UINT Width, UINT Height)
{
	ShadowViewport.Width = static_cast<float>(Width);
	ShadowViewport.Height = static_cast<float>(Height);
	ShadowViewport.TopLeftX = 0.0f;
	ShadowViewport.TopLeftY = 0.0f;
	ShadowViewport.MinDepth = 0.0f;
	ShadowViewport.MaxDepth = 1.0f;
	ShadowScissorRect.left = 0;
	ShadowScissorRect.top = 0;
	ShadowScissorRect.right = static_cast<LONG>(Width);
	ShadowScissorRect.bottom = static_cast<LONG>(Height);
}

void Renderer::UpdateViewport(UINT Width, UINT Height)
{
	this->Width = Width;
	this->Height = Height;

	Viewport.Width = static_cast<float>(Width);
	Viewport.Height = static_cast<float>(Height);
	Viewport.TopLeftX = 0.0f;
	Viewport.TopLeftY = 0.0f;
	Viewport.MinDepth = 0.0f;
	Viewport.MaxDepth = 1.0f;

	ScissorRect.left = 0.0f;
	ScissorRect.top = 0.0f;
	ScissorRect.right = static_cast<LONG>(Width);
	ScissorRect.bottom = static_cast<LONG>(Height);
}

void Renderer::UpdateReflectionHistory(const DirectX::XMMATRIX& ViewProjection)
{
	DirectX::XMFLOAT4X4 Current;
	DirectX::XMStoreFloat4x4(&Current, ViewProjection);

	bool bChanged = !bPrevReflectionViewProjection;

	if (bPrevReflectionViewProjection)
	{
		for (int row = 0; row < 4; row++)
		{
			for (int col = 0; col < 4; col++)
			{
				float Difference = std::fabs(Current.m[row][col] - PreviousReflectionViewProjection.m[row][col]);
				if (Difference > 0.00001f)
				{
					bChanged = true;
					break;
				}
			}
		}
	}

	if (bChanged)
	{
		ReflectionHistoryFrameCount = 0;
	}

	PreviousReflectionViewProjection = Current;
	bPrevReflectionViewProjection = true;
}

std::shared_ptr<RenderModel> Renderer::CreateRenderModel(const std::string& FilePath)
{
	ModelData LoadedModel{};
	if (!ModelLoader.Load(FilePath, LoadedModel))
	{
		return nullptr;
	}

	return CreateRenderModel(LoadedModel);
}

std::shared_ptr<RenderModel> Renderer::CreateRenderModel(const ModelData& Data)
{
	if (!ResourceUploader.Begin())
	{
		return nullptr;
	}

	std::shared_ptr<RenderModel> Model = std::make_shared<RenderModel>();
	Model->Mesh = CreateMesh(Data.Mesh);
	Model->SubMeshes = Data.SubMeshes;
	Model->Materials.reserve(Data.Materials.size());
	Model->BLAS = std::make_unique<BottomLevelAccelerationStructure>();
	if (!Model->BLAS->BuildBLAS(&Device, &CommandContext, Model->Mesh.get(), Model->SubMeshes))
	{
		return nullptr;
	}

	for (const MaterialData& MaterialData : Data.Materials)
	{
		std::shared_ptr<Texture> ModelTexture = DefaultWhiteTexture;
		std::shared_ptr<Texture> MRTexture = DefaultWhiteTexture;
		std::shared_ptr<Texture> NormalTexture = DefaultNormalTexture;

		if (MaterialData.BaseColorImage.has_value())
		{
			ModelTexture = CreateTexture(MaterialData.BaseColorImage.value(), TextureColorSpace::SRGB);
			if (!ModelTexture)
			{
				return nullptr;
			}
		}
		if (MaterialData.MetallicRoughnessImage.has_value())
		{
			MRTexture = CreateTexture(MaterialData.MetallicRoughnessImage.value(), TextureColorSpace::Linear);
			if (!MRTexture)
			{
				return nullptr;
			}
		}
		if (MaterialData.NormalMapImage.has_value())
		{
			NormalTexture = CreateTexture(MaterialData.NormalMapImage.value(), TextureColorSpace::Linear);
			if (!NormalTexture)
			{
				return nullptr;
			}
		}
		auto ModelMaterial = std::make_shared<Material>(ModelTexture, MRTexture, NormalTexture, MaterialData.BaseColor, MaterialData.Roughness, MaterialData.Metallic, static_cast<uint32_t>(MaterialData.AlphaMode), MaterialData.AlphaCutoff);
		if (!ModelMaterial)
		{
			return nullptr;
		}
		if (!ModelMaterial->InitializeGPU(Device.GetDevice(), BufferCount))
		{
			return nullptr;
		}

		Model->Materials.push_back(ModelMaterial);
	}

	if (!ResourceUploader.End())
	{
		return nullptr;
	}

	return Model;
}

void Renderer::BuildDrawCommand(const Scene& Scene, std::vector<DrawCommand>& OutCommands)
{
	auto& Objects = Scene.GetRenderObjects();
	uint32_t Index = 0;
	OutCommands.clear();

	for (auto& Object : Objects)
	{
		for (auto SubMesh : Object.Model->SubMeshes)
		{
			DrawCommand Command;
			Command.Mesh = Object.Model->Mesh.get();
			Command.Material = DefaultMaterial.get();
			if (SubMesh.MaterialIndex != InvalidMaterialIndex && SubMesh.MaterialIndex < Object.Model->Materials.size())
			{
				Command.Material = Object.Model->Materials[SubMesh.MaterialIndex].get();
			}
			Command.IndexStart = SubMesh.IndexStart;
			Command.IndexCount = SubMesh.IndexCount;
			Command.ObjectIndex = Index;

			OutCommands.push_back(Command);
		}
		Index++;
	}
}

bool Renderer::CreateRaytracingOutputBuffer(UINT Width, UINT Height)
{
	D3D12_RESOURCE_DESC Desc{};
	Desc.Width = Width;
	Desc.Height = Height;
	Desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
	Desc.MipLevels = 1;
	Desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	Desc.DepthOrArraySize = 1;
	Desc.SampleDesc = { 1,0 };
	Desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
	Desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

	D3D12_HEAP_PROPERTIES HeapProp{};
	HeapProp.Type = D3D12_HEAP_TYPE_DEFAULT;

	HRESULT Result = Device.GetRaytracingDevice()->CreateCommittedResource(&HeapProp, D3D12_HEAP_FLAG_NONE, &Desc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, 
		nullptr, IID_PPV_ARGS(&RaytracingOutput));
	if (FAILED(Result))
	{
		return false;
	}

	StateTracker.RegisterResource(RaytracingOutput.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	return true;
}

bool Renderer::CreateRaytracingDescriptors()
{
	RaytracingTLASSRV = SRVDescriptorAllocator.Allocate(1);
	RaytracingOutputUAV = SRVDescriptorAllocator.Allocate(1);

	D3D12_SHADER_RESOURCE_VIEW_DESC TLASSRVDesc{};
	TLASSRVDesc.ViewDimension = D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE;
	TLASSRVDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	TLASSRVDesc.RaytracingAccelerationStructure.Location = TLAS->GetTLASBuffer()->GetGPUVirtualAddress();

	Device.GetRaytracingDevice()->CreateShaderResourceView(nullptr, &TLASSRVDesc, RaytracingTLASSRV.CPU);

	D3D12_UNORDERED_ACCESS_VIEW_DESC OutputUAVDesc{};
	OutputUAVDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
	OutputUAVDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
	OutputUAVDesc.Texture2D.MipSlice = 0;
	OutputUAVDesc.Texture2D.PlaneSlice = 0;

	Device.GetRaytracingDevice()->CreateUnorderedAccessView(RaytracingOutput.Get(), nullptr, &OutputUAVDesc, RaytracingOutputUAV.CPU);
	
	return true;
}

bool Renderer::CreateRaytracedShadowMap(UINT Width, UINT Height)
{
	D3D12_RESOURCE_DESC RTShadowDesc{};
	RTShadowDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	RTShadowDesc.Format = DXGI_FORMAT_R32_FLOAT;
	RTShadowDesc.MipLevels = 1;
	RTShadowDesc.Width = Width;
	RTShadowDesc.Height = Height;
	RTShadowDesc.DepthOrArraySize = 1;
	RTShadowDesc.SampleDesc.Count = 1;
	RTShadowDesc.SampleDesc.Quality = 0;
	RTShadowDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
	RTShadowDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

	D3D12_HEAP_PROPERTIES HeapProp{};
	HeapProp.Type = D3D12_HEAP_TYPE_DEFAULT;

	HRESULT Result = Device.GetRaytracingDevice()->CreateCommittedResource(&HeapProp, D3D12_HEAP_FLAG_NONE, &RTShadowDesc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
		nullptr, IID_PPV_ARGS(&RaytracedShadowMask));
	if (FAILED(Result))
	{
		return false;
	}

	StateTracker.RegisterResource(RaytracedShadowMask.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	RaytracedShadowSRV = SRVDescriptorAllocator.Allocate(1);
	RaytracedShadowUAV = SRVDescriptorAllocator.Allocate(1);

	D3D12_UNORDERED_ACCESS_VIEW_DESC RTShadowUAVDesc{};
	RTShadowUAVDesc.Texture2D.MipSlice = 0;
	RTShadowUAVDesc.Format = DXGI_FORMAT_R32_FLOAT;
	RTShadowUAVDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
	
	Device.GetRaytracingDevice()->CreateUnorderedAccessView(RaytracedShadowMask.Get(), nullptr, &RTShadowUAVDesc, RaytracedShadowUAV.CPU);
	
	D3D12_SHADER_RESOURCE_VIEW_DESC RTShadowSRVDesc{};
	RTShadowSRVDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
	RTShadowSRVDesc.Format = DXGI_FORMAT_R32_FLOAT;
	RTShadowSRVDesc.Texture2D.MipLevels = 1;
	RTShadowSRVDesc.Texture2D.MostDetailedMip = 0;
	RTShadowSRVDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;

	Device.GetRaytracingDevice()->CreateShaderResourceView(RaytracedShadowMask.Get(), &RTShadowSRVDesc, RaytracedShadowSRV.CPU);

	return true;
}

bool Renderer::CreateRaytracedReflection(UINT Width, UINT Height)
{
	D3D12_RESOURCE_DESC RTReflectionDesc{};
	RTReflectionDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	RTReflectionDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
	RTReflectionDesc.MipLevels = 1;
	RTReflectionDesc.Width = Width;
	RTReflectionDesc.Height = Height;
	RTReflectionDesc.DepthOrArraySize = 1;
	RTReflectionDesc.SampleDesc.Count = 1;
	RTReflectionDesc.SampleDesc.Quality = 0;
	RTReflectionDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
	RTReflectionDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

	D3D12_HEAP_PROPERTIES HeapProp{};
	HeapProp.Type = D3D12_HEAP_TYPE_DEFAULT;

	HRESULT Result = Device.GetRaytracingDevice()->CreateCommittedResource(&HeapProp, D3D12_HEAP_FLAG_NONE, &RTReflectionDesc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
		nullptr, IID_PPV_ARGS(&RaytracedReflection));
	if (FAILED(Result))
	{
		return false;
	}
	StateTracker.RegisterResource(RaytracedReflection.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	RaytracedReflectionUAV = SRVDescriptorAllocator.Allocate(1);
	RaytracedReflectionSRV = SRVDescriptorAllocator.Allocate(1);

	D3D12_UNORDERED_ACCESS_VIEW_DESC RTRUAVDesc{};
	RTRUAVDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
	RTRUAVDesc.Texture2D.MipSlice = 0;
	RTRUAVDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;

	Device.GetRaytracingDevice()->CreateUnorderedAccessView(RaytracedReflection.Get(), nullptr, &RTRUAVDesc, RaytracedReflectionUAV.CPU);

	D3D12_SHADER_RESOURCE_VIEW_DESC RTRSRVDesc{};
	RTRSRVDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
	RTRSRVDesc.Texture2D.MipLevels = 1;
	RTRSRVDesc.Texture2D.MostDetailedMip = 0;
	RTRSRVDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
	RTRSRVDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;

	Device.GetRaytracingDevice()->CreateShaderResourceView(RaytracedReflection.Get(), &RTRSRVDesc, RaytracedReflectionSRV.CPU);

	return true;
}

bool Renderer::CreateReflectionHistoryTexture(UINT Width, UINT Height)
{
	D3D12_RESOURCE_DESC RHDesc{};
	RHDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	RHDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
	RHDesc.MipLevels = 1;
	RHDesc.Width = Width;
	RHDesc.Height = Height;
	RHDesc.DepthOrArraySize = 1;
	RHDesc.SampleDesc.Count = 1;
	RHDesc.SampleDesc.Quality = 0;
	RHDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
	RHDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

	D3D12_HEAP_PROPERTIES HeapProp{};
	HeapProp.Type = D3D12_HEAP_TYPE_DEFAULT;

	HRESULT Result = Device.GetRaytracingDevice()->CreateCommittedResource(&HeapProp, D3D12_HEAP_FLAG_NONE, &RHDesc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
		nullptr, IID_PPV_ARGS(&ReflectionHistory1));
	if (FAILED(Result))
	{
		return false;
	}
	Result = Device.GetRaytracingDevice()->CreateCommittedResource(&HeapProp, D3D12_HEAP_FLAG_NONE, &RHDesc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
		nullptr, IID_PPV_ARGS(&ReflectionHistory2));
	if (FAILED(Result))
	{
		return false;
	}

	StateTracker.RegisterResource(ReflectionHistory1.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	StateTracker.RegisterResource(ReflectionHistory2.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	ReflectionHistoryUAV1 = SRVDescriptorAllocator.Allocate(1);
	ReflectionHistorySRV1 = SRVDescriptorAllocator.Allocate(1);
	ReflectionHistoryUAV2 = SRVDescriptorAllocator.Allocate(1);
	ReflectionHistorySRV2 = SRVDescriptorAllocator.Allocate(1);

	D3D12_UNORDERED_ACCESS_VIEW_DESC RHUAVDesc{};
	RHUAVDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
	RHUAVDesc.Texture2D.MipSlice = 0;
	RHUAVDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;

	D3D12_SHADER_RESOURCE_VIEW_DESC RHSRVDesc{};
	RHSRVDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
	RHSRVDesc.Texture2D.MipLevels = 1;
	RHSRVDesc.Texture2D.MostDetailedMip = 0;
	RHSRVDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
	RHSRVDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;

	Device.GetRaytracingDevice()->CreateUnorderedAccessView(ReflectionHistory1.Get(), nullptr, &RHUAVDesc, ReflectionHistoryUAV1.CPU);
	Device.GetRaytracingDevice()->CreateShaderResourceView(ReflectionHistory1.Get(), &RHSRVDesc, ReflectionHistorySRV1.CPU);
	Device.GetRaytracingDevice()->CreateUnorderedAccessView(ReflectionHistory2.Get(), nullptr, &RHUAVDesc, ReflectionHistoryUAV2.CPU);
	Device.GetRaytracingDevice()->CreateShaderResourceView(ReflectionHistory2.Get(), &RHSRVDesc, ReflectionHistorySRV2.CPU);

	return true;
}

bool Renderer::CreateDepthHistoryTexture(UINT Width, UINT Height)
{
	D3D12_RESOURCE_DESC DepthHistoryDesc = DepthBuffer->GetDesc();
	DepthHistoryDesc.Flags = D3D12_RESOURCE_FLAG_NONE;

	D3D12_HEAP_PROPERTIES HeapProp{};
	HeapProp.Type = D3D12_HEAP_TYPE_DEFAULT;	

	for (int i = 0; i < 2; i++)
	{
		HRESULT Result = Device.GetDevice()->CreateCommittedResource(&HeapProp, D3D12_HEAP_FLAG_NONE, &DepthHistoryDesc, D3D12_RESOURCE_STATE_COPY_DEST,
			nullptr, IID_PPV_ARGS(&DepthHistory[i]));
		if (FAILED(Result))
		{
			return false;
		}

		StateTracker.RegisterResource(DepthHistory[i].Get(), D3D12_RESOURCE_STATE_COPY_DEST);

		DepthHistorySRV[i] = SRVDescriptorAllocator.Allocate(1);

		D3D12_SHADER_RESOURCE_VIEW_DESC SRVDesc{};
		SRVDesc.Format = DXGI_FORMAT_R32_FLOAT;
		SRVDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
		SRVDesc.Texture2D.MostDetailedMip = 0;
		SRVDesc.Texture2D.MipLevels = 1;
		SRVDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;

		Device.GetDevice()->CreateShaderResourceView(DepthHistory[i].Get(), &SRVDesc, DepthHistorySRV[i].CPU);
	}
	return true;
}

bool Renderer::CreateNormalHistoryTexture(UINT Width, UINT Height)
{
	D3D12_RESOURCE_DESC NormalDesc = GBufferB->GetDesc();
	NormalDesc.Flags = D3D12_RESOURCE_FLAG_NONE;

	D3D12_HEAP_PROPERTIES HeapProp{};
	HeapProp.Type = D3D12_HEAP_TYPE_DEFAULT;

	for (int i = 0; i < 2; i++)
	{
		HRESULT Result = Device.GetDevice()->CreateCommittedResource(&HeapProp, D3D12_HEAP_FLAG_NONE, &NormalDesc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
			IID_PPV_ARGS(&NormalHistory[i]));
		if (FAILED(Result))
		{
			return false;
		}

		StateTracker.RegisterResource(NormalHistory[i].Get(), D3D12_RESOURCE_STATE_COPY_DEST);

		NormalHistorySRV[i] = SRVDescriptorAllocator.Allocate(1);

		D3D12_SHADER_RESOURCE_VIEW_DESC SRVDesc{};
		SRVDesc.Format = NormalDesc.Format;
		SRVDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
		SRVDesc.Texture2D.MipLevels = 1;
		SRVDesc.Texture2D.MostDetailedMip = 0;
		SRVDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;

		Device.GetDevice()->CreateShaderResourceView(NormalHistory[i].Get(), &SRVDesc, NormalHistorySRV[i].CPU);
	}

	return true;
}

bool Renderer::CreatePointLightShadowMap()
{
	const UINT ShadowMapSize = 1024;

	D3D12_RESOURCE_DESC Desc{};
	Desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	Desc.Format = DXGI_FORMAT_R32_TYPELESS;
	Desc.MipLevels = 1;
	Desc.Width = ShadowMapSize;
	Desc.Height = ShadowMapSize;
	Desc.DepthOrArraySize = 6; // Cube map
	Desc.SampleDesc.Count = 1;
	Desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
	Desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

	D3D12_CLEAR_VALUE ClearValue{};
	ClearValue.Format = DXGI_FORMAT_D32_FLOAT;
	ClearValue.DepthStencil.Depth = 1.0f;
	ClearValue.DepthStencil.Stencil = 0;

	D3D12_HEAP_PROPERTIES HeapProp{};
	HeapProp.Type = D3D12_HEAP_TYPE_DEFAULT;

	HRESULT Result = Device.GetDevice()->CreateCommittedResource(&HeapProp, D3D12_HEAP_FLAG_NONE, &Desc, D3D12_RESOURCE_STATE_DEPTH_WRITE, &ClearValue, IID_PPV_ARGS(&PointLightShadowDepthTexture));
	if (FAILED(Result))
	{
		return false;
	}

	StateTracker.RegisterResource(PointLightShadowDepthTexture.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE);

	D3D12_DESCRIPTOR_HEAP_DESC DSVHeapDesc{};
	DSVHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
	DSVHeapDesc.NumDescriptors = 6;
	DSVHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
	DSVHeapDesc.NodeMask = 0;
	
	Result = Device.GetDevice()->CreateDescriptorHeap(&DSVHeapDesc, IID_PPV_ARGS(&PointLightShadowDSVHeap));
	if (FAILED(Result))
	{
		return false;
	}

	UINT DescriptorSize = Device.GetDevice()->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
	D3D12_CPU_DESCRIPTOR_HANDLE StartHandle = PointLightShadowDSVHeap->GetCPUDescriptorHandleForHeapStart();

	for (int i = 0; i < PointShadowFaceCount; i++)
	{
		D3D12_DEPTH_STENCIL_VIEW_DESC DSVDesc{};
		DSVDesc.Format = DXGI_FORMAT_D32_FLOAT;
		DSVDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY;
		DSVDesc.Texture2DArray.ArraySize = 1;
		DSVDesc.Texture2DArray.MipSlice = 0;
		DSVDesc.Texture2DArray.FirstArraySlice = i;

		PointLightShadowDSV[i] = StartHandle;
		PointLightShadowDSV[i].ptr += i * DescriptorSize;

		Device.GetDevice()->CreateDepthStencilView(PointLightShadowDepthTexture.Get(), &DSVDesc,PointLightShadowDSV[i]);
	}
	PointLightShadowSRV = SRVDescriptorAllocator.Allocate(1);

	D3D12_SHADER_RESOURCE_VIEW_DESC SRVDesc{};
	SRVDesc.Format = DXGI_FORMAT_R32_FLOAT;
	SRVDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
	SRVDesc.TextureCube.MipLevels = 1;
	SRVDesc.TextureCube.MostDetailedMip = 0;
	SRVDesc.TextureCube.ResourceMinLODClamp = 0.0f;	
	SRVDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;

	Device.GetDevice()->CreateShaderResourceView(PointLightShadowDepthTexture.Get(), &SRVDesc, PointLightShadowSRV.CPU);

	return true;
}

bool Renderer::CreateRaytracingGlobalRootSignature()
{
	D3D12_DESCRIPTOR_RANGE Ranges[5]{};

	// t0 : TLAS
	Ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	Ranges[0].NumDescriptors = 1;
	Ranges[0].BaseShaderRegister = 0;
	Ranges[0].RegisterSpace = 0;
	Ranges[0].OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	// u0 : Output
	Ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
	Ranges[1].NumDescriptors = 1;
	Ranges[1].BaseShaderRegister = 0;
	Ranges[1].RegisterSpace = 0;
	Ranges[1].OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	//GBuffer
	Ranges[2].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	Ranges[2].NumDescriptors = 4;
	Ranges[2].RegisterSpace = 0;
	Ranges[2].BaseShaderRegister = 6;
	Ranges[2].OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	Ranges[3].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
	Ranges[3].NumDescriptors = 1;
	Ranges[3].RegisterSpace = 0;
	Ranges[3].BaseShaderRegister = 1; //u1 RTShadow
	Ranges[3].OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	Ranges[4].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
	Ranges[4].NumDescriptors = 1;
	Ranges[4].RegisterSpace = 0;
	Ranges[4].BaseShaderRegister = 2; //u2 RTReflection
	Ranges[4].OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	D3D12_ROOT_PARAMETER RootParameters[7]{};
	RootParameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParameters[0].DescriptorTable.NumDescriptorRanges = 1;
	RootParameters[0].DescriptorTable.pDescriptorRanges = &Ranges[0]; //TLAS
	RootParameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

	RootParameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParameters[1].DescriptorTable.NumDescriptorRanges = 1;
	RootParameters[1].DescriptorTable.pDescriptorRanges = &Ranges[1]; //OutputUAV
	RootParameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL; 

	RootParameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
	RootParameters[2].Descriptor.RegisterSpace = 0;
	RootParameters[2].Descriptor.ShaderRegister = 0; //b0 CameraData constantBuffer
	RootParameters[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

	RootParameters[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
	RootParameters[3].Descriptor.RegisterSpace = 0;
	RootParameters[3].Descriptor.ShaderRegister = 1; //b1 : Lighting ConstantBuffer
	RootParameters[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

	RootParameters[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParameters[4].DescriptorTable.NumDescriptorRanges = 1;
	RootParameters[4].DescriptorTable.pDescriptorRanges = &Ranges[2]; //HybridGBuffer
	RootParameters[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

	RootParameters[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParameters[5].DescriptorTable.NumDescriptorRanges = 1;
	RootParameters[5].DescriptorTable.pDescriptorRanges = &Ranges[3]; //RTShadow UAV
	RootParameters[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

	RootParameters[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParameters[6].DescriptorTable.NumDescriptorRanges = 1;
	RootParameters[6].DescriptorTable.pDescriptorRanges = &Ranges[4]; //RTReflection UAV;
	RootParameters[6].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

	D3D12_STATIC_SAMPLER_DESC SamplerDesc{};
	SamplerDesc.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
	SamplerDesc.AddressU = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
	SamplerDesc.AddressV = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
	SamplerDesc.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
	SamplerDesc.MipLODBias = 0.0f;
	SamplerDesc.MaxAnisotropy = 1;
	SamplerDesc.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
	SamplerDesc.BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_BLACK;
	SamplerDesc.MinLOD = 0.0f;
	SamplerDesc.MaxLOD = D3D12_FLOAT32_MAX;
	SamplerDesc.ShaderRegister = 0; ///s0
	SamplerDesc.RegisterSpace = 0;
	SamplerDesc.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

	D3D12_ROOT_SIGNATURE_DESC RootSignatureDesc{};
	RootSignatureDesc.NumParameters = _countof(RootParameters);
	RootSignatureDesc.pParameters = RootParameters;
	RootSignatureDesc.NumStaticSamplers = 1;
	RootSignatureDesc.pStaticSamplers = &SamplerDesc;
	RootSignatureDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;
	
	Microsoft::WRL::ComPtr<ID3DBlob> SignatureBlob;
	Microsoft::WRL::ComPtr<ID3DBlob> ErrorBlob;

	HRESULT Result = D3D12SerializeRootSignature(&RootSignatureDesc, D3D_ROOT_SIGNATURE_VERSION_1, &SignatureBlob, &ErrorBlob);
	if (FAILED(Result))
	{
		return false;
	}
	
	Result = Device.GetRaytracingDevice()->CreateRootSignature(0, SignatureBlob->GetBufferPointer(), SignatureBlob->GetBufferSize(), IID_PPV_ARGS(&RaytracingGlobalRootSignature));
	if (FAILED(Result))
	{
		return false;
	}

	return true;
}

bool Renderer::CreateRaytracingStateObject()
{
	D3D12_EXPORT_DESC Exports[7] =
	{
		{ L"RayGen", nullptr,D3D12_EXPORT_FLAG_NONE},
		{ L"Miss", nullptr, D3D12_EXPORT_FLAG_NONE},
		{ L"ClosestHit", nullptr, D3D12_EXPORT_FLAG_NONE},
		{ L"ShadowClosestHit", nullptr, D3D12_EXPORT_FLAG_NONE},
		{ L"ShadowMiss", nullptr, D3D12_EXPORT_FLAG_NONE},
		{ L"ShadowRayGen", nullptr, D3D12_EXPORT_FLAG_NONE},
		{ L"ReflectionRayGen", nullptr, D3D12_EXPORT_FLAG_NONE}
	};

	D3D12_DXIL_LIBRARY_DESC DXILLibraryDesc{};
	DXILLibraryDesc.DXILLibrary.BytecodeLength = RaytracingLibrary->GetBufferSize();
	DXILLibraryDesc.DXILLibrary.pShaderBytecode = RaytracingLibrary->GetBufferPointer();
	DXILLibraryDesc.NumExports = _countof(Exports);
	DXILLibraryDesc.pExports = Exports;

	D3D12_HIT_GROUP_DESC HitGroupDesc{};
	HitGroupDesc.HitGroupExport = L"HitGroup";
	HitGroupDesc.ClosestHitShaderImport = L"ClosestHit";
	HitGroupDesc.AnyHitShaderImport = nullptr;
	HitGroupDesc.IntersectionShaderImport = nullptr;
	HitGroupDesc.Type = D3D12_HIT_GROUP_TYPE_TRIANGLES;

	D3D12_HIT_GROUP_DESC ShadowHitGroupDesc{};
	ShadowHitGroupDesc.HitGroupExport = L"ShadowHitGroup";
	ShadowHitGroupDesc.ClosestHitShaderImport = L"ShadowClosestHit";
	ShadowHitGroupDesc.AnyHitShaderImport = nullptr;
	ShadowHitGroupDesc.IntersectionShaderImport = nullptr;
	ShadowHitGroupDesc.Type = D3D12_HIT_GROUP_TYPE_TRIANGLES;

	D3D12_RAYTRACING_SHADER_CONFIG ShaderConfig{};
	ShaderConfig.MaxPayloadSizeInBytes = sizeof(float) * 3;
	ShaderConfig.MaxAttributeSizeInBytes = sizeof(float) * 2;
	
	D3D12_RAYTRACING_PIPELINE_CONFIG PipelineConfig{};
	PipelineConfig.MaxTraceRecursionDepth = 2;

	D3D12_GLOBAL_ROOT_SIGNATURE GlobalRootSignature{};
	GlobalRootSignature.pGlobalRootSignature = RaytracingGlobalRootSignature.Get();

	D3D12_LOCAL_ROOT_SIGNATURE LocalRootSignature{};
	LocalRootSignature.pLocalRootSignature = RaytracingLocalRootSignature.Get();

	D3D12_STATE_SUBOBJECT Subobjects[8]{};
	Subobjects[0].Type = D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY;
	Subobjects[0].pDesc = &DXILLibraryDesc;

	Subobjects[1].Type = D3D12_STATE_SUBOBJECT_TYPE_HIT_GROUP;
	Subobjects[1].pDesc = &HitGroupDesc;

	Subobjects[2].Type = D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG;
	Subobjects[2].pDesc = &ShaderConfig;

	Subobjects[3].Type = D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG;
	Subobjects[3].pDesc = &PipelineConfig;

	Subobjects[4].Type = D3D12_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE;
	Subobjects[4].pDesc = &GlobalRootSignature;

	Subobjects[5].Type = D3D12_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE;
	Subobjects[5].pDesc = &LocalRootSignature;

	const wchar_t* LocalRootExports[] =
	{
		L"HitGroup"
	};
	D3D12_SUBOBJECT_TO_EXPORTS_ASSOCIATION Association{};
	Association.NumExports = 1;
	Association.pExports = LocalRootExports;
	Association.pSubobjectToAssociate = &Subobjects[5];

	Subobjects[6].Type = D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION;
	Subobjects[6].pDesc = &Association;

	Subobjects[7].Type = D3D12_STATE_SUBOBJECT_TYPE_HIT_GROUP;
	Subobjects[7].pDesc = &ShadowHitGroupDesc;

	D3D12_STATE_OBJECT_DESC StateObjectDesc{};
	StateObjectDesc.NumSubobjects = _countof(Subobjects);
	StateObjectDesc.pSubobjects = Subobjects;
	StateObjectDesc.Type = D3D12_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;

	HRESULT Result = Device.GetRaytracingDevice()->CreateStateObject(&StateObjectDesc, IID_PPV_ARGS(&RaytracingStateObject));
	if (FAILED(Result))
	{
		return false;
	}
	Result = RaytracingStateObject.As(&RaytracingPipelineStateProperties);
	if (FAILED(Result))
	{
		return false;
	}
	return true;
}

bool Renderer::CreateShaderBindingTable()
{
	void* RayGenIdentifier = RaytracingPipelineStateProperties->GetShaderIdentifier(L"RayGen");
	void* ShadowRayGenIdentifier = RaytracingPipelineStateProperties->GetShaderIdentifier(L"ShadowRayGen");
	void* ReflectionRayGenIdentifier = RaytracingPipelineStateProperties->GetShaderIdentifier(L"ReflectionRayGen");
	void* MissIdentifier = RaytracingPipelineStateProperties->GetShaderIdentifier(L"Miss");
	void* ShadowMissIdentifier = RaytracingPipelineStateProperties->GetShaderIdentifier(L"ShadowMiss");

	if(!RayGenIdentifier || !ShadowRayGenIdentifier || !ReflectionRayGenIdentifier || !MissIdentifier || !ShadowMissIdentifier)
	{
		return false;
	}

	if (!CreateShaderTable(RayGenIdentifier, RayGenShaderTable))
	{
		return false;
	}
	if (!CreateShaderTable(ShadowRayGenIdentifier, ShadowRayGenShaderTable))
	{
		return false;
	}
	if (!CreateShaderTable(ReflectionRayGenIdentifier, ReflectionRayGenShaderTable))
	{
		return false;
	}
	if (!CreateMissShaderTable(MissIdentifier, ShadowMissIdentifier))
	{
		return false;
	}
	return true;
}

bool Renderer::CreateShaderTable(const void* ShaderIdentifier, Microsoft::WRL::ComPtr<ID3D12Resource>& OutBuffer)
{
	UINT BufferSize = D3D12_RAYTRACING_SHADER_TABLE_BYTE_ALIGNMENT;

	D3D12_HEAP_PROPERTIES HeapProp{};
	HeapProp.Type = D3D12_HEAP_TYPE_UPLOAD;

	D3D12_RESOURCE_DESC BufferDesc{};
	BufferDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	BufferDesc.Width = BufferSize;
	BufferDesc.Height = 1;
	BufferDesc.MipLevels = 1;
	BufferDesc.DepthOrArraySize = 1;
	BufferDesc.SampleDesc.Count = 1;
	BufferDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

	HRESULT Result = Device.GetRaytracingDevice()->CreateCommittedResource(&HeapProp, D3D12_HEAP_FLAG_NONE, &BufferDesc, D3D12_RESOURCE_STATE_GENERIC_READ,
		nullptr, IID_PPV_ARGS(&OutBuffer));
	if (FAILED(Result))
	{
		return false;
	}

	void* MappedData;
	Result = OutBuffer->Map(0, nullptr, &MappedData);
	if (FAILED(Result))
	{
		return false;
	}
	memcpy(MappedData, ShaderIdentifier, D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES);
	OutBuffer->Unmap(0, nullptr);

	return true;
}

bool Renderer::CreateMissShaderTable(const void* MissIdentifier, const void* ShadowMissIdentifier)
{
	UINT BufferSize = D3D12_RAYTRACING_SHADER_TABLE_BYTE_ALIGNMENT;

	D3D12_HEAP_PROPERTIES HeapProp{};
	HeapProp.Type = D3D12_HEAP_TYPE_UPLOAD;

	D3D12_RESOURCE_DESC BufferDesc{};
	BufferDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	BufferDesc.Width = BufferSize;
	BufferDesc.Height = 1;
	BufferDesc.MipLevels = 1;
	BufferDesc.DepthOrArraySize = 1;
	BufferDesc.SampleDesc.Count = 1;
	BufferDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

	HRESULT Result = Device.GetRaytracingDevice()->CreateCommittedResource(&HeapProp, D3D12_HEAP_FLAG_NONE, &BufferDesc, D3D12_RESOURCE_STATE_GENERIC_READ,
		nullptr, IID_PPV_ARGS(&MissShaderTable));
	if (FAILED(Result))
	{
		return false;
	}

	void* MappedData;
	Result = MissShaderTable->Map(0, nullptr, &MappedData);
	if (FAILED(Result))
	{
		return false;
	}
	memcpy(MappedData, MissIdentifier, D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES);
	memcpy(reinterpret_cast<uint8_t*>(MappedData) + D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES, ShadowMissIdentifier, D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES);

	MissShaderTable->Unmap(0, nullptr);

	return true;
}

bool Renderer::CreateHitShaderTable(const Scene& Scene, UINT FrameIndex)
{
	HitGroupRecordCount = 0;
	for (int i = 0; i < Scene.GetRenderObjects().size(); i++)
	{
		HitGroupRecordCount += Scene.GetRenderObjects()[i].Model->SubMeshes.size() * 2; //Camera용 Record + Shadow용 Record 2개라 *2
	}

	const UINT ShaderIdentifierSize = D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES;
	const UINT LocalRootArgumentSize = sizeof(D3D12_GPU_VIRTUAL_ADDRESS) * 3 + sizeof(D3D12_GPU_DESCRIPTOR_HANDLE) * 3; //VertexBuffer, IndexBuffer, MaterialConstant + TextureDescriptorHandle(Basecolor, MRTexture, Normal)

	//32byte Alignment
	HitGroupRecordSize = (ShaderIdentifierSize + LocalRootArgumentSize + D3D12_RAYTRACING_SHADER_RECORD_BYTE_ALIGNMENT - 1) & ~(D3D12_RAYTRACING_SHADER_RECORD_BYTE_ALIGNMENT - 1);
	D3D12_HEAP_PROPERTIES HeapProp{};
	HeapProp.Type = D3D12_HEAP_TYPE_UPLOAD;

	D3D12_RESOURCE_DESC BufferDesc{};
	BufferDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	BufferDesc.Width = HitGroupRecordSize * HitGroupRecordCount;
	BufferDesc.Height = 1;
	BufferDesc.MipLevels = 1;
	BufferDesc.DepthOrArraySize = 1;
	BufferDesc.SampleDesc.Count = 1;
	BufferDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

	HRESULT Result = Device.GetRaytracingDevice()->CreateCommittedResource(&HeapProp, D3D12_HEAP_FLAG_NONE, &BufferDesc, D3D12_RESOURCE_STATE_GENERIC_READ,
		nullptr, IID_PPV_ARGS(&HitGroupShaderTable[FrameIndex]));
	if (FAILED(Result))
	{
		return false;
	}

	void* MappedData;
	Result = HitGroupShaderTable[FrameIndex]->Map(0, nullptr, &MappedData);
	if (FAILED(Result))
	{
		return false;
	}

	UINT RecordIndex = 0;
	for (const auto& Object : Scene.GetRenderObjects())
	{
		for (const auto& Submesh : Object.Model->SubMeshes)
		{
			uint8_t* Record = reinterpret_cast<uint8_t*>(MappedData) + RecordIndex * HitGroupRecordSize;
			// 0 ~ 31
			memcpy(Record, RaytracingPipelineStateProperties->GetShaderIdentifier(L"HitGroup"), ShaderIdentifierSize);

			D3D12_GPU_VIRTUAL_ADDRESS VertexAddress = Object.Model->Mesh->GetVertexBuffer()->GetGPUVirtualAddress();
			D3D12_GPU_VIRTUAL_ADDRESS IndexAddress = Object.Model->Mesh->GetIndexBuffer()->GetGPUVirtualAddress() + Submesh.IndexStart * sizeof(uint32_t);
			
			Material* CurrentMaterial = DefaultMaterial.get();
			if (Submesh.MaterialIndex != InvalidMaterialIndex && Submesh.MaterialIndex < Object.Model->Materials.size())
			{
				CurrentMaterial = Object.Model->Materials[Submesh.MaterialIndex].get();
			}
			D3D12_GPU_VIRTUAL_ADDRESS MaterialConstantAddress = CurrentMaterial->GetConstantBufferGPUAddress(FrameIndex);

			// 32 ~ 39
			memcpy(Record + ShaderIdentifierSize, &VertexAddress, sizeof(VertexAddress));

			// 40 ~ 47
			memcpy(Record + ShaderIdentifierSize + sizeof(VertexAddress), &IndexAddress, sizeof(IndexAddress));
			
			//48~55
			memcpy(Record + ShaderIdentifierSize + sizeof(VertexAddress) + sizeof(IndexAddress), &MaterialConstantAddress, sizeof(MaterialConstantAddress));

			D3D12_GPU_DESCRIPTOR_HANDLE BaseColorHandle = CurrentMaterial->GetAlbedoTexture()->GetSRV().GPU;
			D3D12_GPU_DESCRIPTOR_HANDLE MRTexture = CurrentMaterial->GetMetallicRoughnessTexture()->GetSRV().GPU;
			D3D12_GPU_DESCRIPTOR_HANDLE NormalTexture = CurrentMaterial->GetNormalTexture()->GetSRV().GPU;
			
			//56~63
			memcpy(Record + ShaderIdentifierSize + sizeof(VertexAddress) + sizeof(IndexAddress) + sizeof(MaterialConstantAddress),
				&BaseColorHandle, sizeof(BaseColorHandle));
			//64~71
			memcpy(Record + ShaderIdentifierSize + sizeof(VertexAddress) + sizeof(IndexAddress) + sizeof(MaterialConstantAddress) + sizeof(BaseColorHandle),
				&MRTexture, sizeof(MRTexture));
			//72~79
			memcpy(Record + ShaderIdentifierSize + sizeof(VertexAddress) + sizeof(IndexAddress) + sizeof(MaterialConstantAddress) + sizeof(BaseColorHandle) + sizeof(MRTexture),
				&NormalTexture, sizeof(NormalTexture));

			RecordIndex++;
			Record = reinterpret_cast<uint8_t*>(MappedData) + RecordIndex * HitGroupRecordSize;
			// 96 ~ 127
			memcpy(Record, RaytracingPipelineStateProperties->GetShaderIdentifier(L"ShadowHitGroup"), ShaderIdentifierSize);
			//128 ~ 191 Padding
			RecordIndex++;
		}
	}

	HitGroupShaderTable[FrameIndex]->Unmap(0, nullptr);

	return true;
}

bool Renderer::CreateLocalRootSignature()
{
	D3D12_DESCRIPTOR_RANGE TextureRanges[3]{};
	TextureRanges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	TextureRanges[0].NumDescriptors = 1;
	TextureRanges[0].BaseShaderRegister = 3; // t3 BaseColorTexture
	TextureRanges[0].RegisterSpace = 0;
	TextureRanges[0].OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	TextureRanges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	TextureRanges[1].NumDescriptors = 1;
	TextureRanges[1].BaseShaderRegister = 4; //t4 MRTexture
	TextureRanges[1].RegisterSpace = 0;
	TextureRanges[1].OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	TextureRanges[2].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	TextureRanges[2].NumDescriptors = 1;
	TextureRanges[2].BaseShaderRegister = 5; //t5 NormalTexture
	TextureRanges[2].RegisterSpace = 0;
	TextureRanges[2].OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

	D3D12_ROOT_PARAMETER RootParams[6]{};
	RootParams[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
	RootParams[0].Descriptor.RegisterSpace = 0;
	RootParams[0].Descriptor.ShaderRegister = 1; // t1 : Vertices
	RootParams[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

	RootParams[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
	RootParams[1].Descriptor.RegisterSpace = 0;	
	RootParams[1].Descriptor.ShaderRegister = 2; // t2 : Indices
	RootParams[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

	RootParams[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
	RootParams[2].Descriptor.RegisterSpace = 0;
	RootParams[2].Descriptor.ShaderRegister = 2; //b2 : Material Constant Buffer;
	RootParams[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

	RootParams[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParams[3].DescriptorTable.NumDescriptorRanges = 1;
	RootParams[3].DescriptorTable.pDescriptorRanges = &TextureRanges[0];
	RootParams[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

	RootParams[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParams[4].DescriptorTable.NumDescriptorRanges = 1;
	RootParams[4].DescriptorTable.pDescriptorRanges = &TextureRanges[1];
	RootParams[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

	RootParams[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	RootParams[5].DescriptorTable.NumDescriptorRanges = 1;
	RootParams[5].DescriptorTable.pDescriptorRanges = &TextureRanges[2];
	RootParams[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

	D3D12_ROOT_SIGNATURE_DESC RootSignatureDesc{};
	RootSignatureDesc.NumParameters = _countof(RootParams);
	RootSignatureDesc.pParameters = RootParams;
	RootSignatureDesc.NumStaticSamplers = 0;
	RootSignatureDesc.pStaticSamplers = nullptr;
	RootSignatureDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE;

	Microsoft::WRL::ComPtr<ID3DBlob> SignatureBlob;
	Microsoft::WRL::ComPtr<ID3DBlob> ErrorBlob;

	HRESULT Result = D3D12SerializeRootSignature(&RootSignatureDesc, D3D_ROOT_SIGNATURE_VERSION_1, &SignatureBlob, &ErrorBlob);
	if (FAILED(Result))
	{
		return false;
	}

	Result = Device.GetRaytracingDevice()->CreateRootSignature(0, SignatureBlob->GetBufferPointer(), SignatureBlob->GetBufferSize(), IID_PPV_ARGS(&RaytracingLocalRootSignature));
	if (FAILED(Result))
	{
		return false;
	}
	return true;
}

bool Renderer::StartRecordingWorkers()
{
	try {
		GBufferWorker.Start();
		ShadowWorker.Start();

		return true;
	}
	catch (...) {
		GBufferWorker.Stop();
		ShadowWorker.Stop();

		return false;
	}
}

bool Renderer::InitializeGpuTimestampResources()
{
	D3D12_QUERY_HEAP_DESC QueryHeapDesc = {};
	QueryHeapDesc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
	QueryHeapDesc.Count = 8 * BufferCount; //GBufferPass Start/End, ShadowPass Start/End DeferredPass Start/End, ToneMappingPass Start/End
	QueryHeapDesc.NodeMask = 0;

	HRESULT Result = Device.GetDevice()->CreateQueryHeap(&QueryHeapDesc, IID_PPV_ARGS(&GPUTimeStampQueryHeap));
	if (FAILED(Result))
	{
		return false;
	}
	Result = CommandQueue.GetNativeCommandQueue()->GetTimestampFrequency(&GPUTimeFrequency);
	if (FAILED(Result))
	{
		return false;
	}	

	return true;
}

bool Renderer::ReadRasterGPUTimeStamp(FrameResource& Frame, double& OutGBufferGpuTime, double& OutShadowGpuTime, double& OutDeferredGpuTime, double& OutToneMappingGpuTime)
{
	D3D12_RANGE ReadRange = { 0, sizeof(uint64_t) * 8};
	void* MappedData = nullptr;
	HRESULT Result = Frame.GPUTimeStampBuffer->Map(0, &ReadRange, &MappedData);

	if (FAILED(Result) || MappedData == nullptr)
	{
		return false;
	}

	const UINT64* Timestamps = static_cast<const UINT64*>(MappedData);

	UINT64 GBufferStartTick = Timestamps[0];
	UINT64 GBufferEndTick = Timestamps[1];
	UINT64 ShadowStartTick = Timestamps[2];
	UINT64 ShadowEndTick = Timestamps[3];
	UINT64 DeferredStartTick = Timestamps[4];
	UINT64 DeferredEndTick = Timestamps[5];
	UINT64 ToneMappingStratTick = Timestamps[6];
	UINT64 ToneMappingEndTick = Timestamps[7];

	OutGBufferGpuTime = static_cast<double>(GBufferEndTick - GBufferStartTick) * 1000.0 / static_cast<double>(GPUTimeFrequency);
	OutShadowGpuTime = static_cast<double>(ShadowEndTick - ShadowStartTick) * 1000.0 / static_cast<double>(GPUTimeFrequency);
	OutDeferredGpuTime = static_cast<double>(DeferredEndTick - DeferredStartTick) * 1000.0 / static_cast<double>(GPUTimeFrequency);
	OutToneMappingGpuTime = static_cast<double>(ToneMappingEndTick - ToneMappingStratTick) * 1000.0 / static_cast<double>(GPUTimeFrequency);	

	D3D12_RANGE WriteRange = { 0, 0 };
	Frame.GPUTimeStampBuffer->Unmap(0, &WriteRange);
	Frame.bGpuTimeStampPending = false;

	return true;
}
