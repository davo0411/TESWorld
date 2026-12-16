#pragma once

#include "tesworld/Plugins.h"

#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

// Skyrim SE plugin containers (TES4 file, GRUP, record, subrecord, XXXX, compression), read strictly and written.
//
// This is the exact reader, for tools that copy or write records. Plugins.h's parser is the fast one, for loading a
// world: it keeps what a world needs and skips what it can't follow. This one gives access to every byte, and refuses a
// file it can't account for, since a writer that skipped a damaged part would lose it.
//
// Nothing here knows what a subrecord means. FormIDs are raw, in the file's own numbering.
namespace tesworld::plugin
{
	// The file breaks the container format. Offset() is in the file, or in the decoded payload for a compressed
	// record's contents (the text says which).
	class FormatError : public std::runtime_error
	{
	public:
		FormatError(const std::string& a_what, std::uint64_t a_offset);
		[[nodiscard]] std::uint64_t Offset() const noexcept { return _offset; }

	private:
		std::uint64_t _offset;
	};

	inline constexpr FourCC kGroup = MakeFourCC('G', 'R', 'U', 'P');
	inline constexpr FourCC kFileHeader = MakeFourCC('T', 'E', 'S', '4');
	inline constexpr FourCC kLongSize = MakeFourCC('X', 'X', 'X', 'X');

	inline constexpr std::uint32_t kHeaderSize = 24;           // a record's and a group's
	inline constexpr std::uint32_t kSubrecordHeaderSize = 6;
	inline constexpr std::uint16_t kCurrentFormVersion = 44;   // Skyrim SE's

	// Record flags. The same bit means other things on some record types.
	namespace flag
	{
		inline constexpr std::uint32_t Master = 0x1;             // TES4
		inline constexpr std::uint32_t Deleted = 0x20;
		inline constexpr std::uint32_t Localized = 0x80;         // TES4
		inline constexpr std::uint32_t Light = 0x200;            // TES4
		inline constexpr std::uint32_t Persistent = 0x400;       // placed references
		inline constexpr std::uint32_t Ignored = 0x1000;
		inline constexpr std::uint32_t PartialForm = 0x4000;
		inline constexpr std::uint32_t HasDistantLod = 0x8000;   // base objects
		inline constexpr std::uint32_t Compressed = 0x40000;
	}

	enum class GroupType : std::int32_t
	{
		Top = 0,                 // label: the record type
		WorldChildren = 1,       // label: the world's FormID
		InteriorBlock = 2,       // label: the block's number
		InteriorSubBlock = 3,
		ExteriorBlock = 4,       // label: Y in the low half, X in the high half
		ExteriorSubBlock = 5,
		CellChildren = 6,        // label: the cell's FormID
		TopicChildren = 7,       // label: the topic's FormID
		CellPersistent = 8,      // label: the cell's FormID
		CellTemporary = 9,
	};

	struct RecordHeader
	{
		FourCC signature{ 0 };
		std::uint32_t flags{ 0 };
		std::uint32_t formID{ 0 };
		std::uint32_t revision{ 0 };     // version control stamps of the Creation Kit
		std::uint16_t formVersion{ kCurrentFormVersion };
		std::uint16_t revision2{ 0 };

		friend bool operator==(const RecordHeader&, const RecordHeader&) = default;
	};

	struct GroupHeader
	{
		std::uint32_t label{ 0 };
		GroupType type{ GroupType::Top };
		std::uint32_t stamp{ 0 };        // version control stamps of the Creation Kit
		std::uint32_t stamp2{ 0 };

		friend bool operator==(const GroupHeader&, const GroupHeader&) = default;
	};

	struct Subrecord
	{
		FourCC signature{ 0 };
		std::span<const std::uint8_t> data;
		// The length came from a XXXX before it. Needed past 65,535 bytes; kept when a file has one without need.
		bool longSize{ false };
		std::uint16_t shortSize{ 0 };    // what the subrecord's own length field says under a XXXX: 0, or ignored
	};

	// One record or group of a file. A group's children follow it, up to `end`.
	struct Node
	{
		std::uint64_t offset{ 0 };       // of the header
		std::uint32_t size{ 0 };         // of the contents, without the header
		std::uint32_t end{ 0 };          // index of the first node after this one and all it holds
		bool isGroup{ false };
	};

	// A record's contents, decompressed if need be. The subrecords' data points into the file or into this object, so
	// both must outlive them.
	class RecordContents
	{
	public:
		[[nodiscard]] std::span<const Subrecord> Subrecords() const noexcept { return _subrecords; }
		[[nodiscard]] const Subrecord* Find(FourCC a_signature) const noexcept;   // the first one, or null

	private:
		friend class PluginTree;
		std::vector<std::uint8_t> _decoded;
		std::vector<Subrecord> _subrecords;
	};

	// The structure of a plugin whose bytes the caller keeps. Reading it checks every group and record header; a
	// record's contents are checked when they're opened.
	class PluginTree
	{
	public:
		explicit PluginTree(std::span<const std::uint8_t> a_bytes);   // throws FormatError

		[[nodiscard]] std::span<const std::uint8_t> Bytes() const noexcept { return _bytes; }
		// In file order; the first is the TES4 record.
		[[nodiscard]] std::span<const Node> Nodes() const noexcept { return _nodes; }

		[[nodiscard]] RecordHeader Record(const Node& a_record) const;
		[[nodiscard]] GroupHeader Group(const Node& a_group) const;
		// The stored contents: still compressed if the record's flag says so.
		[[nodiscard]] std::span<const std::uint8_t> Stored(const Node& a_node) const;
		[[nodiscard]] RecordContents Open(const Node& a_record) const;   // throws FormatError

	private:
		std::span<const std::uint8_t> _bytes;
		std::vector<Node> _nodes;
	};

	// Writes containers into memory: sizes, XXXX and group ends are its work. It places what it's given where it's
	// given; whether a record belongs there is the caller's.
	class PluginBuilder
	{
	public:
		// Every subrecord until the next Begin or End is this record's.
		void BeginRecord(const RecordHeader& a_header);
		void Add(FourCC a_signature, std::span<const std::uint8_t> a_data);
		void Add(const Subrecord& a_subrecord);   // as it was read, with a needless XXXX if it had one
		void EndRecord();

		// A whole record whose contents are already in stored form, such as a compressed one copied unchanged.
		void AddStored(const RecordHeader& a_header, std::span<const std::uint8_t> a_stored);

		void BeginGroup(const GroupHeader& a_header);
		void EndGroup();

		// Records and groups so far, without the first record: what HEDR counts.
		[[nodiscard]] std::uint32_t Count() const noexcept { return _count == 0 ? 0 : _count - 1; }
		[[nodiscard]] std::span<const std::uint8_t> Bytes() const noexcept { return _bytes; }
		[[nodiscard]] std::vector<std::uint8_t> Take();

	private:
		void Header(const RecordHeader& a_header, std::uint32_t a_size);
		void PatchSize(std::size_t a_header, std::uint32_t a_size);

		std::vector<std::uint8_t> _bytes;
		std::vector<std::size_t> _groups;
		std::size_t _record{ kNone };
		std::uint32_t _count{ 0 };
		static constexpr std::size_t kNone = static_cast<std::size_t>(-1);
	};

	// The file written again with every header, size and XXXX made anew; compressed records keep their stored bytes.
	// Equal to the file when the reader and the builder both account for all of it.
	[[nodiscard]] std::vector<std::uint8_t> Rebuild(const PluginTree& a_file);
}
