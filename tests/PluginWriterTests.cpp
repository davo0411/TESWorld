#undef NDEBUG
#include "tesworld/Platform.h"
#include "tesworld/PluginWriter.h"

#include <cassert>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <map>

using namespace tesworld;
using namespace tesworld::plugin;

namespace
{
	using Bytes = std::vector<std::uint8_t>;
	namespace fs = std::filesystem;

	consteval FourCC Sig(const char (&a_text)[5]) { return MakeFourCC(a_text[0], a_text[1], a_text[2], a_text[3]); }

	// A payload put together from values, little-endian as they are in memory.
	template <class... Values>
	Bytes Data(const Values&... a_values)
	{
		Bytes bytes;
		const auto add = [&](const auto& a_value) {
			if constexpr (std::is_convertible_v<decltype(a_value), std::string_view>) {
				const std::string_view text = a_value;
				bytes.insert(bytes.end(), text.begin(), text.end());
			} else {
				const auto* at = reinterpret_cast<const std::uint8_t*>(&a_value);
				bytes.insert(bytes.end(), at, at + sizeof(a_value));
			}
		};
		(add(a_values), ...);
		return bytes;
	}

	Bytes Text(std::string_view a_text)
	{
		Bytes bytes(a_text.begin(), a_text.end());
		bytes.push_back(0);
		return bytes;
	}

	std::uint32_t U32(const Bytes& a_bytes, std::size_t a_offset = 0)
	{
		std::uint32_t value;
		assert(a_bytes.size() >= a_offset + 4);
		std::memcpy(&value, a_bytes.data() + a_offset, 4);
		return value;
	}

	template <class Call>
	std::string Refused(Call a_call)
	{
		try {
			a_call();
		} catch (const std::runtime_error& error) {
			return error.what();
		}
		assert(false && "should have been refused");
		return {};
	}

	bool Says(const std::string& a_text, const char* a_part) { return a_text.find(a_part) != std::string::npos; }

	// The raw FormIDs a subrecord holds.
	std::vector<std::uint32_t> Links(FourCC a_record, FourCC a_subrecord, const Bytes& a_data, std::optional<FourCC> a_type = {})
	{
		std::vector<std::uint32_t> links;
		Walk(*Describe(a_record), a_subrecord, a_data, {
			.link = [&](std::size_t a_offset) { links.push_back(U32(a_data, a_offset)); return links.back(); },
			.typeOf = [&](std::uint32_t) { return a_type; },
		});
		return links;
	}

	using Ids = std::vector<std::uint32_t>;

	// ---- Descriptions

