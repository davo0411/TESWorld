#include "tesworld/Platform.h"
#include "tesworld/PluginWriter.h"
#include "tesworld/Stop.h"


#include <algorithm>
#include <array>
#include <cstring>
#include <iterator>

namespace tesworld::plugin
{
	namespace
	{
		constexpr auto CELL = MakeFourCC('C', 'E', 'L', 'L');
		constexpr auto RNAM = MakeFourCC('R', 'N', 'A', 'M');
		constexpr auto WRLD = MakeFourCC('W', 'R', 'L', 'D');

		[[nodiscard]] std::uint32_t Load32(std::span<const std::uint8_t> a_bytes, std::size_t a_offset)
		{
			std::uint32_t value;
			std::memcpy(&value, a_bytes.data() + a_offset, sizeof(value));
			return value;
		}

		// A .STRINGS file: how many, the texts' size, then each one's ID and offset, then the texts, zero-terminated.
		[[nodiscard]] std::unordered_map<std::uint32_t, std::string> ParseStrings(std::span<const std::uint8_t> a_bytes, const std::string& a_path)
		{
			const auto damaged = [&] { return RecordError("damaged strings file: " + a_path); };
			if (a_bytes.size() < 8) throw damaged();
			const std::uint64_t count = Load32(a_bytes, 0);
			const auto texts = 8 + count * 8;
			if (texts > a_bytes.size()) throw damaged();
			const auto data = a_bytes.subspan(static_cast<std::size_t>(texts));
			std::unordered_map<std::uint32_t, std::string> result;
			result.reserve(static_cast<std::size_t>(count));
			for (std::size_t i = 0; i < count; ++i) {
				const auto offset = Load32(a_bytes, 8 + i * 8 + 4);
				if (offset >= data.size()) throw damaged();
				const auto text = data.subspan(offset);
				const auto end = std::ranges::find(text, std::uint8_t{ 0 });
				if (end == text.end()) throw damaged();
				result.emplace(Load32(a_bytes, 8 + i * 8), std::string(text.begin(), end));
			}
			return result;
		}

		[[nodiscard]] std::string Id(FormID a_id) { return a_id.ToString(); }

		// One corner of a worldspace's bounds (X and Y), with a partial form's taken in.
		void Widen(RecordCopy& a_world, const RecordCopy& a_partial, FourCC a_corner, float (*a_pick)(float, float))
		{
			const auto* added = a_partial.Find(a_corner);
			if (!added) return;
			const auto* present = a_world.Find(a_corner);
			if (!present) {
				a_world.Set(a_corner, *added);
				return;
			}
			std::array<float, 2> left;
			std::array<float, 2> right;
			if (present->size() != sizeof(left) || added->size() != sizeof(right)) throw RecordError("a worldspace's bounds aren't 8 bytes");
			std::memcpy(left.data(), present->data(), sizeof(left));
			std::memcpy(right.data(), added->data(), sizeof(right));
			for (std::size_t i = 0; i < left.size(); ++i) left[i] = a_pick(left[i], right[i]);
			std::vector<std::uint8_t> data(sizeof(left));
			std::memcpy(data.data(), left.data(), sizeof(left));
			a_world.Set(a_corner, std::move(data));
		}
	}

	// ---- Record copies

	const std::vector<std::uint8_t>* RecordCopy::Find(FourCC a_signature) const noexcept
	{
		const auto found = std::ranges::find(fields, a_signature, &Field::signature);
		return found == fields.end() ? nullptr : &found->data;
	}

	void RecordCopy::Set(FourCC a_signature, std::vector<std::uint8_t> a_data)
	{
		const auto found = std::ranges::find(fields, a_signature, &Field::signature);
		if (found != fields.end()) {
			found->data = std::move(a_data);
			return;
		}
		const auto* description = Describe(header.signature);
		const auto* added = description ? description->Find(a_signature) : nullptr;
		if (!added) throw RecordError("no description of " + FourCCString(header.signature) + "'s " + FourCCString(a_signature));
		// Before the first that comes after it. Undescribed ones count as coming before.
		const auto next = std::ranges::find_if(fields, [&](const Field& a_field) { return description->Find(a_field.signature) > added; });
		fields.insert(next, Field{ a_signature, std::move(a_data) });
	}

	void RecordCopy::Remove(FourCC a_signature)
	{
		std::erase_if(fields, [&](const Field& a_field) { return a_field.signature == a_signature; });
	}

