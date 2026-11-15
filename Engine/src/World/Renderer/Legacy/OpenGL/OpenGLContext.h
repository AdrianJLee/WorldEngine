#pragma once
#include "World/Renderer/Legacy/Gfx/GraphicsContext.h"

struct GLFWwindow;
namespace World
{
	class OpenGLContext :public GraphicsContext
	{
	public:
		OpenGLContext(GLFWwindow* windowHandle, bool initializeLoader = true);
		virtual ~OpenGLContext() = default;
		virtual void Init() override;
		virtual void SwapBuffers() override;
	private:
		GLFWwindow* m_WindowHandle;
		bool m_InitializeLoader = true;
	};
}
