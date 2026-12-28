#pragma once

#include "D3D12CommandQueue.h"
#include "D3D12CommandContext.h"
#include "D3D12SwapChain.h"
#include "D3D12ResourceUploader.h"
#include "D3D12DescriptorAllocator.h"
#include "Mesh.h"
#include "Texture.h"
#include "GLTFLoader.h"
#include "ImageLoader.h"
#include "RenderModel.h"
#include "RenderObject.h"
#include "Scene.h"
#include "Light.h"
#include "DrawCommand.h"
#include "D3D12ResourceStateTracker.h"
#include "RenderGraph.h"
#include "RenderRecordingWorker.h"
#include "dxgi1_6.h"
#include "dxcapi.h"
#include "DirectXMath.h"
#include <vector>
#include <memory>
#include <atomic>
#include <fstream>

//#include <wincodec.h>
//#include <wrl.h>
//
//#pragma comment(lib, "windowscodecs.lib")

static constexpr UINT MaxRenderObjects = 1024;
constexpr UINT PointShadowFaceCount = 6;
struct PointShadowFaceConstant
{
	DirectX::XMFLOAT4X4 LightViewProjectionMatrix;
};

constexpr UINT PointShadowFaceStride = (sizeof(PointShadowFaceConstant) + 255) & ~255;

class IDxcBlob;
class Camera;
class Material;
class TopLevelAccelerationStructure;

enum class RenderMode
{
	E_Raster,
	E_Raytracing,
	E_Hybrid
};

struct PassCommandResources
{
	Microsoft::WRL::ComPtr<ID3D12CommandAllocator> Allocator;
	D3D12CommandContext Context;
};

struct FrameResource
{
	PassCommandResources GBufferPassCommand;
	PassCommandResources ShadowPassCommand;

	Microsoft::WRL::ComPtr<ID3D12CommandAllocator> CommandAllocator = nullptr;
	UINT FenceValue = 0;

	Microsoft::WRL::ComPtr<ID3D12Resource> ObjectConstantBuffer = nullptr;
	uint8_t* ObjectConstantBufferMappedData = nullptr;

	Microsoft::WRL::ComPtr<ID3D12Resource> SceneConstantBuffer = nullptr;
	void* SceneConstantBufferMappedData = nullptr;

	Microsoft::WRL::ComPtr<ID3D12Resource> DirLgtConstantBuffer = nullptr;
	void* DirLgtConstantBufferMappedData = nullptr;

	Microsoft::WRL::ComPtr<ID3D12Resource> PointLgtConstantBuffer = nullptr;
	void* PointLgtConstantBufferMappedData = nullptr;

	Microsoft::WRL::ComPtr<ID3D12Resource> PointLgtBuffer = nullptr; //Structured Buffer
	void* PointLgtBufferMappedData = nullptr;
	D3D12DescriptorHandle PointLgtSRV;

	Microsoft::WRL::ComPtr<ID3D12Resource> ShadowPassConstantBuffer;
	void* ShadowPassMappedData = nullptr;

	Microsoft::WRL::ComPtr<ID3D12Resource> DeferredPassConstantBuffer;
	void* DeferredPassMappedData = nullptr;

	Microsoft::WRL::ComPtr<ID3D12Resource> ReflectionAccumulationConstantBuffer;
	void* ReflectionAccumulationMappedData = nullptr;

	bool bGpuTimeStampPending = false;
	Microsoft::WRL::ComPtr<ID3D12Resource> GPUTimeStampBuffer;

	Microsoft::WRL::ComPtr<ID3D12Resource> PointShadowFaceConstantBuffer;
	uint8_t* PointShadowFaceMappedData = nullptr;
};

struct ObjectConstant
{
	DirectX::XMFLOAT4X4 WorldMatrix;
	DirectX::XMFLOAT4X4 WorldInverseTranspose;
	DirectX::XMFLOAT4X4 PrevWorldMatrix;
	float ObjectHistoryValid = 0.0f;
	float Padding[3]{};
};

struct SceneConstant
{
	DirectX::XMFLOAT4X4 ViewMatrix;
	DirectX::XMFLOAT4X4 ProjectionMatrix;
	DirectX::XMFLOAT4X4 PreviousViewProjection;
	DirectX::XMFLOAT3 CameraPosition;
	float HistoryValid;