	void TestDescriptions()
	{
		for (const auto& record : Descriptions()) {
			assert(Describe(record.signature) == &record);
			for (const auto& subrecord : record.subrecords) assert(record.Find(subrecord.signature) == &subrecord && "described twice");
		}
		assert(!Describe(Sig("WEAP")));
		assert(Says(Refused([] { (void)Links(Sig("STAT"), Sig("FULL"), {}); }), "no description of STAT's FULL"));

		assert((Links(Sig("STAT"), Sig("DNAM"), Data(90.0f, 0x01000801u)) == Ids{ 0x01000801 }));
		assert((Links(Sig("STAT"), Sig("DNAM"), Data(90.0f, 0x01000801u, 1u)) == Ids{ 0x01000801 }));
		Refused([] { (void)Links(Sig("STAT"), Sig("DNAM"), Data(90.0f)); });
		Refused([] { (void)Links(Sig("STAT"), Sig("DNAM"), Data(90.0f, 1u, 1u, 1u)); });
		assert((Links(Sig("DOOR"), Sig("DSTD"), Data(0u, 0u, 5u, 6u, 0u)) == Ids{ 5, 6 }));
		assert((Links(Sig("MSTT"), Sig("KWDA"), Data(5u, 6u, 7u)) == Ids{ 5, 6, 7 }));
		Refused([] { (void)Links(Sig("MSTT"), Sig("KWDA"), Data(5u, std::uint8_t{ 6 })); });
		assert((Links(Sig("STAT"), Sig("MODS"), Data(2u, 3u, "abc", 8u, 0u, 1u, "d", 9u, 1u)) == Ids{ 8, 9 }));
		Refused([] { (void)Links(Sig("STAT"), Sig("MODS"), Data(2u, 3u, "abc", 8u, 0u)); });        // one too few
		Refused([] { (void)Links(Sig("STAT"), Sig("MODS"), Data(1u, 0xFFFFFFFFu, "abc", 8u, 0u)); });   // a length past the end
		assert((Links(Sig("WRLD"), Sig("RNAM"), Data(0u, 2u, 5u, 0u, 6u, 0u)) == Ids{ 5, 6 }));

		// The owner's type says whether the next four bytes are a global.
		const auto owner = Data(5u, 6u, 1.0f);
		assert((Links(Sig("CONT"), Sig("COED"), owner, Sig("NPC_")) == Ids{ 5, 6 }));
		assert((Links(Sig("CONT"), Sig("COED"), owner, Sig("FACT")) == Ids{ 5 }));
		Refused([&] { (void)Links(Sig("CONT"), Sig("COED"), owner); });
		assert((Links(Sig("CONT"), Sig("COED"), Data(0u, 3u, 1.0f)) == Ids{ 0 }));

		// Scripts: a property of each type, an array of objects, and both orders of an object.
		constexpr std::uint8_t set = 1;
		const auto property = [&](std::uint8_t a_type, const Bytes& a_value) {
			auto bytes = Data(std::uint16_t{ 1 }, "p", a_type, set);
			bytes.insert(bytes.end(), a_value.begin(), a_value.end());
			return bytes;
		};
		auto scripts = Data(std::int16_t{ 5 }, std::int16_t{ 2 }, std::uint16_t{ 1 }, std::uint16_t{ 2 }, "ab", set, std::uint16_t{ 6 });
		for (const auto& bytes : { property(1, Data(0xFFFF0000u, 7u)), property(2, Data(std::uint16_t{ 2 }, "hi")), property(3, Data(1u)),
				 property(4, Data(1.0f)), property(5, Data(set)), property(11, Data(2u, 0u, 8u, 0u, 9u)) }) {
			scripts.insert(scripts.end(), bytes.begin(), bytes.end());
		}
		assert((Links(Sig("ACTI"), Sig("VMAD"), scripts) == Ids{ 7, 8, 9 }));
		scripts.push_back(0);   // a fragment, or whatever it is
		Refused([&] { (void)Links(Sig("ACTI"), Sig("VMAD"), scripts); });
		assert((Links(Sig("ACTI"), Sig("VMAD"), Data(std::int16_t{ 2 }, std::int16_t{ 1 }, std::uint16_t{ 1 }, std::uint16_t{ 0 }, std::uint16_t{ 1 },
			std::uint16_t{ 0 }, std::uint8_t{ 1 }, 7u, 0xFFFFu)) == Ids{ 7 }));

		// A quest's: its scripts, the fragments of its stages, and its aliases' scripts.
		const auto none = Data(std::int16_t{ 5 }, std::int16_t{ 2 }, std::uint16_t{ 0 });
		assert((Links(Sig("QUST"), Sig("VMAD"), none) == Ids{}));
		auto quest = none;
		for (const auto& bytes : { Data(std::int8_t{ 2 }, std::uint16_t{ 1 }, std::uint16_t{ 1 }, "f"),
				 Data(std::uint16_t{ 10 }, std::int16_t{ 0 }, 0u, std::uint8_t{ 1 }, std::uint16_t{ 1 }, "f", std::uint16_t{ 2 }, "go"),
				 Data(std::uint16_t{ 1 }, std::uint16_t{ 0 }, std::int16_t{ 0 }, 7u), none }) {
			quest.insert(quest.end(), bytes.begin(), bytes.end());
		}
		assert((Links(Sig("QUST"), Sig("VMAD"), quest) == Ids{ 7 }));
		Refused([&] { (void)Links(Sig("ACTI"), Sig("VMAD"), quest); });
		quest.pop_back();
		Refused([&] { (void)Links(Sig("QUST"), Sig("VMAD"), quest); });

		assert((Decode<CellGrid>(Data(-3, 4)) == CellGrid{ -3, 4, {} }));
		assert((Encode(CellGrid{ -3, 4, {} }) == Data(-3, 4)));
		assert((Decode<CellGrid>(Data(-3, 4, 1u)) == CellGrid{ -3, 4, 1 }));
		assert((Encode(CellGrid{ -3, 4, 1 }) == Data(-3, 4, 1u)));
		Refused([] { (void)Decode<CellGrid>(Data(-3)); });
		assert((Encode(FileStats{ 1.7f, 2, 0x801 }) == Data(1.7f, 2u, 0x801u)));
	}

