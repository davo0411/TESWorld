#include "tesworld/PluginTree.h"

#include <zlib.h>

#include <algorithm>
#include <bit>
#include <concepts>
#include <cstring>
#include <limits>
#include <tuple>
#include <utility>

namespace tesworld::plugin
{
	namespace
	{
		static_assert(std::endian::native == std::endian::little, "plugins are little-endian, and read without swapping");

		// The deepest nesting the format has: worldspace, its children, block, sub-block, cell children, references.
		constexpr std::size_t kMaxDepth = 6;

		// zlib can't do better than about 1:1032, so a larger claim is damage, and not worth the allocation.
		constexpr std::uint64_t kMaxInflation = 1100;

		template <std::integral T>
		[[nodiscard]] T Load(std::span<const std::uint8_t> a_bytes, std::size_t a_offset)
		{
			T value;
			std::memcpy(&value, a_bytes.data() + a_offset, sizeof(T));
			return value;
		}

		template <std::integral T>
		void Append(std::vector<std::uint8_t>& a_bytes, T a_value)
		{
			const auto size = a_bytes.size();
			a_bytes.resize(size + sizeof(T));
			std::memcpy(a_bytes.data() + size, &a_value, sizeof(T));
		}

		void Append(std::vector<std::uint8_t>& a_bytes, std::span<const std::uint8_t> a_data)
		{
			a_bytes.insert(a_bytes.end(), a_data.begin(), a_data.end());
		}

		// Which groups may hold a group of this type; -1 is the file itself.
		[[nodiscard]] bool MayHold(std::int32_t a_parent, GroupType a_child)
		{
			using enum GroupType;
			const auto in = [&](std::initializer_list<GroupType> a_parents) {
				return std::ranges::any_of(a_parents, [&](GroupType a_type) { return std::to_underlying(a_type) == a_parent; });
			};
			switch (a_child) {
			case Top: return a_parent == -1;
			case WorldChildren: return in({ Top });
			case InteriorBlock: return in({ Top });
			case InteriorSubBlock: return in({ InteriorBlock });
			case ExteriorBlock: return in({ WorldChildren });
			case ExteriorSubBlock: return in({ ExteriorBlock });
			case CellChildren: return in({ WorldChildren, InteriorSubBlock, ExteriorSubBlock });
			case TopicChildren: return in({ Top });
			case CellPersistent:
			case CellTemporary: return in({ CellChildren });
			}
			return false;
		}

		[[nodiscard]] std::vector<std::uint8_t> Inflate(std::span<const std::uint8_t> a_stored, std::uint64_t a_offset)
		{
			if (a_stored.size() < sizeof(std::uint32_t)) {
				throw FormatError("compressed record without its decompressed size", a_offset);
			}
			const auto claimed = Load<std::uint32_t>(a_stored, 0);
			const auto packed = a_stored.subspan(sizeof(std::uint32_t));
			if (claimed > (packed.size() + 1) * kMaxInflation) {
				throw FormatError("compressed record claims " + std::to_string(claimed) + " bytes from " + std::to_string(packed.size()), a_offset);
			}
			std::vector<std::uint8_t> result(claimed);
			std::uint8_t empty{};   // zlib wants a destination even for nothing
			auto size = static_cast<uLongf>(claimed);
			auto used = static_cast<uLong>(packed.size());
			const auto status = uncompress2(claimed == 0 ? &empty : result.data(), &size, packed.data(), &used);
			if (status != Z_OK || size != claimed) {
				throw FormatError("compressed record doesn't decompress to its stated size", a_offset);
			}
			if (used != packed.size()) {
				throw FormatError("bytes after a record's compressed data", a_offset + sizeof(std::uint32_t) + used);
			}
			return result;
		}
	}

	FormatError::FormatError(const std::string& a_what, std::uint64_t a_offset) :
		std::runtime_error(a_what + " (at " + std::to_string(a_offset) + ")"), _offset(a_offset) {}