	DirectX::XMFLOAT2 RenderTargetSize;
	DirectX::XMFLOAT2 Padding;
};
struct DeferredPassConstant
{
	DirectX::XMFLOAT4X4 InverseViewMatrix;
	DirectX::XMFLOAT3 CameraPosition;
	UINT SampleFrameIndex;

	DirectX::XMFLOAT4X4 ViewProjectionMatrix;
};

struct DirectionalLightConstant
{
	DirectX::XMFLOAT3 Direction = { 1.0f, -0.5f, 1.0f };
	float Intensity = 1.0f;
	DirectX::XMFLOAT3 Color{ 1.0f,1.0f,1.0f };
	float AmbientIntensity = 0.5f;
};

struct PointLightGPU
{
	DirectX::XMFLOAT3 Position{};
	float Range = 1.0f;

	DirectX::XMFLOAT3 Color{ 1.0f, 1.0f, 1.0f };
	float Intensity = 1.0f;
};
struct PointLightConstant
{
	UINT NumLights;
	UINT Padding[3];
};

struct ShadowPassConstant
{
	DirectX::XMFLOAT4X4 LightViewProjectionMatrix;
};

struct ReflectionAccumulationConstant
{
	UINT Width;
	UINT Height;
	UINT HistoryFrameCount;
	UINT Padding;
};

class Renderer
{
public:
	Renderer();
	~Renderer();

	void SetRenderMode(RenderMode Mode)
	{ 
		if (CurrentRenderMode == Mode)
		{
			return;
		}
		CurrentRenderMode = Mode; 
		ReflectionHistoryFrameCount = 0;
		bPrevReflectionViewProjection = false;
	}

	uint64_t GetPresentedFrameCount() const
	{
		return PresentedFrameCount.load();
	}

	bool Initialize(HWND Hwnd, UINT Width, UINT Height);

	void RenderGBufferPass(ID3D12GraphicsCommandList* CommandList, std::vector<DrawCommand>& DrawCommands, FrameResource& Frame, UINT FrameIndex);
	void RenderShadowPass(ID3D12GraphicsCommandList* CommandList, std::vector<DrawCommand>& DrawCommands, FrameResource& Frame, UINT FrameIndex);
	void RenderPointShadowPass(ID3D12GraphicsCommandList* CommandList, std::vector<DrawCommand>& DrawCommands, FrameResource& Frame, UINT FrameIndex);
	void RenderDeferredLightingPass(ID3D12GraphicsCommandList* CommandList, FrameResource& Frame, const D3D12DescriptorHandle* ReflectionInputSRV = nullptr);
	void RenderSSRPass(ID3D12GraphicsCommandList* CommandList, FrameResource& Frame);
	void RenderToneMapping(ID3D12GraphicsCommandList* CommandList, FrameResource& Frame, D3D12DescriptorHandle& InputSRV);
	void RenderRaytracingPass(ID3D12GraphicsCommandList4* CommandList, FrameResource& Frame);
	void RenderRaytracedShadowPass(ID3D12GraphicsCommandList4* CommandList, FrameResource& Frame);
	void RenderRaytracedReflectionPass(ID3D12GraphicsCommandList4* CommandList, FrameResource& Frame);
	void RenderReflectionAccumulationPass(ID3D12GraphicsCommandList* CommandList, FrameResource& Frame, const D3D12DescriptorHandle& PreviousHistorySRV, const D3D12DescriptorHandle& OutputHistoryUAV, const D3D12DescriptorHandle& PrevDepthSRV, const D3D12DescriptorHandle& PrevNormalSRV);
	
	void RenderFrame(const Scene& Scene, const Camera& MainCamera);

	bool CreatePassCommandResources(PassCommandResources& Resources);

	bool CreateMainRootSignature();
	bool CreateMainPipelineState();

	bool CreateShadowRootSignature();
	bool CreateShadowPipelineState();

	bool CreateGBufferRootSignature();
	bool CreateGBufferPipelineState();

	bool CreateDeferredLightingRootSignature();
	bool CreateDeferredLightingPipelineState();

	bool CreateSSRRootSignature();
	bool CreateSSRPipelineState();

	bool CreateMipRootSignature();
	bool CreateMipPipelineState();

	bool CreateToneMappingRootSignature();
	bool CreateToneMappingPipelineState();

	bool CreateReflectionAccumulationRootSignature();
	bool CreateReflectionAccumulationPipelineState();