	void TestPlacedDescriptions()
	{
		constexpr auto REFR = Sig("REFR");
		assert((Links(REFR, Sig("NAME"), Data(5u)) == Ids{ 5 }));
		assert((Links(REFR, Sig("XESP"), Data(5u, 1u)) == Ids{ 5 }));
		assert((Links(REFR, Sig("XTEL"), Data(5u, Placement{}, 1u)) == Ids{ 5 }));
		assert((Links(REFR, Sig("XLOC"), Data(50u, 5u, 1u, 0u, 0u)) == Ids{ 5 }));
		assert((Links(REFR, Sig("XPOD"), Data(5u, 6u)) == Ids{ 5, 6 }));
		assert((Links(REFR, Sig("XNDP"), Data(5u, 9u)) == Ids{ 5 }));
		assert((Links(REFR, Sig("XAPR"), Data(5u, 1.0f)) == Ids{ 5 }));
		assert((Links(REFR, Sig("XLKR"), Data(5u, 6u)) == Ids{ 5, 6 }) && "a keyword and a reference");
		assert((Links(REFR, Sig("XLKR"), Data(6u)) == Ids{ 6 }) && "an old one, without a keyword");
		Refused([] { (void)Links(REFR, Sig("XLKR"), Data(5u, 6u, 7u)); });
		// What's said at a patrol point: a topic, or a subtype's letters.
		assert((Links(REFR, Sig("PDTO"), Data(0u, 5u)) == Ids{ 5 }));
		assert((Links(REFR, Sig("PDTO"), Data(1u, "HELO")) == Ids{}));
		Refused([] { (void)Links(REFR, Sig("PDTO"), Data(2u, 5u)); });
		assert((Links(REFR, Sig("XLIG"), Bytes(16)) == Ids{}) && (Links(REFR, Sig("XLIG"), Bytes(20)) == Ids{}));
		Refused([] { (void)Links(REFR, Sig("XLIG"), Bytes(18)); });
		Refused([] { (void)Links(REFR, Sig("XRGD"), Bytes(29)); });
		Refused([] { (void)Links(REFR, Sig("XMRK"), Bytes(1)); });
		// Only ever seen as 0, so anything else isn't understood.
		assert((Links(REFR, Sig("XCZA"), Data(0u)) == Ids{}));
		Refused([] { (void)Links(REFR, Sig("XCZA"), Data(5u)); });
		assert(Says(Refused([] { (void)Links(REFR, Sig("XCHG"), Data(1.0f)); }), "no description of REFR's XCHG"));
		assert((Links(Sig("ACHR"), Sig("XHOR"), Data(5u)) == Ids{ 5 }));

		const Placement at{ 1, -2, 3, 0.5f, 0, -0.5f };
		assert(Decode<Placement>(Encode(at)) == at && Encode(at) == Data(1.0f, -2.0f, 3.0f, 0.5f, 0.0f, -0.5f));
		Refused([] { (void)Decode<Placement>(Bytes(20)); });
		assert((Decode<EnableParent>(Data(0x14u, 1u)) == EnableParent{ 0x14, EnableParent::kOpposite }));

		// A subrecord added goes where most plugins have it; what an old one's form version means isn't known.
		RecordCopy reference{ .header = { .signature = REFR, .formVersion = 40 } };
		reference.fields = { { Sig("NAME"), Data(5u) }, { Sig("DATA"), Encode(at) } };
		reference.Set(Sig("XSCL"), Data(2.0f));
		reference.Set(Sig("XESP"), Encode(EnableParent{ 0x14, 1 }));
		reference.Set(Sig("EDID"), Text("Here"));
		std::string order;
		for (const auto& field : reference.fields) order += FourCCString(field.signature) + " ";
		assert(order == "EDID NAME XESP XSCL DATA ");
		assert(Says(Refused([&] { reference.RaiseFormVersion(); }), "isn't known"));
	}

