#pragma once

#include "World/WUI/WuiTextBuffer.h"

#include <functional>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace World
{
	// A panel explicitly lists its presentation fields. No second asset, editor
	// instance, worker, save baseline or undo stack is constructed for a view.
	// Bind once, then exchange only these values around each UI-thread callback.
	class EditorViewState
	{
	public:
		explicit EditorViewState(std::string id) : Id(std::move(id)) {}
		EditorViewState(const EditorViewState&) = delete;
		EditorViewState& operator=(const EditorViewState&) = delete;

		const std::string Id;
		std::function<void(bool defer)> ReleasePreview;

		template<class... T> void Copy(T&... fields) { (Bind<true>(fields), ...); }
		template<class... T> void Fresh(T&... fields) { (Bind<false>(fields), ...); }

		template<class T> void Init(T& field, T initial)
		{
			m_Entries.emplace_back(std::make_unique<Value<T>>(field, std::move(initial)));
		}

		void Text(Wui::WuiTextBuffer& buffer)
		{
			m_Entries.emplace_back(std::make_unique<Selection>(buffer));
		}

		class Scope
		{
		public:
			explicit Scope(EditorViewState& state) : m_State(state)
			{
				if (!m_State.m_Depth++) m_State.Exchange();
			}
			~Scope() { if (!--m_State.m_Depth) m_State.Exchange(); }
			Scope(const Scope&) = delete;
			Scope& operator=(const Scope&) = delete;
		private:
			EditorViewState& m_State;
		};

	private:
		struct Entry
		{
			virtual ~Entry() = default;
			virtual void Exchange() noexcept = 0;
		};

		template<class T> struct Value final : Entry
		{
			Value(T& field, T initial) : Field(field), Saved(std::move(initial)) {}
			void Exchange() noexcept override { using std::swap; swap(Field, Saved); }
			T& Field;
			T Saved;
		};

		struct Selection final : Entry
		{
			explicit Selection(Wui::WuiTextBuffer& text) : Text(text), Cursor(text.CreateViewCursor()) {}
			void Exchange() noexcept override { Text.SwapViewCursor(Cursor); }
			Wui::WuiTextBuffer& Text;
			Wui::WuiTextBuffer::Cursor Cursor;
		};

		template<bool copy, class T> void Bind(T& field)
		{
			if constexpr (std::is_array_v<T>)
			{
				for (auto& element : field) Bind<copy>(element);
			}
			else if constexpr (copy) Init(field, field);
			else Init(field, T{});
		}
		void Exchange() noexcept { for (const auto& entry : m_Entries) entry->Exchange(); }
		std::vector<std::unique_ptr<Entry>> m_Entries;
		unsigned m_Depth = 0;
	};
}
