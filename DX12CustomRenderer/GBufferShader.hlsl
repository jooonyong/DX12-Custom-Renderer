Texture2D AlbedoTexture : register(t0);
Texture2D MetallicRoughnessTexture : register(t1);
Texture2D NormalMapTexture : register(t2);

SamplerState LinearSampler : register(s0);

cbuffer ObjectBuffer : register(b0)
{
    float4x4 World;
    float4x4 WorldInverseTranspose;
    float4x4 PreviousWorld;
    
    float ObjectHistoryValid;
    float3 ObjectPadding;
}

cbuffer SceneBuffer : register(b1)
{
    float4x4 View;
    float4x4 Projection;
    float4x4 PreviousViewProjection;
    float3 CameraPosition;
    float HistoryValid;
    float2 RenderTargetSize;
    float2 Padding;
}
cbuffer MaterialBuffer : register(b2)
{
    float4 BaseColor;
    float Roughness;
    float Metallic;
    uint AlphaMode;
    float AlphaCutoff;
}

struct VSInput
{
    float3 Position : POSITION;
    float4 Color    : COLOR;
    float2 UV       : TEXCOORD;
    float3 Normal   : NORMAL;
    float4 Tangent  : TANGENT;
};

struct VSOutput
{
    float4 Position : SV_POSITION;
    float2 UV       : TEXCOORD;
    float3 WorldNormal   : TEXCOORD1;
    float4 WorldTangent  : TEXCOORD2;
    float4 PrevClipPosition : TEXCOORD3;
};

struct GBufferOutput
{
    float4 GBufferA : SV_Target0;
    float4 GBufferB : SV_Target1;
    float4 GBufferC : SV_Target2;
    float4 GBufferVelocity : SV_Target3;
};

VSOutput VSMain(VSInput Input)
{
	VSOutput Output;
    
    float3 WorldPosition = mul(float4(Input.Position, 1.0f), World).xyz;
    float3 WorldNormal = mul(float4(Input.Normal, 0.0f), WorldInverseTranspose).xyz;
    float3 T = mul(float4(Input.Tangent.xyz, 0.0f), World).xyz;
  
    Output.Position = mul(float4(WorldPosition, 1.0f), View);
    Output.Position = mul(Output.Position, Projection);
    
    float4 PreviousWorldPosition = mul(float4(Input.Position, 1.0f), PreviousWorld);
    float4 PreviousClipPosition = mul(PreviousWorldPosition, PreviousViewProjection);
    
    Output.UV = Input.UV;
    Output.WorldNormal = normalize(WorldNormal);
    Output.WorldTangent = float4(T, Input.Tangent.w);
    Output.PrevClipPosition = PreviousClipPosition;
    
    return Output;
}

GBufferOutput PSMain(VSOutput Input)
{
    GBufferOutput Output;

    float4 TextureColor = AlbedoTexture.SampleLevel(LinearSampler, Input.UV, 8);
    float3 Albedo = TextureColor.rgb * BaseColor.rgb;
    float Alpha = TextureColor.a * BaseColor.a;
    
    //mask
    if(AlphaMode == 1)
    {
        clip(Alpha - AlphaCutoff);
    }
    //BaseColor
    Output.GBufferA = float4(Albedo, Alpha);
    
    //Normal
    float3 N = normalize(Input.WorldNormal);  //Normal
    float3 T = normalize(Input.WorldTangent.xyz); //Tangent for TangentSpace
    //float3 V = normalize(CameraPosition - Input.WorldPosition.xyz); //View Direction
   
    //그램슈미트 직교화
    T = normalize(T - N * dot(T, N)); 

    float3 B = normalize(cross(N, T)) * Input.WorldTangent.w;  //BiTangent
    float3 NormalTS = NormalMapTexture.Sample(LinearSampler, Input.UV).xyz;

    //노멀맵 [0,1] to [-1,1]
    NormalTS = NormalTS * 2.0f - 1.0f;
    
    float3 NormalWS = normalize(NormalTS.x * T + NormalTS.y * B + NormalTS.z * N);
    N = NormalWS;
    Output.GBufferB = float4(N, 1.0f);
    
    //MaterialMetallic, MaterialRoughness
    float4 MR = MetallicRoughnessTexture.Sample(LinearSampler, Input.UV);
    float MaterialRoughness = clamp(MR.g * Roughness, 0.04f, 1.0f);
    float MaterialMetallic = saturate(MR.b * Metallic);
    Output.GBufferC = float4(MaterialRoughness, MaterialMetallic, 0.0f, 1.0f);

    //MotionVector
    float2 CurrentUV = Input.Position.xy / RenderTargetSize;
    float2 MotionVector = float2(0.0f, 0.0f);
    float MotionValid = 0.0f;
    float ExpectedPrevDepth = 1.0f;
    
    if (HistoryValid > 0.5f && ObjectHistoryValid > 0.5f && Input.PrevClipPosition.w > 1e-6f)
    {
        float3 PrevNDC = Input.PrevClipPosition.xyz / Input.PrevClipPosition.w;
        float2 PrevUV = float2(PrevNDC.x * 0.5f + 0.5f, 0.5f - PrevNDC.y * 0.5f);

        if (all(isfinite(PrevUV)) && all(PrevUV >= 0.0f) && all(PrevUV <= 1.0f) && PrevNDC.z >= 0.0f && PrevNDC.z < 1.0f)
        {
            MotionVector = CurrentUV - PrevUV;
            ExpectedPrevDepth = PrevNDC.z;
            MotionValid = 1.0f;
        }
    }

    Output.GBufferVelocity = float4(MotionVector, MotionValid, ExpectedPrevDepth);
    
    return Output;
}