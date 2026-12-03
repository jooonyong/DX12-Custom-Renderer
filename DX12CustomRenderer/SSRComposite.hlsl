Texture2D<float4> SceneColorTexture : register(t0);
Texture2D<float4> GBufferA : register(t1);
Texture2D<float4> GBufferB : register(t2); 
Texture2D<float4> GBufferC : register(t3); 
Texture2D<float> SceneDepth : register(t4);

SamplerState PointSampler : register(s0);
SamplerState LinearSampler : register(s1);

cbuffer SSRConstants : register(b0)
{
    float4x4 InverseViewMatrix;
    float3 CameraPosition;
    uint SampleFrameIndex;
    float4x4 ViewProjectionMatrix;
};

float3 ReconstructWorldPosition(float2 UV, float Depth)
{
    float2 NDC;

    NDC.x = UV.x * 2.0f - 1.0f;
    NDC.y = 1.0f - UV.y * 2.0f;

    float4 Position = float4(NDC.x, NDC.y, Depth, 1.0f);
    float4 WorldPosition = mul(Position, InverseViewMatrix);

    WorldPosition.xyz /= WorldPosition.w;

    return WorldPosition.xyz;
}

bool TraceSSR(float3 WorldPosition, float3 Normal, out float2 HitUV)
{
    HitUV = float2(0.0f, 0.0f);
    
    float3 InRay = normalize(WorldPosition - CameraPosition);
    float3 OutRayDirection = normalize(reflect(InRay, Normal));
    
    float3 RayPosition = WorldPosition + Normal * 0.03f;
    const int MaxSteps = 96;
    const float StepLength = 0.1f;
    float3 PreviousRayPosition = RayPosition;
    
    float PreviousDepthDifference = 0.0f;
    bool HasPreviousDepth = false;
    
    for (int i = 0; i < MaxSteps; i++)
    {
        RayPosition += OutRayDirection * StepLength;
        
        float4 ProjectedPosition = mul(float4(RayPosition, 1.0f), ViewProjectionMatrix);
        if (ProjectedPosition.w <= 0.0f)
        {
            continue;
        }
        
        float3 NDC = ProjectedPosition.xyz / ProjectedPosition.w;
        float2 UV;
        UV.x = NDC.x * 0.5f + 0.5f;
        UV.y = -NDC.y * 0.5f + 0.5f;
        
        if (UV.x < 0.0f || UV.x > 1.0f || UV.y < 0.0f || UV.y > 1.0f)
        {
            break;
        }
        
        float SceneZ = SceneDepth.SampleLevel(PointSampler, UV, 0).r;
        if (SceneZ >= 1.0f)
        {
            HasPreviousDepth = false;
            continue;
        }
        
        float3 HitWorldPosition = ReconstructWorldPosition(UV, SceneZ);
        
        float RayDistance = length(RayPosition - CameraPosition);
        float HitDistance = length(HitWorldPosition - CameraPosition);
        float CurrentDepthDifference = RayDistance - HitDistance;
        
        if (HasPreviousDepth && PreviousDepthDifference < 0.0f && CurrentDepthDifference > 0.0f)
        {
            HitUV = UV;
            
            float3 Front = PreviousRayPosition;
            float3 Back = RayPosition;

            //BinarySearch
            for (int i = 0; i < 6; i++)
            {
                float3 Mid = (Front + Back) * 0.5f; //world
                float4 MidProjected = mul(float4(Mid, 1.0f), ViewProjectionMatrix);
                
                float3 MidNDC = MidProjected.xyz / MidProjected.w;
                float2 MidUV = float2(MidNDC.x * 0.5f + 0.5f, 0.5f - MidNDC.y * 0.5f);
                float MidDepth = SceneDepth.SampleLevel(PointSampler, MidUV, 0).r;
                
                float3 MidScenePosition = ReconstructWorldPosition(MidUV, MidDepth);

                float MidDepthDifference = length(Mid - CameraPosition) - length(MidScenePosition - CameraPosition);
                if (MidDepthDifference >= 0.0f)
                {
                    Back = Mid;
                    HitUV = MidUV;
                }
                else
                {
                    Front = Mid;
                }
            }
            return true;
        }
        
        PreviousDepthDifference = CurrentDepthDifference;
        PreviousRayPosition = RayPosition;
        HasPreviousDepth = true;
    }
    return false;
}

struct VSOutput
{
    float4 Position : SV_POSITION;
    float2 UV : TEXCOORD0;
};

VSOutput VSMain(uint VertexID : SV_VertexID)
{
    VSOutput Output;
    static const float2 Positions[3] =
    {
        float2(-1.0f, 1.0f),
        float2(3.0f, 1.0f),
        float2(-1.0f, -3.0f)
    };

    static const float2 UVs[3] =
    {
        float2(0.0f, 0.0f),
        float2(2.0f, 0.0f),
        float2(0.0f, 2.0f)
    };

    Output.Position = float4(Positions[VertexID], 0.0f, 1.0f);
    Output.UV = UVs[VertexID];

    return Output;
}

float4 PSMain() : SV_TARGET0
{
	return float4(1.0f, 1.0f, 1.0f, 1.0f);
}