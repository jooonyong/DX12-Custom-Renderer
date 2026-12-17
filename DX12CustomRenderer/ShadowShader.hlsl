Texture2D AlbedoTexture : register(t0);
SamplerState LinearSampler : register(s0);

cbuffer ShadowObjectBuffer : register(b0)
{
    float4x4 World;
}

cbuffer ShadowPassBuffer : register(b1)
{
    float4x4 LightViewProjection;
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
    float2 UV : TEXCOORD0;
};

struct VSOutput
{
    float4 Position : SV_Position;
    float2 UV : TEXCOORD0;
};

VSOutput VSMain(VSInput Input) 
{
    VSOutput Output;
    
    float4 WorldPosition = mul(float4(Input.Position, 1.0f), World);
    Output.Position = mul(WorldPosition, LightViewProjection);
    Output.UV = Input.UV;
    
    return Output;
}

void PSMain(VSOutput Input)
{
    if (AlphaMode == 1)
    {
        float4 TextureColor = AlbedoTexture.Sample(LinearSampler, Input.UV);
        float Alpha = TextureColor.a * BaseColor.a;
        clip(Alpha - AlphaCutoff);
    }
}