	void TestCopyChanges()
	{
		RecordCopy cell{ .header = { .signature = Sig("CELL"), .formVersion = 43 } };
		cell.fields = { { Sig("EDID"), Text("Here") }, { Sig("XCLC"), Data(0, 0) }, { Sig("MHDT"), Data(0.0f) }, { Sig("LTMP"), Data(0u) } };
		cell.Set(Sig("TVDT"), Bytes(684));
		assert(cell.fields[2].signature == Sig("TVDT") && "goes where its description has it");
		cell.Set(Sig("TVDT"), Bytes(684, 1));
		assert(cell.fields.size() == 5 && (*cell.Find(Sig("TVDT")))[0] == 1);
		cell.Remove(Sig("TVDT"));
		assert(!cell.Find(Sig("TVDT")));
		Refused([&] { cell.Set(Sig("ZZZZ"), {}); });

		// The old layout of the textures' hashes would be read as today's.
		RecordCopy old{ .header = { .signature = Sig("STAT"), .formVersion = 39 } };
		old.fields = { { Sig("MODL"), Text("a.nif") }, { Sig("MODT"), Bytes(24) }, { Sig("MODS"), Data(0u) } };
		old.RaiseFormVersion();
		assert(old.header.formVersion == kCurrentFormVersion && old.fields.size() == 2 && !old.Find(Sig("MODT")));
		RecordCopy recent{ .header = { .signature = Sig("STAT"), .formVersion = 40 } };
		recent.fields = { { Sig("MODT"), Bytes(12) } };
		recent.RaiseFormVersion();
		assert(recent.Find(Sig("MODT")));
		RecordCopy oldest{ .header = { .signature = Sig("STAT"), .formVersion = 14 } };
		oldest.fields = { { Sig("MODS"), Data(0u) } };
		assert(Says(Refused([&] { oldest.RaiseFormVersion(); }), "another layout"));
	}

	// ---- A load order

	struct Folder
	{
		fs::path path;
		std::map<std::string, Bytes> strings;

		Folder()
		{
			path = fs::temp_directory_path() / "tesworld-plugin-writer-tests";
			fs::remove_all(path);
			fs::create_directories(path);
		}
		~Folder()
		{
			std::error_code ignored;
			fs::remove_all(path, ignored);
		}

		void Write(const std::string& a_name, PluginBuilder& a_builder) const { platform::WriteFileBytes(path / a_name, a_builder.Take()); }

		LoadOrder Open(const std::vector<std::string>& a_names) const
		{
			std::vector<LoadOrderEntry> entries;
			for (const auto& name : a_names) entries.push_back({ .path = path / name, .pluginName = name });
			return LoadOrder(PrepareLoadOrder(std::move(entries)), { .readStrings = [this](const std::string& a_path) {
				const auto found = strings.find(a_path);
				return found == strings.end() ? std::nullopt : std::optional(found->second);
			} });
		}
	};

	void Header(PluginBuilder& a_builder, std::uint32_t a_flags, const std::vector<std::string>& a_masters)
	{
		a_builder.BeginRecord({ .signature = kFileHeader, .flags = a_flags });
		a_builder.Add(Sig("HEDR"), Encode(FileStats{}));
		for (const auto& master : a_masters) {
			a_builder.Add(Sig("MAST"), Text(master));
			a_builder.Add(Sig("DATA"), Bytes(8));
		}
		a_builder.EndRecord();
	}

	void Record(PluginBuilder& a_builder, RecordHeader a_header, const std::vector<RecordCopy::Field>& a_fields)
	{
		a_builder.BeginRecord(a_header);
		for (const auto& field : a_fields) a_builder.Add(field.signature, field.data);
		a_builder.EndRecord();
	}

	Bytes Strings(std::uint32_t a_id, std::string_view a_text) { return Data(1u, static_cast<std::uint32_t>(a_text.size() + 1), a_id, 0u, a_text, '\0'); }

