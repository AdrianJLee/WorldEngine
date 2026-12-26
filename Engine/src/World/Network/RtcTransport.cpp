#include "World/Network/INetTransport.h"

#include <rtc/peerconnection.hpp>

#include <chrono>
#include <cstring>
#include <deque>
#include <exception>
#include <mutex>
#include <optional>
#include <utility>
#include <variant>

namespace World::Network
{
    namespace
    {
        using Peer = rtc::PeerConnection;
        using SdpType = rtc::Description::Type;

        // Only this mailbox is visible to RTC workers. Every generation gets a new
        // mailbox, and no RTC callback owns the peer, a channel or the transport.
        struct Inbox
        {
            Inbox(ConnectionId id, const ConnectOptions& options)
                : Id(id), ByteLimit(options.QueueBytes), MessageLimit(options.QueueMessages) {}

            const ConnectionId Id;
            const std::size_t ByteLimit;
            const std::size_t MessageLimit;
            std::mutex Mutex;
            std::deque<TransportEvent> Control;
            std::deque<TransportEvent> Realtime;
            std::size_t Bytes = 0;
            uint64_t Dropped = 0;
            uint64_t Received = 0;

            // Reserved even when the data queues are full. Only the first stop wins.
            struct End { EventType Type; const char* Reason; };
            std::optional<End> Terminal;

            bool Stopped()
            {
                std::lock_guard lock(Mutex);
                return Terminal.has_value();
            }

            void Stop(EventType type, const char* reason = "")
            {
                std::lock_guard lock(Mutex);
                if (!Terminal)
                    Terminal = End{type, reason};
            }

            void Receive(Channel lane, const rtc::message_variant& message)
            {
                std::lock_guard lock(Mutex);
                if (Terminal)
                    return;

                const auto* data = std::get_if<rtc::binary>(&message);
                if (!data || data->empty() ||
                    data->size() > (lane == Channel::Control ? MaxControlBytes : MaxRealtimeBytes))
                {
                    Terminal = End{EventType::Failed, "Invalid data channel payload"};
                    return;
                }

                const auto size = data->size();
                Received += size;
                const auto full = [&] {
                    return size > ByteLimit - Bytes || Control.size() + Realtime.size() >= MessageLimit;
                };
                // Prefer control traffic and recent updates. Never evict reliable messages.
                while (full() && !Realtime.empty() && size <= ByteLimit)
                {
                    Bytes -= Realtime.front().Data.size();
                    Realtime.pop_front();
                    ++Dropped;
                }
                if (full())
                {
                    if (lane == Channel::Realtime)
                        ++Dropped;
                    else
                        Terminal = End{EventType::Failed, "Control receive queue exhausted"};
                    return;
                }

                TransportEvent event;
                event.Id = Id;
                event.Type = EventType::Message;
                event.Lane = lane;
                event.Data.resize(size);
                std::memcpy(event.Data.data(), data->data(), size);
                (lane == Channel::Control ? Control : Realtime).push_back(std::move(event));
                Bytes += size;
            }
        };

        Path SelectedPath(Peer& peer, bool requireBothRelayed)
        {
            rtc::Candidate local, remote;
            if (!peer.getSelectedCandidatePair(&local, &remote))
                return Path::Unknown;
            using Type = rtc::Candidate::Type;
            if (requireBothRelayed && (local.type() != Type::Relayed || remote.type() != Type::Relayed))
                return Path::Unknown;
            if (local.type() == Type::Relayed || remote.type() == Type::Relayed)
                return Path::Relay;
            if (local.type() == Type::Unknown || remote.type() == Type::Unknown)
                return Path::Unknown;
            return Path::Direct;
        }

        class RtcTransport final : public INetTransport
        {
        public:
            ~RtcTransport() override { Close(m_Generation); }

