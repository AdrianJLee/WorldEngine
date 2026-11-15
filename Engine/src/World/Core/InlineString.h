#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <type_traits>

namespace World
{
	// ---------------------------------------------------------------------------
	//
	//
	//
	// ---------------------------------------------------------------------------
	template <std::size_t N>
	class InlineString
	{
	public:
		static_assert(N >= 8, "InlineString capacity is too small (need at least a few characters)");
		static_assert(N % 4 == 0, "InlineString<N>: N must be a multiple of 4 so sizeof == 4 + N");

		InlineString() { Data[0] = '\0'; }

		InlineString(std::string_view text) { AssignUnchecked(text); }
		InlineString(const char* text) { AssignUnchecked(text ? std::string_view(text) : std::string_view()); }

		static constexpr std::size_t Capacity() { return N - 1; }

		std::size_t Size() const { return m_Length; }
		bool Empty() const { return m_Length == 0; }
		const char* CStr() const { return Data; }
		std::string_view View() const { return std::string_view(Data, m_Length); }

		bool Assign(std::string_view text)
		{
			if (text.size() > Capacity())
			{
				AssignUnchecked(text);
				return false;
			}
			AssignUnchecked(text);
			return true;
		}

		bool Append(std::string_view text)
		{
			const std::size_t room = Capacity() - m_Length;
			if (text.size() > room)
			{
				AppendUnchecked(text.substr(0, room));
				return false;
			}
			AppendUnchecked(text);
			return true;
		}

		void Clear()
		{
			m_Length = 0;
			Data[0] = '\0';
		}

		operator std::string_view() const { return View(); }

		bool operator==(std::string_view other) const { return View() == other; }
		bool operator!=(std::string_view other) const { return View() != other; }
		bool operator==(const char* other) const { return View() == std::string_view(other ? other : ""); }
		bool operator!=(const char* other) const { return !(*this == other); }

		std::string ToString() const { return std::string(View()); }

	private:
		void AssignUnchecked(std::string_view text)
		{
			const std::size_t count = text.size() < Capacity() ? text.size() : Capacity();
			if (count != 0)
				std::memcpy(Data, text.data(), count);
			m_Length = static_cast<uint32_t>(count);
			Data[count] = '\0';
		}

		void AppendUnchecked(std::string_view text)
		{
			if (!text.empty())
				std::memcpy(Data + m_Length, text.data(), text.size());
			m_Length += static_cast<uint32_t>(text.size());
			Data[m_Length] = '\0';
		}

		uint32_t m_Length = 0;
		char Data[N] {};
	};

	namespace Detail
	{
		template <std::size_t N>
		struct InlineStringInvariants
		{
			static_assert(sizeof(InlineString<N>) == 4 + N,
				"InlineString must be exactly (length + N) bytes with no padding");
			static_assert(std::is_trivially_copyable_v<InlineString<N>>,
				"InlineString must stay trivially copyable so components can be memcpy'd");
			static_assert(std::is_trivially_destructible_v<InlineString<N>>,
				"InlineString must stay trivially destructible (no heap)");
			static constexpr bool Value = true;
		};
	}

	using InlineText16 = InlineString<12>;
	using InlineText20 = InlineString<16>;
	using InlineText24 = InlineString<20>;
	using InlineText32 = InlineString<28>;

	static_assert(Detail::InlineStringInvariants<12>::Value, "InlineText16 invariants");
	static_assert(Detail::InlineStringInvariants<16>::Value, "InlineText20 invariants");
	static_assert(Detail::InlineStringInvariants<20>::Value, "InlineText24 invariants");
	static_assert(Detail::InlineStringInvariants<28>::Value, "InlineText32 invariants");
	static_assert(sizeof(InlineText16) == 16 && sizeof(InlineText20) == 20, "alias sizes must match their names");
	static_assert(sizeof(InlineText24) == 24 && sizeof(InlineText32) == 32, "alias sizes must match their names");
}