	void RecordCopy::RaiseFormVersion(std::uint16_t a_version)
	{
		if (header.formVersion >= a_version) return;
		const auto* description = Describe(header.signature);
		if (!description) throw RecordError("no description of " + FourCCString(header.signature));
		if (!description->raisable) throw RecordError("what changed in " + FourCCString(header.signature) + " since form version " + std::to_string(header.formVersion) + " isn't known");
		std::vector<FourCC> dropped;
		for (const auto& field : fields) {
			const auto* subrecord = description->Find(field.signature);
			if (!subrecord) throw RecordError("no description of " + FourCCString(header.signature) + "'s " + FourCCString(field.signature));
			if (subrecord->since <= header.formVersion || subrecord->since > a_version) continue;
			if (subrecord->older != Older::Drop) {
				throw RecordError(FourCCString(header.signature) + " " + Id(FormID{ header.formID }) + " is form version " + std::to_string(header.formVersion) +
					", whose " + FourCCString(field.signature) + " has another layout");
			}
			dropped.push_back(field.signature);
		}
		for (const auto signature : dropped) Remove(signature);
		header.formVersion = a_version;
	}

	std::vector<LargeReferences> GetLargeReferences(const RecordCopy& a_world)
	{
		std::vector<LargeReferences> cells;
		for (const auto& field : a_world.fields) {
			if (field.signature == RNAM) cells.push_back(Decode<LargeReferences>(field.data));
		}
		return cells;
	}

	void SetLargeReferences(RecordCopy& a_world, std::vector<LargeReferences> a_cells)
	{
		if (a_world.header.signature != WRLD) throw RecordError("large references belong to a worldspace, not a " + FourCCString(a_world.header.signature));
		const auto place = [](const LargeReferences& a_cell) { return std::pair(a_cell.x, a_cell.y); };
		std::ranges::sort(a_cells, {}, place);
		if (const auto twice = std::ranges::adjacent_find(a_cells, {}, place); twice != a_cells.end()) {
			throw RecordError("large references of cell " + std::to_string(twice->x) + ", " + std::to_string(twice->y) + " are given twice");
		}
		a_world.Remove(RNAM);
		if (a_cells.empty()) return;
		a_world.Set(RNAM, {});   // finds their place
		const auto at = std::ranges::find(a_world.fields, RNAM, &RecordCopy::Field::signature);
		std::vector<RecordCopy::Field> fields;
		for (const auto& cell : a_cells) fields.push_back({ RNAM, Encode(cell) });
		a_world.fields.insert(a_world.fields.erase(at), std::make_move_iterator(fields.begin()), std::make_move_iterator(fields.end()));
	}

	// ---- The load order

	namespace
	{
		constexpr std::uint32_t kNotLoaded = UINT32_MAX;
		// The last light plugin's slot, of 4096, for what a master that isn't loaded defines: a FormID there finds no record.
		constexpr std::uint32_t kUnloadedSlot = 0xFEFFF000u;

		bool IsOfUnloaded(FormID a_id) { return (a_id.value & 0xFFFFF000u) == kUnloadedSlot; }
	}

	struct LoadOrder::Plugin
	{
		struct World
		{
			std::uint32_t begin{ 0 };
			std::uint32_t end{ 0 };
			FormID world{};
		};

		platform::FileByteView view;
		std::optional<PluginTree> tree;
		std::vector<std::uint32_t> masters;   // in the load order; kNotLoaded for one that isn't
		std::vector<World> worlds;            // the nodes of each worldspace's children
		std::vector<std::pair<FormID, std::uint32_t>> records;
		bool localized{ false };

		std::once_flag stringsRead;
		std::optional<std::unordered_map<std::uint32_t, std::string>> strings;
		std::string stringsError;
	};