	const Subrecord* RecordContents::Find(FourCC a_signature) const noexcept
	{
		const auto found = std::ranges::find(_subrecords, a_signature, &Subrecord::signature);
		return found == _subrecords.end() ? nullptr : &*found;
	}

	PluginTree::PluginTree(std::span<const std::uint8_t> a_bytes) : _bytes(a_bytes)
	{
		struct Open
		{
			std::uint32_t node;
			std::uint64_t end;
			std::int32_t type;
		};
		std::vector<Open> open;

		std::uint64_t at = 0;
		const auto close = [&] {
			while (!open.empty() && open.back().end == at) {
				_nodes[open.back().node].end = static_cast<std::uint32_t>(_nodes.size());
				open.pop_back();
			}
		};

		while (at < _bytes.size()) {
			const auto limit = open.empty() ? _bytes.size() : open.back().end;
			if (limit - at < kHeaderSize) throw FormatError("no room for a record or group header", at);
			const auto signature = Load<FourCC>(_bytes, at);
			const auto size = Load<std::uint32_t>(_bytes, at + 4);

			if (_nodes.empty() && signature != kFileHeader) throw FormatError("not a plugin: no TES4 record at the start", at);
			if (_nodes.size() >= std::numeric_limits<std::uint32_t>::max()) throw FormatError("too many records", at);

			if (signature == kGroup) {
				// A group's size counts its own header; a record's doesn't.
				if (size < kHeaderSize || size > limit - at) throw FormatError("group's size is out of bounds", at);
				const auto type = Load<std::int32_t>(_bytes, at + 12);
				const auto parent = open.empty() ? -1 : open.back().type;
				if (open.size() >= kMaxDepth || !MayHold(parent, static_cast<GroupType>(type))) {
					throw FormatError("group of type " + std::to_string(type) + " inside " + (parent < 0 ? std::string("the file") : "type " + std::to_string(parent)), at);
				}
				const auto index = static_cast<std::uint32_t>(_nodes.size());
				_nodes.push_back(Node{ .offset = at, .size = size - kHeaderSize, .isGroup = true });
				open.push_back(Open{ index, at + size, type });
				at += kHeaderSize;
			} else {
				if (size > limit - at - kHeaderSize) throw FormatError("record's size is out of bounds: " + FourCCString(signature), at);
				if (!_nodes.empty() && open.empty()) throw FormatError("record outside every group: " + FourCCString(signature), at);
				if (!_nodes.empty() && signature == kFileHeader) throw FormatError("a second TES4 record", at);
				_nodes.push_back(Node{ .offset = at, .size = size, .end = static_cast<std::uint32_t>(_nodes.size() + 1) });
				at += kHeaderSize + size;
			}
			close();
		}
		if (_nodes.empty()) throw FormatError("the file is empty", 0);
	}

	RecordHeader PluginTree::Record(const Node& a_record) const
	{
		const auto at = static_cast<std::size_t>(a_record.offset);
		return RecordHeader{
			.signature = Load<FourCC>(_bytes, at),
			.flags = Load<std::uint32_t>(_bytes, at + 8),
			.formID = Load<std::uint32_t>(_bytes, at + 12),
			.revision = Load<std::uint32_t>(_bytes, at + 16),
			.formVersion = Load<std::uint16_t>(_bytes, at + 20),
			.revision2 = Load<std::uint16_t>(_bytes, at + 22),
		};
	}

	GroupHeader PluginTree::Group(const Node& a_group) const
	{
		const auto at = static_cast<std::size_t>(a_group.offset);
		return GroupHeader{
			.label = Load<std::uint32_t>(_bytes, at + 8),
			.type = static_cast<GroupType>(Load<std::int32_t>(_bytes, at + 12)),
			.stamp = Load<std::uint32_t>(_bytes, at + 16),
			.stamp2 = Load<std::uint32_t>(_bytes, at + 20),
		};
	}