	// Base.esm (localized), Other.esm, Light.esl, then Mod.esp, whose masters are in another order than loaded.
	void WriteOrder(Folder& a_folder)
	{
		PluginBuilder base;
		Header(base, flag::Master | flag::Localized, {});
		base.BeginGroup({ .label = Sig("DOOR") });
		Record(base, { .signature = Sig("DOOR"), .formID = 0x900 }, { { Sig("EDID"), Text("Door") }, { Sig("FULL"), Data(0x77u) }, { Sig("SNAM"), Data(0x901u) } });
		Record(base, { .signature = Sig("DOOR"), .formID = 0x902 }, { { Sig("FULL"), Data(0x78u) } });   // a text that isn't there
		Record(base, { .signature = Sig("DOOR"), .formID = 0x903 }, { { Sig("FULL"), Data(0u) } });
		base.EndGroup();
		base.BeginGroup({ .label = Sig("WRLD") });
		Record(base, { .signature = Sig("WRLD"), .formID = 0x3C }, { { Sig("EDID"), Text("Tamriel") }, { Sig("NAM0"), Data(-10.0f, -10.0f) }, { Sig("NAM9"), Data(10.0f, 10.0f) }, { Sig("OFST"), Bytes(8) } });
		base.BeginGroup({ .label = 0x3C, .type = GroupType::WorldChildren });
		Record(base, { .signature = Sig("CELL"), .flags = flag::Persistent, .formID = 0xD74 }, { { Sig("DATA"), Data(std::uint16_t{ 0 }) } });
		base.BeginGroup({ .label = 0xFFFFFFFFu, .type = GroupType::ExteriorBlock });
		base.BeginGroup({ .label = 0xFFFFFFFFu, .type = GroupType::ExteriorSubBlock });
		Record(base, { .signature = Sig("CELL"), .formID = 0xA00 }, { { Sig("DATA"), Data(std::uint16_t{ 2 }) }, { Sig("XCLC"), Data(-1, -1, 0u) } });
		for (int i = 0; i < 4; ++i) base.EndGroup();
		a_folder.Write("Base.esm", base);
		a_folder.strings["strings\\base_english.strings"] = Strings(0x77, "Oak Door");

		PluginBuilder other;
		Header(other, flag::Master, { "Base.esm" });
		other.BeginGroup({ .label = Sig("STAT") });
		Record(other, { .signature = Sig("STAT"), .formID = 0x01000801 }, { { Sig("EDID"), Text("Rock") }, { Sig("DNAM"), Data(90.0f, 0x01000802u) } });
		Record(other, { .signature = Sig("STAT"), .flags = flag::Deleted, .formID = 0x01000803 }, {});
		Record(other, { .signature = Sig("STAT"), .formID = 0x01000804 }, { { Sig("ZZZZ"), Data(1u) } });
		other.EndGroup();
		a_folder.Write("Other.esm", other);

		PluginBuilder light;
		Header(light, flag::Light, { "Base.esm" });
		light.BeginGroup({ .label = Sig("STAT") });
		Record(light, { .signature = Sig("STAT"), .formID = 0x01000805 }, { { Sig("DNAM"), Data(90.0f, 0x01000806u) } });
		light.EndGroup();
		a_folder.Write("Light.esl", light);

		PluginBuilder mod;
		Header(mod, 0, { "Base.esm", "Light.esl", "Other.esm" });
		mod.BeginGroup({ .label = Sig("STAT") });
		// Links: Other.esm's 802 through the third master, then its own, then Light.esl's.
		Record(mod, { .signature = Sig("STAT"), .formID = 0x02000801 }, { { Sig("EDID"), Text("Rock") }, { Sig("DNAM"), Data(45.0f, 0x03000900u) } });
		Record(mod, { .signature = Sig("STAT"), .formID = 0x03000900 }, { { Sig("DNAM"), Data(45.0f, 0x01000806u) } });
		mod.EndGroup();
		mod.BeginGroup({ .label = Sig("WRLD") });
		Record(mod, { .signature = Sig("WRLD"), .flags = flag::PartialForm, .formID = 0x3C }, { { Sig("NAM0"), Data(-20.0f, 5.0f) }, { Sig("NAM9"), Data(5.0f, 20.0f) } });
		mod.BeginGroup({ .label = 0x3C, .type = GroupType::WorldChildren });
		mod.BeginGroup({ .label = 0xFFFFFFFFu, .type = GroupType::ExteriorBlock });
		mod.BeginGroup({ .label = 0xFFFFFFFFu, .type = GroupType::ExteriorSubBlock });
		Record(mod, { .signature = Sig("CELL"), .flags = flag::PartialForm, .formID = 0xA00 }, {});
		for (int i = 0; i < 4; ++i) mod.EndGroup();
		a_folder.Write("Mod.esp", mod);
	}

