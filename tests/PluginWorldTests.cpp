#undef NDEBUG
#include "PluginFixtures.h"
#include "tesworld/PluginScripts.h"
#include "tesworld/PluginWorld.h"

#include <algorithm>
#include <iostream>

using namespace fixtures;

// What dynamic LOD needs of plugins: placed references found and written, a master and a plugin made together, scripts
// and quests, large references, regions and navigation meshes.
namespace
{
	constexpr FormID kTamriel{ 0x3C };
	constexpr FormID kOther{ 0xB00 };
	constexpr FormID kPersistentCell{ 0xD74 };
	constexpr FormID kCell{ 0xA00 };
	constexpr FormID kInterior{ 0xC21 };
	constexpr std::uint32_t kBase = 0x900;

	RecordHeader Head(FourCC a_signature, std::uint32_t a_id, std::uint32_t a_flags = 0) { return { .signature = a_signature, .flags = a_flags, .formID = a_id }; }

	void Reference(PluginBuilder& a_builder, std::uint32_t a_id, std::uint32_t a_base, float a_x, std::uint32_t a_flags = 0)
	{
		Record(a_builder, Head(Sig("REFR"), a_id, a_flags), { { Sig("NAME"), Data(a_base) }, { Sig("DATA"), Encode(Placement{ .x = a_x }) } });
	}

	// A cell's children: what a_persistent and a_temporary write.
	template <class Persistent, class Temporary>
	void Children(PluginBuilder& a_builder, std::uint32_t a_cell, const Persistent& a_persistent, const Temporary& a_temporary)
	{
		a_builder.BeginGroup({ .label = a_cell, .type = GroupType::CellChildren });
		a_builder.BeginGroup({ .label = a_cell, .type = GroupType::CellPersistent });
		a_persistent();
		a_builder.EndGroup();
		a_builder.BeginGroup({ .label = a_cell, .type = GroupType::CellTemporary });
		a_temporary();
		a_builder.EndGroup();
		a_builder.EndGroup();
	}

	template <class Cells>
	void World(PluginBuilder& a_builder, FormID a_world, const char* a_name, const Cells& a_cells)
	{
		Record(a_builder, Head(Sig("WRLD"), a_world.value), { { Sig("EDID"), Text(a_name) } });
		a_builder.BeginGroup({ .label = a_world.value, .type = GroupType::WorldChildren });
		a_cells();
		a_builder.EndGroup();
	}

	template <class Call>
	void Block(PluginBuilder& a_builder, std::uint32_t a_label, const Call& a_cells)
	{
		a_builder.BeginGroup({ .label = a_label, .type = GroupType::ExteriorBlock });
		a_builder.BeginGroup({ .label = a_label, .type = GroupType::ExteriorSubBlock });
		a_cells();
		a_builder.EndGroup();
		a_builder.EndGroup();
	}

	void CellRecord(PluginBuilder& a_builder, FormID a_cell, std::int32_t a_x, std::int32_t a_y)
	{
		Record(a_builder, Head(Sig("CELL"), a_cell.value), { { Sig("DATA"), Data(std::uint16_t{ 2 }) }, { Sig("XCLC"), Encode(CellGrid{ a_x, a_y, 0 }) } });
	}