	bool CreateShaders();
	Microsoft::WRL::ComPtr<IDxcBlob> CompileShader(const wchar_t* FilePath, const wchar_t* EntryPoint, const wchar_t* TargetProfile);
	bool CompileRaytracingShader(const wchar_t* FilePath, Microsoft::WRL::ComPtr<IDxcBlob>& OutShaderBlob);
	
	bool CreateDepthBuffer();
	bool CreateShadowMap();
	bool CreateGBuffers(uint32_t Width, uint32_t Height);
	bool CreateSSRSceneColor(uint32_t Width, uint32_t Height);
	bool CreateSceneColor(uint32_t Width, uint32_t Height);
	bool CreateMappedConstantBuffer(uint64_t DataSize, Microsoft::WRL::ComPtr<ID3D12Resource>& OutResource, void** OutMappedData);
	bool CreatePointLightBuffer(FrameResource& Frame);

	bool GenerateMipmaps(ID3D12Resource* Resource, TextureColorSpace ColorSpace);
	std::shared_ptr<Texture> CreateTexture(const ImageData& Image, TextureColorSpace ColorSpace);
	std::unique_ptr<Mesh> CreateMesh(const MeshData& Data);

	void UpdateShadowPassConstant(FrameResource& Frame);
	void UpdatePointShadowFaceConstants(FrameResource& Frame, const PointLight& Light);

	void UpdateShadowViewport(UINT Width, UINT Height);
	void UpdateViewport(UINT Width, UINT Height);

	void UpdateReflectionHistory(const DirectX::XMMATRIX& ViewProjection);

	//Application 호출용 임시 함수
	std::shared_ptr<RenderModel> CreateRenderModel(const std::string& FilePath);
	std::shared_ptr<RenderModel> CreateRenderModel(const ModelData& Data);

	void BuildDrawCommand(const Scene& Scene, std::vector<DrawCommand>& OutCommands);

	bool CreateRaytracingOutputBuffer(UINT Width, UINT Height);
	bool CreateRaytracingDescriptors();

	bool CreateRaytracedShadowMap(UINT Width, UINT Height);
	bool CreateRaytracedReflection(UINT Width, UINT Height);
	bool CreateReflectionHistoryTexture(UINT Width, UINT Height);
	bool CreateDepthHistoryTexture(UINT Width, UINT Height);
	bool CreateNormalHistoryTexture(UINT Width, UINT Height);
	bool CreatePointLightShadowMap();

	bool CreateRaytracingGlobalRootSignature();
	bool CreateRaytracingStateObject();

	bool CreateShaderBindingTable();
	bool CreateShaderTable(const void* ShaderIdentifier, Microsoft::WRL::ComPtr<ID3D12Resource>& OutBuffer);
	bool CreateMissShaderTable(const void* MissIdentifier, const void* ShadowMissIdentifier);
	bool CreateHitShaderTable(const Scene& Scene, UINT FrameIndex);

	bool CreateLocalRootSignature();

	bool StartRecordingWorkers();

	bool InitializeGpuTimestampResources();
	bool ReadRasterGPUTimeStamp(FrameResource& Frame, double& OutGpuTime, double& OutShadowGpuTime, double& OutDeferredGpuTime, double& OutToneMappingGpuTime);
private:
	RenderMode CurrentRenderMode = RenderMode::E_Raster;
	std::atomic<uint64_t> PresentedFrameCount{ 0 };

	D3D12Device Device;
	D3D12CommandQueue CommandQueue;
	D3D12CommandContext CommandContext;
	D3D12SwapChain SwapChain;

	FrameResource Frame[BufferCount];

	Microsoft::WRL::ComPtr<ID3D12RootSignature> MainRootSignature = nullptr;
	Microsoft::WRL::ComPtr<ID3D12RootSignature> ShadowRootSignature = nullptr;
	Microsoft::WRL::ComPtr<ID3D12RootSignature> GBufferRootSignature = nullptr;
	Microsoft::WRL::ComPtr<ID3D12RootSignature> DeferredLightingRootSignature = nullptr;
	Microsoft::WRL::ComPtr<ID3D12RootSignature> ToneMappingRootSignature = nullptr;

	Microsoft::WRL::ComPtr<IDxcBlob> MainVertexShader;
	Microsoft::WRL::ComPtr<IDxcBlob> MainPixelShader;

	Microsoft::WRL::ComPtr<IDxcBlob> ShadowVertexShader;
	Microsoft::WRL::ComPtr<IDxcBlob> ShadowPixelShader;

	Microsoft::WRL::ComPtr<IDxcBlob> GBufferVertexShader;
	Microsoft::WRL::ComPtr<IDxcBlob> GBufferPixelShader;

