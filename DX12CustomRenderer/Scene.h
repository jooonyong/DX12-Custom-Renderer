#pragma once
#include "RenderObject.h"
#include "Light.h"

class Scene
{
public:
    uint64_t AddRenderObject(const RenderObject& Object);
    const std::vector<RenderObject>& GetRenderObjects() const;

    bool AddPointLight(const PointLight& Light);
	const std::vector<PointLight>& GetPointLights() const;
private:
    std::vector<RenderObject> RenderObjects;
    std::vector<PointLight> PointLights;
};