#include "tesworld/PluginWorld.h"
#include "tesworld/Stop.h"

#include <algorithm>
#include <cstring>
#include <set>

namespace tesworld::plugin
{
	namespace
	{
		constexpr auto CELL = MakeFourCC('C', 'E', 'L', 'L');
		constexpr auto LAND = MakeFourCC('L', 'A', 'N', 'D');
		constexpr auto NAVM = MakeFourCC('N', 'A', 'V', 'M');
		constexpr auto REGN = MakeFourCC('R', 'E', 'G', 'N');
		constexpr auto WRLD = MakeFourCC('W', 'R', 'L', 'D');

		struct Found
		{
			FormID id;
			PlacedVersion version;
		};

		// A plugin's references and navigation meshes, one group of a cell's children after another. a_wants says which
		// worldspaces (0: the interiors) are looked into.
		template <class Wants, class Each>
		void ForEachPlaced(const LoadOrder& a_order, std::uint32_t a_plugin, const Wants& a_wants, const Each& a_each)
		{
			const auto& tree = a_order.Tree(a_plugin);
			const auto nodes = tree.Nodes();
			FormID world{};
			std::uint32_t worldEnd = 0;
			for (std::uint32_t i = 1; i < nodes.size();) {
				if (!nodes[i].isGroup) {
					++i;
					continue;
				}
				const auto group = tree.Group(nodes[i]);
				if (group.type == GroupType::Top && group.label != CELL && group.label != WRLD) {
					i = nodes[i].end;
					continue;
				}
				if (group.type == GroupType::WorldChildren) {
					world = a_order.ToLoadOrder(a_plugin, group.label);
					worldEnd = nodes[i].end;
					if (!a_wants(world)) {
						i = worldEnd;
						continue;
					}
				}
				if (group.type != GroupType::CellChildren) {
					++i;   // into it
					continue;
				}
				const auto end = nodes[i].end;
				if (i >= worldEnd && !a_wants(FormID{})) {
					i = end;
					continue;
				}
				const auto refuse = [&](const std::string& a_what) {
					return RecordError(a_order.Entries()[a_plugin].pluginName + ": " + a_what + " among the children of cell " + FormID{ group.label }.ToString());
				};
				PlacedVersion version{ .cell = a_order.ToLoadOrder(a_plugin, group.label), .world = i < worldEnd ? world : FormID{} };
				for (++i; i < end;) {
					if (!nodes[i].isGroup) throw refuse("a record in neither the persistent nor the temporary group");
					const auto inner = tree.Group(nodes[i]);
					if (inner.type != GroupType::CellPersistent && inner.type != GroupType::CellTemporary) throw refuse("a group of another kind");
					version.persistent = inner.type == GroupType::CellPersistent;
					const auto innerEnd = nodes[i].end;
					for (++i; i < innerEnd; ++i) {
						if (nodes[i].isGroup) throw refuse("a group among the records");
						const auto header = tree.Record(nodes[i]);
						if (header.signature == LAND || (header.flags & flag::Ignored) != 0) continue;
						version.record = { a_plugin, i };
						version.signature = header.signature;
						version.flags = header.flags;
						a_each(Found{ a_order.ToLoadOrder(a_plugin, header.formID), version });
					}
				}
			}
		}

		[[nodiscard]] std::uint32_t Index(std::size_t a_value) { return static_cast<std::uint32_t>(a_value); }
	}