            ConnectionId Connect(const ConnectOptions& options) override
            {
                const bool turn = options.RelayOnly || !options.TurnHost.empty() || options.TurnPort ||
                                  !options.TurnUser.empty() || !options.TurnPassword.empty();
                if (!options.QueueBytes || !options.QueueMessages || !options.HandshakeTimeoutMs ||
                    (m_Inbox && !m_Ended) ||
                    (turn && (options.TurnHost.empty() || !options.TurnPort ||
                              options.TurnUser.empty() || options.TurnPassword.empty())))
                    return 0;

                ReleasePeer();
                if (++m_Generation == 0)
                    ++m_Generation;
                m_Inbox = std::make_shared<Inbox>(m_Generation, options);
                m_Initiator = options.Initiator;
                m_RelayOnly = options.RelayOnly;
                m_Deadline = std::chrono::steady_clock::now() +
                             std::chrono::milliseconds(options.HandshakeTimeoutMs);
                m_Described = m_RemoteSet = m_Opened = m_Ended = false;
                m_Stats = {};
                try
                {
                    rtc::Configuration config;
                    config.disableAutoNegotiation = true;
                    // libdatachannel truncates oversized inbound SCTP messages. Keep one
                    // extra byte so a truncated payload can never pass the protocol limit.
                    config.maxMessageSize = MaxControlBytes + 1;
                    if (!options.BindAddress.empty())
                        config.bindAddress = options.BindAddress;
                    if (turn)
                        config.iceServers.emplace_back(options.TurnHost, options.TurnPort,
                                                       options.TurnUser, options.TurnPassword);
                    if (m_RelayOnly)
                        config.iceTransportPolicy = rtc::TransportPolicy::Relay;

                    m_Peer = std::make_unique<Peer>(std::move(config));
                    const std::weak_ptr<Inbox> weak = m_Inbox;
                    m_Peer->onStateChange([weak](Peer::State state) {
                        if (auto inbox = weak.lock())
                        {
                            if (state == Peer::State::Failed)
                                inbox->Stop(EventType::Failed, "Peer connection failed");
                            else if (state == Peer::State::Disconnected || state == Peer::State::Closed)
                                inbox->Stop(EventType::Closed);
                        }
                    });
                    m_Peer->onDataChannel([weak](std::shared_ptr<rtc::DataChannel>) {
                        if (auto inbox = weak.lock())
                            inbox->Stop(EventType::Failed, "Unexpected data channel");
                    });

                    // Both sides install these same streams before starting ICE. No
                    // in-band channel creation or first-message race with onDataChannel.
                    m_Control = CreateChannel(Channel::Control, 0);
                    m_Realtime = CreateChannel(Channel::Realtime, 1);
                    if (m_Initiator)
                        m_Peer->setLocalDescription(SdpType::Offer);
                }
                catch (const std::exception&)
                {
                    m_Inbox->Stop(EventType::Failed, "Peer initialization failed");
                    ReleasePeer();
                }
                return m_Generation;
            }

            bool SetRemoteDescription(ConnectionId id, const std::string& sdp) override
            {
                if (!Active(id) || m_RemoteSet || (m_Initiator && !m_Described) ||
                    sdp.empty() || sdp.size() > MaxDescriptionBytes || sdp.find('\0') != std::string::npos)
                    return false;
                try
                {
                    rtc::Description remote(sdp, m_Initiator ? SdpType::Answer : SdpType::Offer);
                    if (!remote.ended() || remote.mediaCount() != 1 || !remote.hasApplication() ||
                        remote.candidates().empty())
                        return false;
                    if (m_RelayOnly)
                        for (const auto& candidate : remote.candidates())
                            if (candidate.type() != rtc::Candidate::Type::Relayed)
                                return false;
                    m_Peer->setRemoteDescription(std::move(remote));
                    if (!m_Initiator)
                        m_Peer->setLocalDescription(SdpType::Answer);
                    m_RemoteSet = true;
                    return true;
                }
                catch (const std::exception&)
                {
                    m_Inbox->Stop(EventType::Failed, "Remote description rejected");
                    return false;
                }
            }

