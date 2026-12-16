#undef NDEBUG
#include "tesworld/PluginTree.h"

#include <zlib.h>

#include <cassert>
#include <cstring>
#include <iostream>
#include <stdexcept>

using namespace tesworld;
using namespace tesworld::plugin;

namespace
{
	using Bytes = std::vector<std::uint8_t>;

	constexpr auto EDID = MakeFourCC('E', 'D', 'I', 'D');
	constexpr auto STAT = MakeFourCC('S', 'T', 'A', 'T');
	constexpr auto WRLD = MakeFourCC('W', 'R', 'L', 'D');
	constexpr auto CELL = MakeFourCC('C', 'E', 'L', 'L');
	constexpr auto REFR = MakeFourCC('R', 'E', 'F', 'R');

	Bytes Text(const char* a_text) { return Bytes(a_text, a_text + std::strlen(a_text) + 1); }

	void U32At(Bytes& a_bytes, std::size_t a_offset, std::uint32_t a_value) { std::memcpy(a_bytes.data() + a_offset, &a_value, 4); }

	Bytes Packed(const Bytes& a_data)
	{
		auto size = compressBound(static_cast<uLong>(a_data.size()));
		Bytes result(size + 4);
		U32At(result, 0, static_cast<std::uint32_t>(a_data.size()));
		assert(compress2(result.data() + 4, &size, a_data.data(), static_cast<uLong>(a_data.size()), 9) == Z_OK);
		result.resize(size + 4);
		return result;
	}

	template <class Call>
	std::uint64_t Refused(Call a_call)
	{
		try {
			a_call();
		} catch (const FormatError& error) {
			return error.Offset();
		}
		assert(false && "should have been refused");
		return 0;
	}

	void Simple(PluginBuilder& a_builder, FourCC a_type, std::uint32_t a_id, const char* a_name)
	{
		a_builder.BeginRecord({ .signature = a_type, .formID = a_id });
		a_builder.Add(EDID, Text(a_name));
		a_builder.EndRecord();
	}

