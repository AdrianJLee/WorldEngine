#pragma once

#include <string>

//
//
namespace World::Utf8
{
	inline bool IsContinuation(char ch)
	{
		return (static_cast<unsigned char>(ch) & 0xC0u) == 0x80u;
	}

	inline bool PopBack(std::string& text)
	{
		if (text.empty())
			return false;
		size_t i = text.size();
		while (i > 0 && IsContinuation(text[i - 1]))
			--i;
		if (i > 0)
			--i;
		text.resize(i);
		return !text.empty();
	}

	inline size_t SafeByteCount(const std::string& text, size_t maxBytes)
	{
		if (text.size() <= maxBytes)
			return text.size();
		size_t cut = maxBytes;
		while (cut > 0 && IsContinuation(text[cut]))
			--cut;
		return cut;
	}

	inline bool IsValid(const std::string& text)
	{
		size_t i = 0;
		while (i < text.size())
		{
			const unsigned char c = static_cast<unsigned char>(text[i]);
			size_t need = 0;
			if (c < 0x80) need = 0;
			else if ((c >> 5) == 0x6) need = 1;
			else if ((c >> 4) == 0xE) need = 2;
			else if ((c >> 3) == 0x1E) need = 3;
			else return false;
			if (i + need >= text.size() + 0 && need > 0 && i + need > text.size() - 1)
				return false;
			for (size_t k = 1; k <= need; ++k)
				if (i + k >= text.size() || !IsContinuation(text[i + k]))
					return false;
			i += need + 1;
		}
		return true;
	}

	inline std::string TrimToBytes(const std::string& text, size_t maxBytes)
	{
		return text.substr(0, SafeByteCount(text, maxBytes));
	}
}