	Microsoft::WRL::ComPtr<IDxcBlob> DeferredLightingVertexShader;
	Microsoft::WRL::ComPtr<IDxcBlob> DeferredLightingPixelShader;

	Microsoft::WRL::ComPtr<IDxcBlob> SSRVertexShader;
	Microsoft::WRL::ComPtr<IDxcBlob> SSRPixelShader;

	Microsoft::WRL::ComPtr<IDxcBlob> MipComputeShader;

	Microsoft::WRL::ComPtr<IDxcBlob> ToneMappingVertexShader;
	Microsoft::WRL::ComPtr<IDxcBlob> ToneMappingPixelShader;
	
	Microsoft::WRL::ComPtr<IDxcBlob> RaytracingLibrary = nullptr;

	Microsoft::WRL::ComPtr<ID3D12PipelineState> MainPipelineState = nullptr;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> ShadowPipelineState = nullptr;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> GBufferPipelineState = nullptr;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> DeferredLightingPipelineState = nullptr;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> ToneMappingPipelineState = nullptr;

	DirectionalLightConstant DirLgtData{};
	PointLightConstant PointLgtData{};

	D3D12ResourceUploader ResourceUploader{};
	D3D12DescriptorAllocator SRVDescriptorAllocator;
	D3D12DescriptorAllocator MipDescriptorAllocator;

	GLTFLoader ModelLoader;
	ImageLoader TextureImageLoader;

	ResourceStateTracker StateTracker;
	RenderGraph Graph;

	std::shared_ptr<Texture> DefaultWhiteTexture;
	std::shared_ptr<Texture> DefaultNormalTexture;
	std::shared_ptr<Material> DefaultMaterial;

	Microsoft::WRL::ComPtr<ID3D12Resource> DepthBuffer = nullptr;
	Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> DSVHeap = nullptr;
	D3D12_CPU_DESCRIPTOR_HANDLE DSV;

	Microsoft::WRL::ComPtr<ID3D12Resource> ShadowDepthTexture;
	Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> ShadowDSVHeap;
	D3D12_CPU_DESCRIPTOR_HANDLE ShadowDSV;
	D3D12DescriptorHandle ShadowSRV;
	
	Microsoft::WRL::ComPtr<ID3D12Resource> PointLightShadowDepthTexture;
	Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> PointLightShadowDSVHeap;

	D3D12_CPU_DESCRIPTOR_HANDLE PointLightShadowDSV[PointShadowFaceCount]{};
	D3D12DescriptorHandle PointLightShadowSRV;

	Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> GBufferRTVDescriptorHeap;
	D3D12DescriptorHandle GBufferDescriptorTable;

	Microsoft::WRL::ComPtr<ID3D12Resource> GBufferA; //BaseColor
	Microsoft::WRL::ComPtr<ID3D12Resource> GBufferB; //Normal
	Microsoft::WRL::ComPtr<ID3D12Resource> GBufferC; //MRTexture
	Microsoft::WRL::ComPtr<ID3D12Resource> GBufferVelocity; //MotionVector

	D3D12_CPU_DESCRIPTOR_HANDLE GBufferARTV;
	D3D12_CPU_DESCRIPTOR_HANDLE GBufferBRTV;
	D3D12_CPU_DESCRIPTOR_HANDLE GBufferCRTV;
	D3D12_CPU_DESCRIPTOR_HANDLE GBufferVelocityRTV;

	D3D12DescriptorHandle GBufferASRV;
	D3D12DescriptorHandle GBufferBSRV;
	D3D12DescriptorHandle GBufferCSRV;

	Microsoft::WRL::ComPtr<ID3D12Resource> SceneColor;
	D3D12_CPU_DESCRIPTOR_HANDLE SceneColorRTV;
	D3D12DescriptorHandle SceneColorSRV;
	Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> SceneColorRTVHeap;
	float Exposure = 1.0f;

	D3D12_VIEWPORT Viewport;
	D3D12_RECT ScissorRect;

	D3D12_VIEWPORT ShadowViewport;
	D3D12_RECT ShadowScissorRect;

	UINT Width;
	UINT Height;
	
	Microsoft::WRL::ComPtr<ID3D12Resource> SSRSceneColor;
	Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> SSRRTVHeap;

	Microsoft::WRL::ComPtr<ID3D12RootSignature> SSRRootSignature;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> SSRPipelineState;

