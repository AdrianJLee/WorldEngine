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
		if (m_Mapped || offset >= m_Desc.Size || size > m_Desc.Size - offset)
			return nullptr;
		const uint64_t length = size != 0 ? size : m_Desc.Size - offset;
		if (offset + length <= m_QueryValues.size() * sizeof(GLuint64))
		{
			m_QueryMapped = true;
			m_Mapped = reinterpret_cast<uint8_t*>(m_QueryValues.data()) + offset;
			return m_Mapped;
		}
		m_Mapped = glMapNamedBufferRange(m_ID, offset, length, GL_MAP_READ_BIT);
		return m_Mapped;
	}

	void OpenGLBuffer::Unmap()
	{
		if (!m_Mapped)
			return;
		if (!m_QueryMapped)
			glUnmapNamedBuffer(m_ID);
		if (m_DiscardQueryOnUnmap)
		{
			m_QueryValues.clear();
			m_DiscardQueryOnUnmap = false;
		}
		m_QueryMapped = false;
		m_Mapped = nullptr;
	}

	GLuint OpenGLBuffer::GetWriteID()
	{
		// A previously returned CPU snapshot must stay readable until Unmap.
		// Writes still reach the GL storage, which becomes authoritative then.
		if (m_QueryMapped)
			m_DiscardQueryOnUnmap = true;
		else
			m_QueryValues.clear();
		return m_ID;
	}

	void OpenGLBuffer::SetData(const void* data, uint64_t size, uint64_t offset)
	{
		glNamedBufferSubData(GetWriteID(), offset, size, data);
	}

	void OpenGLBuffer::SetQueryResults(std::vector<GLuint64>&& results)
	{
		// glGetQueryObject has already delivered these bytes to the CPU.
		// Preserve the full GL copy for transfers and reads outside this prefix,
		// but avoid a second GPU round trip for dedicated timestamp readbacks.
		const uint64_t bytes = results.size() * sizeof(GLuint64);
		if (!bytes || bytes > m_Desc.Size)
			return;
		SetData(results.data(), bytes);
		if (!m_QueryMapped && m_Desc.Usage == BufferUsageTransferDst && m_Desc.Memory == MemoryHint::HostVisible)
			m_QueryValues = std::move(results);
	}
}