	// Base.esm: two worldspaces, an interior, navigation meshes and regions. Mod.esp moves, deletes, ignores and adds.
	void WriteOrder(Folder& a_folder)
	{
		const auto nothing = [] {};
		PluginBuilder base;
		Header(base, flag::Master, {});
		base.BeginGroup({ .label = Sig("STAT") });
		Record(base, Head(Sig("STAT"), kBase), { { Sig("EDID"), Text("Rock") } });
		base.EndGroup();
		base.BeginGroup({ .label = Sig("REGN") });
		Record(base, Head(Sig("REGN"), 0xE00, Region::kBorder), { { Sig("EDID"), Text("Border") }, { Sig("RCLR"), Data(0u) }, { Sig("WNAM"), Data(kTamriel.value) },
			{ Sig("RPLI"), Data(0u) }, { Sig("RPLD"), Data(1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f) }, { Sig("RPLI"), Data(0u) }, { Sig("RPLD"), Data(7.0f, 8.0f) } });
		Record(base, Head(Sig("REGN"), 0xE01), { { Sig("EDID"), Text("Sounds") } });
		Record(base, Head(Sig("REGN"), 0xE02), { { Sig("EDID"), Text("Gone") } });
		base.EndGroup();
		base.BeginGroup({ .label = Sig("CELL") });
		base.BeginGroup({ .label = 5, .type = GroupType::InteriorBlock });
		base.BeginGroup({ .label = 0, .type = GroupType::InteriorSubBlock });
		Record(base, Head(Sig("CELL"), kInterior.value), { { Sig("DATA"), Data(std::uint16_t{ 1 }) } });
		Children(base, kInterior.value, nothing, [&] { Reference(base, 0x1010, kBase, 0); });
		for (int i = 0; i < 3; ++i) base.EndGroup();
		base.BeginGroup({ .label = Sig("WRLD") });
		World(base, kTamriel, "Tamriel", [&] {
			Record(base, Head(Sig("CELL"), kPersistentCell.value, flag::Persistent), { { Sig("DATA"), Data(std::uint16_t{ 0 }) } });
			Children(base, kPersistentCell.value, [&] { Reference(base, 0x1000, kBase, 1, flag::Persistent); }, nothing);
			Block(base, 0, [&] {
				CellRecord(base, kCell, 0, 0);
				Children(base, kCell.value, nothing, [&] {
					Record(base, Head(Sig("LAND"), 0x1100), {});
					Record(base, Head(Sig("NAVM"), 0x1101), {});
					for (std::uint32_t id = 0x1001; id <= 0x1005; ++id) Reference(base, id, kBase, 2);
				});
				CellRecord(base, FormID{ 0xA01 }, 1, 0);
				Children(base, 0xA01, nothing, [&] { Record(base, Head(Sig("NAVM"), 0x1102), {}); });
			});
		});
		World(base, kOther, "Other", [&] {
			Block(base, 0, [&] {
				CellRecord(base, FormID{ 0xB01 }, 0, 0);
				Children(base, 0xB01, nothing, [&] { Reference(base, 0x1020, kBase, 3); });
			});
		});
		base.EndGroup();
		a_folder.Write("Base.esm", base);

		PluginBuilder mod;
		Header(mod, 0, { "Base.esm" });
		mod.BeginGroup({ .label = Sig("REGN") });
		Record(mod, Head(Sig("REGN"), 0xE02, flag::Deleted), {});
		mod.EndGroup();
		mod.BeginGroup({ .label = Sig("WRLD") });
		World(mod, kTamriel, "Tamriel", [&] {
			Record(mod, Head(Sig("CELL"), kPersistentCell.value, flag::Persistent), { { Sig("DATA"), Data(std::uint16_t{ 0 }) } });
			Children(mod, kPersistentCell.value, [&] { Reference(mod, 0x1002, kBase, 4, flag::Persistent); }, nothing);   // made persistent
			Block(mod, 0, [&] {
				CellRecord(mod, kCell, 0, 0);
				Children(mod, kCell.value, nothing, [&] {
					Reference(mod, 0x1003, kBase, 5, flag::Deleted);
					Reference(mod, 0x1004, kBase, 6, flag::Ignored);
					Reference(mod, 0x01000900, kBase, 7);
				});
				CellRecord(mod, FormID{ 0xA01 }, 1, 0);
				Children(mod, 0xA01, nothing, [&] { Record(mod, Head(Sig("NAVM"), 0x1102, flag::Deleted), {}); });
			});
		});
		World(mod, kOther, "Other", [&] {
			Block(mod, 0, [&] {
				CellRecord(mod, FormID{ 0xB01 }, 0, 0);
				Children(mod, 0xB01, nothing, [&] { Reference(mod, 0x1005, kBase, 8); });   // moved to the other worldspace
			});
		});
		mod.EndGroup();
		a_folder.Write("Mod.esp", mod);
	}

	const std::vector<std::string> kOrder{ "Base.esm", "Mod.esp" };

	std::vector<std::uint32_t> Values(std::span<const FormID> a_ids)
	{
		std::vector<std::uint32_t> values;
		for (const auto id : a_ids) values.push_back(id.value);
		return values;
	}
	using Ids = std::vector<std::uint32_t>;

