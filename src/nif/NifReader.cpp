#include "tesworld/Nif.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <set>
#include <spanstream>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>

#include <NifFile.hpp>
#include <Factory.hpp>

namespace tesworld::nif
{
	namespace
	{
		Transform FromNifly(const nifly::MatTransform& a_transform)
		{
			Transform result;
			for (int i = 0; i < 3; ++i) {
				result.rotation[i] = { a_transform.rotation[i].x, a_transform.rotation[i].y, a_transform.rotation[i].z };
			}
			result.translation = { a_transform.translation.x, a_transform.translation.y, a_transform.translation.z };
			result.scale = a_transform.scale;
			return result;
		}

		bool IsEditorOnly(std::string_view a_name)
		{
			std::string lower(a_name);
			std::ranges::transform(lower, lower.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
			return lower.starts_with("editormarker") || lower.starts_with("markerx") || lower.starts_with("marker_") || lower == "marker";
		}

		Shader ReadShader(nifly::NifFile& a_nif, nifly::NiShape* a_shape)
		{
			Shader shader;
			if (auto* source = a_nif.GetShader(a_shape)) {
				if (auto* lighting = dynamic_cast<nifly::BSLightingShaderProperty*>(source)) {
					shader.kind = ShaderKind::Lighting;
					shader.flags1 = lighting->shaderFlags1;
					shader.flags2 = lighting->shaderFlags2;
					shader.shaderType = lighting->GetShaderType();
					shader.uvOffset = { lighting->uvOffset.u, lighting->uvOffset.v };
					shader.uvScale = { lighting->uvScale.u, lighting->uvScale.v };
					shader.textureClampMode = static_cast<std::uint32_t>(lighting->textureClampMode);
					shader.alpha = lighting->alpha;
					shader.refractionStrength = lighting->refractionStrength;
					shader.glossiness = lighting->glossiness;
					shader.specularColor = { lighting->specularColor.x, lighting->specularColor.y, lighting->specularColor.z };
					shader.specularStrength = lighting->specularStrength;
					shader.softLighting = lighting->softlighting;
					shader.rimLightPower = lighting->rimlightPower;
					shader.environmentMapScale = lighting->environmentMapScale;
					shader.parallaxInnerLayerThickness = lighting->parallaxInnerLayerThickness;
					shader.parallaxRefractionScale = lighting->parallaxRefractionScale;
					shader.parallaxInnerLayerTextureScale = { lighting->parallaxInnerLayerTextureScale.u, lighting->parallaxInnerLayerTextureScale.v };
					shader.parallaxEnvironmentMapStrength = lighting->parallaxEnvmapStrength;
					shader.skinTintColor = { lighting->skinTintColor.x, lighting->skinTintColor.y, lighting->skinTintColor.z };
					shader.hairTintColor = { lighting->hairTintColor.x, lighting->hairTintColor.y, lighting->hairTintColor.z };
					shader.lightingMaxPasses = lighting->maxPasses;
					shader.lightingScale = lighting->scale;
					shader.sparkleParameters = { lighting->sparkleParameters.r, lighting->sparkleParameters.g, lighting->sparkleParameters.b, lighting->sparkleParameters.a };
					shader.eyeCubemapScale = lighting->eyeCubemapScale;
					shader.eyeLeftReflectionCenter = { lighting->eyeLeftReflectionCenter.x, lighting->eyeLeftReflectionCenter.y, lighting->eyeLeftReflectionCenter.z };
					shader.eyeRightReflectionCenter = { lighting->eyeRightReflectionCenter.x, lighting->eyeRightReflectionCenter.y, lighting->eyeRightReflectionCenter.z };
					shader.emissiveColor = { lighting->emissiveColor.x, lighting->emissiveColor.y, lighting->emissiveColor.z };
					shader.emissiveMultiple = lighting->emissiveMultiple;
				} else if (auto* effect = dynamic_cast<nifly::BSEffectShaderProperty*>(source)) {
					shader.kind = ShaderKind::Effect;
					shader.flags1 = effect->shaderFlags1;
					shader.flags2 = effect->shaderFlags2;
					shader.uvOffset = { effect->uvOffset.u, effect->uvOffset.v };
					shader.uvScale = { effect->uvScale.u, effect->uvScale.v };
					shader.textureClampMode = effect->textureClampMode;
					shader.effectTexture = effect->sourceTexture.get();
					shader.effectPalette = effect->greyscaleTexture.get();
					shader.effectColor = { effect->baseColor.r, effect->baseColor.g, effect->baseColor.b, effect->baseColor.a };
					shader.effectColorScale = effect->baseColorScale;
					shader.effectFalloff = { effect->falloffStartAngle, effect->falloffStopAngle, effect->falloffStartOpacity, effect->falloffStopOpacity };
				} else {
					shader.kind = ShaderKind::Other;
				}
				for (std::uint32_t slot = 0; slot < kTextureSlots; ++slot) {
					std::string texture;
					a_nif.GetTextureSlot(a_shape, texture, slot);
					shader.textures[slot] = std::move(texture);
				}
			}
			if (auto* alpha = a_nif.GetAlphaProperty(a_shape)) {
				shader.alphaFlags = alpha->flags;
				shader.alphaBlend = (alpha->flags & 0x0001u) != 0;
				shader.alphaTest = (alpha->flags & 0x0200u) != 0;
				shader.alphaThreshold = alpha->threshold;
			}
			return shader;
		}

		// Which of a node's children a visit goes on to.
		enum class Into
		{
			None,
			First,
			All,
		};

		// Goes through everything under a model's root, parents first. a_visit is given each object and where its parent stands
		// in the model, and answers which of its children come next. A block is visited once, though a damaged file lists it
		// again, even under itself: the work is bounded by the file's size. It may ask for the parent as well.
		template <class Visit>
		class Traversal
		{
		public:
			Traversal(nifly::NifFile& a_nif, Visit a_visit) : _nif(a_nif), _visit(std::move(a_visit)) {}

			// A placed reference replaces its model root's transform with its own, so the root's is never applied.
			void Run(nifly::NiNode* a_root)
			{
				_seen.insert(a_root);
				Children(a_root, Transform{}, Into::All, 1);
			}

		private:
			void Children(nifly::NiNode* a_node, const Transform& a_toModel, Into a_into, int a_depth)
			{
				if (a_into == Into::None || a_depth > 64) return;
				for (auto& child : a_node->childRefs) {
					if (auto* object = _nif.GetHeader().GetBlock<nifly::NiAVObject>(child); object && _seen.insert(object).second) {
						Into into;
						if constexpr (std::is_invocable_v<Visit, nifly::NiAVObject*, const Transform&, nifly::NiNode*>) into = _visit(object, a_toModel, a_node);
						else into = _visit(object, a_toModel);
						if (auto* node = dynamic_cast<nifly::NiNode*>(object)) Children(node, a_toModel * FromNifly(node->GetTransformToParent()), into, a_depth + 1);
					}
					if (a_into == Into::First) return;
				}
			}

			nifly::NifFile& _nif;
			Visit _visit;
			std::unordered_set<const nifly::NiAVObject*> _seen;
		};

		// Where a node stands in the model, and its number among Model::nodes.
		struct Placed
		{
			Transform toModel;
			int number{ 0 };
		};
		using NodeTransforms = std::map<const nifly::NiObject*, Placed>;

		// Every node of the model, hidden ones too: a bone needn't be seen.
		NodeTransforms PlaceNodes(nifly::NifFile& a_nif, nifly::NiNode* a_root, std::vector<Node>& a_listed)
		{
			NodeTransforms nodes{ { a_root, {} } };
			a_listed.push_back({ .name = a_root->name.get() });
			Traversal(a_nif, [&](nifly::NiAVObject* a_object, const Transform& a_parentToModel, nifly::NiNode* a_parent) {
				if (auto* node = dynamic_cast<nifly::NiNode*>(a_object)) {
					const auto local = FromNifly(node->GetTransformToParent());
					nodes.emplace(node, Placed{ a_parentToModel * local, static_cast<int>(a_listed.size()) });
					a_listed.push_back({ node->name.get(), nodes.at(a_parent).number, local });
				}
				return Into::All;
			}).Run(a_root);
			return nodes;
		}

		// What hangs a shape on its bones: each vertex by those that hold the most of it.
		std::optional<Skin> SkinOf(nifly::NifFile& a_nif, nifly::NiShape* a_shape, const NodeTransforms& a_nodes, std::size_t a_vertices)
		{
			auto& header = a_nif.GetHeader();
			auto* from = header.GetBlock<nifly::NiBoneContainer>(a_shape->SkinInstanceRef());
			if (!from) return std::nullopt;
			Skin skin;
			skin.indices.resize(a_vertices);
			skin.weights.resize(a_vertices);
			const auto hold = [&](std::size_t a_vertex, std::size_t a_bone, float a_weight) {
				if (a_vertex >= a_vertices || !(a_weight > 0.0f) || !(a_weight <= 1e6f)) return;
				auto& weights = skin.weights[a_vertex];
				const auto least = std::ranges::min_element(weights);
				if (*least >= a_weight) return;
				*least = a_weight;
				skin.indices[a_vertex][static_cast<std::size_t>(least - weights.begin())] = static_cast<std::uint16_t>(a_bone);
			};
			// A bone without its transform holds nothing.
			std::vector<bool> holds;
			for (auto& ref : from->boneRefs) {
				if (skin.bones.size() > 0xFFFF) break;
				const auto bone = skin.bones.size();
				const auto node = a_nodes.find(ref.IsEmpty() ? nullptr : header.GetBlock<nifly::NiObject>(ref.index));
				nifly::MatTransform toBone;
				holds.push_back(a_nif.GetShapeTransformSkinToBone(a_shape, static_cast<std::uint32_t>(bone), toBone));
				skin.bones.push_back(node == a_nodes.end() ? -1 : node->second.number);
				skin.toBone.push_back(FromNifly(toBone));
			}
			if (const auto* triangles = dynamic_cast<const nifly::BSTriShape*>(a_shape)) {
				for (std::size_t v = 0; v < std::min(a_vertices, triangles->vertData.size()); ++v) {
					const auto& vertex = triangles->vertData[v];
					for (std::size_t i = 0; i < Skin::kInfluences; ++i) {
						if (const std::size_t bone = vertex.weightBones[i]; bone < holds.size() && holds[bone]) hold(v, bone, vertex.weights[i]);
					}
				}
			} else {
				std::unordered_map<std::uint16_t, float> weights;
				for (std::size_t bone = 0; bone < holds.size(); ++bone) {
					if (!holds[bone]) continue;
					a_nif.GetShapeBoneWeights(a_shape, static_cast<std::uint32_t>(bone), weights);
					for (const auto& [vertex, weight] : weights) hold(vertex, bone, weight);
				}
			}
			for (auto& weights : skin.weights) {
				const auto all = weights[0] + weights[1] + weights[2] + weights[3];
				if (all > 0.0f) for (auto& weight : weights) weight /= all;
			}
			return skin;
		}

		// Moves a skinned shape from its own space to the model's: each vertex by its bones, as they stand in the file.
		// A vertex whose bones aren't in the file stays as it is stored.
		void Pose(nifly::NifFile& a_nif, nifly::NiShape* a_shape, const NodeTransforms& a_nodes, Shape& a_result)
		{
			auto& header = a_nif.GetHeader();
			auto* skin = header.GetBlock<nifly::NiBoneContainer>(a_shape->SkinInstanceRef());
			if (!skin) return;
			struct Posed
			{
				Vec3 position, normal, tangent, bitangent;
				float weight{ 0.0f };
			};
			std::vector<Posed> posed(a_result.positions.size());
			std::uint32_t index = 0;
			for (auto& ref : skin->boneRefs) {
				const auto bone = index++;
				const auto node = a_nodes.find(ref.IsEmpty() ? nullptr : header.GetBlock<nifly::NiObject>(ref.index));
				nifly::MatTransform toBone;
				std::unordered_map<std::uint16_t, float> weights;
				if (node == a_nodes.end() || !a_nif.GetShapeTransformSkinToBone(a_shape, bone, toBone) || a_nif.GetShapeBoneWeights(a_shape, bone, weights) == 0) continue;
				const auto transform = node->second.toModel * FromNifly(toBone);
				for (const auto& [vertex, weight] : weights) {
					if (vertex >= posed.size()) continue;
					auto& p = posed[vertex];
					p.position = p.position + transform.Apply(a_result.positions[vertex]) * weight;
					if (!a_result.normals.empty()) p.normal = p.normal + transform.RotateVector(a_result.normals[vertex]) * weight;
					if (!a_result.tangents.empty()) p.tangent = p.tangent + transform.RotateVector(a_result.tangents[vertex]) * weight;
					if (!a_result.bitangents.empty()) p.bitangent = p.bitangent + transform.RotateVector(a_result.bitangents[vertex]) * weight;
					p.weight += weight;
				}
			}
			for (std::size_t i = 0; i < posed.size(); ++i) {
				const auto& p = posed[i];
				if (p.weight < 1e-3f) continue;
				a_result.positions[i] = p.position * (1.0f / p.weight);
				if (!a_result.normals.empty()) a_result.normals[i] = Normalize(p.normal);
				if (!a_result.tangents.empty()) a_result.tangents[i] = Normalize(p.tangent);
				if (!a_result.bitangents.empty()) a_result.bitangents[i] = Normalize(p.bitangent);
			}
		}

		// a_nodes: where the model's nodes are, to pose skinned shapes by, or to say what they hang on.
		void ReadShape(nifly::NifFile& a_nif, nifly::NiShape* a_shape, const Transform& a_toModel, Model& a_model, const NodeTransforms& a_nodes, Skins a_skins)
		{
			std::vector<nifly::Vector3> positions;
			std::vector<nifly::Triangle> triangles;
			if (!a_nif.GetVertsForShape(a_shape, positions) || positions.empty() || !a_shape->GetTriangles(triangles) || triangles.empty()) {
				++a_model.skippedShapes;
				return;
			}

			Shape shape;
			shape.name = a_shape->name.get();
			shape.blockType = a_shape->GetBlockName();
			shape.skinned = a_shape->IsSkinned();
			shape.shader = ReadShader(a_nif, a_shape);

			// Skinned geometry is posed by its bones, not its nodes; the bind pose is the closest static form.
			const auto transform = shape.skinned ? Transform{} : a_toModel * FromNifly(a_shape->GetTransformToParent());
			shape.positions.reserve(positions.size());
			for (const auto& p : positions) {
				shape.positions.push_back(transform.Apply({ p.x, p.y, p.z }));
			}
			const auto rotate = [&](const nifly::Vector3& v) { return Normalize(transform.RotateVector({ v.x, v.y, v.z })); };
			if (const auto* normals = a_nif.GetNormalsForShape(a_shape); normals && normals->size() == positions.size()) {
				shape.normals.reserve(normals->size());
				for (const auto& n : *normals) shape.normals.push_back(rotate(n));
			}
			std::vector<nifly::Vector3> vectors;
			if (a_nif.GetTangentsForShape(a_shape, vectors) && vectors.size() == positions.size()) {
				for (const auto& t : vectors) shape.tangents.push_back(rotate(t));
			}
			vectors.clear();
			if (a_nif.GetBitangentsForShape(a_shape, vectors) && vectors.size() == positions.size()) {
				for (const auto& b : vectors) shape.bitangents.push_back(rotate(b));
			}
			std::vector<nifly::Vector2> uvs;
			if (a_nif.GetUvsForShape(a_shape, uvs) && uvs.size() == positions.size()) {
				shape.uvs.reserve(uvs.size());
				for (const auto& uv : uvs) shape.uvs.push_back({ uv.u, uv.v });
			}
			std::vector<nifly::Color4> colors;
			if (a_nif.GetColorsForShape(a_shape, colors) && colors.size() == positions.size()) {
				shape.colors.reserve(colors.size());
				for (const auto& c : colors) shape.colors.push_back({ c.r, c.g, c.b, c.a });
			}

			shape.indices.reserve(triangles.size() * 3);
			const auto count = static_cast<std::uint32_t>(positions.size());
			std::vector<std::uint32_t> segmentOf;
			if (const auto* divided = dynamic_cast<const nifly::BSSubIndexTriShape*>(a_shape)) {
				const auto segments = divided->GetSegments();
				if (!segments.empty()) segmentOf.resize(triangles.size());
				for (std::size_t s = 0; s < segments.size(); ++s) {
					const auto first = std::min<std::size_t>(segments[s].index / 3, segmentOf.size());
					const auto last = std::min<std::size_t>(first + segments[s].numTris, segmentOf.size());
					std::fill(segmentOf.begin() + static_cast<std::ptrdiff_t>(first), segmentOf.begin() + static_cast<std::ptrdiff_t>(last), static_cast<std::uint32_t>(s));
				}
			}
			nifly::NiVector<nifly::BSDismemberSkinInstance::PartitionInfo> parts;
			std::vector<int> partOf;
			if (a_skins == Skins::Kept && shape.skinned && a_nif.GetHeader().GetBlock<nifly::BSDismemberSkinInstance>(a_shape->SkinInstanceRef())) {
				if (!a_nif.GetShapePartitions(a_shape, parts, partOf) || partOf.size() != triangles.size()) partOf.clear();
			}
			for (std::size_t t = 0; t < triangles.size(); ++t) {
				const auto& triangle = triangles[t];
				if (triangle.p1 >= count || triangle.p2 >= count || triangle.p3 >= count ||
					triangle.p1 == triangle.p2 || triangle.p2 == triangle.p3 || triangle.p1 == triangle.p3) {
					continue;
				}
				shape.indices.insert(shape.indices.end(), { triangle.p1, triangle.p2, triangle.p3 });
				if (!segmentOf.empty()) shape.segments.push_back(segmentOf[t]);
				if (!partOf.empty()) shape.bodyParts.push_back(partOf[t] >= 0 && static_cast<std::uint32_t>(partOf[t]) < parts.size() ? parts[static_cast<std::uint32_t>(partOf[t])].partID : std::uint16_t{ 0 });
			}
			if (shape.indices.empty()) {
				++a_model.skippedShapes;
				return;
			}
			if (shape.skinned && a_skins == Skins::Posed) Pose(a_nif, a_shape, a_nodes, shape);
			if (shape.skinned && a_skins == Skins::Kept) shape.skin = SkinOf(a_nif, a_shape, a_nodes, shape.positions.size());
			a_model.shapes.push_back(std::move(shape));
		}

		void ReadShapes(nifly::NifFile& a_nif, nifly::NiNode* a_root, Model& a_model, const NodeTransforms& a_nodes, Skins a_skins)
		{
			Traversal(a_nif, [&](nifly::NiAVObject* a_object, const Transform& a_parentToModel) {
				auto* shape = dynamic_cast<nifly::NiShape*>(a_object);
				// Hidden objects (flag bit 0) and editor markers never render.
				if ((a_object->flags & 0x1u) != 0 || IsEditorOnly(a_object->name.get())) {
					if (shape) ++a_model.skippedShapes;
					return Into::None;
				}
				if (shape) {
					ReadShape(a_nif, shape, a_parentToModel, a_model, a_nodes, a_skins);
					return Into::None;
				}
				// A switch node shows one child at a time; LOD takes the first.
				return std::string_view(a_object->GetBlockName()) == "NiSwitchNode" ? Into::First : Into::All;
			}).Run(a_root);
		}
	}