	LoadOrder::LoadOrder(std::vector<LoadOrderEntry> a_entries, LoadOrderOptions a_options) :
		_entries(std::move(a_entries)), _options(std::move(a_options))
	{
		std::unordered_map<std::string, std::uint32_t> names;
		for (std::uint32_t i = 0; i < _entries.size(); ++i) {
			names.emplace(_entries[i].pluginName, i);
			_bySlot.emplace(_entries[i].fileID.BaseFormID(), i);
		}
		for (const auto& entry : _entries) {
			auto& plugin = *_plugins.emplace_back(std::make_unique<Plugin>());
			for (const auto& master : entry.masters) {
				const auto found = names.find(master);
				plugin.masters.push_back(found == names.end() ? kNotLoaded : found->second);
			}
		}

		tesworld::jobs::ParallelFor(std::size_t{ 0 }, _entries.size(), [&](std::size_t a_index) {
			auto& plugin = *_plugins[a_index];
			const auto index = static_cast<std::uint32_t>(a_index);
			plugin.view = platform::MapFileBytes(_entries[a_index].path);
			try {
				plugin.tree.emplace(plugin.view.Span());
			} catch (const FormatError& error) {
				throw FormatError(_entries[a_index].pluginName + ": " + error.what(), error.Offset());
			}
			const auto nodes = plugin.tree->Nodes();
			plugin.localized = (plugin.tree->Record(nodes[0]).flags & flag::Localized) != 0;
			for (std::uint32_t i = 1; i < nodes.size();) {
				if (nodes[i].isGroup) {
					const auto group = plugin.tree->Group(nodes[i]);
					if (group.type == GroupType::CellChildren || group.type == GroupType::TopicChildren) {
						i = nodes[i].end;
						continue;
					}
					if (group.type == GroupType::WorldChildren) plugin.worlds.push_back({ i, nodes[i].end, ToLoadOrder(index, group.label) });
				} else {
					const auto header = plugin.tree->Record(nodes[i]);
					const auto id = ToLoadOrder(index, header.formID);
					if ((header.flags & flag::Ignored) == 0 && !IsOfUnloaded(id)) plugin.records.emplace_back(id, i);
				}
				++i;
			}
		});

		std::size_t total = 0;
		for (const auto& plugin : _plugins) total += plugin->records.size();
		_versions.reserve(total);
		for (std::uint32_t i = 0; i < _plugins.size(); ++i) {
			for (const auto& [id, node] : _plugins[i]->records) _versions[id].push_back({ i, node });
			_plugins[i]->records = {};
		}
	}

	LoadOrder::~LoadOrder() = default;

	const PluginTree& LoadOrder::Tree(std::uint32_t a_plugin) const { return *_plugins.at(a_plugin)->tree; }

	std::string LoadOrder::FileName(std::uint32_t a_plugin) const { return platform::PathToUtf8(_entries.at(a_plugin).path.filename()); }

	std::optional<std::uint32_t> LoadOrder::PluginOf(FormID a_id) const noexcept
	{
		const auto found = _bySlot.find(a_id.value & ((a_id.value >> 24) == 0xFEu ? 0xFFFFF000u : 0xFF000000u));
		return found == _bySlot.end() ? std::nullopt : std::optional(found->second);
	}

	std::optional<FormID> LoadOrder::Find(std::string_view a_plugin, std::uint32_t a_objectID) const
	{
		const auto found = std::ranges::find(_entries, LowerAscii(a_plugin), &LoadOrderEntry::pluginName);
		if (found == _entries.end() || (a_objectID & ~found->fileID.ObjectMask()) != 0) return std::nullopt;
		const FormID id{ found->fileID.BaseFormID() | a_objectID };
		return _versions.contains(id) ? std::optional(id) : std::nullopt;
	}

	std::span<const RecordVersion> LoadOrder::Versions(FormID a_id) const noexcept
	{
		const auto found = _versions.find(a_id);
		return found == _versions.end() ? std::span<const RecordVersion>() : found->second;
	}

	std::optional<FourCC> LoadOrder::TypeOf(FormID a_id) const noexcept
	{
		const auto versions = Versions(a_id);
		if (versions.empty()) return std::nullopt;
		const auto& tree = *_plugins[versions.back().plugin]->tree;
		return tree.Record(tree.Nodes()[versions.back().node]).signature;
	}

	std::optional<FormID> LoadOrder::WorldOf(RecordVersion a_cell) const
	{
		const auto& worlds = _plugins.at(a_cell.plugin)->worlds;
		const auto found = std::ranges::find_if(worlds, [&](const Plugin::World& a_world) { return a_world.begin < a_cell.node && a_cell.node < a_world.end; });
		return found == worlds.end() ? std::nullopt : std::optional(found->world);
	}

	FormID LoadOrder::ToLoadOrder(std::uint32_t a_plugin, std::uint32_t a_raw) const
	{
		// The game's own forms below 0x800 (the player, Tamriel) are the same everywhere.
		if (a_raw == 0xFFFFFFFFu || FormID{ a_raw }.IsHardcoded()) return FormID{ a_raw };
		// An index past the masters is the plugin itself.
		const auto& masters = _plugins.at(a_plugin)->masters;
		const auto index = a_raw >> 24;
		if (index < masters.size() && masters[index] == kNotLoaded) return FormID{ kUnloadedSlot | (a_raw & 0xFFFu) };
		const auto& owner = _entries[index < masters.size() ? masters[index] : a_plugin].fileID;
		return FormID{ owner.BaseFormID() | (a_raw & owner.ObjectMask()) };
	}

