// The tests check with assert, so it stays on in every configuration.
#undef NDEBUG

#include "tesworld/CommunityShadersLighting.h"

#include <cassert>
#include <cmath>
#include <iostream>

using namespace tesworld;
using namespace tesworld::texture;

namespace
{
	bool Near(float a, float b, float a_tolerance) { return std::abs(a - b) <= a_tolerance; }
	bool Near(Vec3 a, Vec3 b, float a_tolerance) { return Near(a.x, b.x, a_tolerance) && Near(a.y, b.y, a_tolerance) && Near(a.z, b.z, a_tolerance); }
	Vec3 Rgb(Vec4 a) { return { a.x, a.y, a.z }; }
	Vec3 Gamma22ToLinear(Vec3 a) { return { std::pow(a.x, 2.2f), std::pow(a.y, 2.2f), std::pow(a.z, 2.2f) }; }

	const cs::Lighting kGamma{};
	const cs::Lighting kLinear{ .linear = cs::LinearLighting{} };

	// Linear Lighting's curve puts its mid reflectance at 0.5 and its white at 1 (LinearLighting.cpp), and the inverse
	// gives the diffuse back.
	void TheCurveIsLinearLightingsAndInverts()
	{
		const auto mid = cs::DiffuseToWorking({ 0.5f, 0.5f, 0.5f }, kLinear);
		assert(Near(mid, { 0.2871746f, 0.2871746f, 0.2871746f }, 1.0e-5f));
		assert(Near(cs::DiffuseToWorking({ 1.0f, 1.0f, 1.0f }, kLinear), { 1.0f, 1.0f, 1.0f }, 1.0e-5f));
		for (const float value : { 0.02f, 0.1f, 0.3f, 0.5f, 0.75f, 0.95f }) {
			const Vec3 diffuse{ value, value * 0.8f, value * 0.5f };
			assert(Near(cs::WorkingToDiffuse(cs::DiffuseToWorking(diffuse, kLinear), kLinear), diffuse, 1.0e-4f));
		}
		// With Linear Lighting off, a legacy diffuse is the working colour.
		assert(Near(cs::DiffuseToWorking({ 0.3f, 0.6f, 0.9f }, kGamma), { 0.3f, 0.6f, 0.9f }, 0.0f));
	}

	// CS's own way from a legacy diffuse to a PBR base colour (Common/LightingLandscape.hlsli, a legacy tile on PBR land:
	// Gamma22ToLinear(d / PBRLightingScale) with Linear Lighting off, DiffuseToWorking(d) with it on, and an RMAOS of
	// (1 - gloss, 0, 1, 0)) comes back to the diffuse. A rough surface's specular albedo is about nothing.
	void CommunityShadersLegacyTilesComeBack()
	{
		const Vec4 rmaos{ 1.0f, 0.0f, 1.0f, 0.0f };
		for (const float value : { 0.1f, 0.25f, 0.4f, 0.6f }) {
			const Vec3 diffuse{ value, value * 0.9f, value * 0.6f };
			const Vec3 gammaBase = Gamma22ToLinear(diffuse * (1.0f / cs::kGammaPbrLightingScale));
			const auto gamma = cs::LegacyDiffuse({ gammaBase.x, gammaBase.y, gammaBase.z, 1.0f }, rmaos, {}, kGamma);
			assert(Near(Rgb(gamma), diffuse, 0.01f));
			const Vec3 linearBase = cs::DiffuseToWorking(diffuse, kLinear);
			const auto linear = cs::LegacyDiffuse({ linearBase.x, linearBase.y, linearBase.z, 1.0f }, rmaos, {}, kLinear);
			assert(Near(Rgb(linear), diffuse, 0.01f));
		}
	}

	// An sRGB base colour sampled by the GPU, with Linear Lighting off, is about 0.65 of what the file stores (TexGen's
	// StitchPBRScale) when it is rough; a smoother one reflects more.
	void GammaPipelineScalesStoredSrgb()
	{
		const Vec3 stored{ 0.6f, 0.4f, 0.2f };
		const Vec3 sampled = Gamma22ToLinear(stored);
		const auto rough = cs::LegacyDiffuse({ sampled.x, sampled.y, sampled.z, 1.0f }, { 1.0f, 0.0f, 1.0f, 1.0f }, {}, kGamma);
		assert(Near(Rgb(rough), stored * 0.65f, 0.02f));
		const auto smooth = cs::LegacyDiffuse({ sampled.x, sampled.y, sampled.z, 1.0f }, { 0.3f, 0.0f, 1.0f, 1.0f }, {}, kGamma);
		// Smoother: more specular albedo, white reflection that gives back more than it takes from the diffuse, most where
		// the colour is darkest.
		assert(smooth.x > rough.x && smooth.z > rough.z && smooth.z - rough.z > smooth.x - rough.x);
	}

