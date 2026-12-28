#pragma once

#include "World/RHI/RhiTexture.h"

#include <glad/glad.h>

namespace World::Rhi::OpenGL
{
	class OpenGLTexture : public Texture
	{
	public:
		explicit OpenGLTexture(const TextureDesc& desc);
		~OpenGLTexture() override;

		const TextureDesc& GetDesc() const override { return m_Desc; }
		void SetData(const void* data, uint64_t size, uint32_t layer = 0, uint32_t mip = 0) override;
		bool UpdateRgba8Rows(const void* rows, uint32_t firstRow, uint32_t rowCount);

		GLuint GetID() const { return m_ID; }
		void Adopt(GLuint id) { m_ID = id; m_OwnsId = false; }

	private:
		TextureDesc m_Desc;
		GLuint m_ID = 0;
		bool m_OwnsId = true;
	};
}
