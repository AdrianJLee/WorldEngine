#include "wldpch.h"
#include "World/RHI/OpenGL/OpenGLRenderPass.h"
#include "World/RHI/OpenGL/OpenGLTexture.h"

#include <glad/glad.h>
#include <GLFW/glfw3.h>

namespace World::Rhi::OpenGL
{
	namespace
	{
		bool IsDepthStencilFormat(Format format)
		{
			return format == Format::D16_UNORM || format == Format::D32_SFLOAT ||
				format == Format::D24_UNORM_S8_UINT || format == Format::D32_SFLOAT_S8_UINT;
		}
	}

	OpenGLFramebuffer::OpenGLFramebuffer(const FramebufferDesc& desc)
		: m_Desc(desc)
	{
		WLD_CORE_ASSERT(desc.RenderPass, "FramebufferDesc requires a render pass");
		const auto& passDesc = desc.RenderPass->GetDesc();

		std::vector<bool> isResolveTarget(passDesc.Attachments.size(), false);
		for (const SubpassDesc& subpass : passDesc.Subpasses)
			for (uint32_t index : subpass.ResolveAttachments)
				if (index < isResolveTarget.size())
					isResolveTarget[index] = true;

		glCreateFramebuffers(1, &m_ID);
		m_AttachmentIDs.resize(passDesc.Attachments.size(), 0);
		std::vector<GLenum> drawBuffers;
		for (size_t i = 0; i < passDesc.Attachments.size() && i < desc.Attachments.size(); i++)
		{
			if (isResolveTarget[i])
				continue;
			const auto& attachment = passDesc.Attachments[i];
			const auto texture = std::dynamic_pointer_cast<OpenGLTexture>(desc.Attachments[i]);
			if (!texture)
				continue;
			m_AttachmentIDs[i] = texture->GetID();

			if (IsDepthStencilFormat(attachment.Format))
			{
				const bool hasStencil = attachment.Format == Format::D24_UNORM_S8_UINT ||
					attachment.Format == Format::D32_SFLOAT_S8_UINT;
				glNamedFramebufferTexture(m_ID,
					hasStencil ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT, texture->GetID(), 0);
			}
			else
			{
				glNamedFramebufferTexture(m_ID, GL_COLOR_ATTACHMENT0 + static_cast<GLenum>(i), texture->GetID(), 0);
				drawBuffers.push_back(GL_COLOR_ATTACHMENT0 + static_cast<GLenum>(i));
			}
		}
		if (!drawBuffers.empty())
			glNamedFramebufferDrawBuffers(m_ID, static_cast<GLsizei>(drawBuffers.size()), drawBuffers.data());
		else
			glNamedFramebufferDrawBuffer(m_ID, GL_NONE);

		const GLenum status = glCheckNamedFramebufferStatus(m_ID, GL_FRAMEBUFFER);
		if (status != GL_FRAMEBUFFER_COMPLETE)
			WLD_CORE_WARN("OpenGL framebuffer '{0}' is incomplete (status=0x{1:x})", desc.DebugName,
				static_cast<uint32_t>(status));
		static const bool traceFramebuffers = std::getenv("WLD_GL_TRACE_DRAW") != nullptr;
		if (traceFramebuffers)
		{
			std::string attachments;
			for (size_t i = 0; i < m_AttachmentIDs.size(); ++i)
			{
				if (i)
					attachments += ",";
				attachments += std::to_string(m_AttachmentIDs[i]);
			}
			WLD_CORE_INFO("[gl-fbo] id={0} name='{1}' attachments=[{2}] ctx={3}", m_ID, desc.DebugName,
				attachments, reinterpret_cast<uintptr_t>(wglGetCurrentContext()));
		}
	}

	OpenGLFramebuffer::~OpenGLFramebuffer()
	{
		if (m_BlitReadFbo && glfwGetCurrentContext() == m_BlitReadContext)
		{
			glDeleteFramebuffers(1, &m_BlitReadFbo);
			m_BlitReadFbo = 0;
		}
		if (m_ID)
			glDeleteFramebuffers(1, &m_ID);
	}

	uint32_t OpenGLFramebuffer::GetAttachmentID(size_t index) const
	{
		return index < m_AttachmentIDs.size() ? m_AttachmentIDs[index] : 0;
	}

	uint32_t OpenGLFramebuffer::GetOrCreateBlitReadFbo(uint32_t colorTexId) const
	{
		void* ctx = glfwGetCurrentContext();
		if (m_BlitReadFbo == 0 || m_BlitReadContext != ctx || !glIsFramebuffer(m_BlitReadFbo))
		{
			glCreateFramebuffers(1, &m_BlitReadFbo);
			m_BlitReadContext = ctx;
			m_BlitReadTexId = 0;
		}
		if (m_BlitReadFbo && m_BlitReadTexId != colorTexId)
		{
			glNamedFramebufferTexture(m_BlitReadFbo, GL_COLOR_ATTACHMENT0, colorTexId, 0);
			m_BlitReadTexId = colorTexId;
		}
		return m_BlitReadFbo;
	}

	int OpenGLFramebuffer::ReadPixel(uint32_t attachmentIndex, int x, int y)
	{
		if (attachmentIndex >= m_AttachmentIDs.size())
			return -1;
		if (attachmentIndex < m_Desc.Attachments.size())
			if (const auto texture = std::dynamic_pointer_cast<OpenGLTexture>(m_Desc.Attachments[attachmentIndex]))
				if (texture->GetDesc().Samples != SampleCount::Count1)
				{
					WLD_CORE_WARN("ReadPixel on multisampled attachment {0} of framebuffer '{1}' is not supported; "
						"read the single-sampled resolve target instead", attachmentIndex, m_Desc.DebugName);
					return -1;
				}
		glBindFramebuffer(GL_READ_FRAMEBUFFER, m_ID);
		glReadBuffer(GL_COLOR_ATTACHMENT0 + attachmentIndex);
		int pixel = -1;
		glReadPixels(x, y, 1, 1, GL_RED_INTEGER, GL_INT, &pixel);
		glReadBuffer(GL_NONE);
		glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
		return pixel;
	}
}
