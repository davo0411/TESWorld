#include "tesworld/CommunityShadersLighting.h"

#include "tesworld/Stop.h"

#include <algorithm>
#include <cmath>

namespace tesworld::texture::cs
{
	namespace
	{
		constexpr float kGamma22 = 2.2f;
		constexpr float kMinRoughness = 0.04f;

		float Saturate(float a_value) { return std::clamp(a_value, 0.0f, 1.0f); }
		Vec3 Pow(Vec3 a_value, float a_exponent)
		{
			return { std::pow(std::abs(a_value.x), a_exponent), std::pow(std::abs(a_value.y), a_exponent), std::pow(std::abs(a_value.z), a_exponent) };
		}
		Vec3 Mul(Vec3 a, Vec3 b) { return { a.x * b.x, a.y * b.y, a.z * b.z }; }
		Vec3 Add(Vec3 a, Vec3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }

		// LinearLighting.cpp's diffuseCurve, with its bounds.
		struct Curve
		{
			float gamma;
			float white;
			float curve;
		};
		Curve CurveOf(const LinearLighting& a_linear)
		{
			const auto bounded = [](float a_value, float a_fallback, float a_min, float a_max) { return std::clamp(std::isfinite(a_value) ? a_value : a_fallback, a_min, a_max); };
			Curve curve{};
			curve.gamma = bounded(a_linear.diffuseGamma, 2.2f, 0.1f, 4.0f);
			curve.white = bounded(a_linear.diffuseWhiteReflectance, 1.0f, 0.001f, 1.0f);
			const float reflectance = bounded(a_linear.diffuseMidReflectance, 0.2871746f, 0.0001f, curve.white * 0.999f);
			const float midpoint = std::pow(0.5f, curve.gamma);
			curve.curve = reflectance * (1.0f - midpoint) / (midpoint * (curve.white - reflectance));
			return curve;
		}

		// BRDF::EnvBRDFApproxLazarov.
		Vec2 EnvBrdf(float a_roughness, float a_NdotV)
		{
			const Vec4 c0{ -1.0f, -0.0275f, -0.572f, 0.022f };
			const Vec4 c1{ 1.0f, 0.0425f, 1.04f, -0.04f };
			const Vec4 r{ a_roughness * c0.x + c1.x, a_roughness * c0.y + c1.y, a_roughness * c0.z + c1.z, a_roughness * c0.w + c1.w };
			const float a004 = (std::min)(r.x * r.x, std::exp2(-9.28f * a_NdotV)) * r.x + r.y;
			return { -1.04f * a004 + r.z, 1.04f * a004 + r.w };
		}

		// MultiBounceAO (Shading.hlsli).
		Vec3 MultiBounceAO(Vec3 a_baseColor, float a_ao)
		{
			const auto one = [a_ao](float a_color) {
				const float a = 2.0404f * a_color - 0.3324f, b = -4.7951f * a_color + 0.6417f, c = 2.7552f * a_color + 0.6903f;
				return (std::max)(a_ao, ((a_ao * a + b) * a_ao + c) * a_ao);
			};
			return { one(a_baseColor.x), one(a_baseColor.y), one(a_baseColor.z) };
		}

		// SpecularOcclusion (Shading.hlsli).
		float SpecularOcclusion(float a_NdotV, float a_alpha, float a_occlusion)
		{
			return Saturate(std::pow(std::abs(a_NdotV + a_occlusion), a_alpha) - 1.0f + a_occlusion);
		}
	}

	Vec3 DiffuseToWorking(Vec3 a_diffuse, const Lighting& a_lighting)
	{
		if (!a_lighting.linear) return a_diffuse;
		const auto curve = CurveOf(*a_lighting.linear);
		const auto one = [&](float a_value) {
			const float color = std::pow(Saturate(a_value), curve.gamma);
			const float scaled = curve.curve * color;
			return curve.white * (scaled / (1.0f - color + scaled));
		};
		return { one(a_diffuse.x), one(a_diffuse.y), one(a_diffuse.z) };
	}

	Vec3 WorkingToDiffuse(Vec3 a_working, const Lighting& a_lighting)
	{
		if (!a_lighting.linear) return { Saturate(a_working.x), Saturate(a_working.y), Saturate(a_working.z) };
		const auto curve = CurveOf(*a_lighting.linear);
		const auto one = [&](float a_value) {
			// a = w*c*x / (1 - x + c*x), for x = d^gamma: x = a / (c*(w - a) + a).
			const float albedo = (std::max)(a_value, 0.0f);
			if (albedo >= curve.white) return 1.0f;
			const float color = albedo / (curve.curve * (curve.white - albedo) + albedo);
			return std::pow(Saturate(color), 1.0f / curve.gamma);
		};
		return { one(a_working.x), one(a_working.y), one(a_working.z) };
	}

