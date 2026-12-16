#pragma once

#include "tesworld/PluginTree.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

// What records hold, described once (src/plugin/RecordDescriptions.cpp) for everything that needs to know: reading,
// writing, finding and renumbering FormIDs, and raising a record's form version.
//
// A subrecord is described only as far as something needs. What isn't described can't be copied into another plugin,
// since it may hold a FormID that would then name another record.
namespace tesworld::plugin
{
	// A record can't be read by its description, or has something none describes. Nothing is guessed.
	class RecordError : public std::runtime_error
	{
	public:
		using std::runtime_error::runtime_error;
	};

	// ---- Subrecords as values. Each is read and written by one description.

	// TES4's HEDR.
	struct FileStats
	{
		float version{ 1.7f };
		std::uint32_t records{ 0 };        // records and groups, without TES4
		std::uint32_t nextObjectID{ 0x800 };

		friend bool operator==(const FileStats&, const FileStats&) = default;
	};

	// An exterior CELL's XCLC.
	struct CellGrid
	{
		std::int32_t x{ 0 };
		std::int32_t y{ 0 };
		std::optional<std::uint32_t> hideLand;

		friend bool operator==(const CellGrid&, const CellGrid&) = default;
	};

	// A placed reference's DATA: where it is, in game units, and how it's turned, in radians.
	struct Placement
	{
		float x{ 0 };
		float y{ 0 };
		float z{ 0 };
		float angleX{ 0 };
		float angleY{ 0 };
		float angleZ{ 0 };

		friend bool operator==(const Placement&, const Placement&) = default;
	};

	// A placed reference's XESP: it's enabled when another is, or when that one isn't.
	struct EnableParent
	{
		static constexpr std::uint32_t kOpposite = 0x1;

		std::uint32_t reference{ 0 };   // a FormID, numbered as the record it's in is
		std::uint32_t flags{ 0 };       // the upper three bytes hold leftovers in many records

		friend bool operator==(const EnableParent&, const EnableParent&) = default;
	};

	// A WRLD's RNAM, one for each cell with large references: those drawn at full detail past the loaded cells when the
	// cell is loaded. Each is listed with the cell it stands in. The file has every Y before its X.
	struct LargeReference
	{
		std::uint32_t formID{ 0 };
		std::int16_t x{ 0 };
		std::int16_t y{ 0 };

		friend bool operator==(const LargeReference&, const LargeReference&) = default;
	};
	struct LargeReferences
	{
		std::int16_t x{ 0 };
		std::int16_t y{ 0 };
		std::vector<LargeReference> references;

		friend bool operator==(const LargeReferences&, const LargeReferences&) = default;
	};

	template <class T>
	[[nodiscard]] T Decode(std::span<const std::uint8_t> a_data);   // throws RecordError
	template <class T>
	[[nodiscard]] std::vector<std::uint8_t> Encode(const T& a_value);

	extern template FileStats Decode<FileStats>(std::span<const std::uint8_t>);
	extern template CellGrid Decode<CellGrid>(std::span<const std::uint8_t>);
	extern template Placement Decode<Placement>(std::span<const std::uint8_t>);
	extern template EnableParent Decode<EnableParent>(std::span<const std::uint8_t>);
	extern template LargeReferences Decode<LargeReferences>(std::span<const std::uint8_t>);
	extern template std::vector<std::uint8_t> Encode<FileStats>(const FileStats&);
	extern template std::vector<std::uint8_t> Encode<CellGrid>(const CellGrid&);
	extern template std::vector<std::uint8_t> Encode<Placement>(const Placement&);
	extern template std::vector<std::uint8_t> Encode<EnableParent>(const EnableParent&);
	extern template std::vector<std::uint8_t> Encode<LargeReferences>(const LargeReferences&);

	// ---- Records.

	// What a walk over a subrecord reports. Offsets are into its data.
	struct SubrecordVisitor
	{
		// A FormID (never called for what only looks like one); returns the record it names, in whatever numbering
		// `typeOf` takes.
		std::function<std::uint32_t(std::size_t a_offset)> link;
		// A record's type, for the few layouts that depend on what a link names; none when it isn't known.
		std::function<std::optional<FourCC>(std::uint32_t a_formID)> typeOf;
	};

	// What becomes of a subrecord laid out differently before a form version, when its record is raised past it.
	enum class Older
	{
		Same,       // no such version
		Drop,       // data the game can do without
		Refuse,
	};

	struct SubrecordDescription
	{
		FourCC signature{ 0 };
		// Reads the whole payload, reporting its links; false when it doesn't fit.
		bool (*walk)(std::span<const std::uint8_t>, const SubrecordVisitor&){ nullptr };
		bool localized{ false };           // text: a string's ID in a localized plugin
		std::uint16_t since{ 0 };          // the form version this layout began with
		Older older{ Older::Same };
	};

	struct RecordDescription
	{
		FourCC signature{ 0 };
		// In writing order, which says where an added one goes. A record read keeps its own order.
		std::span<const SubrecordDescription> subrecords;
		// The subrecords' `since` is all that changed over the form versions, so an older record can be raised to today's.
		bool raisable{ true };

		[[nodiscard]] const SubrecordDescription* Find(FourCC a_signature) const noexcept;
	};

	// Null for a type that isn't described.
	[[nodiscard]] const RecordDescription* Describe(FourCC a_signature) noexcept;
	[[nodiscard]] std::span<const RecordDescription> Descriptions() noexcept;

	// The links of a record's subrecord. Throws RecordError when the subrecord isn't described or doesn't fit.
	void Walk(const RecordDescription& a_record, FourCC a_signature, std::span<const std::uint8_t> a_data, const SubrecordVisitor& a_visitor);
}