	// One of each container: a top group, a world down to a reference, an empty group, a compressed record, a long
	// subrecord, a needless XXXX, and stamps in every header.
	Bytes Everything()
	{
		PluginBuilder b;
		b.BeginRecord({ .signature = kFileHeader, .flags = flag::Master, .revision = 7, .formVersion = 43, .revision2 = 9 });
		b.Add(MakeFourCC('H', 'E', 'D', 'R'), Bytes(12));
		b.EndRecord();

		b.BeginGroup({ .label = STAT, .stamp = 0x1234, .stamp2 = 5 });
		Simple(b, STAT, 0x800, "Rock");
		b.BeginRecord({ .signature = STAT, .formID = 0x801 });
		b.Add(EDID, Bytes(70'000, 'x'));
		const auto small = Text("small");
		b.Add(Subrecord{ MakeFourCC('M', 'O', 'D', 'L'), small, true, 17 });
		b.Add(MakeFourCC('M', 'O', 'D', 'T'), {});
		b.EndRecord();
		Bytes contents{ 'E', 'D', 'I', 'D', 4, 0, 'b', 'i', 'g', 0 };
		b.AddStored({ .signature = STAT, .flags = flag::Compressed, .formID = 0x802 }, Packed(contents));
		b.AddStored({ .signature = STAT, .flags = flag::Deleted, .formID = 0x803 }, {});
		b.EndGroup();

		b.BeginGroup({ .label = WRLD });
		Simple(b, WRLD, 0x810, "World");
		b.BeginGroup({ .label = 0x810, .type = GroupType::WorldChildren });
		b.BeginGroup({ .label = 0, .type = GroupType::ExteriorBlock });
		b.BeginGroup({ .label = 0, .type = GroupType::ExteriorSubBlock });
		Simple(b, CELL, 0x811, "Cell");
		b.BeginGroup({ .label = 0x811, .type = GroupType::CellChildren });
		b.BeginGroup({ .label = 0x811, .type = GroupType::CellTemporary });
		Simple(b, REFR, 0x812, "Ref");
		for (int i = 0; i < 6; ++i) b.EndGroup();

		b.BeginGroup({ .label = CELL });
		b.EndGroup();
		assert(b.Count() == 15);
		return b.Take();
	}

	void RoundTrip()
	{
		const auto bytes = Everything();
		const PluginTree file(bytes);
		assert(Rebuild(file) == bytes);

		const auto nodes = file.Nodes();
		assert(nodes.size() == 16 && !nodes[0].isGroup && nodes[1].isGroup);
		assert(nodes[0].end == 1 && nodes[1].end == 6 && nodes[6].end == 15 && nodes[15].end == 16);
		const auto header = file.Record(nodes[0]);
		assert(header == (RecordHeader{ kFileHeader, flag::Master, 0, 7, 43, 9 }));
		assert(file.Group(nodes[1]) == (GroupHeader{ STAT, GroupType::Top, 0x1234, 5 }));

		const auto longOne = file.Open(nodes[3]);
		assert(longOne.Subrecords().size() == 3);
		assert(longOne.Subrecords()[0].data.size() == 70'000 && longOne.Subrecords()[0].longSize);
		assert(longOne.Subrecords()[1].longSize && longOne.Subrecords()[1].shortSize == 17 && longOne.Subrecords()[1].data.size() == 6);
		assert(longOne.Subrecords()[2].data.empty());

		auto packed = file.Open(nodes[4]);
		const auto moved = std::move(packed);   // the data stays where the subrecords point
		assert(moved.Find(EDID) != nullptr && moved.Find(EDID)->data.size() == 4 && moved.Find(EDID)->data[0] == 'b');
		assert(moved.Find(STAT) == nullptr);
		assert(file.Open(nodes[5]).Subrecords().empty());
	}

	// Every file cut short, and every header byte made absurd, is refused or read; never read past.
	void Damage()
	{
		const auto whole = Everything();
		const auto headerEnd = std::size_t{ 24 + 18 };
		std::size_t topEnds = 0;
		for (std::size_t size = 0; size < whole.size(); size += size < 400 || size + 1500 > whole.size() ? 1 : 997) {
			const Bytes cut(whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(size));   // its own allocation, so a sanitizer sees an overrun
			try {
				const PluginTree file(cut);
				(void)Rebuild(file);
				++topEnds;
			} catch (const FormatError&) {}
		}
		assert(topEnds == 3);   // after TES4, the statics and the world: the ends of whole groups

		for (std::size_t i = 0; i < whole.size(); i += i < 400 || i + 1500 > whole.size() ? 1 : 997) {
			for (const auto value : { std::uint8_t{ 0x00 }, std::uint8_t{ 0x01 }, std::uint8_t{ 0x7F }, std::uint8_t{ 0xFF } }) {
				auto bytes = whole;
				bytes[i] = value;
				try {
					const PluginTree file(bytes);
					assert(Rebuild(file) == bytes);
				} catch (const FormatError&) {}
			}
		}

		assert(Refused([] { PluginTree{ {} }; }) == 0);
		assert(Refused([&] { PluginTree{ std::span(whole).subspan(headerEnd) }; }) == 0);

		auto bytes = whole;
		U32At(bytes, headerEnd + 4, 23);                     // a group smaller than its header
		assert(Refused([&] { PluginTree{ bytes }; }) == headerEnd);
		bytes = whole;
		U32At(bytes, headerEnd + 12, 8);                     // persistent references outside a cell
		assert(Refused([&] { PluginTree{ bytes }; }) == headerEnd);
		bytes = whole;
		U32At(bytes, headerEnd + 12, 0xFFFFFFFF);
		assert(Refused([&] { PluginTree{ bytes }; }) == headerEnd);
		bytes = whole;
		U32At(bytes, headerEnd + 24 + 4, 0x7FFFFFFF);        // a record larger than its group
		assert(Refused([&] { PluginTree{ bytes }; }) == headerEnd + 24);
		bytes = whole;
		bytes.insert(bytes.end(), whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(headerEnd));
		assert(Refused([&] { PluginTree{ bytes }; }) == whole.size());
	}

	void Contents(const Bytes& a_contents, std::uint32_t a_flags, bool a_valid)
	{
		PluginBuilder b;
		b.AddStored({ .signature = kFileHeader }, {});
		b.BeginGroup({ .label = STAT });
		b.AddStored({ .signature = STAT, .flags = a_flags, .formID = 0x800 }, a_contents);
		b.EndGroup();
		const auto bytes = b.Take();
		const PluginTree file(bytes);
		if (a_valid) (void)file.Open(file.Nodes()[2]);
		else (void)Refused([&] { (void)file.Open(file.Nodes()[2]); });
	}

	void DamagedContents()
	{
		Contents({ 'E', 'D', 'I', 'D', 1, 0, 0 }, 0, true);
		Contents({ 'E', 'D', 'I', 'D', 2, 0, 0 }, 0, false);
		Contents({ 'E', 'D', 'I', 'D', 1, 0, 0, 0 }, 0, false);
		Contents({ 'E', 'D', 'I' }, 0, false);
		Contents({ 'X', 'X', 'X', 'X', 4, 0, 1, 0, 0, 0 }, 0, false);
		Contents({ 'X', 'X', 'X', 'X', 2, 0, 1, 0, 'E', 'D', 'I', 'D', 0, 0, 0 }, 0, false);
		Contents({ 'X', 'X', 'X', 'X', 4, 0, 4, 0, 0, 0, 'X', 'X', 'X', 'X', 4, 0, 0, 0, 0, 0 }, 0, false);
		Contents({ 'X', 'X', 'X', 'X', 4, 0, 0xFF, 0xFF, 0xFF, 0xFF, 'E', 'D', 'I', 'D', 0, 0 }, 0, false);

		const auto good = Packed({ 'E', 'D', 'I', 'D', 1, 0, 0 });
		Contents(good, flag::Compressed, true);
		Contents(Packed({}), flag::Compressed, true);
		Contents(Packed({ 'E', 'D', 'I', 'D', 2, 0, 0 }), flag::Compressed, false);
		Contents({ 1, 0, 0 }, flag::Compressed, false);
		for (int damage = 0; damage < 5; ++damage) {
			auto bad = good;
			if (damage == 0) ++bad[0];
			if (damage == 1) --bad[0];
			if (damage == 2) bad.pop_back();
			if (damage == 3) bad.push_back(0);
			if (damage == 4) U32At(bad, 0, 0xFFFFFFFF);   // refused before it's allocated
			Contents(bad, flag::Compressed, false);
		}
	}

	void BuilderMisuse()
	{
		const auto misuse = [](auto a_call) {
			PluginBuilder b;
			try {
				a_call(b);
			} catch (const std::logic_error&) {
				return;
			}
			assert(false && "should have been refused");
		};
		misuse([](PluginBuilder& b) { b.BeginGroup({}); });
		misuse([](PluginBuilder& b) { b.BeginRecord({ .signature = STAT }); });
		misuse([](PluginBuilder& b) { b.Add(EDID, {}); });
		misuse([](PluginBuilder& b) { b.BeginRecord({ .signature = kFileHeader, .flags = flag::Compressed }); });
		misuse([](PluginBuilder& b) { b.BeginRecord({ .signature = kFileHeader }); (void)b.Take(); });
		misuse([](PluginBuilder& b) { b.AddStored({ .signature = kFileHeader }, {}); b.AddStored({ .signature = STAT }, {}); });
		misuse([](PluginBuilder& b) { b.AddStored({ .signature = kFileHeader }, {}); b.BeginGroup({}); (void)b.Take(); });
		misuse([](PluginBuilder& b) { b.AddStored({ .signature = kFileHeader }, {}); b.EndGroup(); });
	}
}

int main()
{
	RoundTrip();
	Damage();
	DamagedContents();
	BuilderMisuse();
	std::cout << "plugin tree tests passed\n";
}