	void TestWorldReferences()
	{
		Folder folder("tesworld-plugin-world-tests");
		WriteOrder(folder);
		const auto order = folder.Open(kOrder);
		assert(order.Versions(FormID{ 0x1001 }).empty() && "the load order itself doesn't index them");
		const WorldReferences references(order, { .worlds = { kTamriel } });

		const auto* first = references.First(FormID{ 0x1002 });
		const auto* winner = references.Winner(FormID{ 0x1002 });
		assert(references.Versions(FormID{ 0x1002 }).size() == 2);
		assert(first->record.plugin == 0 && first->cell == kCell && first->world == kTamriel && !first->persistent && first->signature == Sig("REFR"));
		assert(winner->record.plugin == 1 && winner->cell == kPersistentCell && winner->persistent);
		assert(Decode<Placement>(*order.Copy(winner->record).Find(Sig("DATA"))).x == 4);
		assert((references.Winner(FormID{ 0x1003 })->flags & flag::Deleted) != 0);
		assert(references.Versions(FormID{ 0x1004 }).size() == 1 && "the ignored version is no version");
		assert(references.Versions(FormID{ 0x01000900 }).size() == 1);

		// Moved out of the worldspace: still known, with the version that says so, and not among its references.
		assert(references.Winner(FormID{ 0x1005 })->world == kOther && references.First(FormID{ 0x1005 })->world == kTamriel);
		assert((Values(references.InWorld(kTamriel)) == Ids{ 0x1000, 0x1001, 0x1002, 0x1003, 0x1004, 0x01000900 }));
		assert((Values(references.InCell(kPersistentCell)) == Ids{ 0x1000, 0x1002 }));
		assert((Values(references.InCell(kCell)) == Ids{ 0x1001, 0x1003, 0x1004, 0x01000900 }));
		assert(references.InCell(FormID{ 0xFFF }).empty());
		// What only other places have isn't indexed, nor is land.
		assert(references.Versions(FormID{ 0x1020 }).empty() && references.Versions(FormID{ 0x1010 }).empty() && references.Versions(FormID{ 0x1100 }).empty());
		assert(!references.Winner(FormID{ 0x1020 }) && !references.First(FormID{ 0x1020 }));

		// The second cell's navigation mesh is deleted.
		assert((Values(references.NavmeshCells(kTamriel)) == Ids{ kCell.value }) && references.NavmeshCells(kOther).empty());
		assert(references.Size() == 9 && references.VersionCount() == 13 && references.MemoryBytes() >= 13 * sizeof(PlacedVersion));

		const WorldReferences everything(order, { .everything = true });
		assert((Values(everything.InWorld(kOther)) == Ids{ 0x1005, 0x1020 }) && (Values(everything.InCell(kInterior)) == Ids{ 0x1010 }));
		assert(everything.Winner(FormID{ 0x1010 })->world.IsNull() && everything.InWorld(FormID{}).empty());
		assert(WorldReferences(order, {}).Size() == 0);

		// A record straight among a cell's children belongs to neither group.
		PluginBuilder odd;
		Header(odd, 0, { "Base.esm" });
		odd.BeginGroup({ .label = Sig("WRLD") });
		World(odd, kTamriel, "Tamriel", [&] {
			Record(odd, Head(Sig("CELL"), kPersistentCell.value, flag::Persistent), {});
			odd.BeginGroup({ .label = kPersistentCell.value, .type = GroupType::CellChildren });
			Reference(odd, 0x1000, kBase, 0);
			odd.EndGroup();
		});
		odd.EndGroup();
		folder.Write("Odd.esp", odd);
		const auto broken = folder.Open({ "Base.esm", "Odd.esp" });
		assert(Says(Refused([&] { (void)WorldReferences(broken, { .worlds = { kTamriel } }); }), "odd.esp"));
	}

	void TestRegions()
	{
		Folder folder("tesworld-plugin-world-tests");
		WriteOrder(folder);
		const auto regions = ReadRegions(folder.Open(kOrder));
		assert(regions.size() == 2 && "the deleted one is gone");
		assert(regions[0].id.value == 0xE00 && regions[0].editorID == "Border" && regions[0].world == kTamriel && (regions[0].flags & Region::kBorder) != 0);
		assert((regions[0].outlines == std::vector<Region::Outline>{ { { 1, 2 }, { 3, 4 }, { 5, 6 } }, { { 7, 8 } } }));
		assert(regions[1].world.IsNull() && regions[1].outlines.empty() && regions[1].flags == 0);

		PluginBuilder bad;
		Header(bad, 0, {});
		bad.BeginGroup({ .label = Sig("REGN") });
		Record(bad, Head(Sig("REGN"), 0x900), { { Sig("RPLD"), Data(1.0f, 2.0f, 3.0f) } });
		bad.EndGroup();
		folder.Write("Bad.esp", bad);
		assert(Says(Refused([&] { (void)ReadRegions(folder.Open({ "Bad.esp" })); }), "RPLD"));
	}

	// ---- Values

	void TestLargeReferences()
	{
		const LargeReferences cell{ .x = -2, .y = 5, .references = { { 0x1000, -2, 5 }, { 0x1001, -3, 4 } } };
		const auto bytes = Encode(cell);
		assert(bytes == Data(std::int16_t{ 5 }, std::int16_t{ -2 }, 2u, 0x1000u, std::int16_t{ 5 }, std::int16_t{ -2 }, 0x1001u, std::int16_t{ 4 }, std::int16_t{ -3 }) && "Y before X");
		assert(Decode<LargeReferences>(bytes) == cell);
		Refused([&] { (void)Decode<LargeReferences>(std::span(bytes).first(bytes.size() - 1)); });
		Refused([] { (void)Decode<LargeReferences>(Data(0u, 0xFFFFFFFFu)); });   // a count no file could hold
		Refused([] { (void)Decode<LargeReferences>(Data(0u)); });

		RecordCopy world{ .header = Head(Sig("WRLD"), kTamriel.value) };
		world.fields = { { Sig("EDID"), Text("Tamriel") }, { Sig("RNAM"), Data(0u, 0u) }, { Sig("RNAM"), Data(1u, 0u) }, { Sig("DATA"), Bytes(1) } };
		SetLargeReferences(world, { { .x = 1, .y = -5 }, cell, { .x = -2, .y = -6 } });
		assert(world.fields.size() == 5 && world.fields[0].signature == Sig("EDID") && world.fields[4].signature == Sig("DATA"));
		const auto cells = GetLargeReferences(world);
		assert(cells.size() == 3 && cells[0].y == -6 && cells[1] == cell && cells[2].x == 1 && "by X, then Y");
		assert(Says(Refused([&] { SetLargeReferences(world, { cell, cell }); }), "twice"));
		assert(GetLargeReferences(world).size() == 3 && "a refusal changes nothing");
		SetLargeReferences(world, {});
		assert(world.fields.size() == 2 && GetLargeReferences(world).empty());
		RecordCopy stat{ .header = Head(Sig("STAT"), kBase) };
		Refused([&] { SetLargeReferences(stat, {}); });
	}

