Texture2D<float4> SrcTexture : register(t0);
RWTexture2D<float4> DstTexture : register(u0);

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

    uint2 SrcPosition = Pixel * 2;

    float4 Color0 = SrcTexture.Load(int3(SrcPosition + uint2(0, 0), 0));
    float4 Color1 = SrcTexture.Load(int3(SrcPosition + uint2(1, 0), 0));
    float4 Color2 = SrcTexture.Load(int3(SrcPosition + uint2(0, 1), 0));
    float4 Color3 = SrcTexture.Load(int3(SrcPosition + uint2(1, 1), 0));

    float4 Result = (Color0 + Color1 + Color2 + Color3) * 0.25f;
    
    DstTexture[ID.xy] = Result;
}