	const std::vector<std::string> kOrder{ "Base.esm", "Other.esm", "Light.esl", "Mod.esp" };

	void TestLoadOrder()
	{
		Folder folder;
		WriteOrder(folder);
		const auto order = folder.Open(kOrder);
		assert(order.FileName(0) == "Base.esm" && order.Entries()[0].pluginName == "base.esm");

		const auto rock = *order.Find("OTHER.esm", 0x801);
		assert(rock.value == 0x01000801 && order.Versions(rock).size() == 2 && order.TypeOf(rock) == Sig("STAT"));
		assert(!order.Find("other.esm", 0x999) && !order.Find("none.esm", 0x801));
		const auto light = *order.Find("Light.esl", 0x805);
		assert((light.value >> 24) == 0xFE && *order.PluginOf(light) == 2);
		assert(!order.PluginOf(FormID{ 0x30000800 }) && !order.PluginOf(FormID{ 0xFE050800 }));

		const auto copy = order.Copy(rock);
		assert(copy.header.formID == rock.value && U32(*copy.Find(Sig("DNAM")), 4) == 0x02000900 && "Mod.esp's own, in the third full place");
		const auto first = order.Copy(order.Versions(rock)[0]);
		assert(U32(*first.Find(Sig("DNAM")), 4) == 0x01000802);
		const auto mine = order.Copy(*order.Find("mod.esp", 0x900));
		assert(U32(*mine.Find(Sig("DNAM")), 4) == ((light.value & 0xFFFFF000u) | 0x806));
		assert(Says(Refused([&] { (void)order.Copy(FormID{ 0x01000803 }); }), "deleted"));
		assert(Says(Refused([&] { (void)order.Copy(FormID{ 0x01000804 }); }), "STAT 01000804 of other.esm"));
		assert(Says(Refused([&] { (void)order.Copy(FormID{ 0x01000999 }); }), "no record"));

		// Text comes out of the strings file.
		assert(*order.Copy(FormID{ 0x900 }).Find(Sig("FULL")) == Text("Oak Door"));
		assert(Says(Refused([&] { (void)order.Copy(FormID{ 0x902 }); }), "no string 120"));
		assert(*order.Copy(FormID{ 0x903 }).Find(Sig("FULL")) == Text(""));

		// Partial forms: a worldspace's widens the bounds, a cell's adds nothing.
		const auto world = order.Copy(FormID{ 0x3C });
		assert((world.header.flags & flag::PartialForm) == 0 && *world.Find(Sig("EDID")) == Text("Tamriel") && !world.Find(Sig("OFST")));
		assert(*world.Find(Sig("NAM0")) == Data(-20.0f, -10.0f) && *world.Find(Sig("NAM9")) == Data(10.0f, 20.0f));
		const auto cell = order.Copy(FormID{ 0xA00 });
		assert((cell.header.flags & flag::PartialForm) == 0 && cell.Find(Sig("XCLC")));
		assert(order.WorldOf(order.Versions(FormID{ 0xA00 }).back())->value == 0x3C);

		// A strings file that's cut short is an error, not a crash.
		Folder& damaged = folder;
		damaged.strings["strings\\base_english.strings"].resize(14);
		const auto again = damaged.Open(kOrder);
		assert(Says(Refused([&] { (void)again.Copy(FormID{ 0x900 }); }), "damaged strings file"));
		assert(Says(Refused([&] { (void)folder.Open({ "Other.esm" }); }), ""));
	}

	// ---- Writing

	RecordCopy CellAt(std::uint32_t a_objectID, std::int32_t a_x, std::int32_t a_y)
	{
		RecordCopy cell{ .header = { .signature = Sig("CELL"), .formID = OwnFormID(a_objectID).value } };
		cell.fields = { { Sig("DATA"), Data(std::uint16_t{ 2 }) }, { Sig("XCLC"), Encode(CellGrid{ a_x, a_y, 0 }) } };
		return cell;
	}