	Microsoft::WRL::ComPtr<ID3D12RootSignature> MipRootSignature;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> MipPipelineState;

	D3D12_CPU_DESCRIPTOR_HANDLE SSRSceneColorRTV{};
	D3D12DescriptorHandle SSRSceneColorSRV;
	
	D3D12DescriptorHandle RaytracingTLASSRV;
	D3D12DescriptorHandle RaytracingOutputUAV;

	std::unique_ptr<TopLevelAccelerationStructure> TLAS;
	Microsoft::WRL::ComPtr<ID3D12Resource> RaytracingOutput;

	Microsoft::WRL::ComPtr<ID3D12RootSignature> RaytracingGlobalRootSignature;
	Microsoft::WRL::ComPtr<ID3D12StateObject> RaytracingStateObject;
	Microsoft::WRL::ComPtr<ID3D12StateObjectProperties> RaytracingPipelineStateProperties;

	Microsoft::WRL::ComPtr<ID3D12Resource> RayGenShaderTable;
	Microsoft::WRL::ComPtr<ID3D12Resource> ShadowRayGenShaderTable;
	Microsoft::WRL::ComPtr<ID3D12Resource> ReflectionRayGenShaderTable;
	Microsoft::WRL::ComPtr<ID3D12Resource> MissShaderTable;
	Microsoft::WRL::ComPtr<ID3D12Resource> HitGroupShaderTable[BufferCount];

	Microsoft::WRL::ComPtr<ID3D12RootSignature> RaytracingLocalRootSignature;
	UINT HitGroupRecordSize = 0;
	UINT HitGroupRecordCount = 0;

	Microsoft::WRL::ComPtr<ID3D12Resource> RaytracedShadowMask;
	D3D12DescriptorHandle RaytracedShadowUAV;
	D3D12DescriptorHandle RaytracedShadowSRV;

	Microsoft::WRL::ComPtr<ID3D12Resource> RaytracedReflection;
	D3D12DescriptorHandle RaytracedReflectionUAV;
	D3D12DescriptorHandle RaytracedReflectionSRV;

	UINT ReflectionSampleFrameIndex = 0;

	Microsoft::WRL::ComPtr<ID3D12RootSignature> ReflectionAccumulationRootSignature = nullptr;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> ReflectionAccumulationPipelineState = nullptr;

	Microsoft::WRL::ComPtr<IDxcBlob> ReflectionAccumulationComputeShader;

	Microsoft::WRL::ComPtr<ID3D12Resource> ReflectionHistory1;
	Microsoft::WRL::ComPtr<ID3D12Resource> ReflectionHistory2;

	D3D12DescriptorHandle ReflectionHistoryUAV1;
	D3D12DescriptorHandle ReflectionHistorySRV1;
	D3D12DescriptorHandle ReflectionHistoryUAV2;
	D3D12DescriptorHandle ReflectionHistorySRV2;

	Microsoft::WRL::ComPtr<ID3D12Resource> DepthHistory[2]{};
	D3D12DescriptorHandle DepthHistorySRV[2]{};	

	Microsoft::WRL::ComPtr<ID3D12Resource> NormalHistory[2]{};
	D3D12DescriptorHandle NormalHistorySRV[2]{};

	UINT ReflectionHistoryWriteIndex = 1;
	UINT ReflectionHistoryFrameCount = 0;

	DirectX::XMFLOAT4X4 PreviousReflectionViewProjection{};
	bool bPrevReflectionViewProjection = false;

	RenderRecordingWorker GBufferWorker;
	RenderRecordingWorker ShadowWorker;

	bool bRecording = false;
	std::ofstream RecordingTimingLog;

	LARGE_INTEGER RecordingTimerFrequency{};

	double RecordingTimeSumMs = 0.0;
	double WaitingTimeSumMs = 0.0;
	uint32_t RecordingTimeSampleCount = 0;

	std::vector<double> RecordingTimeSamples;

	double GBufferRecordingTime = 0.0;
	double ShadowRecordingTime = 0.0;
	double MainRecordingTime = 0.0;

	std::vector<double> GBufferTimeSamples;
	std::vector<double> ShadowTimeSamples;
	std::vector<double> MainTimeSamples;

	Microsoft::WRL::ComPtr<ID3D12QueryHeap> GPUTimeStampQueryHeap;
	uint64_t GPUTimeFrequency = 0;

	std::unordered_map<uint64_t, DirectX::XMFLOAT4X4> PreviousWorldMatrices;
};