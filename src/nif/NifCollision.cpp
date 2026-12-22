#include "tesworld/Nif.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <numbers>
#include <spanstream>
#include <unordered_set>

#include <NifFile.hpp>
#include <bhk.hpp>

namespace tesworld::nif
{
	namespace
	{
		// Havok's metres in the game's units.
		constexpr float kHavok = 69.99125f;
		constexpr int kSides = 12;
		// A damaged file may name a shape in itself.
		constexpr int kDeepest = 32;
		// More than any model has: one named over and over, a few deep, would go on for ever.
		constexpr int kMost = 65536;

		Vec3 V(const nifly::Vector3& a_value) { return { a_value.x, a_value.y, a_value.z }; }
		Vec3 V(const nifly::Vector4& a_value) { return { a_value.x, a_value.y, a_value.z }; }

		Transform Turned(const nifly::QuaternionXYZW& q, Vec3 a_translation)
		{
			Transform result;
			const auto squared = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
			const auto s = squared > 1e-12f ? 2.0f / squared : 0.0f;
			result.rotation = { { { 1 - s * (q.y * q.y + q.z * q.z), s * (q.x * q.y - q.z * q.w), s * (q.x * q.z + q.y * q.w) },
				{ s * (q.x * q.y + q.z * q.w), 1 - s * (q.x * q.x + q.z * q.z), s * (q.y * q.z - q.x * q.w) },
				{ s * (q.x * q.z - q.y * q.w), s * (q.y * q.z + q.x * q.w), 1 - s * (q.x * q.x + q.y * q.y) } } };
			result.translation = a_translation;
			return result;
		}

		struct Mesh
		{
			std::vector<Vec3> positions;
			std::vector<std::uint32_t> indices;

			void Triangle(Vec3 a, Vec3 b, Vec3 c)
			{
				for (const auto& corner : { a, b, c }) {
					indices.push_back(static_cast<std::uint32_t>(positions.size()));
					positions.push_back(corner);
				}
			}
			void Quad(Vec3 a, Vec3 b, Vec3 c, Vec3 d)
			{
				Triangle(a, b, c);
				Triangle(a, c, d);
			}
		};

		void Box(Mesh& a_mesh, Vec3 a_half)
		{
			const auto corner = [&](int i) { return Vec3{ (i & 1) != 0 ? a_half.x : -a_half.x, (i & 2) != 0 ? a_half.y : -a_half.y, (i & 4) != 0 ? a_half.z : -a_half.z }; };
			for (const auto& side : { std::array{ 0, 2, 3, 1 }, { 4, 5, 7, 6 }, { 0, 1, 5, 4 }, { 2, 6, 7, 3 }, { 0, 4, 6, 2 }, { 1, 3, 7, 5 } }) {
				a_mesh.Quad(corner(side[0]), corner(side[1]), corner(side[2]), corner(side[3]));
			}
		}

