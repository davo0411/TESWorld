#include "tesworld/PluginWriter.h"
#include "tesworld/Platform.h"

#include <algorithm>
#include <array>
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
		constexpr auto ONAM = MakeFourCC('O', 'N', 'A', 'M');

		constexpr std::uint32_t kSlotMask = 0xFF000000u;
		constexpr std::uint32_t kOwnSlot = OwnFormID(0).value;
		constexpr std::uint32_t kMasterSlot = MasterFormID(0).value;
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

		constexpr auto LAND = MakeFourCC('L', 'A', 'N', 'D');

		// What a cell holds, among its persistent or its temporary children.
		[[nodiscard]] bool IsPlaced(FourCC a_signature)
		{
			constexpr std::array types{ MakeFourCC('R', 'E', 'F', 'R'), MakeFourCC('A', 'C', 'H', 'R'), MakeFourCC('P', 'H', 'Z', 'D'), MakeFourCC('P', 'G', 'R', 'E'),
				MakeFourCC('P', 'M', 'I', 'S'), MakeFourCC('P', 'A', 'R', 'W'), MakeFourCC('P', 'B', 'A', 'R'), MakeFourCC('P', 'B', 'E', 'A'), MakeFourCC('P', 'C', 'O', 'N'),
				MakeFourCC('P', 'F', 'L', 'A'), LAND };
			return std::ranges::find(types, a_signature) != types.end();
		}

		// An interior's block and sub-block: the last decimal digit of its object ID, and the one before. So it is for
		// all 3,078 interiors of a real load order.
		[[nodiscard]] std::pair<std::uint32_t, std::uint32_t> InteriorBlock(std::uint32_t a_id)
		{
			const auto object = a_id & 0xFFFFFFu;
			return { object % 10, object / 10 % 10 };
		}

		// The top-level groups in the order the Creation Kit writes them, of the described types.
		[[nodiscard]] std::size_t GroupRank(FourCC a_signature)
		{
			const auto descriptions = Descriptions();
			return static_cast<std::size_t>(std::ranges::find(descriptions, a_signature, &RecordDescription::signature) - descriptions.begin());
		}
	}

	OutputPlugin::OutputPlugin(const LoadOrder& a_order, OutputOptions a_options) :
		_order(a_order), _options(std::move(a_options))
	{
		if (!_options.master && !_options.generatedMaster) return;
		if (_options.master && _options.generatedMaster) throw RecordError("a generated master can't have another");
		if (_options.generatedMaster && (!_options.generatedMaster->_options.master || &_options.generatedMaster->_order != &a_order)) {
			throw RecordError("the generated master must be one, over the same load order");
		}
		if (_options.generatedMaster && _options.generatedMasterName.empty()) throw RecordError("the generated master needs its file name");
		if (a_order.PluginOf(MasterFormID(0x800))) throw RecordError("the load order has no place left for a generated master");
	}

	std::uint32_t OutputPlugin::OwnSlot() const noexcept { return _options.master ? kMasterSlot : kOwnSlot; }

	void OutputPlugin::Take(const RecordCopy& a_record, std::uint32_t a_parent)
	{
		const FormID id{ a_record.header.formID };
		const auto name = FourCCString(a_record.header.signature) + " " + id.ToString();
		if (!Describe(a_record.header.signature) || a_record.header.signature == kFileHeader) throw RecordError("can't write " + name + ": no description of its type");
		if ((a_record.header.flags & flag::Compressed) != 0) throw RecordError(name + " has the compressed flag, but its subrecords are separate");
		if ((id.value & kSlotMask) == OwnSlot()) {
			const auto object = id.value & ~kSlotMask;
			if (object < kFirstOwn || (_options.light && object > kLastLight)) throw RecordError(name + " is outside the IDs the plugin may have of its own");
		} else if ((id.value & kSlotMask) == kMasterSlot && _options.generatedMaster) {
			if (!_options.generatedMaster->Contains(id)) throw RecordError(name + " isn't in the generated master");
		} else if (!_order.PluginOf(id)) {
			throw RecordError(name + " belongs to no loaded plugin");
		}
		if (!_ids.emplace(id.value, Held{ a_record.header.signature, a_parent }).second) throw RecordError(name + " is already in the plugin");
	}

	void OutputPlugin::Add(RecordCopy a_record)
	{
		if (a_record.header.signature == CELL) throw RecordError("a cell needs its worldspace: AddCell");
		if (IsPlaced(a_record.header.signature)) throw RecordError("a placed reference needs its cell: AddPlaced");
		Take(a_record, 0);
		const auto id = a_record.header.formID;
		_records[a_record.header.signature].emplace(id, std::move(a_record));
	}

	void OutputPlugin::AddCell(RecordCopy a_cell, FormID a_world, bool a_persistentCell)
	{
		if (a_cell.header.signature != CELL) throw RecordError("not a cell: " + FourCCString(a_cell.header.signature));
		if (a_world.IsEmpty()) throw RecordError("an exterior cell needs a worldspace");
		std::optional<CellGrid> grid;
		if (!a_persistentCell && (a_cell.header.flags & flag::Persistent) == 0) {
			const auto* data = a_cell.Find(XCLC);
			if (!data) throw RecordError("cell " + FormID{ a_cell.header.formID }.ToString() + " has no place in its worldspace (XCLC)");
			grid = Decode<CellGrid>(*data);
		}
		Take(a_cell, a_world.value);
		const auto id = a_cell.header.formID;
		_cells[a_world.value].emplace(id, Cell{ std::move(a_cell), grid });
	}

	void OutputPlugin::AddInteriorCell(RecordCopy a_cell)
	{
		if (a_cell.header.signature != CELL) throw RecordError("not a cell: " + FourCCString(a_cell.header.signature));
		if (a_cell.Find(XCLC)) throw RecordError("cell " + FormID{ a_cell.header.formID }.ToString() + " has a place in a worldspace (XCLC), so isn't an interior");
		Take(a_cell, 0);
		const auto id = a_cell.header.formID;
		_cells[0].emplace(id, Cell{ std::move(a_cell), std::nullopt });
	}

	void OutputPlugin::AddPlaced(RecordCopy a_reference, FormID a_cell, bool a_persistentGroup)
	{
		if (!IsPlaced(a_reference.header.signature)) throw RecordError("not a placed reference: " + FourCCString(a_reference.header.signature));
		if (a_cell.IsEmpty()) throw RecordError("a placed reference needs a cell");
		const bool persistent = a_persistentGroup || (a_reference.header.flags & flag::Persistent) != 0;
		if (persistent && a_reference.header.signature == LAND) throw RecordError("a cell's terrain is never persistent");
		Take(a_reference, a_cell.value);
		auto& children = _placed[a_cell.value];
		const auto id = a_reference.header.formID;
		(persistent ? children.persistent : children.temporary).emplace(id, std::move(a_reference));
	}

	void OutputPlugin::RequireMaster(std::uint32_t a_plugin)
	{
		if (a_plugin >= _order.Entries().size()) throw RecordError("no plugin " + std::to_string(a_plugin) + " in the load order");
		_requiredMasters.insert(a_plugin);
	}

	void OutputPlugin::RequireGeneratedMaster()
	{
		if (!_options.generatedMaster) throw RecordError("there's no generated master");
		_generatedMasterRequired = true;
	}

	void OutputPlugin::RaiseNextObjectID(std::uint32_t a_objectID)
	{
		if (a_objectID > (_options.light ? kLastLight + 1 : ~kSlotMask)) throw RecordError("the next object ID is outside the plugin's range");
		_nextObjectID = std::max(_nextObjectID, a_objectID);
	}

	const RecordCopy* OutputPlugin::Find(FormID a_id) const noexcept
	{
		const auto held = _ids.find(a_id.value);
		if (held == _ids.end()) return nullptr;
		const auto [signature, parent] = held->second;
		if (signature == CELL) return &_cells.find(parent)->second.find(a_id.value)->second.record;
		if (!IsPlaced(signature)) return &_records.find(signature)->second.find(a_id.value)->second;
		const auto& children = _placed.find(parent)->second;
		const auto found = children.persistent.find(a_id.value);
		return found != children.persistent.end() ? &found->second : &children.temporary.find(a_id.value)->second;
	}

	std::vector<std::uint8_t> OutputPlugin::Build() const
	{
		const auto holds = [&](std::uint32_t a_id, FourCC a_signature) {
			const auto found = _ids.find(a_id);
			return found != _ids.end() && found->second.signature == a_signature;
		};
		for (const auto& [world, cells] : _cells) {
			if (world != 0 && !holds(world, WRLD)) throw RecordError("cells of worldspace " + FormID{ world }.ToString() + ", which isn't in the plugin");
		}
		for (const auto& [cell, children] : _placed) {
			if (!holds(cell, CELL)) throw RecordError("references of cell " + FormID{ cell }.ToString() + ", which isn't in the plugin");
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
			for (const auto& [cell, children] : _placed) {
				for (const auto& [id, record] : children.persistent) a_call(record);
				for (const auto& [id, record] : children.temporary) a_call(record);
			}
		};
		const auto typeOf = [&](std::uint32_t a_id) {
			if (const auto own = _ids.find(a_id); own != _ids.end()) return std::optional(own->second.signature);
			if (_options.generatedMaster) {
				const auto& ids = _options.generatedMaster->_ids;
				if (const auto below = ids.find(a_id); below != ids.end()) return std::optional(below->second.signature);
			}
			return _order.TypeOf(FormID{ a_id });
		};

		// Masters: the plugin of every record and of every record a link names, in load order, and those asked for.
		auto masters = _requiredMasters;
		bool overGenerated = _generatedMasterRequired;
		auto nextOwn = _nextObjectID;
		const auto need = [&](std::uint32_t a_id, const RecordCopy& a_record) {
			const FormID id{ a_id };
			if (id.IsEmpty()) return;
			const auto names = [&] { return FormID{ a_record.header.formID }.ToString() + " names "; };
			if ((a_id & kSlotMask) == OwnSlot()) {
				if (!_ids.contains(a_id)) throw RecordError(names() + "a record of the plugin's own that it doesn't have: " + id.ToString());
				return;
			}
			if ((a_id & kSlotMask) == kMasterSlot && _options.generatedMaster) {
				if (!_options.generatedMaster->Contains(id)) throw RecordError(names() + "a record the generated master doesn't have: " + id.ToString());
				overGenerated = true;
				return;
			}
			const auto plugin = _order.PluginOf(id);
			if (!plugin) throw RecordError(names() + id.ToString() + ", which belongs to no loaded plugin");
			masters.insert(*plugin);
		};
		everyRecord([&](const RecordCopy& a_record) {
			need(a_record.header.formID, a_record);
			if ((a_record.header.formID & kSlotMask) == OwnSlot()) nextOwn = std::max(nextOwn, (a_record.header.formID & ~kSlotMask) + 1);
			visit(a_record, [&](const RecordDescription& a_description, const RecordCopy::Field& a_field) {
				Walk(a_description, a_field.signature, a_field.data, { .link = [&](std::size_t a_offset) {
					const auto id = Load32(a_field.data, a_offset);
					need(id, a_record);
					return id;
				}, .typeOf = typeOf });
			});
		});
		const auto masterCount = masters.size() + (overGenerated ? 1 : 0);
		if (masterCount > kMostMasters) throw RecordError("the plugin would need " + std::to_string(masterCount) + " masters; a plugin can have " + std::to_string(kMostMasters));
		std::map<std::uint32_t, std::uint32_t> indexes;
		for (const auto master : masters) indexes.emplace(master, static_cast<std::uint32_t>(indexes.size()));

		const auto toFile = [&](std::uint32_t a_id) {
			const FormID id{ a_id };
			if (id.IsEmpty()) return a_id;
			const auto slot = a_id & kSlotMask;
			if (slot == OwnSlot()) return static_cast<std::uint32_t>(masterCount) << 24 | (a_id & ~kSlotMask);
			if (slot == kMasterSlot && _options.generatedMaster) return static_cast<std::uint32_t>(masters.size()) << 24 | (a_id & ~kSlotMask);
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
		const auto writeCell = [&](std::uint32_t a_id, const Cell& a_cell) {
			write(a_cell.record);
			const auto found = _placed.find(a_id);
			if (found == _placed.end()) return;
			const auto label = toFile(a_id);
			builder.BeginGroup({ .label = label, .type = GroupType::CellChildren });
			const auto group = [&](const std::map<std::uint32_t, RecordCopy>& a_records, GroupType a_type) {
				if (a_records.empty()) return;
				builder.BeginGroup({ .label = label, .type = a_type });
				// Terrain first, as nearly every plugin has it.
				for (const bool land : { true, false }) {
					for (const auto& [id, record] : a_records) {
						if ((record.header.signature == LAND) == land) write(record);
					}
				}
				builder.EndGroup();
			};
			group(found->second.persistent, GroupType::CellPersistent);
			group(found->second.temporary, GroupType::CellTemporary);
			builder.EndGroup();
		};
		// Cells in two levels of groups: a key's first two parts are the groups' labels.
		using Placed = std::map<std::tuple<std::uint32_t, std::uint32_t, std::uint32_t>, const Cell*>;
		const auto writeBlocks = [&](const Placed& a_cells, GroupType a_block, GroupType a_subBlock) {
			std::optional<std::uint32_t> block;
			std::optional<std::uint32_t> subBlock;
			for (const auto& [key, cell] : a_cells) {
				const auto [inBlock, inSubBlock, cellId] = key;
				if (subBlock && (*block != inBlock || *subBlock != inSubBlock)) {
					builder.EndGroup();
					subBlock.reset();
				}
				if (block && *block != inBlock) {
					builder.EndGroup();
					block.reset();
				}
				if (!block) builder.BeginGroup({ .label = *(block = inBlock), .type = a_block });
				if (!subBlock) builder.BeginGroup({ .label = *(subBlock = inSubBlock), .type = a_subBlock });
				writeCell(cellId, *cell);
			}
			if (subBlock) builder.EndGroup();
			if (block) builder.EndGroup();
		};

		builder.BeginRecord({ .signature = kFileHeader, .flags = (_options.master ? flag::Master : 0u) | (_options.light ? flag::Light : 0u) });
		const auto stats = builder.Bytes().size() + kSubrecordHeaderSize;
		builder.Add(HEDR, Encode(FileStats{ .version = _options.headerVersion, .nextObjectID = nextOwn }));
		builder.Add(CNAM, ZString(_options.author));
		if (!_options.description.empty()) builder.Add(SNAM, ZString(_options.description));
		const auto addMaster = [&](const std::string& a_name) {
			builder.Add(MAST, ZString(a_name));
			builder.Add(DATA, std::vector<std::uint8_t>(8));
		};
		for (const auto master : masters) addMaster(_order.FileName(master));
		if (overGenerated) addMaster(_options.generatedMasterName);
		if (_options.master) {
			// As the game's masters and DynDOLOD's have it: exactly the overrides in temporary groups.
			std::vector<std::uint32_t> overridden;
			for (const auto& [cell, children] : _placed) {
				for (const auto& [id, record] : children.temporary) {
					if ((id & kSlotMask) != OwnSlot()) overridden.push_back(toFile(id));
				}
			}
			std::ranges::sort(overridden);
			std::vector<std::uint8_t> data(overridden.size() * sizeof(std::uint32_t));
			if (!data.empty()) {
				std::memcpy(data.data(), overridden.data(), data.size());
				builder.Add(ONAM, data);
			}
		}
		builder.EndRecord();

		std::vector<FourCC> types;
		for (const auto& [type, records] : _records) types.push_back(type);
		const auto interiors = _cells.find(0);
		if (interiors != _cells.end()) types.push_back(CELL);
		std::ranges::sort(types, {}, GroupRank);
		for (const auto type : types) {
			builder.BeginGroup({ .label = type });
			if (type == CELL) {
				Placed placed;
				for (const auto& [cellId, cell] : interiors->second) {
					const auto [block, subBlock] = InteriorBlock(toFile(cellId));
					placed.emplace(std::tuple(block, subBlock, cellId), &cell);
				}
				writeBlocks(placed, GroupType::InteriorBlock, GroupType::InteriorSubBlock);
				builder.EndGroup();
				continue;
			}
			for (const auto& [id, record] : _records.at(type)) {
				write(record);
				const auto cells = type == WRLD ? _cells.find(id) : _cells.end();
				if (cells == _cells.end()) continue;

				builder.BeginGroup({ .label = toFile(id), .type = GroupType::WorldChildren });
				// The persistent cell, then the others by block, sub-block and FormID.
				Placed placed;
				for (const auto& [cellId, cell] : cells->second) {
					if (!cell.grid) writeCell(cellId, cell);
					else placed.emplace(std::tuple(BlockLabel(*cell.grid, 32), BlockLabel(*cell.grid, 8), cellId), &cell);
				}
				writeBlocks(placed, GroupType::ExteriorBlock, GroupType::ExteriorSubBlock);
				builder.EndGroup();
			}
			builder.EndGroup();
		}

		const auto count = builder.Count();
		auto bytes = builder.Take();
		const auto header = Encode(FileStats{ .version = _options.headerVersion, .records = count, .nextObjectID = nextOwn });   // the count is known only now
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
		std::set<std::uint32_t> listed;       // in the header's ONAM
		std::set<std::uint32_t> overridden;   // temporary references of masters'
		try {
			const auto header = tree->Open(nodes[0]);
			const auto* hedr = header.Find(HEDR);
			if (!hedr) return { "no HEDR" };
			stats = Decode<FileStats>(hedr->data);
			masters = static_cast<std::uint32_t>(std::ranges::count(header.Subrecords(), MAST, &Subrecord::signature));
			if (const auto* onam = header.Find(ONAM)) {
				if (onam->data.size() % sizeof(std::uint32_t) != 0) problems.push_back("ONAM isn't a list of FormIDs");
				for (std::size_t at = 0; at + sizeof(std::uint32_t) <= onam->data.size(); at += sizeof(std::uint32_t)) listed.insert(Load32(onam->data, at));
			}
		} catch (const std::runtime_error& error) {
			return { error.what() };
		}
		if (stats.records != nodes.size() - 1) problems.push_back("HEDR counts " + std::to_string(stats.records) + " records and groups; there are " + std::to_string(nodes.size() - 1));

		std::set<std::uint32_t> ids;
		std::vector<std::uint32_t> open;   // the groups about the record
		std::vector<std::uint32_t> links;
		std::set<std::pair<std::uint32_t, GroupType>> cellGroups;   // of each cell's children
		std::optional<std::uint32_t> before;   // the record just before a group of children
		for (std::uint32_t i = 1; i < nodes.size(); ++i) {
			while (!open.empty() && nodes[open.back()].end == i) open.pop_back();
			if (nodes[i].isGroup) {
				const auto group = tree->Group(nodes[i]);
				if (group.type == GroupType::WorldChildren || group.type == GroupType::CellChildren || group.type == GroupType::TopicChildren) {
					if (before != group.label) problems.push_back("children of " + hex(group.label) + " don't follow it");
				}
				if (group.type == GroupType::CellPersistent || group.type == GroupType::CellTemporary) {
					const auto children = open.back();   // the reader holds groups to their nesting
					if (tree->Group(nodes[children]).label != group.label) problems.push_back("a group of references of " + hex(group.label) + " isn't among its children");
					if (!cellGroups.insert({ children, group.type }).second) problems.push_back("cell " + hex(group.label) + " has two groups of one kind");
					if (group.type == GroupType::CellPersistent && cellGroups.contains({ children, GroupType::CellTemporary })) {
						problems.push_back("the persistent references of " + hex(group.label) + " come after the temporary ones");
					}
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
			const bool temporary = in.type == GroupType::CellTemporary;
			if (IsPlaced(header.signature)) {
				if (!temporary && in.type != GroupType::CellPersistent) problems.push_back(name + " isn't among a cell's references");
				if (temporary && (header.flags & flag::Persistent) != 0) problems.push_back(name + " is flagged persistent, but among the temporary references");
			} else if (in.type == GroupType::CellChildren || in.type == GroupType::CellPersistent || (temporary && Describe(header.signature))) {
				problems.push_back(name + " is among a cell's references");
			}
			if (temporary && index < masters) overridden.insert(header.formID);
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
				if (header.signature == CELL && in.type == GroupType::InteriorSubBlock) {
					const auto [block, subBlock] = InteriorBlock(header.formID);
					if (in.label != subBlock || tree->Group(nodes[open[open.size() - 2]]).label != block) problems.push_back(name + " is in the wrong block");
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
		if ((fileFlags & flag::Master) != 0) {
			for (const auto id : overridden) {
				if (!listed.contains(id)) problems.push_back("a master's ONAM leaves out " + hex(id));
			}
			for (const auto id : listed) {
				if (!overridden.contains(id)) problems.push_back("ONAM lists " + hex(id) + ", which isn't a temporary reference of a master's in the plugin");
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