	WorldReferences::WorldReferences(const LoadOrder& a_order, const WorldReferencesOptions& a_options)
	{
		const auto plugins = a_order.Entries().size();
		const auto wanted = [&](FormID a_world) { return a_options.everything || (!a_world.IsNull() && std::ranges::find(a_options.worlds, a_world) != a_options.worlds.end()); };
		std::vector<std::vector<Found>> found(plugins);
		tesworld::jobs::ParallelFor(std::size_t{ 0 }, plugins, [&](std::size_t a_plugin) {
			ForEachPlaced(a_order, Index(a_plugin), wanted, [&](const Found& a_found) { found[a_plugin].push_back(a_found); });
		});

		for (const auto& some : found) {
			for (const auto& one : some) _ids.push_back(one.id);
		}
		const auto sortIds = [&] {
			std::ranges::sort(_ids);
			_ids.erase(std::unique(_ids.begin(), _ids.end()), _ids.end());
		};
		sortIds();

		// The same references where other plugins have them: one moved to another worldspace isn't in this one any more.
		if (!a_options.everything) {
			const auto others = [&](FormID a_world) { return !wanted(a_world); };
			tesworld::jobs::ParallelFor(std::size_t{ 0 }, plugins, [&](std::size_t a_plugin) {
				ForEachPlaced(a_order, Index(a_plugin), others, [&](const Found& a_found) {
					if (std::ranges::binary_search(_ids, a_found.id)) found[a_plugin].push_back(a_found);
				});
			});
		}
		_ids.shrink_to_fit();

		const auto at = [&](FormID a_id) { return static_cast<std::size_t>(std::ranges::lower_bound(_ids, a_id) - _ids.begin()); };
		_begin.assign(_ids.size() + 1, 0);
		std::vector<std::vector<std::uint32_t>> places(plugins);
		tesworld::jobs::ParallelFor(std::size_t{ 0 }, plugins, [&](std::size_t a_plugin) {
			// A plugin with one twice: the later counts, as in the game.
			std::ranges::sort(found[a_plugin], {}, [](const Found& a_found) { return a_found.version.record.node; });
			for (const auto& one : found[a_plugin]) places[a_plugin].push_back(Index(at(one.id)));
		});
		for (const auto& some : places) {
			for (const auto place : some) ++_begin[place + 1];
		}
		for (std::size_t i = 1; i < _begin.size(); ++i) _begin[i] += _begin[i - 1];
		_versions.resize(_begin.back());
		auto next = _begin;
		for (std::size_t plugin = 0; plugin < plugins; ++plugin) {
			for (std::size_t i = 0; i < places[plugin].size(); ++i) _versions[next[places[plugin][i]]++] = found[plugin][i].version;
			found[plugin] = {};
		}

		const auto list = [&](Ranges& a_ranges, std::vector<FormID>& a_list, FormID PlacedVersion::*a_where) {
			std::vector<std::pair<FormID, FormID>> sorted;
			sorted.reserve(_ids.size());
			for (std::size_t i = 0; i < _ids.size(); ++i) {
				const auto& last = _versions[_begin[i + 1] - 1];
				if (last.signature != NAVM && !(last.*a_where).IsNull()) sorted.emplace_back(last.*a_where, _ids[i]);
			}
			std::ranges::sort(sorted);
			a_list.reserve(sorted.size());
			for (std::size_t i = 0; i < sorted.size(); ++i) {
				auto& range = a_ranges.try_emplace(sorted[i].first, Index(i), Index(i)).first->second;
				range.second = Index(i + 1);
				a_list.push_back(sorted[i].second);
			}
		};
		list(_cells, _byCell, &PlacedVersion::cell);
		list(_worlds, _byWorld, &PlacedVersion::world);
	}

	std::span<const PlacedVersion> WorldReferences::Versions(FormID a_id) const noexcept
	{
		const auto found = std::ranges::lower_bound(_ids, a_id);
		if (found == _ids.end() || *found != a_id) return {};
		const auto index = static_cast<std::size_t>(found - _ids.begin());
		return std::span(_versions).subspan(_begin[index], _begin[index + 1] - _begin[index]);
	}

	const PlacedVersion* WorldReferences::First(FormID a_id) const noexcept
	{
		const auto versions = Versions(a_id);
		return versions.empty() ? nullptr : &versions.front();
	}

	const PlacedVersion* WorldReferences::Winner(FormID a_id) const noexcept
	{
		const auto versions = Versions(a_id);
		return versions.empty() ? nullptr : &versions.back();
	}

	std::span<const FormID> WorldReferences::At(const Ranges& a_ranges, const std::vector<FormID>& a_ids, FormID a_key) noexcept
	{
		const auto found = a_ranges.find(a_key);
		if (found == a_ranges.end()) return {};
		return std::span(a_ids).subspan(found->second.first, found->second.second - found->second.first);
	}

