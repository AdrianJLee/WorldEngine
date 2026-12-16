#include <winsock2.h>
#include <ws2tcpip.h>

#include "wldpch.h"
#include "AiControl/AiControlServer.h"
#include "World/Profiling/ProfilingMacros.h"

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <sstream>

namespace World::Editor
{
	namespace
	{
		void EnsureWinsock()
		{
			static bool initialized = false;
			if (initialized)
				return;
			WSADATA data {};
			WSAStartup(MAKEWORD(2, 2), &data);
			initialized = true;
		}

		constexpr long kPollSliceMicroseconds = 100 * 1000;

		void AiTrace(const char* format, ...)
		{
			static std::FILE* sink = []() -> std::FILE*
			{
				const char* path = std::getenv("WLD_AI_TRACE");
				return (path && *path) ? std::fopen(path, "a") : nullptr;
			}();
			if (!sink)
				return;
			static const std::chrono::steady_clock::time_point origin = std::chrono::steady_clock::now();
			const double milliseconds = std::chrono::duration<double, std::milli>(
				std::chrono::steady_clock::now() - origin).count();
			std::fprintf(sink, "[ai-trace %9.1fms] ", milliseconds);
			va_list arguments;
			va_start(arguments, format);
			std::vfprintf(sink, format, arguments);
			va_end(arguments);
			std::fputc('\n', sink);
			std::fflush(sink);
		}

		int WaitSocket(const SOCKET socket, const bool readable, const bool writable)
		{
			fd_set readSet;
			fd_set writeSet;
			FD_ZERO(&readSet);
			FD_ZERO(&writeSet);
			if (readable)
				FD_SET(socket, &readSet);
			if (writable)
				FD_SET(socket, &writeSet);
			timeval timeout { 0, kPollSliceMicroseconds };
			return select(0, readable ? &readSet : nullptr, writable ? &writeSet : nullptr,
				nullptr, &timeout);
		}

		constexpr int kStoppingSendSlices = 2;

		bool SendAll(const SOCKET client, const std::atomic<bool>& running, const std::string& payload)
		{
			size_t sent = 0;
			int stoppingSlices = 0;
			while (sent < payload.size())
			{
				const bool stopping = !running.load();
				if (stopping && stoppingSlices >= kStoppingSendSlices)
					return false;
				const int writable = WaitSocket(client, false, true);
				if (stopping)
					++stoppingSlices;
				if (writable < 0)
					return false;
				if (writable == 0)
					continue;
				const int written = send(client, payload.data() + sent,
					static_cast<int>(payload.size() - sent), 0);
				if (written <= 0)
					return false;
				sent += static_cast<size_t>(written);
			}
			return true;
		}

