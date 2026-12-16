#pragma once

#include "tesworld/PluginWriter.h"

#include <cstdint>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

// What a load order has in its worldspaces beyond the records LoadOrder indexes: every version of the references placed
// there, the cells with a navigation mesh, and the regions' outlines.
namespace tesworld::plugin
{
	// One plugin's version of a placed reference or a navigation mesh, and where that plugin has it.
	struct PlacedVersion
	{
		RecordVersion record;          // LoadOrder::Copy takes it
		FormID cell;
		FormID world;                  // 0 for an interior cell
		FourCC signature{ 0 };
		std::uint32_t flags{ 0 };      // the record header's; a deleted version is listed
		bool persistent{ false };      // in its cell's persistent group

		friend bool operator==(const PlacedVersion&, const PlacedVersion&) = default;
	};

	struct WorldReferencesOptions
	{
		// The worldspaces wanted. Of a reference that some plugin has in one of them, every version is indexed, wherever
		// the others have it, so the last is the game's.
		std::vector<FormID> worlds;
		bool everything{ false };      // instead: all of them, and the interiors
	};

	// Costs what it indexes: about 40 bytes for each version, so make it for the worldspaces at hand. Versions flagged
	// ignored are left out, as the game leaves them out.
	class WorldReferences
	{
	public:
		// The load order must outlive it. Throws RecordError for a cell's child outside the persistent and temporary groups.
		WorldReferences(const LoadOrder& a_order, const WorldReferencesOptions& a_options);

		// First to last, so the first definition and the game's version are the ends. Empty for one that isn't indexed.
		[[nodiscard]] std::span<const PlacedVersion> Versions(FormID a_id) const noexcept;
		[[nodiscard]] const PlacedVersion* First(FormID a_id) const noexcept;     // null for one that isn't indexed
		[[nodiscard]] const PlacedVersion* Winner(FormID a_id) const noexcept;

		// The references whose last version is there, deleted ones too, by FormID. Navigation meshes aren't among them.
		[[nodiscard]] std::span<const FormID> InCell(FormID a_cell) const noexcept;
		[[nodiscard]] std::span<const FormID> InWorld(FormID a_world) const noexcept;

		// The worldspace's cells that hold a navigation mesh whose last version isn't deleted, by FormID.
		[[nodiscard]] std::vector<FormID> NavmeshCells(FormID a_world) const;

		[[nodiscard]] std::size_t Size() const noexcept { return _ids.size(); }             // references and navigation meshes
		[[nodiscard]] std::size_t VersionCount() const noexcept { return _versions.size(); }
		[[nodiscard]] std::size_t MemoryBytes() const noexcept;

	private:
		using Ranges = std::unordered_map<FormID, std::pair<std::uint32_t, std::uint32_t>, FormIDHash>;
		[[nodiscard]] static std::span<const FormID> At(const Ranges& a_ranges, const std::vector<FormID>& a_ids, FormID a_key) noexcept;

		std::vector<FormID> _ids;                // sorted
		std::vector<std::uint32_t> _begin;       // each one's first version; one more at the end
		std::vector<PlacedVersion> _versions;
		std::vector<FormID> _byCell;             // each cell's together
		std::vector<FormID> _byWorld;
		Ranges _cells;
		Ranges _worlds;
	};

	// A region's outlines: the game's borders, weather and sound areas.
	struct Region
	{
		struct Point
		{
			float x{ 0 };
			float y{ 0 };

			friend bool operator==(const Point&, const Point&) = default;
		};
		using Outline = std::vector<Point>;   // a polygon's corners

		// The record flag of the regions that end the playable world (all five of the game's, named so, and no others).
		static constexpr std::uint32_t kBorder = 0x40;

		FormID id;
		std::uint32_t flags{ 0 };
		std::string editorID;
		FormID world;                  // 0 for one without
		std::vector<Outline> outlines;
	};

	// The game's version of every region that isn't deleted, by FormID. Throws RecordError for one that doesn't fit.
	[[nodiscard]] std::vector<Region> ReadRegions(const LoadOrder& a_order);
}