	// Metal has no diffuse lobe: what's left is its tinted reflection, darker than the same colour as a dielectric. AO
	// darkens, roughness scale and specular level reach the material, and alpha is kept.
	void MetalAoAndParametersCount()
	{
		const Vec4 gold{ 1.0f, 0.78f, 0.34f, 0.5f };
		const auto dielectric = cs::LegacyDiffuse(gold, { 0.4f, 0.0f, 1.0f, 1.0f }, {}, kLinear);
		const auto metal = cs::LegacyDiffuse(gold, { 0.4f, 1.0f, 1.0f, 1.0f }, {}, kLinear);
		assert(metal.x < dielectric.x && metal.x > metal.z && metal.z > 0.0f);
		assert(metal.w == 0.5f && dielectric.w == 0.5f);
		const auto occluded = cs::LegacyDiffuse(gold, { 0.4f, 0.0f, 0.5f, 1.0f }, {}, kLinear);
		assert(occluded.x < dielectric.x && occluded.y < dielectric.y);
		const auto rougher = cs::LegacyDiffuse(gold, { 0.4f, 1.0f, 1.0f, 1.0f }, { .roughnessScale = 2.5f }, kLinear);
		assert(!Near(Rgb(rougher), Rgb(metal), 1.0e-3f));
		const auto noSpecular = cs::LegacyDiffuse(gold, { 0.4f, 0.0f, 1.0f, 1.0f }, { .specularLevel = 0.0f }, kLinear);
		assert(noSpecular.z < dielectric.z);
	}

	// A chain is converted texel by texel with its RMAOS sampled at the same place; without RMAOS CS draws the material
	// as a legacy one, so the chain stays as it is.
	void ChainsConvertEachLevel()
	{
		MipChain base;
		base.levels.emplace_back(4, 4);
		base.levels.emplace_back(2, 2);
		base.levels.emplace_back(1, 1);
		for (auto& level : base.levels)
			for (std::uint32_t y = 0; y < level.height; ++y)
				for (std::uint32_t x = 0; x < level.width; ++x) level.SetTexel(x, y, { 0.8f, 0.5f, 0.3f, 1.0f });
		MipChain rmaos;
		rmaos.levels.emplace_back(2, 2);
		rmaos.levels.emplace_back(1, 1);
		for (auto& level : rmaos.levels)
			for (std::uint32_t y = 0; y < level.height; ++y)
				for (std::uint32_t x = 0; x < level.width; ++x) level.SetTexel(x, y, { 0.6f, 1.0f, 1.0f, 1.0f });
		const auto converted = cs::LegacyDiffuse(base, &rmaos, {}, kGamma);
		assert(converted.levels.size() == 3 && converted.levels[0].width == 4);
		const auto expected = cs::LegacyDiffuse(base.levels[0].Texel(0, 0), rmaos.levels[0].Texel(0, 0), {}, kGamma);
		for (const auto& level : converted.levels) assert(Near(Rgb(level.Texel(0, 0)), Rgb(expected), 1.5f / 255.0f));
		const auto kept = cs::LegacyDiffuse(base, nullptr, {}, kGamma);
		assert(kept.levels[0].rgba == base.levels[0].rgba);
	}

	void TwoChannelNormalsGetTheirZ()
	{
		const auto flat = cs::ReconstructTwoChannelNormal({ 0.5f, 0.5f, 0.0f, 1.0f });
		assert(Near(flat.z, 1.0f, 1.0e-5f));
		const auto tilted = cs::ReconstructTwoChannelNormal({ 0.8f, 0.5f, 0.0f, 1.0f });
		const float x = 0.6f, z = tilted.z * 2.0f - 1.0f;
		assert(Near(x * x + z * z, 1.0f, 1.0e-4f));
	}
}

int main()
{
	TheCurveIsLinearLightingsAndInverts();
	CommunityShadersLegacyTilesComeBack();
	GammaPipelineScalesStoredSrgb();
	MetalAoAndParametersCount();
	ChainsConvertEachLevel();
	TwoChannelNormalsGetTheirZ();
	std::cout << "tesworld Community Shaders lighting tests passed\n";
	return 0;
}
