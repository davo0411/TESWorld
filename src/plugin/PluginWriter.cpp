#include "tesworld/PluginWriter.h"
#include "tesworld/Platform.h"

#include <algorithm>
#include <cstring>
#include <set>
#include <tuple>
#include <utility>

namespace tesworld::plugin
{
	namespace
	{
		constexpr auto CELL = MakeFourCC('C', 'E', 'L', 'L');
		constexpr auto WRLD = MakeFourCC('W', 'R', 'L', 'D');
		constexpr auto XCLC = MakeFourCC('X', 'C', 'L', 'C');
		constexpr auto HEDR = MakeFourCC('H', 'E', 'D', 'R');
		constexpr auto CNAM = MakeFourCC('C', 'N', 'A', 'M');
		constexpr auto SNAM = MakeFourCC('S', 'N', 'A', 'M');
		constexpr auto MAST = MakeFourCC('M', 'A', 'S', 'T');
		constexpr auto DATA = MakeFourCC('D', 'A', 'T', 'A');

		constexpr std::uint32_t kOwnSlot = 0xFF000000u;
		// A FormID's first byte counts the masters and then the plugin itself; 0xFE and 0xFF mean other things in a game.
		constexpr std::size_t kMostMasters = 0xFD;
		constexpr std::uint32_t kFirstOwn = 0x800;
		constexpr std::uint32_t kLastLight = 0xFFF;

		[[nodiscard]] std::uint32_t Load32(std::span<const std::uint8_t> a_bytes, std::size_t a_offset)
		{
			std::uint32_t value;
			std::memcpy(&value, a_bytes.data() + a_offset, sizeof(value));
			return value;
		}

		// Rounding down, also below zero.
		[[nodiscard]] std::int32_t FloorDiv(std::int32_t a_value, std::int32_t a_by)
		{
			return a_value / a_by - (a_value % a_by < 0 ? 1 : 0);
		}

		// An exterior block's label: Y in the low half, X in the high half.
		[[nodiscard]] std::uint32_t BlockLabel(const CellGrid& a_grid, std::int32_t a_cells)
		{
			const auto x = static_cast<std::uint16_t>(FloorDiv(a_grid.x, a_cells));
			const auto y = static_cast<std::uint16_t>(FloorDiv(a_grid.y, a_cells));
			return static_cast<std::uint32_t>(x) << 16 | y;
		}

		[[nodiscard]] std::vector<std::uint8_t> ZString(const std::string& a_text)
		{
			std::vector<std::uint8_t> bytes(a_text.begin(), a_text.end());
			bytes.push_back(0);
			return bytes;
		}

		// The top-level groups in the order the Creation Kit writes them, of the described types.
		[[nodiscard]] std::size_t GroupRank(FourCC a_signature)
		{
			const auto descriptions = Descriptions();
			return static_cast<std::size_t>(std::ranges::find(descriptions, a_signature, &RecordDescription::signature) - descriptions.begin());
		}
	}

	OutputPlugin::OutputPlugin(const LoadOrder& a_order, OutputOptions a_options) :
		_order(a_order), _options(std::move(a_options)) {}

	void OutputPlugin::Take(const RecordCopy& a_record)
	{
		const FormID id{ a_record.header.formID };
		const auto name = FourCCString(a_record.header.signature) + " " + id.ToString();
		if (!Describe(a_record.header.signature) || a_record.header.signature == kFileHeader) throw RecordError("can't write " + name + ": no description of its type");
		if ((a_record.header.flags & flag::Compressed) != 0) throw RecordError(name + " has the compressed flag, but its subrecords are separate");
		if ((id.value & kOwnSlot) == kOwnSlot) {
			const auto object = id.value & ~kOwnSlot;
			if (object < kFirstOwn || (_options.light && object > kLastLight)) throw RecordError(name + " is outside the IDs the plugin may have of its own");
		} else if (!_order.PluginOf(id)) {
			throw RecordError(name + " belongs to no loaded plugin");
		}
		if (!_ids.emplace(id.value, a_record.header.signature).second) throw RecordError(name + " is already in the plugin");
	}

	void OutputPlugin::Add(RecordCopy a_record)
	{
		if (a_record.header.signature == CELL) throw RecordError("a cell needs its worldspace: AddCell");
		Take(a_record);
		const auto id = a_record.header.formID;
		_records[a_record.header.signature].emplace(id, std::move(a_record));
	}