	void TestScripts()
	{
		const auto version = [] { return Data(std::int16_t{ 5 }, std::int16_t{ 2 }); };
		const auto join = [](std::initializer_list<Bytes> a_parts) {
			Bytes all;
			for (const auto& part : a_parts) all.insert(all.end(), part.begin(), part.end());
			return all;
		};
		const auto text = [](std::string_view a_text) { return Data(static_cast<std::uint16_t>(a_text.size()), a_text); };
		constexpr std::uint8_t edited = 1;
		constexpr std::uint8_t local = 0;

		const RecordScripts scripts{ { { .name = "Master", .properties = { { .name = "Me", .value = ScriptObject{ 0x14 } }, { .name = "Name", .value = std::string("LOD") } } } } };
		const auto bytes = Encode(scripts);
		assert(bytes == join({ version(), Data(std::uint16_t{ 1 }), text("Master"), Data(local, std::uint16_t{ 2 }),
			text("Me"), Data(std::uint8_t{ 1 }, edited, std::uint16_t{ 0 }, std::int16_t{ -1 }, 0x14u), text("Name"), Data(std::uint8_t{ 2 }, edited), text("LOD") }));
		assert(Decode<RecordScripts>(bytes) == scripts);
		for (std::size_t size = 0; size < bytes.size(); ++size) Refused([&] { (void)Decode<RecordScripts>(std::span(bytes).first(size)); });

		RecordScripts every{ { { .name = "All", .flags = 3, .properties = { { .name = "i", .value = std::int32_t{ -7 } }, { .name = "f", .value = 1.5f, .flags = 3 }, { .name = "b", .value = true } } } } };
		assert(Decode<RecordScripts>(Encode(every)) == every);
		every.scripts[0].name.resize(0x10000);
		assert(Says(Refused([&] { (void)Encode(every); }), "too many characters"));
		// An old object format, an array.
		Refused([] { (void)Decode<RecordScripts>(Data(std::int16_t{ 5 }, std::int16_t{ 1 }, std::uint16_t{ 0 })); });
		Refused([&] { (void)Decode<RecordScripts>(join({ version(), Data(std::uint16_t{ 1 }), text("A"), Data(local, std::uint16_t{ 1 }), text("a"), Data(std::uint8_t{ 13 }, edited, 0u) })); });

		const QuestScripts quest{ .quest = 0x01000911, .scripts = scripts.scripts, .aliases = { { .alias = 0, .scripts = { { .name = "Alias" } } } } };
		const auto questBytes = Encode(quest);
		assert(questBytes == join({ bytes, Data(std::int8_t{ 2 }, std::uint16_t{ 0 }, std::uint16_t{ 0 }, std::uint16_t{ 1 }, std::uint16_t{ 0 }, std::int16_t{ 0 }, 0x01000911u),
			version(), Data(std::uint16_t{ 1 }), text("Alias"), Data(local, std::uint16_t{ 0 }) }));
		assert(Decode<QuestScripts>(questBytes) == quest);
		for (std::size_t size = 0; size < questBytes.size(); ++size) Refused([&] { (void)Decode<QuestScripts>(std::span(questBytes).first(size)); });
		Refused([&] { (void)Encode(QuestScripts{ .aliases = quest.aliases }); });

		// The descriptions find the links of what's written.
		std::vector<std::uint32_t> links;
		const SubrecordVisitor visitor{ .link = [&](std::size_t a_offset) { links.push_back(U32(questBytes, a_offset)); return links.back(); } };
		Walk(*Describe(Sig("QUST")), Sig("VMAD"), questBytes, visitor);
		assert((links == Ids{ 0x14, 0x01000911 }));
	}

	// ---- Writing

	RecordCopy Made(FourCC a_signature, FormID a_id, std::vector<RecordCopy::Field> a_fields, std::uint32_t a_flags = 0)
	{
		return { .header = Head(a_signature, a_id.value, a_flags), .fields = std::move(a_fields) };
	}

	RecordCopy MadeReference(FormID a_id, FormID a_base, std::uint32_t a_flags = 0)
	{
		return Made(Sig("REFR"), a_id, { { Sig("NAME"), Data(a_base.value) }, { Sig("DATA"), Encode(Placement{}) } }, a_flags);
	}

