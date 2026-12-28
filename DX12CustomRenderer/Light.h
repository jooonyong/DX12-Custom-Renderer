#pragma once
#include <DirectXMath.h>
#include <cstdint>

constexpr uint32_t MaxPointLights = 1024;

struct PointLight
{
	DirectX::XMFLOAT3 Position{0.0f, 0.0f, 0.0f};
	float Range = 1.0f;

	DirectX::XMFLOAT3 Color{1.0f, 1.0f, 1.0f};
	float Intensity = 1.0f;
};