	void OutputPlugin::AddCell(RecordCopy a_cell, FormID a_world)
	{
		if (a_cell.header.signature != CELL) throw RecordError("not a cell: " + FourCCString(a_cell.header.signature));
		std::optional<CellGrid> grid;
		if ((a_cell.header.flags & flag::Persistent) == 0) {
			const auto* data = a_cell.Find(XCLC);
			if (!data) throw RecordError("cell " + FormID{ a_cell.header.formID }.ToString() + " has no place in its worldspace (XCLC)");
			grid = Decode<CellGrid>(*data);
		}
		Take(a_cell);
		const auto id = a_cell.header.formID;
		_cells[a_world.value].emplace(id, Cell{ std::move(a_cell), grid });
	}

	std::vector<std::uint8_t> OutputPlugin::Build() const
	{
		for (const auto& [world, cells] : _cells) {
			const auto found = _ids.find(world);
			if (found == _ids.end() || found->second != WRLD) throw RecordError("cells of worldspace " + FormID{ world }.ToString() + ", which isn't in the plugin");
		}

		const auto visit = [&](const RecordCopy& a_record, const auto& a_field) {
			const auto& description = *Describe(a_record.header.signature);
			for (std::size_t i = 0; i < a_record.fields.size(); ++i) a_field(description, a_record.fields[i]);
		};
		const auto everyRecord = [&](const auto& a_call) {
			for (const auto& [type, records] : _records) {
				for (const auto& [id, record] : records) a_call(record);
			}
			for (const auto& [world, cells] : _cells) {
				for (const auto& [id, cell] : cells) a_call(cell.record);
			}
		};
		const auto typeOf = [&](std::uint32_t a_id) {
			const auto own = _ids.find(a_id);
			return own != _ids.end() ? std::optional(own->second) : _order.TypeOf(FormID{ a_id });
		};

		// Masters: the plugin of every record and of every record a link names, in load order.
		std::set<std::uint32_t> masters;
		std::uint32_t nextOwn = kFirstOwn;
		const auto need = [&](std::uint32_t a_id, const RecordCopy& a_record) {
			const FormID id{ a_id };
			if (id.IsEmpty()) return;
			if ((a_id & kOwnSlot) == kOwnSlot) {
				if (!_ids.contains(a_id)) throw RecordError(FormID{ a_record.header.formID }.ToString() + " names a record of the plugin's own that it doesn't have: " + id.ToString());
				return;
			}
			const auto plugin = _order.PluginOf(id);
			if (!plugin) throw RecordError(FormID{ a_record.header.formID }.ToString() + " names " + id.ToString() + ", which belongs to no loaded plugin");
			masters.insert(*plugin);
		};
		everyRecord([&](const RecordCopy& a_record) {
			need(a_record.header.formID, a_record);
			if ((a_record.header.formID & kOwnSlot) == kOwnSlot) nextOwn = std::max(nextOwn, (a_record.header.formID & ~kOwnSlot) + 1);
			visit(a_record, [&](const RecordDescription& a_description, const RecordCopy::Field& a_field) {
				Walk(a_description, a_field.signature, a_field.data, { .link = [&](std::size_t a_offset) {
					const auto id = Load32(a_field.data, a_offset);
					need(id, a_record);
					return id;
				}, .typeOf = typeOf });
			});
		});
		if (masters.size() > kMostMasters) throw RecordError("the plugin would need " + std::to_string(masters.size()) + " masters; a plugin can have " + std::to_string(kMostMasters));
		std::map<std::uint32_t, std::uint32_t> indexes;
		for (const auto master : masters) indexes.emplace(master, static_cast<std::uint32_t>(indexes.size()));

		const auto toFile = [&](std::uint32_t a_id) {
			const FormID id{ a_id };
			if (id.IsEmpty()) return a_id;
			if ((a_id & kOwnSlot) == kOwnSlot) return static_cast<std::uint32_t>(indexes.size()) << 24 | (a_id & ~kOwnSlot);
			const auto plugin = *_order.PluginOf(id);
			const auto index = indexes.at(plugin);
			// The game's own forms are written as they are, which the reader takes for the first master's.
			if (id.IsHardcoded() && index != 0) throw RecordError("the game's own forms need its first plugin as the first master");
			return index << 24 | (a_id & _order.Entries()[plugin].fileID.ObjectMask());
		};

		PluginBuilder builder;
		const auto write = [&](const RecordCopy& a_record) {
			auto header = a_record.header;
			header.formID = toFile(header.formID);
			builder.BeginRecord(header);
			std::vector<std::uint8_t> data;
			visit(a_record, [&](const RecordDescription& a_description, const RecordCopy::Field& a_field) {
				data = a_field.data;
				Walk(a_description, a_field.signature, a_field.data, { .link = [&](std::size_t a_offset) {
					const auto id = Load32(a_field.data, a_offset);
					const auto raw = toFile(id);
					std::memcpy(data.data() + a_offset, &raw, sizeof(raw));
					return id;
				}, .typeOf = typeOf });
				builder.Add(a_field.signature, data);
			});
			builder.EndRecord();
		};

		builder.BeginRecord({ .signature = kFileHeader, .flags = _options.light ? flag::Light : 0u });
		const auto stats = builder.Bytes().size() + kSubrecordHeaderSize;
		builder.Add(HEDR, Encode(FileStats{ .nextObjectID = nextOwn }));
		builder.Add(CNAM, ZString(_options.author));
		if (!_options.description.empty()) builder.Add(SNAM, ZString(_options.description));
		for (const auto master : masters) {
			builder.Add(MAST, ZString(_order.FileName(master)));
			builder.Add(DATA, std::vector<std::uint8_t>(8));
		}
		builder.EndRecord();

		std::vector<FourCC> types;
		for (const auto& [type, records] : _records) types.push_back(type);
		std::ranges::sort(types, {}, GroupRank);
		for (const auto type : types) {
			builder.BeginGroup({ .label = type });
			for (const auto& [id, record] : _records.at(type)) {
				write(record);
				const auto cells = type == WRLD ? _cells.find(id) : _cells.end();
				if (cells == _cells.end()) continue;

				builder.BeginGroup({ .label = toFile(id), .type = GroupType::WorldChildren });
				// By block, sub-block and FormID.
				std::map<std::tuple<std::uint32_t, std::uint32_t, std::uint32_t>, const Cell*> placed;
				for (const auto& [cellId, cell] : cells->second) {
					if (!cell.grid) write(cell.record);
					else placed.emplace(std::tuple(BlockLabel(*cell.grid, 32), BlockLabel(*cell.grid, 8), cellId), &cell);
				}
				std::optional<std::uint32_t> block;
				std::optional<std::uint32_t> subBlock;
				for (const auto& [key, cell] : placed) {
					const auto [inBlock, inSubBlock, cellId] = key;
					if (subBlock && (*block != inBlock || *subBlock != inSubBlock)) {
						builder.EndGroup();
						subBlock.reset();
					}
					if (block && *block != inBlock) {
						builder.EndGroup();
						block.reset();
					}
					if (!block) builder.BeginGroup({ .label = *(block = inBlock), .type = GroupType::ExteriorBlock });
					if (!subBlock) builder.BeginGroup({ .label = *(subBlock = inSubBlock), .type = GroupType::ExteriorSubBlock });
					write(cell->record);
				}
				if (subBlock) builder.EndGroup();
				if (block) builder.EndGroup();
				builder.EndGroup();
			}
			builder.EndGroup();
		}

		const auto count = builder.Count();
		auto bytes = builder.Take();
		const auto header = Encode(FileStats{ .records = count, .nextObjectID = nextOwn });   // the count is known only now
		std::ranges::copy(header, bytes.begin() + static_cast<std::ptrdiff_t>(stats));
		return bytes;
	}

