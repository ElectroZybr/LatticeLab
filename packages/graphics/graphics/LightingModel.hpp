#pragma once

#include <filesystem>
#include <string>

/// How materials and the lights of a scene make a color (the `lighting` slot of Render).
/// Its WGSL declares `Material`, the scene's `lights` (group 0, binding 1) and
/// `fn shade(material: Material, world, normal, toCamera: vec3<f32>) -> vec3<f32>`;
/// renderers put it before their own shader. Changing the model rebuilds their programs.
class LightingModel {
public:
    virtual ~LightingModel() = default;
    virtual const std::string& source() const = 0;
};

/// Lambert diffuse and a Blinn–Phong highlight: Material::params x — specular, y — shininess.
class BlinnPhong final : public LightingModel {
public:
    explicit BlinnPhong(const std::filesystem::path& shader = {});

    const std::string& source() const override { return source_; }

private:
    std::string source_;
};