	std::string Sound(const Bytes& a_bytes)
	{
		const auto problems = CheckPlugin(a_bytes);
		return problems.empty() ? std::string() : problems.front();
	}

	void TestOutput()
	{
		Folder folder;
		WriteOrder(folder);
		const auto order = folder.Open(kOrder);

		const auto fill = [&](OutputPlugin& a_output, bool a_backwards) {
			std::vector<RecordCopy> records{ order.Copy(FormID{ 0x01000801 }), order.Copy(*order.Find("mod.esp", 0x900)), order.Copy(FormID{ 0x3C }) };
			RecordCopy own{ .header = { .signature = Sig("STAT"), .formID = OwnFormID(0x810).value } };
			own.fields = { { Sig("EDID"), Text("Mine") }, { Sig("DNAM"), Data(0.0f, OwnFormID(0x810).value) } };
			records.push_back(own);
			std::vector<RecordCopy> cells{ order.Copy(FormID{ 0xA00 }), order.Copy(FormID{ 0xD74 }), CellAt(0x811, -33, 8), CellAt(0x812, 0, 0), CellAt(0x813, 7, 7), CellAt(0x814, 8, 0) };
			if (a_backwards) {
				std::ranges::reverse(records);
				std::ranges::reverse(cells);
			}
			for (auto& cell : cells) a_output.AddCell(std::move(cell), FormID{ 0x3C });
			for (auto& record : records) a_output.Add(std::move(record));
		};
		OutputPlugin output(order, { .light = true, .author = "me", .description = "what it is" });
		fill(output, false);
		assert(output.Size() == 10 && output.Contains(FormID{ 0x3C }) && !output.Contains(FormID{ 0x3D }));
		const auto bytes = output.Build();
		assert(Sound(bytes).empty());
		OutputPlugin backwards(order, { .light = true, .author = "me", .description = "what it is" });
		fill(backwards, true);
		assert(backwards.Build() == bytes && "the same records give the same file");

		const PluginTree tree(bytes);
		const auto nodes = tree.Nodes();
		const auto header = tree.Open(nodes[0]);
		std::vector<std::string> masters;
		for (const auto& subrecord : header.Subrecords()) {
			if (subrecord.signature == Sig("MAST")) masters.emplace_back(reinterpret_cast<const char*>(subrecord.data.data()));
		}
		assert((masters == std::vector<std::string>{ "Base.esm", "Other.esm", "Light.esl", "Mod.esp" }) && "those used, in load order");
		const auto stats = Decode<FileStats>(header.Find(Sig("HEDR"))->data);
		assert(stats.records == nodes.size() - 1 && stats.nextObjectID == 0x815);

		std::vector<std::uint32_t> ids;
		std::vector<std::pair<int, std::uint32_t>> groups;
		for (const auto& node : nodes.subspan(1)) {
			if (node.isGroup) groups.emplace_back(static_cast<int>(tree.Group(node).type), tree.Group(node).label);
			else ids.push_back(tree.Record(node).formID);
		}
		// The persistent cell, then blocks: (0,0) with its sub-blocks (0,0) and (1,0), (-1,-1), (-2,0).
		assert((ids == Ids{ 0x01000801, 0x03000900, 0x04000810, 0x3C, 0xD74, 0x04000812, 0x04000813, 0x04000814, 0x04000811, 0xA00 }));
		assert((groups == std::vector<std::pair<int, std::uint32_t>>{ { 0, Sig("STAT") }, { 0, Sig("WRLD") }, { 1, 0x3C }, { 4, 0 }, { 5, 0 }, { 5, 0x00010000 },
			{ 4, 0xFFFE0000 }, { 5, 0xFFFB0001 }, { 4, 0xFFFFFFFF }, { 5, 0xFFFFFFFF } }));

		// Read as another plugin of the order, every copy comes back as it went in.
		WritePlugin(folder.path / "Out.esp", bytes);
		assert(!fs::exists(folder.path / "Out.esp.tmp"));
		auto names = kOrder;
		names.push_back("Out.esp");
		const auto after = folder.Open(names);
		for (const std::uint32_t id : { 0x01000801u, 0x02000900u, 0x3Cu, 0xA00u, 0xD74u }) {
			const auto before = order.Copy(FormID{ id });
			const auto written = after.Copy(FormID{ id });
			assert(after.Versions(FormID{ id }).back().plugin == 4);
			assert(before.header.flags == written.header.flags && before.header.formVersion == written.header.formVersion && before.fields.size() == written.fields.size());
			for (std::size_t i = 0; i < before.fields.size(); ++i) {
				assert(before.fields[i].signature == written.fields[i].signature && before.fields[i].data == written.fields[i].data);
			}
		}
	}

