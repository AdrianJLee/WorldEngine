#include "wldpch.h"
#include "World/WUI/WuiWidgets.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

namespace World::Wui
{
	WuiTheme ResolveTheme(WuiThemeMode mode);

	namespace
	{
		WuiTheme MakeDarkTheme()
		{
			return WuiTheme {};
		}

		WuiTheme MakeLightTheme()
		{
			WuiTheme theme;
			theme.WindowBg = { 0.949f, 0.957f, 0.969f, 1.0f };      // #F2F4F7
			theme.PanelBg = { 1.000f, 1.000f, 1.000f, 1.0f };       // #FFFFFF
			theme.PanelHeader = { 0.941f, 0.949f, 0.961f, 1.0f };   // #F0F2F5
			theme.ContentBg = { 0.980f, 0.984f, 0.992f, 1.0f };     // #FAFBFC
			theme.HoverBg = { 0.906f, 0.918f, 0.941f, 1.0f };       // #E7EAF0
			theme.ActiveBg = { 0.867f, 0.886f, 0.918f, 1.0f };      // #DDE2EA
			theme.Border = { 0.816f, 0.835f, 0.867f, 1.0f };        // #D0D5DD
			theme.BorderStrong = { 0.706f, 0.733f, 0.780f, 1.0f };  // #B4BBC7
			theme.Text = { 0.106f, 0.122f, 0.149f, 1.0f };          // #1B1F26
			theme.TextMuted = { 0.353f, 0.392f, 0.447f, 1.0f };     // #5A6472
			theme.TextDisabled = { 0.604f, 0.639f, 0.686f, 1.0f };  // #9AA3AF
			theme.Accent = { 0.184f, 0.435f, 0.922f, 1.0f };        // #2F6FEB
			theme.Success = { 0.078f, 0.490f, 0.216f, 1.0f };       // #147D37
			theme.Warning = { 0.706f, 0.478f, 0.031f, 1.0f };       // #B47A08
			theme.Danger = { 0.839f, 0.196f, 0.192f, 1.0f };        // #D63231
			theme.Selection = { 0.184f, 0.435f, 0.922f, 0.18f };
			theme.FocusRing = theme.Accent;
			theme.ButtonBg = theme.PanelHeader;
			theme.ButtonHover = theme.HoverBg;
			theme.TextBright = { 1.0f, 1.0f, 1.0f, 1.0f };
			theme.Info = { 0.12f, 0.55f, 0.85f, 1.0f };
			theme.AxisX = { 0.85f, 0.22f, 0.22f, 1.0f };
			theme.AxisY = { 0.18f, 0.65f, 0.28f, 1.0f };
			theme.AxisZ = { 0.18f, 0.45f, 0.88f, 1.0f };
			theme.ModalBackdrop = { 0.0f, 0.0f, 0.0f, 0.35f };
			theme.CardBg = { 0.96f, 0.97f, 0.98f, 1.0f };
			theme.TrackBg = { 0.88f, 0.90f, 0.93f, 1.0f };
			theme.Transparent = { 0.0f, 0.0f, 0.0f, 0.0f };
			return theme;
		}

		bool SystemPrefersLightTheme()
		{
#if defined(_WIN32)
			DWORD value = 0;
			DWORD size = sizeof(value);
			const LSTATUS status = RegGetValueW(HKEY_CURRENT_USER,
				L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
				L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &value, &size);
			if (status == ERROR_SUCCESS)
				return value != 0;
#endif
			return false;
		}

		const char* EnvString(const char* name)
		{
			const char* value = std::getenv(name);
			return value && value[0] ? value : nullptr;
		}

		WuiThemeMode ModeFromEnvironment()
		{
			if (const char* mode = EnvString("WLD_UI_THEME"))
			{
				if (std::strcmp(mode, "light") == 0)
					return WuiThemeMode::Light;
				if (std::strcmp(mode, "system") == 0)
					return WuiThemeMode::System;
			}
			return WuiThemeMode::Dark;
		}