	std::span<const std::uint8_t> PluginTree::Stored(const Node& a_node) const
	{
		return _bytes.subspan(static_cast<std::size_t>(a_node.offset) + kHeaderSize, a_node.size);
	}

	RecordContents PluginTree::Open(const Node& a_record) const
	{
		RecordContents result;
		auto data = Stored(a_record);
		const bool compressed = (Record(a_record).flags & flag::Compressed) != 0;
		// Offsets are the file's, or the decoded payload's when there is one.
		const auto base = compressed ? 0 : a_record.offset + kHeaderSize;
		const std::string where = compressed ? ", in decompressed contents of the record at " + std::to_string(a_record.offset) : "";
		if (compressed) {
			result._decoded = Inflate(data, a_record.offset + kHeaderSize);
			data = result._decoded;
		}

		std::size_t at = 0;
		while (at < data.size()) {
			const auto header = [&](const char* a_what) {
				if (data.size() - at < kSubrecordHeaderSize) throw FormatError(a_what + where, base + at);
				return std::pair{ Load<FourCC>(data, at), Load<std::uint16_t>(data, at + 4) };
			};
			auto [signature, shortSize] = header("no room for a subrecord header");
			std::uint32_t size = shortSize;
			bool longSize = false;
			if (signature == kLongSize) {
				if (shortSize != sizeof(std::uint32_t) || data.size() - at - kSubrecordHeaderSize < sizeof(std::uint32_t)) {
					throw FormatError("XXXX isn't a 4-byte length" + where, base + at);
				}
				size = Load<std::uint32_t>(data, at + kSubrecordHeaderSize);
				at += kSubrecordHeaderSize + sizeof(std::uint32_t);
				std::tie(signature, shortSize) = header("XXXX with no subrecord after it");
				if (signature == kLongSize) throw FormatError("XXXX after XXXX" + where, base + at);
				longSize = true;
			}
			at += kSubrecordHeaderSize;
			if (size > data.size() - at) throw FormatError("subrecord runs past its record: " + FourCCString(signature) + where, base + at - kSubrecordHeaderSize);
			result._subrecords.push_back(Subrecord{ signature, data.subspan(at, size), longSize, longSize ? shortSize : std::uint16_t{ 0 } });
			at += size;
		}
		return result;
	}

	void PluginBuilder::Header(const RecordHeader& a_header, std::uint32_t a_size)
	{
		if (_record != kNone) throw std::logic_error("a record can't hold a record");
		if (_count == 0 ? a_header.signature != kFileHeader : _groups.empty()) throw std::logic_error("only TES4, first, stands outside the groups");
		++_count;
		Append(_bytes, a_header.signature);
		Append(_bytes, a_size);
		Append(_bytes, a_header.flags);
		Append(_bytes, a_header.formID);
		Append(_bytes, a_header.revision);
		Append(_bytes, a_header.formVersion);
		Append(_bytes, a_header.revision2);
	}

	void PluginBuilder::PatchSize(std::size_t a_header, std::uint32_t a_size)
	{
		std::memcpy(_bytes.data() + a_header + 4, &a_size, sizeof(a_size));
	}

	void PluginBuilder::BeginRecord(const RecordHeader& a_header)
	{
		if ((a_header.flags & flag::Compressed) != 0) throw std::logic_error("subrecords are written uncompressed: clear the flag, or use AddStored");
		const auto at = _bytes.size();
		Header(a_header, 0);
		_record = at;
	}

	void PluginBuilder::Add(FourCC a_signature, std::span<const std::uint8_t> a_data)
	{
		Add(Subrecord{ a_signature, a_data, a_data.size() > std::numeric_limits<std::uint16_t>::max(), 0 });
	}