	std::vector<std::string> Masters(const PluginTree& a_tree)
	{
		std::vector<std::string> masters;
		const auto header = a_tree.Open(a_tree.Nodes()[0]);
		for (const auto& subrecord : header.Subrecords()) {
			if (subrecord.signature == Sig("MAST")) masters.emplace_back(reinterpret_cast<const char*>(subrecord.data.data()));
		}
		return masters;
	}

	RecordCopy Winner(const LoadOrder& a_order, const WorldReferences& a_references, std::uint32_t a_id)
	{
		return a_order.Copy(a_references.Winner(FormID{ a_id })->record);
	}

	// The master overrides a temporary reference and has a base, a cell and a marker of its own; the plugin overrides the
	// marker, places the master's base and has a quest.
	void Fill(const LoadOrder& a_order, OutputPlugin& a_master, OutputPlugin& a_plugin, bool a_backwards)
	{
		const WorldReferences references(a_order, { .worlds = { kTamriel } });
		const auto cell = [&](FormID a_id) { return a_order.Copy(a_id); };
		const auto newCell = Made(Sig("CELL"), MasterFormID(0x1003), { { Sig("DATA"), Data(std::uint16_t{ 2 }) }, { Sig("XCLC"), Encode(CellGrid{ -1, 40, 0 }) } });
		const auto marker = MadeReference(MasterFormID(0x1002), MasterFormID(0x928), 0x40000200);
		std::vector<std::function<void()>> steps{
			[&] { a_master.Add(Made(Sig("STAT"), MasterFormID(0x928), { { Sig("EDID"), Text("Marker") } })); },
			[&] {
				auto world = a_order.Copy(kTamriel);
				SetLargeReferences(world, { { .x = -1, .y = 40, .references = { { MasterFormID(0x1002).value, -1, 40 } } } });
				a_master.Add(std::move(world));
			},
			[&] { a_master.AddCell(cell(kCell), kTamriel); },
			[&] { a_master.AddCell(newCell, kTamriel); },
			[&] { a_master.AddPlaced(marker, MasterFormID(0x1003)); },
			[&] { a_master.AddPlaced(Winner(a_order, references, 0x1004), kCell); },
			[&] { a_master.AddPlaced(Winner(a_order, references, 0x1001), kCell); },
			[&] { a_master.AddCell(cell(kPersistentCell), kTamriel); },
			[&] { a_master.AddPlaced(Winner(a_order, references, 0x1000), kPersistentCell); },
		};
		const auto run = [&] {
			if (a_backwards) std::ranges::reverse(steps);
			for (const auto& step : steps) step();
		};
		run();

		steps = {
			[&] { a_plugin.Add(a_order.Copy(kTamriel)); },
			[&] { a_plugin.AddCell(newCell, kTamriel); },
			[&] { a_plugin.AddPlaced(MadeReference(MasterFormID(0x1002), MasterFormID(0x928)), MasterFormID(0x1003)); },
			[&] { a_plugin.AddCell(cell(kPersistentCell), kTamriel); },
			[&] { a_plugin.AddPlaced(MadeReference(OwnFormID(0x1000), MasterFormID(0x928), flag::Persistent), kPersistentCell); },
			[&] { a_plugin.AddPlaced(Winner(a_order, references, 0x01000900), kPersistentCell, true); },   // persistent by its group alone
			[&] {
				const auto id = OwnFormID(0x911);
				const QuestScripts scripts{ .quest = id.value, .scripts = { { .name = "Quest", .properties = { { .name = "Base", .value = ScriptObject{ MasterFormID(0x928).value } } } } },
					.aliases = { { .alias = 0, .scripts = { { .name = "Alias" } } } } };
				a_plugin.Add(Made(Sig("QUST"), id, { { Sig("EDID"), Text("Quest") }, { Sig("VMAD"), Encode(scripts) }, { Sig("DNAM"), Bytes(12) }, { Sig("NEXT"), {} }, { Sig("ANAM"), Data(1u) },
					{ Sig("ALST"), Data(0u) }, { Sig("ALID"), Text("Player") }, { Sig("FNAM"), Data(0u) }, { Sig("ALFR"), Data(0x14u) }, { Sig("ALED"), {} } }));
			},
		};
		run();
	}

