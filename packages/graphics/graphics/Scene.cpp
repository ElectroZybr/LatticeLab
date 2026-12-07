#include "Scene.hpp"

#include <algorithm>
#include <cstring>
#include <span>

Scene::Scene(Wgpu::Device& device, Wgpu::TextureFormat colorFormat) : device_(device), layout_(device, colorFormat) {
    uploadLights();
}

void Scene::uploadLights() {
    // The buffer grows with the lights (never below 4); viewports rebuild group 0 after it.
    const size_t capacity = std::max<size_t>(4, lights_.size());
    if (capacity > lightCapacity_) {
        lightCapacity_ = capacity;
        lightBuffer_ = std::make_unique<Wgpu::Buffer>(
            device_, Wgpu::BufferDesc{.size = sizeof(LightsHeader) + capacity * sizeof(LightRecord),
                                      .usage = Wgpu::BufferUsage::Storage | Wgpu::BufferUsage::CopyDestination,
                                      .label = "scene/lights"});
        ++lightBufferVersion_;
    }
    const LightsHeader header{.ambient = glm::vec4(ambient, 0.0f),
                              .count = glm::uvec4(uint32_t(lights_.size()), 0, 0, 0)};
    lightBytes_.resize(sizeof(LightsHeader) + lights_.size() * sizeof(LightRecord));
    std::memcpy(lightBytes_.data(), &header, sizeof(header));
    for (size_t i = 0; i < lights_.size(); ++i) {
        const Light& light = *lights_[i];
        const LightRecord record{
            .position =
                light.point ? glm::vec4(light.position, 1.0f) : glm::vec4(glm::normalize(light.direction), 0.0f),
            .color = glm::vec4(light.color * light.intensity, light.range),
        };
        std::memcpy(lightBytes_.data() + sizeof(LightsHeader) + i * sizeof(LightRecord), &record, sizeof(record));
    }
    device_.writeBuffer(*lightBuffer_, 0, std::span<const std::byte>(lightBytes_));
}