	std::vector<std::uint8_t> LoadOrder::Text(std::uint32_t a_plugin, std::span<const std::uint8_t> a_id) const
	{
		const auto& name = _entries[a_plugin].pluginName;
		if (a_id.size() != 4) throw RecordError("a string's ID isn't 4 bytes in " + name);
		const auto id = Load32(a_id, 0);
		if (id == 0) return { 0 };
		auto& plugin = *_plugins[a_plugin];
		std::call_once(plugin.stringsRead, [&] {
			const auto path = "strings\\" + name.substr(0, name.find_last_of('.')) + "_" + LowerAscii(_options.language) + ".strings";
			try {
				const auto bytes = _options.readStrings ? _options.readStrings(path) : std::nullopt;
				if (bytes) plugin.strings = ParseStrings(*bytes, path);
				else plugin.stringsError = "no " + path;
			} catch (const std::exception& error) {
				plugin.stringsError = error.what();
			}
		});
		if (!plugin.strings) throw RecordError("can't read " + name + "'s text: " + plugin.stringsError);
		const auto found = plugin.strings->find(id);
		if (found == plugin.strings->end()) throw RecordError(name + " has no string " + std::to_string(id));
		std::vector<std::uint8_t> text(found->second.begin(), found->second.end());
		text.push_back(0);
		return text;
	}

	RecordCopy LoadOrder::Copy(RecordVersion a_version, std::span<const FourCC> a_only) const
	{
		const auto& plugin = *_plugins.at(a_version.plugin);
		const auto& node = plugin.tree->Nodes()[a_version.node];
		RecordCopy copy{ .header = plugin.tree->Record(node) };
		copy.header.flags &= ~flag::Compressed;
		copy.header.formID = ToLoadOrder(a_version.plugin, copy.header.formID).value;
		copy.header.revision = 0;
		copy.header.revision2 = 0;
		const auto failed = [&](const std::string& a_why) {
			return RecordError(FourCCString(copy.header.signature) + " " + Id(FormID{ copy.header.formID }) + " of " + _entries[a_version.plugin].pluginName + ": " + a_why);
		};

		const auto* description = Describe(copy.header.signature);
		if (!description) throw failed("no description of its type");
		try {
			const auto contents = plugin.tree->Open(node);
			copy.fields.reserve(contents.Subrecords().size());
			for (const auto& subrecord : contents.Subrecords()) {
				if (!a_only.empty() && std::ranges::find(a_only, subrecord.signature) == a_only.end()) continue;
				if (copy.header.signature == WRLD && subrecord.signature == MakeFourCC('O', 'F', 'S', 'T')) continue;   // places in its own file
				auto& field = copy.fields.emplace_back(RecordCopy::Field{ subrecord.signature, { subrecord.data.begin(), subrecord.data.end() } });
				const SubrecordVisitor visitor{
					.link = [&](std::size_t a_offset) {
						const auto id = ToLoadOrder(a_version.plugin, Load32(subrecord.data, a_offset)).value;
						std::memcpy(field.data.data() + a_offset, &id, sizeof(id));
						return id;
					},
					.typeOf = [&](std::uint32_t a_id) { return TypeOf(FormID{ a_id }); },
				};
				Walk(*description, subrecord.signature, subrecord.data, visitor);
				if (plugin.localized && description->Find(subrecord.signature)->localized) field.data = Text(a_version.plugin, subrecord.data);
			}
		} catch (const std::runtime_error& error) {
			throw failed(error.what());
		}
		return copy;
	}

	RecordCopy LoadOrder::Copy(FormID a_id) const
	{
		const auto versions = Versions(a_id);
		if (versions.empty()) throw RecordError("no record " + Id(a_id));
		const auto flags = [&](const RecordVersion& a_version) {
			const auto& tree = *_plugins[a_version.plugin]->tree;
			return tree.Record(tree.Nodes()[a_version.node]).flags;
		};
		if ((flags(versions.back()) & flag::Deleted) != 0) throw RecordError("record " + Id(a_id) + " is deleted");

		const auto type = TypeOf(a_id);
		const bool partials = type == CELL || type == WRLD;   // the flag means nothing on the other types here
		auto whole = versions.size();
		while (whole != 0 && partials && (flags(versions[whole - 1]) & flag::PartialForm) != 0) --whole;
		if (whole == 0) throw RecordError("record " + Id(a_id) + " is only a partial form");
		auto copy = Copy(versions[whole - 1]);
		// The game takes only a worldspace's bounds from a partial form, and only to widen them (0x140305E80); from a cell's, nothing.
		for (auto i = whole; type == WRLD && i < versions.size(); ++i) {
			const auto partial = Copy(versions[i]);
			Widen(copy, partial, MakeFourCC('N', 'A', 'M', '0'), [](float a_left, float a_right) { return std::min(a_left, a_right); });
			Widen(copy, partial, MakeFourCC('N', 'A', 'M', '9'), [](float a_left, float a_right) { return std::max(a_left, a_right); });
		}
		return copy;
	}
}
