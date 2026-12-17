#pragma once

#include "tesworld/Math.h"
#include "tesworld/Texture.h"

#include <optional>

// Community Shaders' colour handling, for what is drawn by its LOD shaders. Those light a legacy (non-PBR) diffuse with
// Lambert and ambient only, while full-detail True PBR materials are lit with its PBR model; LegacyDiffuse gives the
// diffuse that looks under the first as a PBR material does under the second. The formulas follow CS's shaders
// (Common/TransferFunctions.hlsli, ColorManagement.hlsli, Color.hlsli, PBRMath.hlsli, Shading.hlsli, BRDF.hlsli and
// Lighting.hlsl's True PBR material setup), whose names are kept.
namespace tesworld::texture::cs
{
	// Linear Lighting's diffuse curve (LinearLighting.cpp, its defaults).
	struct LinearLighting
	{
		float diffuseGamma{ 2.2f };
		float diffuseMidReflectance{ 0.2871746f };
		float diffuseWhiteReflectance{ 1.0f };
	};

	// What lights the scene: with Linear Lighting off (or an Effects 11 preset on), CS shades in gamma space and keeps
	// PBR material colours gamma 2.2 encoded, scaling PBR results by 0.65; with it on, shading is linear and a legacy
	// diffuse goes through the curve.
	struct Lighting
	{
		std::optional<LinearLighting> linear;
	};

	// A True PBR material's scalars: the texture set's PBRTextureSets entry, or the NIF's (roughness scale in its
	// specular strength, specular level in its glossiness, BSLightingShaderMaterialPBR).
	struct PbrParameters
	{
		float roughnessScale{ 1.0f };
		float specularLevel{ 0.04f };
	};

	// PBRLightingScale with Linear Lighting off.
	inline constexpr float kGammaPbrLightingScale = 0.65f;
	// The view a LOD surface is taken to be seen at for its specular albedo (NdotV): LOD is far, and seen at a slant.
	inline constexpr float kLodViewCosine = 0.5f;

	// DiffuseToWorking for a legacy diffuse (what CS's LOD shaders do to one), and its inverse.
	[[nodiscard]] Vec3 DiffuseToWorking(Vec3 a_diffuse, const Lighting& a_lighting);
	[[nodiscard]] Vec3 WorkingToDiffuse(Vec3 a_working, const Lighting& a_lighting);

	// The legacy diffuse showing a PBR texel as CS's PBR shading does: a_base and a_rmaos as the GPU samples them (sRGB
	// textures decoded), the base's alpha kept. Its diffuse lobe (base colour without metal, less the specular albedo,
	// under multi-bounce AO) and its specular albedo under uniform light (seen at kLodViewCosine, specularly occluded)
	// are summed, then turned into what the LOD shader takes.
	[[nodiscard]] Vec4 LegacyDiffuse(Vec4 a_base, Vec4 a_rmaos, const PbrParameters& a_parameters, const Lighting& a_lighting);

	// LegacyDiffuse over each level of a chain, a_rmaos sampled where each texel's centre is. Without an RMAOS texture CS
	// draws the material as a legacy one, so the chain is a_base as it is.
	[[nodiscard]] MipChain LegacyDiffuse(const MipChain& a_base, const MipChain* a_rmaos, const PbrParameters& a_parameters, const Lighting& a_lighting);

	// A two-channel normal map's z made again, as CS's PBR shaders read every PBR normal map (ReconstructTwoChannelNormal).
	[[nodiscard]] Vec4 ReconstructTwoChannelNormal(Vec4 a_encoded);
	[[nodiscard]] MipChain ReconstructTwoChannelNormals(const MipChain& a_normals);
}