	std::span<const FormID> WorldReferences::InCell(FormID a_cell) const noexcept { return At(_cells, _byCell, a_cell); }
	std::span<const FormID> WorldReferences::InWorld(FormID a_world) const noexcept { return At(_worlds, _byWorld, a_world); }

	std::vector<FormID> WorldReferences::NavmeshCells(FormID a_world) const
	{
		std::vector<FormID> cells;
		for (std::size_t i = 0; i < _ids.size(); ++i) {
			const auto& last = _versions[_begin[i + 1] - 1];
			if (last.signature == NAVM && last.world == a_world && (last.flags & flag::Deleted) == 0) cells.push_back(last.cell);
		}
		std::ranges::sort(cells);
		cells.erase(std::unique(cells.begin(), cells.end()), cells.end());
		return cells;
	}

	std::size_t WorldReferences::MemoryBytes() const noexcept
	{
		const auto map = [](const Ranges& a_ranges) { return a_ranges.size() * (sizeof(Ranges::value_type) + 2 * sizeof(void*)) + a_ranges.bucket_count() * 2 * sizeof(void*); };
		return (_ids.capacity() + _byCell.capacity() + _byWorld.capacity()) * sizeof(FormID) + _begin.capacity() * sizeof(std::uint32_t) +
			_versions.capacity() * sizeof(PlacedVersion) + map(_cells) + map(_worlds);
	}

	// ---- Regions

	std::vector<Region> ReadRegions(const LoadOrder& a_order)
	{
		std::set<FormID> ids;
		for (std::uint32_t plugin = 0; plugin < a_order.Entries().size(); ++plugin) {
			const auto& tree = a_order.Tree(plugin);
			const auto nodes = tree.Nodes();
			for (std::uint32_t i = 1; i < nodes.size(); i = nodes[i].isGroup ? nodes[i].end : i + 1) {
				if (!nodes[i].isGroup || tree.Group(nodes[i]).label != REGN) continue;
				for (auto record = i + 1; record < nodes[i].end; ++record) {
					if (!nodes[record].isGroup) ids.insert(a_order.ToLoadOrder(plugin, tree.Record(nodes[record]).formID));
				}
			}
		}

		std::vector<Region> regions;
		for (const auto id : ids) {
			const auto versions = a_order.Versions(id);
			if (versions.empty()) continue;   // flagged ignored
			const auto& tree = a_order.Tree(versions.back().plugin);
			const auto& node = tree.Nodes()[versions.back().node];
			const auto header = tree.Record(node);
			if (header.signature != REGN || (header.flags & flag::Deleted) != 0) continue;
			const auto refuse = [&](const std::string& a_what) {
				return RecordError("REGN " + id.ToString() + " of " + a_order.Entries()[versions.back().plugin].pluginName + ": " + a_what);
			};
			Region region{ .id = id, .flags = header.flags };
			const auto contents = tree.Open(node);
			for (const auto& subrecord : contents.Subrecords()) {
				const auto data = subrecord.data;
				if (subrecord.signature == MakeFourCC('E', 'D', 'I', 'D')) {
					region.editorID.assign(data.begin(), std::ranges::find(data, std::uint8_t{ 0 }));
				} else if (subrecord.signature == MakeFourCC('W', 'N', 'A', 'M')) {
					std::uint32_t raw;
					if (data.size() != sizeof(raw)) throw refuse("WNAM has an unexpected size");
					std::memcpy(&raw, data.data(), sizeof(raw));
					region.world = a_order.ToLoadOrder(versions.back().plugin, raw);
				} else if (subrecord.signature == MakeFourCC('R', 'P', 'L', 'D')) {
					// X and Y of each corner.
					static_assert(sizeof(Region::Point) == 8);
					if (data.size() % sizeof(Region::Point) != 0) throw refuse("RPLD has an unexpected size");
					auto& outline = region.outlines.emplace_back(data.size() / sizeof(Region::Point));
					if (!data.empty()) std::memcpy(outline.data(), data.data(), data.size());
				}
			}
			regions.push_back(std::move(region));
		}
		return regions;
	}
}