		// A round body along a line, with a half sphere at each end when a_domes: a sphere when the ends are one point.
		void Round(Mesh& a_mesh, Vec3 a_from, Vec3 a_to, float a_first, float a_last, bool a_domes)
		{
			const auto axis = Normalize(a_to - a_from, { 0.0f, 0.0f, 1.0f });
			const auto side = Normalize(std::abs(axis.z) < 0.9f ? Cross(axis, { 0.0f, 0.0f, 1.0f }) : Cross(axis, { 1.0f, 0.0f, 0.0f }));
			const auto other = Cross(axis, side);
			struct Ring
			{
				Vec3 middle;
				float radius;
			};
			std::vector<Ring> rings;
			constexpr int kDome = kSides / 4;
			if (a_domes) {
				for (int i = 0; i <= kDome; ++i) {
					const auto angle = std::numbers::pi_v<float> * 0.5f * static_cast<float>(i) / kDome;
					rings.push_back({ a_from - axis * (a_first * std::cos(angle)), a_first * std::sin(angle) });
				}
				for (int i = 0; i <= kDome; ++i) {
					const auto angle = std::numbers::pi_v<float> * 0.5f * static_cast<float>(i) / kDome;
					rings.push_back({ a_to + axis * (a_last * std::sin(angle)), a_last * std::cos(angle) });
				}
			} else {
				rings = { { a_from, 0.0f }, { a_from, a_first }, { a_to, a_last }, { a_to, 0.0f } };
			}
			const auto at = [&](const Ring& a_ring, int a_side) {
				const auto angle = 2.0f * std::numbers::pi_v<float> * static_cast<float>(a_side) / kSides;
				return a_ring.middle + (side * std::cos(angle) + other * std::sin(angle)) * a_ring.radius;
			};
			const auto extent = std::max(a_first, a_last) * 1e-4f;
			for (std::size_t ring = 0; ring + 1 < rings.size(); ++ring) {
				const auto &below = rings[ring], &above = rings[ring + 1];
				if (Length(above.middle - below.middle) <= extent && std::abs(above.radius - below.radius) <= extent) continue;
				for (int i = 0; i < kSides; ++i) {
					if (below.radius > extent) a_mesh.Triangle(at(below, i), at(below, i + 1), at(above, i));
					if (above.radius > extent) a_mesh.Triangle(at(below, i + 1), at(above, i + 1), at(above, i));
				}
			}
		}

		// The planes say the faces: each is what lies on one, in order around its middle.
		void Convex(Mesh& a_mesh, nifly::bhkConvexVerticesShape& a_shape)
		{
			std::vector<Vec3> points;
			for (std::uint32_t i = 0; i < a_shape.verts.size(); ++i) points.push_back(V(a_shape.verts[i]));
			for (std::uint32_t i = 0; i < a_shape.normals.size(); ++i) {
				const auto normal = V(a_shape.normals[i]);
				// The farthest along it, whatever the plane says of its place: tools write that more roughly.
				float most = -std::numeric_limits<float>::infinity();
				for (const auto& point : points) most = std::max(most, Dot(normal, point));
				std::vector<Vec3> face;
				Vec3 middle{};
				for (const auto& point : points) {
					if (Dot(normal, point) < most - 0.01f) continue;
					face.push_back(point);
					middle = middle + point;
				}
				if (face.size() < 3) continue;
				middle = middle * (1.0f / static_cast<float>(face.size()));
				const auto side = Normalize(face.front() - middle);
				const auto other = Cross(normal, side);
				std::ranges::sort(face, {}, [&](Vec3 a_point) { return std::atan2(Dot(a_point - middle, other), Dot(a_point - middle, side)); });
				for (std::size_t corner = 1; corner + 1 < face.size(); ++corner) a_mesh.Triangle(face[0], face[corner], face[corner + 1]);
			}
		}

		void Compressed(Mesh& a_mesh, nifly::bhkCompressedMeshShapeData& a_data)
		{
			for (std::uint32_t i = 0; i < a_data.bigTris.size(); ++i) {
				const auto& triangle = a_data.bigTris[i];
				if (std::max({ triangle.triangle1, triangle.triangle2, triangle.triangle3 }) >= a_data.bigVerts.size()) continue;
				a_mesh.Triangle(V(a_data.bigVerts[triangle.triangle1]), V(a_data.bigVerts[triangle.triangle2]), V(a_data.bigVerts[triangle.triangle3]));
			}
			for (std::uint32_t i = 0; i < a_data.chunks.size(); ++i) {
				auto& chunk = a_data.chunks[i];
				Transform stands;
				if (chunk.transformIndex < a_data.transforms.size()) {
					const auto& from = a_data.transforms[chunk.transformIndex];
					stands = Turned(from.rotation, V(from.translation));
				}
				const auto corners = chunk.verts.size() / 3;
				const auto add = [&](std::uint32_t a, std::uint32_t b, std::uint32_t c) {
					if (std::max({ a, b, c }) >= chunk.indices.size()) return;
					std::array<Vec3, 3> corner;
					const std::array places{ a, b, c };
					for (std::size_t j = 0; j < 3; ++j) {
						const std::uint32_t at = chunk.indices[places[j]];
						if (at >= corners) return;
						// Thousandths from the chunk's corner.
						corner[j] = stands.Apply(V(chunk.translation) + Vec3{ static_cast<float>(chunk.verts[at * 3]), static_cast<float>(chunk.verts[at * 3 + 1]), static_cast<float>(chunk.verts[at * 3 + 2]) } * 0.001f);
					}
					a_mesh.Triangle(corner[0], corner[1], corner[2]);
				};
				// Strips first, whose lengths are given; the rest are triangles.
				std::uint32_t at = 0;
				for (std::uint32_t strip = 0; strip < chunk.strips.size(); ++strip) {
					for (std::uint32_t j = 0; j + 2 < chunk.strips[strip]; ++j) (j & 1) != 0 ? add(at + j + 1, at + j, at + j + 2) : add(at + j, at + j + 1, at + j + 2);
					at += chunk.strips[strip];
				}
				for (; at + 2 < chunk.indices.size(); at += 3) add(at, at + 1, at + 2);
			}
		}