	void PluginBuilder::Add(const Subrecord& a_subrecord)
	{
		if (_record == kNone) throw std::logic_error("a subrecord needs a record");
		const auto size = a_subrecord.data.size();
		if (size > std::numeric_limits<std::uint32_t>::max()) throw std::length_error("subrecord over 4 GB");
		const bool longSize = a_subrecord.longSize || size > std::numeric_limits<std::uint16_t>::max();
		if (longSize) {
			Append(_bytes, kLongSize);
			Append(_bytes, static_cast<std::uint16_t>(sizeof(std::uint32_t)));
			Append(_bytes, static_cast<std::uint32_t>(size));
		}
		Append(_bytes, a_subrecord.signature);
		Append(_bytes, longSize ? a_subrecord.shortSize : static_cast<std::uint16_t>(size));
		Append(_bytes, a_subrecord.data);
	}

	void PluginBuilder::EndRecord()
	{
		if (_record == kNone) throw std::logic_error("no record to end");
		const auto size = _bytes.size() - _record - kHeaderSize;
		if (size > std::numeric_limits<std::uint32_t>::max()) throw std::length_error("record over 4 GB");
		PatchSize(_record, static_cast<std::uint32_t>(size));
		_record = kNone;
	}

	void PluginBuilder::AddStored(const RecordHeader& a_header, std::span<const std::uint8_t> a_stored)
	{
		if (a_stored.size() > std::numeric_limits<std::uint32_t>::max()) throw std::length_error("record over 4 GB");
		Header(a_header, static_cast<std::uint32_t>(a_stored.size()));
		Append(_bytes, a_stored);
	}

	void PluginBuilder::BeginGroup(const GroupHeader& a_header)
	{
		if (_record != kNone) throw std::logic_error("a record can't hold a group");
		if (_count == 0) throw std::logic_error("TES4 comes before every group");
		++_count;
		_groups.push_back(_bytes.size());
		Append(_bytes, kGroup);
		Append(_bytes, std::uint32_t{ 0 });
		Append(_bytes, a_header.label);
		Append(_bytes, std::to_underlying(a_header.type));
		Append(_bytes, a_header.stamp);
		Append(_bytes, a_header.stamp2);
	}

	void PluginBuilder::EndGroup()
	{
		if (_record != kNone || _groups.empty()) throw std::logic_error("no group to end");
		const auto size = _bytes.size() - _groups.back();
		if (size > std::numeric_limits<std::uint32_t>::max()) throw std::length_error("group over 4 GB");
		PatchSize(_groups.back(), static_cast<std::uint32_t>(size));
		_groups.pop_back();
	}

	std::vector<std::uint8_t> PluginBuilder::Take()
	{
		if (_record != kNone || !_groups.empty()) throw std::logic_error("a record or group is still open");
		_count = 0;
		return std::exchange(_bytes, {});
	}

	std::vector<std::uint8_t> Rebuild(const PluginTree& a_file)
	{
		PluginBuilder builder;
		std::vector<std::uint32_t> ends;
		const auto nodes = a_file.Nodes();
		const auto close = [&](std::size_t a_index) {
			while (!ends.empty() && ends.back() == a_index) {
				builder.EndGroup();
				ends.pop_back();
			}
		};
		for (std::size_t i = 0; i < nodes.size(); ++i) {
			close(i);
			const auto& node = nodes[i];
			if (node.isGroup) {
				builder.BeginGroup(a_file.Group(node));
				ends.push_back(node.end);
				continue;
			}
			const auto header = a_file.Record(node);
			const auto contents = a_file.Open(node);   // checks a compressed record's contents too
			if ((header.flags & flag::Compressed) != 0) {
				builder.AddStored(header, a_file.Stored(node));
				continue;
			}
			builder.BeginRecord(header);
			for (const auto& subrecord : contents.Subrecords()) builder.Add(subrecord);
			builder.EndRecord();
		}
		close(nodes.size());
		return builder.Take();
	}
}