	void TestTwoPlugins()
	{
		Folder folder("tesworld-plugin-world-tests");
		WriteOrder(folder);
		const auto order = folder.Open(kOrder);
		const auto options = [](const OutputPlugin& a_master) { return OutputOptions{ .generatedMaster = &a_master, .generatedMasterName = "Made.esm" }; };
		OutputPlugin master(order, { .master = true });
		OutputPlugin plugin(order, options(master));
		Fill(order, master, plugin, false);
		const auto masterBytes = master.Build();
		const auto pluginBytes = plugin.Build();
		assert(Sound(masterBytes).empty() && Sound(pluginBytes).empty());

		OutputPlugin otherMaster(order, { .master = true });
		OutputPlugin otherPlugin(order, options(otherMaster));
		Fill(order, otherMaster, otherPlugin, true);
		assert(otherMaster.Build() == masterBytes && otherPlugin.Build() == pluginBytes && "the same records give the same files");

		const PluginTree masterTree(masterBytes);
		const PluginTree pluginTree(pluginBytes);
		assert((Masters(masterTree) == std::vector<std::string>{ "Base.esm" }));
		assert((Masters(pluginTree) == std::vector<std::string>{ "Base.esm", "Mod.esp", "Made.esm" }) && "the generated one last");
		const auto header = masterTree.Open(masterTree.Nodes()[0]);
		assert((masterTree.Record(masterTree.Nodes()[0]).flags & flag::Master) != 0);
		const auto* onam = header.Find(Sig("ONAM"));
		assert(onam && Bytes(onam->data.begin(), onam->data.end()) == Data(0x1001u, 0x1004u) && "the temporary overrides, not the persistent one nor its own");
		assert(!pluginTree.Open(pluginTree.Nodes()[0]).Find(Sig("ONAM")));
		assert(Decode<FileStats>(header.Find(Sig("HEDR"))->data).nextObjectID == 0x1004);

		std::vector<std::pair<int, std::uint32_t>> layout;   // groups by type, records as -1
		for (const auto& node : masterTree.Nodes().subspan(1)) {
			if (node.isGroup) layout.emplace_back(static_cast<int>(masterTree.Group(node).type), masterTree.Group(node).label);
			else layout.emplace_back(-1, masterTree.Record(node).formID);
		}
		assert((layout == std::vector<std::pair<int, std::uint32_t>>{ { 0, Sig("STAT") }, { -1, 0x01000928 }, { 0, Sig("WRLD") }, { -1, 0x3C }, { 1, 0x3C },
			{ -1, 0xD74 }, { 6, 0xD74 }, { 8, 0xD74 }, { -1, 0x1000 },
			{ 4, 0 }, { 5, 0 }, { -1, 0xA00 }, { 6, 0xA00 }, { 9, 0xA00 }, { -1, 0x1001 }, { -1, 0x1004 },
			{ 4, 0xFFFF0001 }, { 5, 0xFFFF0005 }, { -1, 0x01001003 }, { 6, 0x01001003 }, { 9, 0x01001003 }, { -1, 0x01001002 } }));

		// Both read over the load order: the plugin's records are the master's where they should be.
		WritePlugin(folder.path / "Made.esm", masterBytes);
		WritePlugin(folder.path / "Made.esp", pluginBytes);
		const auto after = folder.Open({ "Base.esm", "Mod.esp", "Made.esm", "Made.esp" });
		const WorldReferences references(after, { .worlds = { kTamriel } });
		const auto marker = references.Versions(FormID{ 0x02001002 });
		assert(marker.size() == 2 && marker[0].record.plugin == 2 && marker[1].record.plugin == 3 && marker[1].cell.value == 0x02001003);
		assert(U32(*after.Copy(marker[1].record).Find(Sig("NAME"))) == 0x02000928);
		const auto* own = references.Winner(FormID{ 0x03001000 });
		assert(own && own->persistent && own->cell == kPersistentCell && U32(*after.Copy(own->record).Find(Sig("NAME"))) == 0x02000928);
		const auto* moved = references.Winner(FormID{ 0x01000900 });
		assert(moved->persistent && (moved->flags & flag::Persistent) == 0);
		const auto scripts = Decode<QuestScripts>(*after.Copy(FormID{ 0x03000911 }).Find(Sig("VMAD")));
		assert(scripts.quest == 0x03000911 && std::get<ScriptObject>(scripts.scripts[0].properties[0].value).formID == 0x02000928);
		assert(GetLargeReferences(after.Copy(after.Versions(kTamriel)[2]))[0].references[0].formID == 0x02001002);
		for (const auto id : { 0x1000u, 0x1001u, 0x1004u }) {
			const auto before = master.Find(FormID{ id });
			const auto read = after.Copy(references.Winner(FormID{ id })->record);
			assert(before && read.header == before->header && read.fields.size() == before->fields.size());
			for (std::size_t i = 0; i < read.fields.size(); ++i) assert(read.fields[i].data == before->fields[i].data);
		}
		assert(plugin.Find(OwnFormID(0x911)) && plugin.Find(MasterFormID(0x1003)) && plugin.Find(kTamriel) && !plugin.Find(FormID{ 0x1001 }));
	}

