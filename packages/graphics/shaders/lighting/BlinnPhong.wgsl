// Lighting model: Lambert diffuse and a Blinn–Phong highlight under the scene's lights.
// Renderers put this before their shader and call shade(); Material mirrors Material.hpp.
struct Material {
    color: vec3<f32>,
    opacity: f32,
    emission: vec3<f32>,
    pad: f32,
    params: vec4<f32>,      // x — specular, y — shininess
};
struct LightRecord {
    position: vec4<f32>,
    color: vec4<f32>,
};
struct Lights {
    ambient: vec4<f32>,
    count: vec4<u32>,
    items: array<LightRecord>,
};
@group(0) @binding(1) var<storage, read> lights: Lights;

fn shade(material: Material, world: vec3<f32>, normal: vec3<f32>, toCamera: vec3<f32>) -> vec3<f32> {
    var color = lights.ambient.rgb * material.color + material.emission;
    for (var i = 0u; i < lights.count.x; i++) {
        let light = lights.items[i];
        var toLight = -light.position.xyz;
        var radiance = light.color.rgb;
        if (light.position.w > 0.0) {
            let offset = light.position.xyz - world;
            let distance = length(offset);
            toLight = offset / max(distance, 1e-6);
            let fade = distance / light.color.w;
            radiance = radiance / (1.0 + fade * fade);
        }
        let diffuse = max(dot(normal, toLight), 0.0);
        let halfway = normalize(toLight + toCamera);
        let specular = select(0.0, pow(max(dot(normal, halfway), 0.0), material.params.y), diffuse > 0.0);
        color += radiance * (material.color * diffuse + material.params.x * specular);
    }
    return color;
}