	Vec4 LegacyDiffuse(Vec4 a_base, Vec4 a_rmaos, const PbrParameters& a_parameters, const Lighting& a_lighting)
	{
		const bool gamma = !a_lighting.linear;
		const float roughness = std::clamp(a_rmaos.x * a_parameters.roughnessScale, kMinRoughness, 1.0f);
		const float metallic = Saturate(a_rmaos.y);
		const float ao = Saturate(a_rmaos.z);
		const float specularLevel = a_rmaos.w * a_parameters.specularLevel;
		// Color::Albedo then PBRMaterialToLinear: the sample is the linear base colour either way; with Linear Lighting
		// off, the material's colour is its gamma 2.2 encoding.
		const Vec3 linear{ (std::max)(a_base.x, 0.0f), (std::max)(a_base.y, 0.0f), (std::max)(a_base.z, 0.0f) };
		const Vec3 f0{ specularLevel + (linear.x - specularLevel) * metallic, specularLevel + (linear.y - specularLevel) * metallic,
			specularLevel + (linear.z - specularLevel) * metallic };
		const Vec3 baseColor = (gamma ? Pow(linear, 1.0f / kGamma22) : linear) * (1.0f - metallic);
		const auto brdf = EnvBrdf(roughness, kLodViewCosine);
		// Saturated, as CS's direct light and tree shapes take it: Lazarov's fit goes slightly negative for rough surfaces.
		const Vec3 specularAlbedo{ Saturate(f0.x * brdf.x + brdf.y), Saturate(f0.y * brdf.x + brdf.y), Saturate(f0.z * brdf.x + brdf.y) };
		const Vec3 diffuse = Mul(Mul(baseColor, { 1.0f - specularAlbedo.x, 1.0f - specularAlbedo.y, 1.0f - specularAlbedo.z }), MultiBounceAO(baseColor, ao));
		const Vec3 specular = specularAlbedo * SpecularOcclusion(kLodViewCosine, roughness * roughness, ao);
		const Vec3 working = Add(diffuse, specular);
		const Vec3 legacy = WorkingToDiffuse(gamma ? working * kGammaPbrLightingScale : working, a_lighting);
		return { legacy.x, legacy.y, legacy.z, a_base.w };
	}

	MipChain LegacyDiffuse(const MipChain& a_base, const MipChain* a_rmaos, const PbrParameters& a_parameters, const Lighting& a_lighting)
	{
		// Without its RMAOS texture, CS draws the material as a legacy one (CHECK_PBR_TEXTURE): its base colour as it is.
		if (!a_rmaos || a_rmaos->Empty()) return a_base;
		MipChain result;
		result.hasAlpha = a_base.hasAlpha;
		result.levels.resize(a_base.levels.size());
		jobs::ParallelFor(std::size_t{ 0 }, a_base.levels.size(), [&](std::size_t a_level) {
			const auto& source = a_base.levels[a_level];
			auto& level = result.levels[a_level];
			level = Image(source.width, source.height);
			// The RMAOS level nearest in size, sampled at each texel's centre.
			const Image* rmaosLevel = &a_rmaos->levels.back();
			for (const auto& candidate : a_rmaos->levels) {
				if (candidate.width <= source.width && candidate.height <= source.height) { rmaosLevel = &candidate; break; }
			}
			for (std::uint32_t y = 0; y < source.height; ++y) {
				for (std::uint32_t x = 0; x < source.width; ++x) {
					const Vec2 uv{ (static_cast<float>(x) + 0.5f) / static_cast<float>(source.width), (static_cast<float>(y) + 0.5f) / static_cast<float>(source.height) };
					const Vec4 sample = SampleBilinear(*rmaosLevel, uv, Address::Wrap);
					level.SetTexel(x, y, LegacyDiffuse(source.Texel(x, y), sample, a_parameters, a_lighting));
				}
			}
		});
		return result;
	}

	Vec4 ReconstructTwoChannelNormal(Vec4 a_encoded)
	{
		const float x = a_encoded.x * 2.0f - 1.0f, y = a_encoded.y * 2.0f - 1.0f;
		const float z = std::sqrt(Saturate(1.0f - x * x - y * y));
		return { a_encoded.x, a_encoded.y, z * 0.5f + 0.5f, a_encoded.w };
	}

	MipChain ReconstructTwoChannelNormals(const MipChain& a_normals)
	{
		MipChain result = a_normals;
		for (auto& level : result.levels) {
			for (std::uint32_t y = 0; y < level.height; ++y)
				for (std::uint32_t x = 0; x < level.width; ++x) level.SetTexel(x, y, ReconstructTwoChannelNormal(level.Texel(x, y)));
		}
		return result;
	}
}