	void TestHeaderChoices()
	{
		Folder folder("tesworld-plugin-world-tests");
		WriteOrder(folder);
		const auto order = folder.Open(kOrder);
		const OutputPlugin master(order, { .master = true });
		OutputPlugin plugin(order, { .headerVersion = 1.71f, .generatedMaster = &master, .generatedMasterName = "Made.esm" });
		plugin.Add(Made(Sig("STAT"), OwnFormID(0x1000), {}));
		assert(Masters(PluginTree(plugin.Build())).empty());
		plugin.RequireMaster(1);
		plugin.RequireGeneratedMaster();
		plugin.RaiseNextObjectID(0x2000);
		plugin.RaiseNextObjectID(0x1800);
		const auto bytes = plugin.Build();
		const PluginTree tree(bytes);
		assert(Sound(bytes).empty() && (Masters(tree) == std::vector<std::string>{ "Mod.esp", "Made.esm" }));
		assert((Decode<FileStats>(tree.Open(tree.Nodes()[0]).Find(Sig("HEDR"))->data) == FileStats{ 1.71f, 2, 0x2000 }));
		assert(tree.Record(tree.Nodes()[2]).formID == 0x02001000);
		plugin.Add(Made(Sig("STAT"), OwnFormID(0x3000), {}));
		const auto more = plugin.Build();
		assert(Decode<FileStats>(PluginTree(more).Open(PluginTree(more).Nodes()[0]).Find(Sig("HEDR"))->data).nextObjectID == 0x3001);

		assert(Says(Refused([&] { plugin.RequireMaster(2); }), "no plugin 2"));
		assert(Says(Refused([&] { plugin.RaiseNextObjectID(0x01000000); }), "range"));
		assert(Says(Refused([&] { OutputPlugin(order, { .light = true }).RaiseNextObjectID(0x1001); }), "range"));
		assert(Says(Refused([&] { OutputPlugin(order).RequireGeneratedMaster(); }), "no generated master"));

		// An interior goes into the block its object ID gives.
		OutputPlugin interior(order);
		interior.AddInteriorCell(order.Copy(kInterior));
		const auto within = interior.Build();
		const PluginTree interiorTree(within);
		assert(Sound(within).empty() && interiorTree.Group(interiorTree.Nodes()[2]).label == 5 && interiorTree.Group(interiorTree.Nodes()[3]).label == 0);
	}

	void TestRefusals()
	{
		Folder folder("tesworld-plugin-world-tests");
		WriteOrder(folder);
		const auto order = folder.Open(kOrder);
		OutputPlugin master(order, { .master = true });
		master.Add(Made(Sig("STAT"), MasterFormID(0x900), {}));
		const OutputOptions over{ .generatedMaster = &master, .generatedMasterName = "Made.esm" };

		assert(Says(Refused([&] { OutputPlugin(order, { .generatedMaster = &master }); }), "file name"));
		assert(Says(Refused([&] { OutputPlugin(order, { .master = true, .generatedMaster = &master, .generatedMasterName = "Made.esm" }); }), "another"));
		const OutputPlugin ordinary(order);
		assert(Says(Refused([&] { OutputPlugin(order, { .generatedMaster = &ordinary, .generatedMasterName = "Made.esm" }); }), "must be one"));
		const auto sameAgain = folder.Open(kOrder);
		assert(Says(Refused([&] { OutputPlugin(sameAgain, over); }), "same load order"));

		// Each plugin's records are its own.
		assert(Says(Refused([&] { OutputPlugin(order).Add(Made(Sig("STAT"), MasterFormID(0x900), {})); }), "no loaded plugin"));
		assert(Says(Refused([&] { OutputPlugin(order, { .master = true }).Add(Made(Sig("STAT"), OwnFormID(0x900), {})); }), "no loaded plugin"));
		assert(Says(Refused([&] { OutputPlugin(order, over).Add(Made(Sig("STAT"), MasterFormID(0x901), {})); }), "isn't in the generated master"));
		assert(Says(Refused([&] {
			OutputPlugin plugin(order, over);
			plugin.Add(Made(Sig("STAT"), OwnFormID(0x900), { { Sig("DNAM"), Data(0.0f, MasterFormID(0x901).value) } }));
			(void)plugin.Build();
		}), "the generated master doesn't have"));

		const auto reference = MadeReference(OwnFormID(0x1000), FormID{ kBase });
		assert(Says(Refused([&] { OutputPlugin(order).Add(reference); }), "AddPlaced"));
		assert(Says(Refused([&] { OutputPlugin(order).AddPlaced(order.Copy(FormID{ kBase }), kCell); }), "not a placed reference"));
		assert(Says(Refused([&] { OutputPlugin(order).AddPlaced(reference, FormID{}); }), "needs a cell"));
		assert(Says(Refused([&] { OutputPlugin(order).AddPlaced(Made(Sig("PARW"), OwnFormID(0x1000), {}), kCell); }), "no description"));
		assert(Says(Refused([&] { OutputPlugin(order).AddInteriorCell(order.Copy(kCell)); }), "XCLC"));
		assert(Says(Refused([&] { OutputPlugin(order).AddCell(order.Copy(kCell), FormID{}); }), "needs a worldspace"));
		assert(Says(Refused([&] {
			OutputPlugin plugin(order);
			plugin.AddPlaced(reference, kCell);
			(void)plugin.Build();
		}), "isn't in the plugin"));
		assert(Says(Refused([&] {
			OutputPlugin plugin(order);
			plugin.Add(order.Copy(kTamriel));
			plugin.AddPlaced(reference, kTamriel);   // not a cell
			(void)plugin.Build();
		}), "isn't in the plugin"));
		assert(Says(Refused([&] {
			OutputPlugin plugin(order);
			auto odd = reference;
			odd.fields.push_back({ Sig("XCHG"), Data(1.0f) });
			plugin.AddPlaced(odd, kCell);
			plugin.AddCell(order.Copy(kCell), kTamriel);
			plugin.Add(order.Copy(kTamriel));
			(void)plugin.Build();
		}), "no description of REFR's XCHG"));

		// The check finds what the writer wouldn't do.
		const WorldReferences references(order, { .worlds = { kTamriel } });
		OutputPlugin output(order, { .master = true });
		output.Add(order.Copy(kTamriel));
		output.AddCell(order.Copy(kCell), kTamriel);
		output.AddPlaced(Winner(order, references, 0x1001), kCell);
		output.AddPlaced(MadeReference(MasterFormID(0x1000), FormID{ kBase }, flag::Persistent), kCell);
		const auto good = output.Build();
		assert(Sound(good).empty());
		const auto broken = [&](std::size_t a_node, std::size_t a_offset, std::uint32_t a_value) {
			auto bytes = good;
			std::memcpy(bytes.data() + PluginTree(good).Nodes()[a_node].offset + a_offset, &a_value, 4);
			const auto problems = CheckPlugin(bytes);
			std::string all;
			for (const auto& problem : problems) all += problem + "\n";
			return all;
		};
		// Nodes: TES4, the WRLD group, the world, its children, block, sub-block, cell, its children, persistent, one, temporary, one.
		assert(Says(broken(11, 8, flag::Persistent), "flagged persistent"));
		assert(Says(broken(10, 12, 8), "two groups of one kind"));
		assert(Says(broken(8, 8, 0xA01), "isn't among its children"));
		assert(Says(broken(11, 12, 0x1004), "leaves out") && Says(broken(11, 12, 0x1004), "ONAM lists"));
		assert(Says(broken(11, 0, Sig("STAT")), "is among a cell's references"));
		assert(Says(broken(6, 0, Sig("REFR")), "isn't among a cell's references"));
		auto swapped = good;
		const PluginTree tree(good);
		const std::uint32_t persistent = 8;
		const std::uint32_t temporary = 9;
		std::memcpy(swapped.data() + tree.Nodes()[8].offset + 12, &temporary, 4);
		std::memcpy(swapped.data() + tree.Nodes()[10].offset + 12, &persistent, 4);
		const auto problems = CheckPlugin(swapped);
		assert(std::ranges::any_of(problems, [](const std::string& a_problem) { return Says(a_problem, "come after"); }));

		// Whatever's cut off, the check says so and doesn't crash.
		for (std::size_t size = 0; size < good.size(); ++size) assert(!CheckPlugin(std::span(good).first(size)).empty());
	}