	std::vector<std::string> CheckPlugin(std::span<const std::uint8_t> a_bytes)
	{
		std::vector<std::string> problems;
		std::optional<PluginTree> tree;
		try {
			tree.emplace(a_bytes);
		} catch (const FormatError& error) {
			return { error.what() };
		}
		const auto nodes = tree->Nodes();
		const auto hex = [](std::uint32_t a_id) { return FormID{ a_id }.ToString(); };

		std::uint32_t masters = 0;
		FileStats stats;
		const auto fileFlags = tree->Record(nodes[0]).flags;
		const bool light = (fileFlags & flag::Light) != 0;
		try {
			const auto header = tree->Open(nodes[0]);
			const auto* hedr = header.Find(HEDR);
			if (!hedr) return { "no HEDR" };
			stats = Decode<FileStats>(hedr->data);
			masters = static_cast<std::uint32_t>(std::ranges::count(header.Subrecords(), MAST, &Subrecord::signature));
		} catch (const std::runtime_error& error) {
			return { error.what() };
		}
		if (stats.records != nodes.size() - 1) problems.push_back("HEDR counts " + std::to_string(stats.records) + " records and groups; there are " + std::to_string(nodes.size() - 1));

		std::set<std::uint32_t> ids;
		std::vector<std::uint32_t> open;   // the groups about the record
		std::vector<std::uint32_t> links;
		std::optional<std::uint32_t> before;   // the record just before a group of children
		for (std::uint32_t i = 1; i < nodes.size(); ++i) {
			while (!open.empty() && nodes[open.back()].end == i) open.pop_back();
			if (nodes[i].isGroup) {
				const auto group = tree->Group(nodes[i]);
				if (group.type == GroupType::WorldChildren || group.type == GroupType::CellChildren || group.type == GroupType::TopicChildren) {
					if (before != group.label) problems.push_back("children of " + hex(group.label) + " don't follow it");
				}
				open.push_back(i);
				before.reset();
				continue;
			}
			const auto header = tree->Record(nodes[i]);
			before = header.formID;
			const auto name = FourCCString(header.signature) + " " + hex(header.formID);
			if (!ids.insert(header.formID).second) problems.push_back(name + " is there twice");
			const auto index = header.formID >> 24;
			if (index > masters) problems.push_back(name + " has no such master");
			if (index == masters) {
				const auto object = header.formID & 0xFFFFFFu;
				if (object < kFirstOwn) problems.push_back(name + " uses an ID the game keeps");
				if (light && object > kLastLight) problems.push_back(name + " is outside a light plugin's range");
				if (object >= stats.nextObjectID) problems.push_back(name + " isn't below the next ID in HEDR");
			}
			const auto top = tree->Group(nodes[open.front()]);
			const auto in = tree->Group(nodes[open.back()]);
			if (in.type == GroupType::Top && top.label != header.signature) problems.push_back(name + " is in the group of " + FourCCString(top.label));

			const auto* description = Describe(header.signature);
			if (!description) continue;
			try {
				const auto contents = tree->Open(nodes[i]);
				for (const auto& subrecord : contents.Subrecords()) {
					Walk(*description, subrecord.signature, subrecord.data, { .link = [&](std::size_t a_offset) {
						const auto id = Load32(subrecord.data, a_offset);
						if (!FormID{ id }.IsEmpty()) {
							if (id >> 24 > masters) problems.push_back(name + " names " + hex(id) + ", of no master");
							else if (id >> 24 == masters && masters != 0) links.push_back(id);
						}
						return id;
					}, .typeOf = [&](std::uint32_t) -> std::optional<FourCC> {
						return MakeFourCC('F', 'A', 'C', 'T');   // what a master's record is can't be told from here
					} });
				}
				if (header.signature == CELL && in.type == GroupType::ExteriorSubBlock) {
					const auto* grid = contents.Find(XCLC);
					if (!grid) {
						problems.push_back(name + " is in a block without a place (XCLC)");
					} else {
						const auto at = Decode<CellGrid>(grid->data);
						if (in.label != BlockLabel(at, 8) || tree->Group(nodes[open[open.size() - 2]]).label != BlockLabel(at, 32)) problems.push_back(name + " is in the wrong block");
					}
				}
			} catch (const std::runtime_error& error) {
				problems.push_back(name + ": " + error.what());
			}
		}
		for (const auto link : links) {
			if (!ids.contains(link)) problems.push_back("a link names " + hex(link) + ", which the plugin doesn't have");
		}
		return problems;
	}

	void WritePlugin(const std::filesystem::path& a_path, std::span<const std::uint8_t> a_bytes)
	{
		if (const auto problems = CheckPlugin(a_bytes); !problems.empty()) {
			throw std::runtime_error("the plugin isn't sound, so not written: " + problems.front() + (problems.size() > 1 ? " (and " + std::to_string(problems.size() - 1) + " more)" : ""));
		}
		auto temporary = a_path;
		temporary += ".tmp";
		try {
			platform::WriteFileBytes(temporary, a_bytes);
			if (!std::ranges::equal(platform::ReadFileBytes(temporary), a_bytes)) throw std::runtime_error("the plugin read back differs from what was written");
			std::filesystem::rename(temporary, a_path);
		} catch (const std::exception&) {
			std::error_code ignored;
			std::filesystem::remove(temporary, ignored);
			throw;
		}
	}
}
