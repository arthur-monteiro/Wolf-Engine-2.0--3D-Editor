layout (early_fragment_tests) in;

layout (location = 0) in vec3 inViewPos;
layout (location = 1) in vec2 inTexCoords;
layout (location = 2) flat in uint inMaterialID;
layout (location = 3) in mat3 inTBN;
layout (location = 6) in float inDeviationInPixel;
layout (location = 7) in vec3 inWorldSpacePos;
layout (location = 8) flat in uint inEntityId;
layout (location = 9) flat in uint inLOD;
layout (location = 10) flat in uint inDrawId;
layout (location = 11) flat in uint inMeshletGroupId;
layout (location = 12) flat in uint inTriangleId;
layout (location = 13) flat in uint inMeshletClusterId;

layout (location = 0) out vec4 outColor;

layout(binding = 0, set = 1, std140) uniform readonly UniformBufferDisplay
{
	uint displayType;
    uint enableTrilinearVoxelGI;
    float exposure;
} ubDisplay;

layout (binding = 0, set = 4, r16f) uniform image2D shadowMask;

#include "../common/displayTypes.glsl"
#include "../common/flags.glsl"
#include "../common/colorSpaceTransformations.glsl"

const float PI = 3.14159265359;

float DistributionGGX(vec3 N, vec3 H, float roughness);
float GeometrySchlickGGX(float NdotV, float roughness);
float GeometrySmith(vec3 N, vec3 V, vec3 L, float roughness);
vec3 fresnelSchlick(float cosTheta, vec3 F0);

vec3 computeRadianceForLight(in vec3 V, in vec3 normal, in float roughness, in vec3 F0, in vec3 albedo, in float metalness, in vec3 L, in float attenuation, in vec3 color)
{
    vec3 H = normalize(V + L);
    vec3 radiance = color * attenuation;

    // cook-torrance brdf
    float NDF = DistributionGGX(normal, H, roughness);
    float G   = GeometrySmith(normal, V, L, roughness);
    vec3 F    = fresnelSchlick(max(dot(H, V), 0.0), F0);

    vec3 kS = F;
    vec3 kD = vec3(1.0) - kS;
    kD *= 1.0 - metalness;

    vec3 nominator    = NDF * G * F;
    float denominator = 4 * max(dot(normal, V), 0.0) * max(dot(normal, L), 0.0);
    vec3 specular     = nominator / max(denominator, 0.001);

    // add to outgoing radiance Lo
    float NdotL = max(dot(normal, L), 0.0);
    return (kD * albedo / PI + specular) * radiance * NdotL;
}

vec4 computeLighting(MaterialInfo materialInfo)
{
    if (materialInfo.shadingMode == 0)
    {
        vec3 albedo = materialInfo.albedo.rgb;
        vec3 normal = materialInfo.normal;
        float roughness = materialInfo.roughness;
        float metalness = materialInfo.metalness;
        normal = normalize(normal);
        vec3 worldPos = (getInvViewMatrix() * vec4(inViewPos, 1.0f)).xyz;

        vec3 camPos = getInvViewMatrix()[3].xyz;
        vec3 V = normalize(camPos - worldPos);

        vec3 F0 = vec3(0.04);
        F0 = mix(F0,albedo, metalness);

        vec3 Lo = vec3(0.0);

        // Per-point-light radiance
        for (uint i = 0; i < ubLights.pointLightsCount; ++i)
        {
            vec3 L = normalize(ubLights.pointLights[i].lightPos.xyz - worldPos);
            vec3 H = normalize(V + L);
            float distance    = length(ubLights.pointLights[i].lightPos.xyz - worldPos);
            float attenuation = 1.0 / (distance * distance); // candela to lux -> lx = cd / (d*d)

            Lo += computeRadianceForLight(V, normal, roughness, F0, albedo, metalness, L, attenuation, ubLights.pointLights[i].lightColor.xyz);
        }

        for (uint i = 0; i < ubLights.sunLightsCount; ++i)
        {
            vec3 L = normalize(-ubLights.sunLights[i].sunDirection.xyz);
            vec3 H = normalize(V + L);

            float shadowsCoeff = imageLoad(shadowMask, ivec2(gl_FragCoord.xy)).r;
            Lo += computeRadianceForLight(V, normal, roughness, F0, albedo, metalness, L, 1.0f /* attenuation */, ubLights.sunLights[i].sunColor.xyz) * shadowsCoeff;
        }

        vec3 ambientLight = albedo * computeIrradiance(worldPos, normal, ubDisplay.enableTrilinearVoxelGI == 1) * 8.0;
        
        vec3 result = Lo + ambientLight;
        float exposure = ubDisplay.exposure;
        float exposureMultiplier = pow(2.0, exposure);
        result *= exposureMultiplier;

        return vec4(result, 1.0);
    }
    else 
    {
        return vec4(1, 0, 0, 1);
    }
}

