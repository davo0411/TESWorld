#pragma once

#include "tesworld/PluginRecords.h"

#include <algorithm>
#include <cstring>
#include <type_traits>

// The language subrecords are described in. A layout is a list of parts, each of which can walk over its bytes; parts
// bound to a struct's fields can also read and write them.
namespace tesworld::plugin::layout
{
	// A signature as a template argument.
	struct Name
	{
		FourCC value;
		consteval Name(const char (&a_text)[5]) : value(MakeFourCC(a_text[0], a_text[1], a_text[2], a_text[3])) {}
	};

	struct Cursor
	{
		std::span<const std::uint8_t> data;
		std::size_t at{ 0 };

		[[nodiscard]] std::size_t Left() const { return data.size() - at; }
		[[nodiscard]] bool Skip(std::size_t a_size)
		{
			if (Left() < a_size) return false;
			at += a_size;
			return true;
		}
		template <class T>
		[[nodiscard]] bool Read(T& a_value)
		{
			static_assert(std::is_arithmetic_v<T>);
			if (Left() < sizeof(T)) return false;
			std::memcpy(&a_value, data.data() + at, sizeof(T));
			at += sizeof(T);
			return true;
		}
	};

	template <class T>
	void Append(std::vector<std::uint8_t>& a_bytes, const T& a_value)
	{
		static_assert(std::is_arithmetic_v<T>);
		const auto* first = reinterpret_cast<const std::uint8_t*>(&a_value);
		a_bytes.insert(a_bytes.end(), first, first + sizeof(a_value));
	}

	// ---- Parts

	// Bytes that hold no FormID. Says so: using it is a claim.
	template <std::size_t Size>
	struct Bytes
	{
		static bool Walk(Cursor& a_cursor, const SubrecordVisitor&) { return a_cursor.Skip(Size); }
	};

	// Bytes that have only ever been seen as 0, so nobody knows what they'd hold: anything else is refused.
	template <std::size_t Size>
	struct Zeros
	{
		static bool Walk(Cursor& a_cursor, const SubrecordVisitor&)
		{
			const auto at = a_cursor.at;
			return a_cursor.Skip(Size) && std::ranges::all_of(a_cursor.data.subspan(at, Size), [](std::uint8_t a_byte) { return a_byte == 0; });
		}
	};

	// Any number of such bytes, to the end: text, hashes, arrays of numbers.
	struct Rest
	{
		static bool Walk(Cursor& a_cursor, const SubrecordVisitor&) { return a_cursor.Skip(a_cursor.Left()); }
	};

	struct Link
	{
		static bool Walk(Cursor& a_cursor, const SubrecordVisitor& a_visitor)
		{
			const auto at = a_cursor.at;
			if (!a_cursor.Skip(sizeof(std::uint32_t))) return false;
			a_visitor.link(at);
			return true;
		}
	};

	// Text or bytes after their length.
	template <class Length>
	struct Sized
	{
		static bool Walk(Cursor& a_cursor, const SubrecordVisitor&)
		{
			Length length{};
			return a_cursor.Read(length) && a_cursor.Skip(length);
		}
	};

	template <class... Parts>
	bool WalkAll(Cursor& a_cursor, const SubrecordVisitor& a_visitor) { return (Parts::Walk(a_cursor, a_visitor) && ...); }

	// The parts, as many times as a count before them says.
	template <class Count, class... Parts>
	struct Counted
	{
		static bool Walk(Cursor& a_cursor, const SubrecordVisitor& a_visitor)
		{
			Count count{};
			if (!a_cursor.Read(count)) return false;
			for (Count i = 0; i < count; ++i) {
				if (!WalkAll<Parts...>(a_cursor, a_visitor)) return false;
			}
			return true;
		}
	};

	// The parts, over and over to the end.
	template <class... Parts>
	struct Each
	{
		static bool Walk(Cursor& a_cursor, const SubrecordVisitor& a_visitor)
		{
			while (a_cursor.Left() != 0) {
				if (!WalkAll<Parts...>(a_cursor, a_visitor)) return false;
			}
			return true;
		}
	};

	// Parts that older records end before.
	template <class... Parts>
	struct Tail
	{
		static bool Walk(Cursor& a_cursor, const SubrecordVisitor& a_visitor)
		{
			return a_cursor.Left() == 0 || WalkAll<Parts...>(a_cursor, a_visitor);
		}
	};

	// One field of a struct; an optional one is a tail.
	template <auto Member>
	struct Field;
	template <class T, class M, M T::*Member>
	struct Field<Member>
	{
		static bool Walk(Cursor& a_cursor, const SubrecordVisitor&)
		{
			T value{};
			return Read(a_cursor, value);
		}
		static bool Read(Cursor& a_cursor, T& a_value)
		{
			if constexpr (std::is_arithmetic_v<M>) {
				return a_cursor.Read(a_value.*Member);
			} else {
				if (a_cursor.Left() == 0) return true;
				return a_cursor.Read((a_value.*Member).emplace());
			}
		}
		static void Write(std::vector<std::uint8_t>& a_bytes, const T& a_value)
		{
			if constexpr (std::is_arithmetic_v<M>) Append(a_bytes, a_value.*Member);
			else if (a_value.*Member) Append(a_bytes, *(a_value.*Member));
		}
	};

	// A field that's a FormID.
	template <auto Member>
	struct LinkField : Field<Member>
	{
		static bool Walk(Cursor& a_cursor, const SubrecordVisitor& a_visitor) { return Link::Walk(a_cursor, a_visitor); }
	};

	// ---- Payloads

	template <class... Parts>
	struct Payload
	{
		static bool Walk(std::span<const std::uint8_t> a_data, const SubrecordVisitor& a_visitor)
		{
			Cursor cursor{ a_data };
			return WalkAll<Parts...>(cursor, a_visitor) && cursor.Left() == 0;
		}
		template <class T>
		static bool Read(std::span<const std::uint8_t> a_data, T& a_value)
		{
			Cursor cursor{ a_data };
			return (Parts::Read(cursor, a_value) && ...) && cursor.Left() == 0;
		}
		template <class T>
		static std::vector<std::uint8_t> Write(const T& a_value)
		{
			std::vector<std::uint8_t> bytes;
			(Parts::Write(bytes, a_value), ...);
			return bytes;
		}
	};

	template <Name Signature, class... Parts>
	consteval SubrecordDescription Sub() { return { .signature = Signature.value, .walk = &Payload<Parts...>::Walk }; }

	// The same for a payload described by a struct's layout.
	template <Name Signature, class Described>
	consteval SubrecordDescription SubOf() { return { .signature = Signature.value, .walk = &Described::Walk }; }

	template <Name Signature>
	consteval SubrecordDescription Localized() { return { .signature = Signature.value, .walk = &Payload<Rest>::Walk, .localized = true }; }

	consteval SubrecordDescription Since(std::uint16_t a_version, Older a_older, SubrecordDescription a_description)
	{
		a_description.since = a_version;
		a_description.older = a_older;
		return a_description;
	}
}