            bool Poll(TransportEvent& event) override
            {
                if (!m_Inbox || m_Ended)
                    return false;

                // All SDK queries, including the selected pair, run on the owner
                // thread, outside the mailbox lock. Early data waits for Open.
                if (!m_Opened && Active(m_Generation))
                {
                    try
                    {
                        if (PollHandshake(event))
                            return true;
                    }
                    catch (const std::exception&)
                    {
                        m_Inbox->Stop(EventType::Failed, "Peer negotiation failed");
                    }
                }

                std::unique_lock lock(m_Inbox->Mutex);
                auto& queue = m_Inbox->Control.empty() ? m_Inbox->Realtime : m_Inbox->Control;
                if (m_Opened && !queue.empty())
                {
                    event = std::move(queue.front());
                    queue.pop_front();
                    m_Inbox->Bytes -= event.Data.size();
                }
                else if (m_Inbox->Terminal)
                {
                    event = {};
                    event.Id = m_Generation;
                    event.Type = m_Inbox->Terminal->Type;
                    event.Text = m_Inbox->Terminal->Reason;
                    if (!m_Opened)
                    {
                        // Never expose data from a peer that failed path validation.
                        if (!m_Inbox->Control.empty() && event.Type == EventType::Closed)
                        {
                            event.Type = EventType::Failed;
                            event.Text = "Peer closed before control delivery";
                        }
                        m_Inbox->Dropped += m_Inbox->Realtime.size();
                        m_Inbox->Realtime.clear();
                        m_Inbox->Control.clear();
                        m_Inbox->Bytes = 0;
                    }
                    m_Ended = true;
                }
                else
                    return false;

                if (m_Inbox->Terminal)
                {
                    lock.unlock(); // resetCallbacks can wait for a worker holding a callback lock
                    ReleasePeer();
                }
                return true;
            }

            SendResult Send(ConnectionId id, Channel lane, const uint8_t* data, std::size_t size) override
            {
                if (!Active(id) || !m_Opened)
                    return SendResult::Closed;
                if (!data || !size || (lane != Channel::Control && lane != Channel::Realtime))
                    return SendResult::Invalid;
                auto& channel = lane == Channel::Control ? m_Control : m_Realtime;
                if (size > (lane == Channel::Control ? MaxControlBytes : MaxRealtimeBytes) ||
                    size > channel->maxMessageSize())
                    return SendResult::TooLarge;
                if (!channel->isOpen() || m_Peer->state() != Peer::State::Connected)
                    return SendResult::Closed;

                // Once SCTP starts buffering, wait for that packet to drain. This
                // bounds the SDK backlog to one message, even for tiny payloads.
                if (size > m_Inbox->ByteLimit || BufferedBytes() != 0)
                {
                    ++m_Stats.BackpressureCount;
                    return SendResult::Backpressure;
                }
                try
                {
                    // A false result normally means buffered, so retrying would
                    // duplicate a reliable message. Disconnection is terminal.
                    if (!channel->send(reinterpret_cast<const rtc::byte*>(data), size) &&
                        !channel->bufferedAmount() && m_Peer->bytesSent() <= m_Stats.BytesSent)
                    {
                        m_Inbox->Stop(EventType::Failed, "SCTP did not accept message");
                        return SendResult::Closed;
                    }
                    m_Stats.BytesSent += size;
                    return SendResult::Accepted;
                }
                catch (const std::exception&)
                {
                    m_Inbox->Stop(EventType::Failed, "Data channel send failed");
                    return SendResult::Closed;
                }
            }

            void Close(ConnectionId id) override
            {
                if (!m_Inbox || id != m_Generation)
                    return;
                m_Inbox->Stop(EventType::Closed);
                ReleasePeer();
            }

            TransportStats Stats() const override
            {
                auto stats = m_Stats;
                if (m_Peer)
                {
                    stats.BufferedBytes = BufferedBytes();
                    // Bytes accepted into the SDK queue are counted only after SCTP takes them.
                    stats.BytesSent -= stats.BufferedBytes;
                    if (const auto rtt = m_Peer->rtt())
                        stats.RttMs = static_cast<uint32_t>(rtt->count());
                }
                if (m_Inbox)
                {
                    std::lock_guard lock(m_Inbox->Mutex);
                    stats.QueuedBytes = m_Inbox->Bytes;
                    stats.BytesReceived = m_Inbox->Received;
                    stats.DroppedRealtime = m_Inbox->Dropped;
                }
                return stats;
            }

        private:
            bool Active(ConnectionId id) const
            {
                return m_Peer && id == m_Generation && !m_Inbox->Stopped();
            }

            std::size_t BufferedBytes() const
            {
                return (m_Control ? m_Control->bufferedAmount() : 0) +
                       (m_Realtime ? m_Realtime->bufferedAmount() : 0);
            }