	void TestRefusals()
	{
		Folder folder;
		WriteOrder(folder);
		const auto order = folder.Open(kOrder);
		const auto stat = [](std::uint32_t a_id, std::uint32_t a_link) {
			RecordCopy record{ .header = { .signature = Sig("STAT"), .formID = a_id } };
			record.fields = { { Sig("DNAM"), Data(0.0f, a_link) } };
			return record;
		};
		const auto refuse = [&](bool a_light, RecordCopy a_record) {
			return Refused([&] {
				OutputPlugin output(order, { .light = a_light });
				output.Add(std::move(a_record));
				(void)output.Build();
			});
		};
		assert(Says(refuse(false, stat(OwnFormID(0x7FF).value, 0)), "outside"));
		assert(Says(refuse(true, stat(OwnFormID(0x1000).value, 0)), "outside"));
		assert(Says(refuse(false, stat(0x40000800, 0)), "no loaded plugin"));
		assert(Says(refuse(false, stat(OwnFormID(0x800).value, 0x40000800)), "no loaded plugin"));
		assert(Says(refuse(false, stat(OwnFormID(0x800).value, OwnFormID(0x801).value)), "doesn't have"));
		assert(Says(refuse(false, RecordCopy{ .header = { .signature = Sig("WEAP"), .formID = OwnFormID(0x800).value } }), "no description"));
		assert(Says(refuse(false, CellAt(0x800, 0, 0)), "AddCell"));
		assert(Says(Refused([&] {
			OutputPlugin output(order);
			output.Add(stat(OwnFormID(0x800).value, 0));
			output.Add(stat(OwnFormID(0x800).value, 0));
		}), "already"));
		assert(Says(Refused([&] {
			OutputPlugin output(order);
			output.AddCell(CellAt(0x800, 0, 0), FormID{ 0x3C });
			(void)output.Build();
		}), "isn't in the plugin"));

		// The check finds what the writer wouldn't do.
		OutputPlugin output(order);
		output.Add(order.Copy(FormID{ 0x3C }));
		output.AddCell(CellAt(0x800, 0, 0), FormID{ 0x3C });
		const auto good = output.Build();
		assert(Sound(good).empty());
		const auto broken = [&](std::size_t a_node, std::size_t a_offset, std::uint32_t a_value) {
			auto bytes = good;
			const PluginTree tree(good);
			std::memcpy(bytes.data() + tree.Nodes()[a_node].offset + a_offset, &a_value, 4);
			return Sound(bytes);
		};
		// Nodes: TES4, the WRLD group, the world, its children, block, sub-block, cell.
		assert(Says(broken(0, 24 + 6 + 4, 99), "HEDR counts 99"));
		assert(Says(broken(6, 12, 0x05000800), "no such master"));
		assert(Says(broken(6, 12, 0x3C), "twice"));
		assert(Says(broken(6, 12, 0x01000900), "next ID"));
		assert(Says(broken(5, 8, 1), "wrong block"));
		assert(Says(broken(3, 8, 0x3D), "don't follow"));
		auto cut = good;
		cut.pop_back();
		assert(!Sound(cut).empty());

		// A file that isn't sound leaves the last one in place.
		const auto path = folder.path / "Kept.esp";
		WritePlugin(path, good);
		Refused([&] { WritePlugin(path, cut); });
		assert(platform::ReadFileBytes(path) == good);
		Refused([&] { WritePlugin(folder.path / "no such folder" / "a.esp", good); });
	}
}

int main()
{
	TestDescriptions();
	TestPlacedDescriptions();
	TestCopyChanges();
	TestLoadOrder();
	TestOutput();
	TestRefusals();
	std::cout << "plugin writer tests passed\n";
	return 0;
}