	std::optional<ModelStructure> InspectStructure(std::span<const std::uint8_t> a_bytes, std::string* a_error)
	{
		try {
			std::ispanstream stream(std::span<const char>(reinterpret_cast<const char*>(a_bytes.data()), a_bytes.size()));
			nifly::NiHeader header;
			nifly::NiIStream input(&stream, &header);
			header.Get(input);
			if (!header.IsValid() || header.GetVersion().File() < nifly::V20_2_0_5 || header.HasInlineBlockTypes())
				throw std::runtime_error("model inspection requires a modern NIF with block sizes");
			if (header.GetNumBlocks() > 100000) throw std::runtime_error("model inspection exceeds 100000 blocks");
			std::vector<std::unique_ptr<nifly::NiObject>> blocks;
			blocks.reserve(header.GetNumBlocks());
			nifly::NiFactoryRegister factories;
			// NifFile::Load prepares geometry and trims texture paths. Read blocks directly so inspection never conceals
			// invalid references or changes the texture strings it is meant to validate.
			for (std::uint32_t id = 0; id < header.GetNumBlocks(); ++id) {
				const auto before = stream.tellg();
				const auto size = header.GetBlockSize(id);
				if (before < 0 || static_cast<std::size_t>(before) > a_bytes.size() || size > a_bytes.size() - static_cast<std::size_t>(before))
					throw std::runtime_error("NIF block extends beyond its input");
				if (auto* factory = factories.GetFactoryByName(header.GetBlockTypeStringById(id))) blocks.push_back(factory->Load(input));
				else blocks.push_back(std::make_unique<nifly::NiUnknown>(input, size));
				if (!stream || stream.tellg() - before != static_cast<std::streamoff>(size)) throw std::runtime_error("NIF block size does not match its parsed contents");
			}
			header.GetFooter(input);
			if (!stream) throw std::runtime_error("NIF footer is incomplete");
			header.SetBlockReference(&blocks);
			header.FillStringRefs();
			const auto& version = header.GetVersion();
			ModelStructure result{ .fileVersion = static_cast<std::uint32_t>(version.File()), .userVersion = version.User(),
				.streamVersion = version.Stream(), .roots = header.GetRootBlockIds() };
			for (const auto root : result.roots) if (header.GetBlock<nifly::NiNode>(root)) result.hasRoot = true;
			result.blocks.reserve(header.GetNumBlocks());
			for (std::uint32_t id = 0; id < header.GetNumBlocks(); ++id) {
				auto* block = header.GetBlock<nifly::NiObject>(id);
				if (!block) throw std::runtime_error("missing NIF block");
				InspectedBlock observed{ .id = id, .type = header.GetBlockTypeStringById(id),
					.opaque = dynamic_cast<nifly::NiUnknown*>(block) != nullptr,
					.controller = dynamic_cast<nifly::NiTimeController*>(block) != nullptr };
				observed.node = dynamic_cast<nifly::NiNode*>(block) != nullptr;
				observed.sceneObject = dynamic_cast<nifly::NiAVObject*>(block) != nullptr;
				if (auto* node = dynamic_cast<nifly::NiNode*>(block))
					for (const auto& child : node->childRefs) observed.sceneChildren.push_back(child.index);
				if (const auto* shape = dynamic_cast<nifly::NiShape*>(block)) {
					observed.shape = true;
					if (const auto* shader = shape->ShaderPropertyRef(); shader && shader->index != nifly::NIF_NPOS) observed.shaderRef = shader->index;
				}
				if (const auto* shader = dynamic_cast<nifly::NiShader*>(block)) {
					observed.shaderProperty = true;
					if (const auto* texture = shader->TextureSetRef(); texture && texture->index != nifly::NIF_NPOS) observed.textureSetRef = texture->index;
				}
				if (const auto* object = dynamic_cast<nifly::NiObjectNET*>(block)) {
					observed.objectNet = true;
					observed.name = object->name.get();
					if (object->controllerRef.index != nifly::NIF_NPOS) observed.controllerRef = object->controllerRef.index;
				}
				if (const auto* controller = dynamic_cast<nifly::NiTimeController*>(block)) {
					if (controller->nextControllerRef.index != nifly::NIF_NPOS) observed.nextController = controller->nextControllerRef.index;
					if (controller->targetRef.index != nifly::NIF_NPOS) observed.controllerTarget = controller->targetRef.index;
				}
				std::set<nifly::NiRef*> children;
				std::set<nifly::NiPtr*> pointers;
				block->GetChildRefs(children);
				block->GetPtrs(pointers);
				for (const auto* ref : children) if (ref->index != nifly::NIF_NPOS) observed.children.push_back(ref->index);
				for (const auto* ref : pointers) if (ref->index != nifly::NIF_NPOS) observed.pointers.push_back(ref->index);
				std::ranges::sort(observed.children);
				std::ranges::sort(observed.pointers);
				if (auto* textures = dynamic_cast<nifly::BSShaderTextureSet*>(block))
					for (const auto& texture : textures->textures) {
						observed.textureSlots.push_back(texture.get());
						if (!texture.get().empty()) observed.textures.push_back(texture.get());
					}
				if (auto* effect = dynamic_cast<nifly::BSEffectShaderProperty*>(block)) {
					for (const auto* texture : { &effect->sourceTexture, &effect->greyscaleTexture, &effect->envMapTexture, &effect->normalTexture,
						&effect->envMaskTexture, &effect->reflectanceTexture, &effect->lightingTexture, &effect->emitGradientTexture })
						if (!texture->get().empty()) observed.textures.push_back(texture->get());
				}
				result.blocks.push_back(std::move(observed));
			}
			return result;
		} catch (const std::exception& ex) {
			if (a_error) *a_error = ex.what();
			return std::nullopt;
		}
	}

	std::optional<Model> ReadModel(std::span<const std::uint8_t> a_bytes, std::string* a_error, Skins a_skins)
	{
		try {
			std::ispanstream stream(std::span<const char>(reinterpret_cast<const char*>(a_bytes.data()), a_bytes.size()));
			nifly::NifFile nif;
			if (nif.Load(stream) != 0 || !nif.IsValid()) {
				if (a_error) *a_error = "not a NIF nifly can read";
				return std::nullopt;
			}
			Model model;
			if (auto* root = nif.GetRootNode()) {
				const auto nodes = a_skins != Skins::Stored ? PlaceNodes(nif, root, model.nodes) : NodeTransforms{};
				if (a_skins != Skins::Kept) model.nodes.clear();
				ReadShapes(nif, root, model, nodes, a_skins);
				for (auto& extra : root->extraDataRefs) {
					const auto* text = a_skins == Skins::Kept ? nif.GetHeader().GetBlock<nifly::NiStringExtraData>(extra) : nullptr;
					if (text && text->name.get() == "Prn") model.wornOn = text->stringData.get();
				}
			}
			return model;
		} catch (const std::exception& ex) {
			if (a_error) *a_error = ex.what();
			return std::nullopt;
		}
	}
}