		class Reader
		{
		public:
			explicit Reader(nifly::NifFile& a_nif) : _nif(a_nif) {}

			void Node(nifly::NiAVObject* a_object, const Transform& a_parent, int a_depth)
			{
				if (!a_object || a_depth > 256 || !_seen.insert(a_object).second) return;
				const auto& to = a_object->GetTransformToParent();
				Transform own;
				for (int i = 0; i < 3; ++i) own.rotation[static_cast<std::size_t>(i)] = { to.rotation[i].x, to.rotation[i].y, to.rotation[i].z };
				own.translation = V(to.translation);
				own.scale = to.scale;
				const auto stands = a_parent * own;
				if (auto* object = Block<nifly::bhkNiCollisionObject>(a_object->collisionRef.index)) {
					if (auto* world = Block<nifly::bhkWorldObject>(object->bodyRef.index)) {
						_layer = world->collisionFilter.layer;
						// Only this kind of body has a place of its own.
						auto* moved = dynamic_cast<nifly::bhkRigidBodyT*>(world);
						Shape(world->shapeRef.index, stands, moved ? Turned(moved->rotation, V(moved->translation)) : Transform{}, 0);
					} else {
						++collision.left[object->bodyRef.IsEmpty() ? "no body" : Name(object->bodyRef.index)];
					}
				}
				if (auto* node = dynamic_cast<nifly::NiNode*>(a_object)) {
					for (const auto& child : node->childRefs) Node(Block<nifly::NiAVObject>(child.index), stands, a_depth + 1);
				}
			}

			Collision collision;

		private:
			template <class T>
			T* Block(std::uint32_t a_index) { return a_index == nifly::NIF_NPOS ? nullptr : _nif.GetHeader().GetBlock<T>(a_index); }

			std::string Name(std::uint32_t a_index) { return a_index < _nif.GetHeader().GetNumBlocks() ? _nif.GetHeader().GetBlockTypeStringById(a_index) : "nothing"; }

