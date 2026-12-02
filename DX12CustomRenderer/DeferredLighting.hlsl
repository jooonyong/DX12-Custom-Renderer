Texture2D GBufferA : register(t0);
Texture2D GBufferB : register(t1);
Texture2D GBufferC : register(t2);
Texture2D SceneDepth : register(t3);
Texture2D ShadowMapTexture : register(t4);
Texture2D ReflectionHistoryTexture : register(t5);

SamplerState PointSampler : register(s0);
SamplerState ShadowMapSampler : register(s1);

static const float PI = 3.1415926535;

cbuffer InverseViewMatrix : register(b0)
{
    float4x4 InverseViewMatrix;
    float3 CameraPosition;
    uint SampleFrameIndex;
    float4x4 ViewProjectionMatrix;
}

cbuffer DirLgtBuffer : register(b1)
{
    float3 LightDirection;
    float LightIntensity;
    float3 LightColor;
    float AmbientIntensity;
}

cbuffer ShadowPassConstant : register(b2)
{
    float4x4 LightViewProjectionMatrix;
}

cbuffer ShadowSettings : register(b3)
{
    uint UseRaytracedShadow;
};

struct VSOutput
{
    float4 Position : SV_POSITION;
    float2 UV       : TEXCOORD0;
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

//Cook-Torrance 반사 모델을 위한 함수
//Specular BRDF = (D * F * G) / (4 * N·L * N·V)
//D: Normal Distribution Function
//F: Fresnel
//G: Geometry Shade masking
float DistributionGGX(float3 N, float3 H, float Roughness)
{
    float a2 = Roughness * Roughness * Roughness * Roughness;
    float Distribution = (dot(N, H) * a2 - dot(N, H)) * dot(N, H) + 1;

    return a2 / (PI * Distribution * Distribution);
}

float GeometrySchlickGGX(float NdotX, float Roughness)
{
    float R = Roughness + 1.0f;
    float K = (R * R) / 8.0f;

    return NdotX / (NdotX * (1.0f - K) + K);
}

float GeometrySmith(float3 N, float3 V, float3 L, float Roughness)
{
    float NdotV = saturate(dot(N, V));
    float NdotL = saturate(dot(N, L));

    float GGXV = GeometrySchlickGGX(NdotV, Roughness);
    float GGXL = GeometrySchlickGGX(NdotL, Roughness);

    return GGXV * GGXL;
}

float3 FresnelSchlick(float CosTheta, float3 F0)
{
    return F0 + (1.0f - F0) * pow(1.0f - CosTheta, 5.0f);
}

float CalculateShadowFactor(float3 WorldPosition)
{
    //Shadow 계산
    float4 ShadowPosition = mul(float4(WorldPosition, 1.0f), LightViewProjectionMatrix);

    float3 ShadowNDC = ShadowPosition.xyz / ShadowPosition.w;
    float2 ShadowUV;
    ShadowUV.x = ShadowNDC.x * 0.5f + 0.5f;
    ShadowUV.y = -ShadowNDC.y * 0.5f + 0.5f; //y축과 v축이 반대이므로 -1을 곱해줌

    float CurrentDepth = ShadowNDC.z;

    uint Width;
    uint Height;
    ShadowMapTexture.GetDimensions(Width, Height);

    float2 TexelSize = 1.0f / float2(Width, Height);

    float ShadowBias = 0.0006f;
    float LitCount = 0.0f;

    //3*3 PCF
    for (int x = -1; x <= 1; x++)
    {
        for (int y = -1; y <= 1; y++)
        {
            float2 Offset = float2(x, y) * TexelSize;
            float StoredDepth = ShadowMapTexture.SampleLevel(ShadowMapSampler, ShadowUV + Offset, 0).r;
            if (StoredDepth + ShadowBias < CurrentDepth)
            {
                //LitCount += 0.0f; //Shadow
            }
            else
            {
                LitCount += 1.0f; //No Shadow
            }
        }
    }

    return LitCount / 9.0f;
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
        if(ProjectedPosition.w <= 0.0f)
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
            for (int i = 0; i < 6;i++)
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

VSOutput VSMain(uint VertexID : SV_VertexID)
{
    VSOutput Output;
    static const float2 Positions[3] =
    {
        float2(-1.0f,  1.0f),
        float2( 3.0f,  1.0f),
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

float4 PSMain(VSOutput Input) : SV_TARGET0
{
    float4 BaseColorData = GBufferA.Sample(PointSampler, Input.UV);
    float4 NormalData = GBufferB.Sample(PointSampler, Input.UV);
    float4 MaterialData = GBufferC.Sample(PointSampler, Input.UV);
   
    float Depth = SceneDepth.Sample(PointSampler, Input.UV).r;
    
    if (Depth >= 0.999999f)
    {
        return float4(0.0f, 0.2f, 0.4f, 1.0f);
    }
    
    float3 WorldPosition = ReconstructWorldPosition(Input.UV, Depth);
   
    float3 Albedo = BaseColorData.rgb;

    float3 N = normalize(NormalData.xyz);

    float Roughness = MaterialData.r;
    float Metallic = MaterialData.g;

    float3 V = normalize(CameraPosition - WorldPosition);
    float3 L = normalize(-LightDirection);
    float3 H = normalize(V + L);

    float NdotL = saturate(dot(N, L));
    float NdotV = saturate(dot(N, V));

    float3 F0 = float3(0.04f, 0.04f, 0.04f);
    F0 = lerp(F0, Albedo, Metallic);

    float D = DistributionGGX(N, H, Roughness);
    float G =  GeometrySmith(N,V, L, Roughness);
    float3 F = FresnelSchlick(saturate(dot(H, V)), F0);
    
    float3 Numerator = D * G * F;
    float Denominator = max( 4.0f * NdotV * NdotL, 0.001f);

    float3 Specular = Numerator / Denominator;
   
    float ShadowFactor;
    float3 ReflectionFactor = float3(0.0f, 0.0f, 0.0f);
    
    if (UseRaytracedShadow == 1)
    {
        //Hybrid 
        int2 Pixel = int2(Input.Position.xy);
        ShadowFactor = ShadowMapTexture.Load(int3(Pixel, 0)).r;
        
        float3 ReflectionFresnel = FresnelSchlick(saturate(NdotV), F0);
        ReflectionFactor = ReflectionHistoryTexture.Load(int3(Pixel, 0)).rgb; 
        
        //return float4(ShadowFactor, ShadowFactor, ShadowFactor, 1.0f);
    }
    else
    {
        //Raster
        ShadowFactor = CalculateShadowFactor(WorldPosition);
        float2 HitUV;
        if(TraceSSR(WorldPosition, N, HitUV))
        {
            return float4(1.0f, 1.0f, 1.0f, 1.0f);
        }
        else
        {
            return float4(0.0f, 0.0f, 0.0f, 1.0f);
        }
        //return float4(ShadowFactor, ShadowFactor, ShadowFactor, 1.0f);
    }
    
    float3 kS = F;
    float3 kD = (1.0f - kS) * (1.0f - Metallic);

    float3 Diffuse = kD * Albedo / PI;
    float3 Radiance = LightColor * LightIntensity;
    float3 DirectLighting = (Diffuse + Specular) * Radiance * NdotL;
    DirectLighting *= ShadowFactor;

    float3 Ambient = Albedo * AmbientIntensity;

    float3 FinalColor = DirectLighting + Ambient + ReflectionFactor;

    return float4(FinalColor, 1.0f);
}