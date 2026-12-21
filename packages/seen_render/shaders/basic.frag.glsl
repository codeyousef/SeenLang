#version 450

layout(set = 0, binding = 0) uniform GlobalUBO {
    mat4 view;
    mat4 proj;
    mat4 viewProj;
    vec4 cameraPos;
    float time;
} global;

layout(location = 0) in vec3 fragWorldPos;
layout(location = 1) in vec3 fragNormal;
layout(location = 2) in vec2 fragUV;

layout(location = 0) out vec4 outColor;

void main() {
    vec3 lightDir = normalize(vec3(0.5, -0.8, 0.3));
    vec3 lightColor = vec3(1.0, 1.0, 0.95);
    float ambientStrength = 0.15;

    vec3 norm = normalize(fragNormal);
    float diff = max(dot(norm, -lightDir), 0.0);

    vec3 viewDir = normalize(global.cameraPos.xyz - fragWorldPos);
    vec3 halfDir = normalize(viewDir + (-lightDir));
    float spec = pow(max(dot(norm, halfDir), 0.0), 32.0);

    vec3 baseColor = vec3(0.6, 0.7, 0.5);

    vec3 ambient = ambientStrength * lightColor;
    vec3 diffuse = diff * lightColor;
    vec3 specular = spec * lightColor * 0.3;

    vec3 result = (ambient + diffuse + specular) * baseColor;
    outColor = vec4(result, 1.0);
}