			// a_stands: the node, in the game's units. a_havok: what's in it, in Havok's.
			void Shape(std::uint32_t a_index, const Transform& a_stands, const Transform& a_havok, int a_depth)
			{
				if (++_visited > kMost) {
					collision.left["too many shapes"] = 1;
					return;
				}
				auto* shape = Block<nifly::bhkShape>(a_index);
				if (!shape || a_depth > kDeepest) {
					++collision.left[shape ? "a shape in itself" : Name(a_index)];
					return;
				}
				const auto each = [&](auto& a_refs) {
					for (const auto& ref : a_refs) {
						if (_visited > kMost) return;
						Shape(ref.index, a_stands, a_havok, a_depth + 1);
					}
				};
				if (auto* tree = dynamic_cast<nifly::bhkMoppBvTreeShape*>(shape)) return Shape(tree->shapeRef.index, a_stands, a_havok, a_depth + 1);
				if (auto* list = dynamic_cast<nifly::bhkListShape*>(shape)) return each(list->subShapeRefs);
				if (auto* convexes = dynamic_cast<nifly::bhkConvexListShape*>(shape)) return each(convexes->shapeRefs);
				if (auto* turned = dynamic_cast<nifly::bhkTransformShape*>(shape)) {
					// Its columns one after another.
					static_assert(sizeof(turned->xform) == sizeof(std::array<float, 16>));
					const auto m = std::bit_cast<std::array<float, 16>>(turned->xform);
					Transform own;
					own.rotation = { { { m[0], m[4], m[8] }, { m[1], m[5], m[9] }, { m[2], m[6], m[10] } } };
					own.translation = { m[12], m[13], m[14] };
					return Shape(turned->shapeRef.index, a_stands, a_havok * own, a_depth + 1);
				}

				Mesh mesh;
				auto scale = kHavok;
				if (auto* box = dynamic_cast<nifly::bhkBoxShape*>(shape)) {
					Box(mesh, V(box->dimensions));
				} else if (auto* sphere = dynamic_cast<nifly::bhkSphereShape*>(shape)) {
					Round(mesh, {}, {}, sphere->radius, sphere->radius, true);
				} else if (auto* capsule = dynamic_cast<nifly::bhkCapsuleShape*>(shape)) {
					Round(mesh, V(capsule->point1), V(capsule->point2), capsule->radius1, capsule->radius2, true);
				} else if (auto* cylinder = dynamic_cast<nifly::bhkCylinderShape*>(shape)) {
					Round(mesh, V(cylinder->vertexA), V(cylinder->vertexB), cylinder->cylinderRadius, cylinder->cylinderRadius, false);
				} else if (auto* convex = dynamic_cast<nifly::bhkConvexVerticesShape*>(shape)) {
					Convex(mesh, *convex);
				} else if (auto* compressed = dynamic_cast<nifly::bhkCompressedMeshShape*>(shape)) {
					if (auto* data = Block<nifly::bhkCompressedMeshShapeData>(compressed->dataRef.index)) Compressed(mesh, *data);
				} else if (auto* strips = dynamic_cast<nifly::bhkNiTriStripsShape*>(shape)) {
					// In the game's units already.
					scale = 1.0f;
					for (const auto& ref : strips->partRefs) {
						auto* data = Block<nifly::NiTriStripsData>(ref.index);
						if (!data) continue;
						for (const auto& triangle : data->StripsToTris()) {
							if (std::max({ triangle.p1, triangle.p2, triangle.p3 }) >= data->vertices.size()) continue;
							mesh.Triangle(V(data->vertices[triangle.p1]), V(data->vertices[triangle.p2]), V(data->vertices[triangle.p3]));
						}
					}
				}
				auto inside = a_havok;
				inside.translation = inside.translation * kHavok;
				for (auto& position : mesh.positions) position = a_stands.Apply(inside.Apply(position * scale));
				if (mesh.indices.empty() || std::ranges::any_of(mesh.positions, [](Vec3 p) { return !std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z); })) {
					++collision.left[Name(a_index)];
					return;
				}
				collision.shapes.push_back({ Name(a_index), _layer, std::move(mesh.positions), std::move(mesh.indices) });
			}

			nifly::NifFile& _nif;
			std::unordered_set<const nifly::NiAVObject*> _seen;
			std::uint8_t _layer{ 0 };
			int _visited{ 0 };
		};
	}

	std::optional<Collision> ReadCollision(std::span<const std::uint8_t> a_bytes, std::string* a_error)
	{
		try {
			std::ispanstream stream(std::span<const char>(reinterpret_cast<const char*>(a_bytes.data()), a_bytes.size()));
			nifly::NifFile nif;
			if (nif.Load(stream) != 0 || !nif.IsValid()) {
				if (a_error) *a_error = "not a NIF nifly can read";
				return std::nullopt;
			}
			Reader reader(nif);
			reader.Node(nif.GetRootNode(), {}, 0);
			return std::move(reader.collision);
		} catch (const std::exception& ex) {
			if (a_error) *a_error = ex.what();
			return std::nullopt;
		}
	}
}