		bool ParseFlatJsonImpl(const std::string& text, std::map<std::string, std::string>* out, std::string* error)
		{
			size_t i = 0;
			auto skipSpace = [&]() { while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i]))) ++i; };
			auto parseString = [&](std::string* value) -> bool
			{
				if (i >= text.size() || text[i] != '"')
					return false;
				++i;
				value->clear();
				while (i < text.size())
				{
					const char c = text[i++];
					if (c == '\\')
					{
						if (i >= text.size())
							return false;
						const char escaped = text[i++];
						switch (escaped)
						{
							case 'n': value->push_back('\n'); break;
							case 't': value->push_back('\t'); break;
							case 'r': value->push_back('\r'); break;
							case 'b': value->push_back('\b'); break;
							case 'f': value->push_back('\f'); break;
							case 'u':
							{
								if (i + 4 > text.size())
									return false;
								unsigned code = static_cast<unsigned>(std::strtoul(text.substr(i, 4).c_str(), nullptr, 16));
								i += 4;
								value->push_back(code < 0x80 ? static_cast<char>(code) : '?');
								break;
							}
							default: value->push_back(escaped); break;
						}
					}
					else if (c == '"')
						return true;
					else
						value->push_back(c);
				}
				return false;
			};

			skipSpace();
			if (i >= text.size() || text[i] != '{')
			{
				if (error)
					*error = "expected '{'";
				return false;
			}
			++i;
			skipSpace();
			if (i < text.size() && text[i] == '}')
				return true;
			while (i < text.size())
			{
				skipSpace();
				std::string key;
				if (!parseString(&key))
				{
					if (error)
						*error = "expected key string";
					return false;
				}
				skipSpace();
				if (i >= text.size() || text[i] != ':')
				{
					if (error)
						*error = "expected ':'";
					return false;
				}
				++i;
				skipSpace();
				std::string value;
				if (i < text.size() && text[i] == '"')
				{
					if (!parseString(&value))
					{
						if (error)
							*error = "bad string value";
						return false;
					}
				}
				else
				{
					const size_t start = i;
					while (i < text.size() && text[i] != ',' && text[i] != '}')
						++i;
					value = text.substr(start, i - start);
					while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back())))
						value.pop_back();
				}
				(*out)[key] = value;
				skipSpace();
				if (i < text.size() && text[i] == ',')
				{
					++i;
					continue;
				}
				if (i < text.size() && text[i] == '}')
					return true;
				if (error)
					*error = "expected ',' or '}'";
				return false;
			}
			return true;
		}

		std::string EscapeJson(const std::string& text)
		{
			std::string escaped;
			escaped.reserve(text.size() + 8);
			for (char c : text)
			{
				switch (c)
				{
					case '"': escaped += "\\\""; break;
					case '\\': escaped += "\\\\"; break;
					case '\n': escaped += "\\n"; break;
					case '\r': escaped += "\\r"; break;
					case '\t': escaped += "\\t"; break;
					default: escaped += c; break;
				}
			}
			return escaped;
		}
	}

	AiControlServer::~AiControlServer()
	{
		Stop();
	}

	bool AiControlServer::ParseFlatJson(const std::string& text, Args* fields, std::string* error)
	{
		return ParseFlatJsonImpl(text, fields, error);
	}

	bool AiControlServer::Start(uint16_t port, Handler handler)
	{
		if (m_Running.load())
			return true;
		EnsureWinsock();
		m_Handler = std::move(handler);
		m_Port = port;

		const SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
		if (listener == INVALID_SOCKET)
		{
			WLD_CORE_ERROR("[ai] socket() failed: {0}", WSAGetLastError());
			return false;
		}
		sockaddr_in address {};
		address.sin_family = AF_INET;
		address.sin_port = htons(port);
		address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		if (bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0)
		{
			WLD_CORE_ERROR("[ai] bind 127.0.0.1:{0} failed: {1}", port, WSAGetLastError());
			closesocket(listener);
			return false;
		}
		if (listen(listener, 4) != 0)
		{
			WLD_CORE_ERROR("[ai] listen failed: {0}", WSAGetLastError());
			closesocket(listener);
			return false;
		}
		m_ListenSocket = static_cast<uintptr_t>(listener);
		m_LastActivity = std::chrono::steady_clock::now();
		m_Running.store(true);
		m_ListenThread = std::thread(&AiControlServer::ListenLoop, this);
		WLD_CORE_INFO("[ai] control channel listening on 127.0.0.1:{0}", port);
		return true;
	}

	void AiControlServer::Stop()
	{
		if (!m_Running.exchange(false))
			return;
		AiTrace("Stop: entered");

		std::deque<std::shared_ptr<Request>> pending;
		{
			std::lock_guard<std::mutex> guard(m_QueueMutex);
			pending.swap(m_Queue);
		}
		m_QueueCv.notify_all();
		for (const std::shared_ptr<Request>& request : pending)
		{
			{
				std::lock_guard<std::mutex> guard(request->Mutex);
				if (request->Done)
					continue;
				request->Done = true;
				request->Response = "{\"seq\":" + std::to_string(request->Seq)
					+ ",\"ok\":false,\"error\":\"server stopping\"}";
			}
			request->Cv.notify_all();
		}

		if (m_ListenThread.joinable())
			m_ListenThread.join();
		AiTrace("Stop: listen thread joined");

		if (m_ListenSocket != kInvalidSocket)
		{
			closesocket(static_cast<SOCKET>(m_ListenSocket));
			m_ListenSocket = kInvalidSocket;
		}
		AiTrace("Stop: done");
	}

	bool AiControlServer::HasPending() const
	{
		std::lock_guard<std::mutex> guard(m_QueueMutex);
		return !m_Queue.empty();
	}

	void AiControlServer::WaitForActivity()
	{
		// Keep follow-up captures, UI events and command bursts at full speed.
		// Check the queue under the same lock as SessionLoop so commands arriving
		// between the last Pump and this wait cannot lose their notification.
		if (std::chrono::steady_clock::now() - m_LastActivity < std::chrono::seconds(1))
			return;
		std::unique_lock<std::mutex> lock(m_QueueMutex);
		m_QueueCv.wait_for(lock, std::chrono::milliseconds(250), [this] {
			return !m_Queue.empty() || !m_Running.load();
		});
	}

	void AiControlServer::ListenLoop()
	{
		AiTrace("ListenLoop: begin");
		while (m_Running.load())
		{
			const SOCKET listener = static_cast<SOCKET>(m_ListenSocket);
			if (listener == INVALID_SOCKET)
				break;
			const int readable = WaitSocket(listener, true, false);
			if (readable < 0)
			{
				AiTrace("ListenLoop: listener not selectable (%d)", WSAGetLastError());
				break;
			}
			if (readable == 0)
				continue;
			if (!m_Running.load())
				break;
			const SOCKET client = accept(listener, nullptr, nullptr);
			if (client == INVALID_SOCKET)
			{
				if (!m_Running.load())
					break;
				continue;
			}
			AiTrace("ListenLoop: accepted client");
			SessionLoop(reinterpret_cast<void*>(static_cast<uintptr_t>(client)));
			AiTrace("ListenLoop: session finished");
		}
		AiTrace("ListenLoop: exit");
	}

	void AiControlServer::SessionLoop(void* clientSocket)
	{
		const SOCKET client = static_cast<SOCKET>(reinterpret_cast<uintptr_t>(clientSocket));
		std::string buffer;
		char chunk[4096];
		bool alive = true;
		AiTrace("SessionLoop: begin");
		while (alive && m_Running.load())
		{
			const int readable = WaitSocket(client, true, false);
			if (readable < 0)
				break;
			if (readable == 0)
				continue;
			const int received = recv(client, chunk, sizeof(chunk), 0);
			if (received <= 0)
				break;
			buffer.append(chunk, static_cast<size_t>(received));
			size_t newline = 0;
			while ((newline = buffer.find('\n')) != std::string::npos)
			{
				std::string line = buffer.substr(0, newline);
				buffer.erase(0, newline + 1);
				while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
					line.pop_back();
				if (line.empty())
					continue;

				std::map<std::string, std::string> fields;
				std::string parseError;
				std::string response;
				if (!ParseFlatJsonImpl(line, &fields, &parseError))
					response = "{\"seq\":0,\"ok\":false,\"error\":\"bad json: " + EscapeJson(parseError) + "\"}\n";
				else
				{
					auto request = std::make_shared<Request>();
					request->Seq = fields.count("seq") ? std::strtoull(fields["seq"].c_str(), nullptr, 10) : 0;
					request->Command = fields.count("cmd") ? fields["cmd"] : std::string();
					request->Arguments = fields;
					bool stopping = false;
					{
						std::lock_guard<std::mutex> guard(m_QueueMutex);
						stopping = !m_Running.load();
						if (!stopping)
							m_Queue.push_back(request);
					}
					if (stopping)
					{
						response = "{\"seq\":" + std::to_string(request->Seq)
							+ ",\"ok\":false,\"error\":\"server stopping\"}\n";
					}
					else
					{
						m_QueueCv.notify_all();
						std::unique_lock<std::mutex> lock(request->Mutex);
						if (!request->Cv.wait_for(lock, std::chrono::seconds(10), [&] { return request->Done; }))
						{
							response = "{\"seq\":" + std::to_string(request->Seq)
								+ ",\"ok\":false,\"error\":\"timeout waiting for main thread\"}\n";
						}
						else
							response = request->Response + "\n";
					}
				}
				if (!SendAll(client, m_Running, response))
				{
					alive = false;
					break;
				}
			}
		}
		closesocket(client);
		AiTrace("SessionLoop: end");
	}

	void AiControlServer::Pump()
	{
		WLD_TRACE_FUNCTION();
		for (;;)
		{
			std::shared_ptr<Request> request;
			{
				std::lock_guard<std::mutex> guard(m_QueueMutex);
				if (m_Queue.empty())
					break;
				request = m_Queue.front();
				m_Queue.pop_front();
			}
			std::string result;
			std::string error;
			bool ok = false;
			if (m_Handler)
			{
				try
				{
					ok = m_Handler(request->Command, request->Arguments, result, error);
				}
				catch (const std::exception& exception)
				{
					ok = false;
					error = std::string("command threw: ") + exception.what();
				}
				catch (...)
				{
					ok = false;
					error = "command threw an unknown exception";
				}
			}
			std::ostringstream out;
			out << "{\"seq\":" << request->Seq << ",\"ok\":" << (ok ? "true" : "false");
			if (ok)
				out << ",\"result\":\"" << EscapeJson(result) << "\"";
			else
				out << ",\"error\":\"" << EscapeJson(error) << "\"";
			out << "}";
			{
				std::lock_guard<std::mutex> guard(request->Mutex);
				request->Response = out.str();
				request->Done = true;
			}
			m_LastActivity = std::chrono::steady_clock::now();
			request->Cv.notify_all();
		}
	}
}
