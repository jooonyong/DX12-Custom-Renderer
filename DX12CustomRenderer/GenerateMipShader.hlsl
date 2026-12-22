Texture2D<float4> SrcTexture : register(t0);
RWTexture2D<float4> DstTexture : register(u0);
cbuffer MipConstants : register(b0)
{
    uint IsSRGB;
};

float3 LinearToSRGB(float3 Color)
{
    Color = saturate(Color);
    float3 Low = 12.92f * Color;
    float3 High = 1.055f * pow(Color, 1.0f / 2.4f) - 0.055f;

    return lerp(Low, High, step(0.0031308f, Color));
}

[numthreads(8, 8, 1)]
void CSMain(uint3 ID : SV_DispatchThreadID )
{
    uint Width;
    uint Height;

    DstTexture.GetDimensions(Width, Height);
    
    int2 Pixel = ID.xy;
    if (Pixel.x >= Width || Pixel.y >= Height)
    {
        return;
    }

    uint SrcWidth;
    uint SrcHeight;
    SrcTexture.GetDimensions(SrcWidth, SrcHeight);

    uint2 MaxPosition = uint2(SrcWidth - 1, SrcHeight - 1);

    uint2 SrcPosition = ID.xy * 2;

    uint2 P0 = min(SrcPosition + uint2(0, 0), MaxPosition);
    uint2 P1 = min(SrcPosition + uint2(1, 0), MaxPosition);
    uint2 P2 = min(SrcPosition + uint2(0, 1), MaxPosition);
    uint2 P3 = min(SrcPosition + uint2(1, 1), MaxPosition);

    float4 Color0 = SrcTexture.Load(int3(P0, 0));
    float4 Color1 = SrcTexture.Load(int3(P1, 0));
    float4 Color2 = SrcTexture.Load(int3(P2, 0));
    float4 Color3 = SrcTexture.Load(int3(P3, 0));

    float4 Result = (Color0 + Color1 + Color2 + Color3) * 0.25f;
    
    if (IsSRGB == 1)
    {
        Result.rgb = LinearToSRGB(Result.rgb);
    }
    
    DstTexture[ID.xy] = Result;
}