	// A plugin whose master isn't loaded: its own records are there, what it changes of the master's isn't, and a link to
	// the master's finds nothing.
	void TestMissingMaster()
	{
		Folder folder("tesworld-plugin-missing-master-tests");
		WriteOrder(folder);
		PluginBuilder orphan;
		Header(orphan, 0, { "Missing.esm", "Base.esm" });
		orphan.BeginGroup({ .label = Sig("STAT") });
		Record(orphan, Head(Sig("STAT"), 0x900), { { Sig("EDID"), Text("Theirs") } });
		Record(orphan, Head(Sig("STAT"), 0x01000000 | kBase), { { Sig("EDID"), Text("Changed") } });
		Record(orphan, Head(Sig("STAT"), 0x02000901), { { Sig("EDID"), Text("Own") }, { Sig("DNAM"), Data(1.0f, 0x00000900u) } });
		orphan.EndGroup();
		folder.Write("Orphan.esp", orphan);
		const auto order = folder.Open({ "Base.esm", "Mod.esp", "Orphan.esp" });
		assert(order.Versions(FormID{ kBase }).size() == 2 && order.Versions(FormID{ kBase }).back().plugin == 2);
		assert(order.Versions(FormID{ 0x02000901 }).size() == 1);
		const auto missing = order.ToLoadOrder(2, 0x900);
		assert(!order.PluginOf(missing) && order.Versions(missing).empty() && !order.TypeOf(missing));
		assert(order.ToLoadOrder(2, 0x01000000 | kBase) == FormID{ kBase });

		OutputPlugin output(order, {});
		output.Add(order.Copy(FormID{ 0x02000901 }));
		assert(Says(Refused([&] { (void)output.Build(); }), "no loaded plugin"));
	}
}

int main()
{
	TestWorldReferences();
	TestMissingMaster();
	TestRegions();
	TestLargeReferences();
	TestScripts();
	TestTwoPlugins();
	TestHeaderChoices();
	TestRefusals();
	std::cout << "plugin world tests passed\n";
	return 0;
}