            std::shared_ptr<rtc::DataChannel> CreateChannel(Channel lane, uint16_t stream)
            {
                rtc::DataChannelInit init;
                init.negotiated = true;
                init.id = stream;
                if (lane == Channel::Realtime)
                {
                    init.reliability.unordered = true;
                    init.reliability.maxRetransmits = 0;
                }
                auto channel = m_Peer->createDataChannel(lane == Channel::Control ? "Control" : "Realtime", init);
                const std::weak_ptr<Inbox> weak = m_Inbox;
                channel->onMessage([weak, lane](rtc::message_variant message) {
                    if (auto inbox = weak.lock())
                    {
                        try
                        {
                            inbox->Receive(lane, message);
                        }
                        catch (const std::exception&)
                        {
                            inbox->Stop(EventType::Failed, "Receive queue allocation failed");
                        }
                    }
                });
                channel->onClosed([weak] {
                    if (auto inbox = weak.lock())
                        inbox->Stop(EventType::Closed);
                });
                channel->onError([weak](std::string) {
                    if (auto inbox = weak.lock())
                        inbox->Stop(EventType::Failed, "Data channel error");
                });
                return channel;
            }

            bool PollHandshake(TransportEvent& event)
            {
                if (std::chrono::steady_clock::now() >= m_Deadline)
                {
                    m_Inbox->Stop(EventType::Failed, "ICE negotiation timed out");
                    return false;
                }
                if (!m_Described)
                {
                    if (m_Peer->gatheringState() != Peer::GatheringState::Complete)
                        return false;
                    auto local = m_Peer->localDescription();
                    if (!local || !local->ended() || local->candidates().empty())
                    {
                        m_Inbox->Stop(EventType::Failed, "No usable ICE candidates");
                        return false;
                    }
                    local->removeIceOption("trickle");
                    auto text = local->generateSdp();
                    if (text.empty() || text.size() > MaxDescriptionBytes)
                    {
                        m_Inbox->Stop(EventType::Failed, "Local description size invalid");
                        return false;
                    }
                    if (m_Inbox->Stopped())
                        return false;
                    event = {};
                    event.Id = m_Generation;
                    event.Type = EventType::Description;
                    event.Text = std::move(text);
                    m_Described = true;
                    return true;
                }

                // Wait for nomination, not just a provisional ICE connection. This
                // generation disallows renegotiation, so the final pair is stable.
                if (!m_RemoteSet || !m_Control->isOpen() || !m_Realtime->isOpen() ||
                    m_Peer->iceState() != Peer::IceState::Completed)
                    return false;
                const auto route = SelectedPath(*m_Peer, m_RelayOnly);
                if (route == Path::Unknown || (m_RelayOnly && route != Path::Relay))
                {
                    m_Inbox->Stop(EventType::Failed, "ICE path did not meet connection policy");
                    return false;
                }
                if (m_Inbox->Stopped())
                    return false;
                m_Stats.Route = route;
                m_Opened = true;
                event = {};
                event.Id = m_Generation;
                event.Type = EventType::Open;
                return true;
            }

            void ReleasePeer()
            {
                if (!m_Peer)
                    return;
                m_Stats.BytesSent -= BufferedBytes();
                if (const auto rtt = m_Peer->rtt())
                    m_Stats.RttMs = static_cast<uint32_t>(rtt->count());
                m_Peer->resetCallbacks();
                if (m_Control)
                    m_Control->resetCallbacks();
                if (m_Realtime)
                    m_Realtime->resetCallbacks();
                m_Control.reset();
                m_Realtime.reset();
                m_Peer.reset();
            }

            std::unique_ptr<Peer> m_Peer;
            std::shared_ptr<rtc::DataChannel> m_Control;
            std::shared_ptr<rtc::DataChannel> m_Realtime;
            std::shared_ptr<Inbox> m_Inbox;
            TransportStats m_Stats;
            std::chrono::steady_clock::time_point m_Deadline{};
            ConnectionId m_Generation = 0;
            bool m_Initiator = false;
            bool m_RelayOnly = false;
            bool m_Described = false;
            bool m_RemoteSet = false;
            bool m_Opened = false;
            bool m_Ended = false;
        };
    }

    std::unique_ptr<INetTransport> CreateRtcTransport()
    {
        return std::make_unique<RtcTransport>();
    }
}