vec3 computeColorFromUint(uint value)
{
    uvec3 col = value * uvec3(158, 2 * 156, 3 * 159);
    col = col % uvec3(255, 253, 256); // skips some channel values

    return vec3(col) / 255.0;
}

vec3 errorHeatmap(float err, float maxErr) 
{
    float t = clamp(err / maxErr, 0.0, 1.0);

    vec3 good = vec3(0.10, 0.75, 0.25); // green
    vec3 mid  = vec3(0.95, 0.80, 0.10); // yellow
    vec3 bad  = vec3(0.95, 0.15, 0.15); // red

    if (t < 0.5) 
    {
        return mix(good, mid, t * 2.0);
    }
    return mix(mid, bad, (t - 0.5) * 2.0);
}

void main() 
{
    MaterialInfo materialInfo = fetchMaterial(inTexCoords, inMaterialID, inTBN, inWorldSpacePos);

    if (ubDisplay.displayType == DISPLAY_TYPE_ALBEDO)
        outColor = vec4(materialInfo.albedo.rgb, 1.0);
    else if (ubDisplay.displayType == DISPLAY_TYPE_NORMAL)
        outColor = vec4(materialInfo.normal.xyz, 1.0);
    else if (ubDisplay.displayType == DISPLAY_TYPE_VERTEX_NORMAL)
        outColor = vec4(inTBN[0].z, inTBN[1].z, inTBN[2].z, 1.0);
    else if (ubDisplay.displayType == DISPLAY_TYPE_ROUGHNESS)
        outColor = vec4(materialInfo.roughness.rrr, 1.0);
    else if (ubDisplay.displayType == DISPLAY_TYPE_METALNESS)
        outColor = vec4(materialInfo.metalness.rrr, 1.0);
    else if (ubDisplay.displayType == DISPLAY_TYPE_MAT_AO)
        outColor = vec4(materialInfo.matAO.rrr, 1.0);
    else if (ubDisplay.displayType == DISPLAY_TYPE_MAT_ANISO_STRENGTH)
        outColor = vec4(materialInfo.anisoStrength.rrr, 1.0);
    else if (ubDisplay.displayType == DISPLAY_TYPE_DRAW_ID)
        outColor = vec4(computeColorFromUint(inDrawId), 1.0);
    else if (ubDisplay.displayType == DISPLAY_TYPE_TRIANGLES_ID)
        outColor = vec4(computeColorFromUint(inTriangleId), 1.0);
    else if (ubDisplay.displayType == DISPLAY_TYPE_LIGHTING)
        outColor = computeLighting(materialInfo);
    else if (ubDisplay.displayType == DISPLAY_TYPE_ENTITY_IDX)
    {
        outColor = vec4(computeColorFromUint(inEntityId), 1.0);
    }
    else if (ubDisplay.displayType == DISPLAY_TYPE_GLOBAL_IRRADIANCE)    
    {
        vec3 normal = materialInfo.normal;
        normal = normalize(normal);
        vec3 worldPos = (getInvViewMatrix() * vec4(inViewPos, 1.0f)).xyz;

        outColor = vec4(computeIrradiance(worldPos, normal, ubDisplay.enableTrilinearVoxelGI == 1), 1.0);
    }
    else if (ubDisplay.displayType == DISPLAY_TYPE_LOD_LEVEL)
    {
        outColor = vec4(computeColorFromUint(inLOD + 1), 1.0);
    }
    else if (ubDisplay.displayType == DISPLAY_TYPE_MATERIAL_COLOR)
    {
        outColor = vec4(materialInfo.materialColor.rgb, 1.0);
    }
    else if (ubDisplay.displayType == DISPLAY_TYPE_MESHLET_GROUP)
    {
        uint shape = inLOD % 4;
        vec3 baseColor = computeColorFromUint(inMeshletGroupId);
        vec4 finalColor = vec4(baseColor, 1.0);

        switch (shape) {
            case 0u:
                // Style 0: Solid color / Standard fill
                break;

            case 1u: {
                // Style 1: Diagonal lines / Stripes
                float stripe = mod(gl_FragCoord.x + gl_FragCoord.y, 16.0);
                if (stripe < 8.0) {
                    finalColor.rgb *= 0.7;
                }
                break;
            }

            case 2u: {
                // Style 2: Checkerboard pattern
                vec2 grid = floor(gl_FragCoord.xy / 12.0);
                float checker = mod(grid.x + grid.y, 2.0);
                finalColor.rgb = mix(baseColor, vec3(1.0), checker * 0.4);
                break;
            }

            case 3u: {
                // Style 3: Dot / Grid pattern or inverted highlight
                vec2 dist = abs(fract(gl_FragCoord.xy / 16.0) - 0.5);
                if (max(dist.x, dist.y) < 0.25) {
                    finalColor.rgb = vec3(1.0) - baseColor;
                }
                break;
            }
        }

        outColor = finalColor;
    }
    else if (ubDisplay.displayType == DISPLAY_TYPE_MESHLET_CLUSTER)
    {
        outColor = vec4(computeColorFromUint(inMeshletClusterId + 1), 1.0);
    }
    else if (ubDisplay.displayType == DISPLAY_TYPE_DEVIATION_IN_PIXEL)
    {
        if (inDeviationInPixel == 0.0)
            outColor = vec4(1.0, 1.0, 1.0, 1.0);
        else
        {
            float maxExpectedError = 100.0;
            vec3 col = errorHeatmap(inDeviationInPixel, maxExpectedError);
            outColor = vec4(col, 1.0);
        }
    }
    else
        outColor = vec4(1.0, 0.0, 0.0, 1.0);
}


float DistributionGGX(vec3 N, vec3 H, float roughness)
{
    float a      = roughness*roughness;
    float a2     = a*a;
    float NdotH  = max(dot(N, H), 0.0);
    float NdotH2 = NdotH*NdotH;

    float nom   = a2;
    float denom = (NdotH2 * (a2 - 1.0) + 1.0);
    denom = PI * denom * denom;

    return nom / denom;
}

float GeometrySchlickGGX(float NdotV, float roughness)
{
    float r = (roughness + 1.0);
    float k = (r*r) / 8.0;

    float nom   = NdotV;
    float denom = NdotV * (1.0 - k) + k;

    return nom / denom;
}

float GeometrySmith(vec3 N, vec3 V, vec3 L, float roughness)
{
    float NdotV = max(dot(N, V), 0.0);
    float NdotL = max(dot(N, L), 0.0);
    float ggx2  = GeometrySchlickGGX(NdotV, roughness);
    float ggx1  = GeometrySchlickGGX(NdotL, roughness);

    return ggx1 * ggx2;
}

vec3 fresnelSchlick(float cosTheta, vec3 F0)
{
	return F0 + (1.0 - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}