		float ScaleFromEnvironment(float& personal)
		{
			if (const char* text = EnvString("WLD_UI_SCALE"))
			{
				const float parsed = static_cast<float>(std::atof(text));
				if (parsed >= 0.5f && parsed <= 2.0f)
				{
					personal = parsed;
					return parsed;
				}
				WLD_CORE_WARN("WLD_UI_SCALE ignored (expected 0.5..2.0, got '{0}')", text);
			}
			float dpi = 96.0f;
#if defined(_WIN32)
			const UINT systemDpi = GetDpiForSystem();
			if (systemDpi > 0)
				dpi = static_cast<float>(systemDpi);
#endif
			personal = 1.30f;
			const float recommended = personal * (dpi / 96.0f);
			return std::clamp(recommended, 1.0f, 1.8f);
		}

		// Keep nested event dispatch local to this thread and this DLL.
		// A zero factor selects the original scale used by non-editor hosts.
		thread_local float s_WindowDpi = 0.0f;

		float DpiFactor(void* handle)
		{
#if defined(_WIN32)
			if (handle)
				if (const UINT dpi = GetDpiForWindow(static_cast<HWND>(handle))) return dpi / 96.0f;
#else
			(void)handle;
#endif
			return 1.0f;
		}

		struct ThemeState
		{
			WuiThemeMode Mode = WuiThemeMode::Dark;
			WuiTheme Theme {};
			uint32_t Generation = 0;
			float FontScale = 1.0f;
			float PersonalScale = 1.0f;
		};

		ThemeState& State()
		{
			static ThemeState state = [] {
				ThemeState out;
				out.Mode = ModeFromEnvironment();
				out.Theme = ResolveTheme(out.Mode);
				out.Generation = 1;
				out.FontScale = ScaleFromEnvironment(out.PersonalScale);
				return out;
			}();
			return state;
		}
	}

	WuiTheme ResolveTheme(WuiThemeMode mode)
	{
		switch (mode)
		{
			case WuiThemeMode::Light:
				return MakeLightTheme();
			case WuiThemeMode::System:
				return SystemPrefersLightTheme() ? MakeLightTheme() : MakeDarkTheme();
			case WuiThemeMode::Dark:
			default:
				return MakeDarkTheme();
		}
	}

	const WuiTheme& CurrentTheme()
	{
		return State().Theme;
	}

	void SetThemeMode(WuiThemeMode mode)
	{
		ThemeState& state = State();
		if (state.Mode == mode)
			return;
		state.Mode = mode;
		state.Theme = ResolveTheme(mode);
		++state.Generation;
	}

	WuiThemeMode GetThemeMode()
	{
		return State().Mode;
	}

	uint32_t ThemeGeneration()
	{
		return State().Generation;
	}

	bool IsDarkTheme()
	{
		const WuiColor& window = CurrentTheme().WindowBg;
		const float luminance = 0.2126f * window.R + 0.7152f * window.G + 0.0722f * window.B;
		return luminance < 0.5f;
	}

	float UiScale()
	{
		const auto& state = State();
		return s_WindowDpi > 0 ? state.PersonalScale * s_WindowDpi : state.FontScale;
	}

	float WindowUiScale(void* platformWindowHandle)
	{
		return State().PersonalScale * DpiFactor(platformWindowHandle);
	}

	ScopedWindowDpi::ScopedWindowDpi(void* platformWindowHandle) : m_Previous(s_WindowDpi)
	{
		static_assert(sizeof(ScopedWindowDpi) == sizeof(float) && offsetof(ScopedWindowDpi, m_Previous) == 0);
		s_WindowDpi = platformWindowHandle ? DpiFactor(platformWindowHandle) : 0.0f;
	}

	ScopedWindowDpi::~ScopedWindowDpi()
	{
		s_WindowDpi = m_Previous;
	}

	void SetUiScale(float scale)
	{
		ThemeState& state = State();
		state.FontScale = state.PersonalScale = std::clamp(scale, 0.5f, 2.0f);
	}
}
