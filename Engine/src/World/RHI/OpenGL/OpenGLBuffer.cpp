#include "wldpch.h"
#include "World/RHI/OpenGL/OpenGLBuffer.h"
#include "World/Profiling/MemoryTrack.h"
#include "World/RHI/OpenGL/OpenGLHelpers.h"

#include <cstring>

namespace World::Rhi::OpenGL
{
	OpenGLBuffer::OpenGLBuffer(const BufferDesc& desc)
		: m_Desc(desc)
	{
		if (desc.Usage & BufferUsageIndex)
			m_Target = GL_ELEMENT_ARRAY_BUFFER;
		else if (desc.Usage & (BufferUsageStorage | BufferUsageIndirect))
			m_Target = GL_SHADER_STORAGE_BUFFER;
		else
			m_Target = GL_ARRAY_BUFFER;

		GLbitfield storageFlags = GL_DYNAMIC_STORAGE_BIT | GL_MAP_READ_BIT;

		glCreateBuffers(1, &m_ID);
		glNamedBufferStorage(m_ID, desc.Size, desc.InitialData, storageFlags);
		World::Profiling::MemoryTrack::AddGpuResident("Rhi.Buffer", desc.Size);
	}

	OpenGLBuffer::~OpenGLBuffer()
	{
		World::Profiling::MemoryTrack::RemoveGpuResident("Rhi.Buffer", m_Desc.Size);
		if (m_ID)
			glDeleteBuffers(1, &m_ID);
	}

	void* OpenGLBuffer::Map(uint64_t offset, uint64_t size)
	{
		if (m_Mapped)
			return nullptr;
		const uint64_t length = size != 0 ? size : (m_Desc.Size > offset ? m_Desc.Size - offset : 0);
		if (length == 0)
			return nullptr;
		m_Mapped = glMapNamedBufferRange(m_ID, offset, length, GL_MAP_READ_BIT);
		return m_Mapped;
	}

	void OpenGLBuffer::Unmap()
	{
		if (!m_Mapped)
			return;
		glUnmapNamedBuffer(m_ID);
		m_Mapped = nullptr;
	}

	void OpenGLBuffer::SetData(const void* data, uint64_t size, uint64_t offset)
	{
		glNamedBufferSubData(m_ID, offset, size, data);
	}
}
