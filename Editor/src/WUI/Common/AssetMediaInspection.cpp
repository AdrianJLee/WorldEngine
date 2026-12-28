#include "WUI/Common/AssetInspection.h"

#include "World/Audio/AudioCooker.h"
#include "World/Audio/SoundEvent.h"
#include "World/Audio/VoicePool.h"
#include "World/Audio/WasapiBackend.h"
#include "World/Audio/WaveOutBackend.h"
#include "World/Core/Thread/JobSystem.h"
#include "World/Renderer/SpriteAnimation.h"
#include "World/Renderer/Texture/TextureLibrary.h"
#include "World/Renderer/TextureAtlas.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiTextureRegistry.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

namespace World::Editor
{
    namespace
    {
        using namespace Wui;
        using Clock = std::chrono::steady_clock;
        constexpr const char* AudioSuffixes = ".waudio|.wav|.mp3|.ogg|.flac";

        void Notice(WuiContext& ctx, WuiId id, const WuiRect& area, const WuiTheme& theme,
            const std::string& message, bool error = true)
        {
            ctx.PushClipRect(area);
            LabelWrapped(ctx, {area.X, area.Y}, message, area.W, error ? theme.Warning : theme.TextMuted,
                theme.FontSizeBody, theme);
            ctx.PopClipRect();
            WuiAccessNode node;
            node.Id = id ^ HashId("media.status");
            node.Kind = "label";
            node.Label = message;
            node.Rect = area;
            node.Interactive = false;
            WuiAccessibility::Get().Register(node);
        }

        struct Layout
        {
            WuiRect Caption, Canvas, Timeline, Play, Stop, Time;

            Layout(const WuiRect& area, const WuiTheme& theme)
            {
                const float h = theme.ControlHeight, gap = theme.PadSmall;
                const float buttonW = std::min(72.0f, (area.W - gap) * 0.5f);
                const bool compact = area.W < 2 * buttonW + 132.0f;
                Play = {area.X, area.Y + area.H - h, buttonW, h};
                Stop = {Play.X + buttonW + gap, Play.Y, buttonW, h};
                const float timeX = compact ? area.X : Stop.X + buttonW + theme.Pad;
                Time = {timeX, compact ? Play.Y - h : Play.Y, area.X + area.W - timeX, h};
                Timeline = {area.X + gap, Time.Y - h - gap, std::max(1.0f, area.W - 2 * gap), h};
                Caption = {area.X, area.Y, area.W, h};
                Canvas = {area.X, area.Y + h, area.W, std::max(0.0f, Timeline.Y - area.Y - h)};
            }
        };

        void Caption(WuiContext& ctx, WuiId id, const WuiRect& area, const WuiTheme& theme,
            const std::string& text, bool error = false)
        {
            const auto shown = EllipsizeMiddleToWidth(ctx, text, area.W, theme.FontSizeSmall);
            Label(ctx, {area.X, area.Y + theme.PadSmall}, shown,
                error ? theme.Warning : theme.Text, theme.FontSizeSmall);
            if (shown != text) Tooltip(ctx, area, text);
            WuiAccessNode node;
            node.Id = id;
            node.Kind = "label";
            node.Label = text;
            node.Rect = area;
            node.Interactive = false;
            WuiAccessibility::Get().Register(node);
        }

        bool Scrub(WuiContext& ctx, WuiId id, const Layout& layout, const WuiTheme& theme,
            float& position, float duration)
        {
            const float before = position;
            const WuiId slider = id ^ HashId("media.timeline");
            SliderFloat(ctx, slider, layout.Timeline, position, 0.0f, duration, theme);
            position = std::clamp(position, 0.0f, duration);
            char text[64];
            std::snprintf(text, sizeof(text), "%.2f / %.2f s", position, duration);
            Caption(ctx, id ^ HashId("media.clock"), layout.Time, theme, text);
            WuiAccessNode node;
            node.Id = slider;
            node.Kind = "slider";
            node.Label = Tr("asset.preview.timeline", "Preview time");
            node.Value = text;
            node.Rect = layout.Timeline;
            node.Focused = ctx.Focus() == slider;
            WuiAccessibility::Get().Register(node);
            Tooltip(ctx, layout.Timeline, node.Label + "  " + text);
            return before != position;
        }

        class SpriteInspection final : public AssetInspection
        {
        public:
            explicit SpriteInspection(std::string path)
            {
                if (!AssetSearch::Normalize(path, true)) return;
                animation = SpriteAnimation::LoadFromFile(AssetSearch::DiskPath(path).string());
                if (!animation || !animation->GetFrameCount()) return;
                for (const auto& frame : animation->GetAllFrames())
                    if (!std::isfinite(frame.Duration) || frame.Duration <= 0.0f) return;
                duration = animation->GetTotalDuration();
                if (animation->GetLoopMode() == AnimationLoopMode::PingPong) duration *= 2.0f;
                if (!std::isfinite(duration) || duration <= 0.0f) return;
                auto atlasPath = animation->GetAtlasPath();
                if (!AssetSearch::Normalize(atlasPath, true)) return;
                atlas = TextureAtlas::LoadFromFile(AssetSearch::DiskPath(atlasPath).u8string());
                if (!atlas || !atlas->GetWidth() || !atlas->GetHeight()) return;
                auto texturePath = atlas->GetTexturePath();
                if (AssetSearch::Normalize(texturePath, true)) texture = std::move(texturePath);
            }

            void Draw(WuiContext& ctx, WuiId id, const WuiRect& area, const WuiTheme& theme) override
            {
                bool pending = false;
                const auto image = texture.empty() ? nullptr :
                    TextureLibrary::Get().GetOrRequestAsync(texture, true, &pending);
                if (pending)
                    return Notice(ctx, id, area, theme, Tr("asset.preview.loading", "Loading preview..."), false);
                // Failed full-size loads return the material library's 1x1 fallback.
                if (!image || image->GetDesc().DebugName == "Material.White")
                    return Notice(ctx, id, area, theme, Tr("asset.preview.animation_error",
                        "Cannot load the animation, atlas or texture."));

                const auto now = Clock::now();
                if (playing)
                {
                    position += std::chrono::duration<float>(now - last).count();
                    if (position >= duration)
                    {
                        if (animation->GetLoopMode() == AnimationLoopMode::Once)
                        {
                            position = duration;
                            playing = false;
                        }
                        else position = std::fmod(position, duration);
                    }
                }
                last = now;
                const Layout layout(area, theme);
                if (ActionButton(ctx, id ^ HashId("media.play"), layout.Play,
                    playing ? Tr("asset.preview.pause", "Pause") : Tr("asset.preview.play", "Play"), theme))
                {
                    playing = !playing;
                    if (playing && position >= duration) position = 0.0f;
                }
                if (ActionButton(ctx, id ^ HashId("media.stop"), layout.Stop,
                    Tr("asset.preview.stop", "Stop"), theme, playing || position > 0.0f))
                {
                    playing = false;
                    position = 0.0f;
                }
                if (Scrub(ctx, id, layout, theme, position, duration)) playing = false;
                const auto index = animation->SampleFrame(std::min(position, std::nextafter(duration, 0.0f)));
                const auto* frame = animation->GetFrame(index);
                const auto* slice = frame ? atlas->FindSubTexture(frame->NameString) : nullptr;
                const auto rect = slice ? slice->PixelRect : glm::vec4(0.0f);
                const float w = static_cast<float>(atlas->GetWidth()), h = static_cast<float>(atlas->GetHeight());
                Caption(ctx, id ^ HashId("media.frame"), layout.Caption, theme,
                    TrFormat("asset.preview.frame", "Frame {index}/{count}  {name}",
                        {{"index", std::to_string(index + 1)}, {"count", std::to_string(animation->GetFrameCount())},
                         {"name", frame ? frame->NameString : std::string()}}));
                const auto& canvas = layout.Canvas;
                if (!(rect.x >= 0 && rect.y >= 0 && rect.z > 0 && rect.w > 0 &&
                    rect.x + rect.z <= w && rect.y + rect.w <= h))
                    return Notice(ctx, id, canvas, theme, Tr("asset.preview.slice_error", "Missing or invalid atlas sprite."));
                BarSurface(ctx, canvas, theme.ContentBg, theme.Border);
                const float scale = std::min((canvas.W - 2 * theme.Pad) / rect.z, (canvas.H - 2 * theme.Pad) / rect.w);
                if (scale <= 0.0f) return;
                const float width = rect.z * scale, height = rect.w * scale;
                Image(ctx, {canvas.X + (canvas.W - width) * 0.5f, canvas.Y + (canvas.H - height) * 0.5f, width, height},
                    WuiTextureRegistry::Get().Register(image), {rect.x / w, rect.y / h, rect.z / w, rect.w / h}, theme);
            }

        private:
            std::shared_ptr<SpriteAnimation> animation;
            std::shared_ptr<TextureAtlas> atlas;
            std::string texture;
            Clock::time_point last {};
            float duration = 0, position = 0;
            bool playing = false;
        };

        struct Track
        {
            std::filesystem::path Path;
            float Gain = 1, Delay = 0;
            std::shared_ptr<Audio::AudioBuffer> Buffer;
        };

        bool DecodePcm(const std::filesystem::path& path, bool cooked, Audio::AudioBuffer& buffer)
        {
            constexpr size_t header = 40;
            std::ifstream stream(path, std::ios::binary | std::ios::ate);
            const std::streamoff length = stream.tellg();
            if (length < std::streamoff(header) || length - header > UINT32_MAX) return false;
            std::vector<uint8_t> bytes(static_cast<size_t>(length));
            stream.seekg(0);
            if (!stream.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) return false;
            auto u32 = [&](size_t offset)
            {
                uint32_t value;
                std::memcpy(&value, bytes.data() + offset, sizeof(value));
                return value;
            };
            if (!cooked)
            {
                // DecodeWavFromBytes accepts common PCM16 and float32. Check every
                // chunk it will read against the actual file bounds before decoding.
                if (std::memcmp(bytes.data(), "RIFF", 4) || std::memcmp(bytes.data() + 8, "WAVE", 4)) return false;
                bool format = false;
                for (size_t pos = 12; pos + 8 <= bytes.size();)
                {
                    const size_t chunk = u32(pos + 4);
                    if (chunk > bytes.size() - pos - 8) return false;
                    if (!std::memcmp(bytes.data() + pos, "fmt ", 4))
                    {
                        if (chunk < 16) return false;
                        const auto tag = u32(pos + 8) & 0xffffu, bits = u32(pos + 20) >> 16;
                        format = (tag == 1 && bits == 16) || (tag == 3 && bits == 32);
                    }
                    else if (!std::memcmp(bytes.data() + pos, "data", 4))
                        return format && Audio::AudioCooker::DecodeWavFromBytes(bytes.data(), bytes.size(), buffer);
                    if (chunk % 2) return false; // use the system decoder for RIFF padding
                    pos += 8 + chunk;
                }
                return false;
            }
            // ParseCookedBinary resizes from the WAUD v1 header before checking the payload.
            const uint64_t count = uint64_t(u32(12)) * u32(16);
            const bool adpcm = bytes[20] == static_cast<uint8_t>(Audio::AudioFormat::Adpcm);
            const uint64_t payload = bytes.size() - header;
            if (!u32(8) || !count || u32(36) != payload || bytes[20] > static_cast<uint8_t>(Audio::AudioFormat::Adpcm)
                || (adpcm ? (count + 1) / 2 != payload : payload % sizeof(float) || count != payload / sizeof(float)))
                return false;
            Audio::AudioCookSettings settings;
            return Audio::AudioCooker::ParseCookedBinary(bytes.data(), bytes.size(), buffer, settings);
        }

        struct AudioData
        {
            std::vector<Track> Tracks;
            std::array<glm::vec2, 512> Envelope {};
            std::atomic<bool> Ready {false}, Cancelled {false};
            float Duration = 0, Pitch = 1;
            bool Valid = false;

            bool Prepare(std::string path)
            {
                if (!AssetSearch::Normalize(path, true)) return false;
                if (!AssetSearch::Matches(path, ".wsound"))
                    Tracks.push_back({AssetSearch::DiskPath(path)});
                else
                {
                    std::ifstream input(AssetSearch::DiskPath(path));
                    std::ostringstream yaml;
                    yaml << input.rdbuf();
                    Audio::SoundEvent event;
                    if (!event.DeserializeYaml(yaml.str())) return false;
                    if (!std::isfinite(event.GetMinVolume()) || !std::isfinite(event.GetMaxVolume()) ||
                        !std::isfinite(event.GetMinPitchSemitones()) || !std::isfinite(event.GetMaxPitchSemitones())) return false;
                    const auto selected = event.EvaluateTracks({}, {});
                    const float gain = event.EvaluateRandomVolume();
                    Pitch = std::clamp(event.EvaluateRandomPitch(), 0.1f, 4.0f);
                    if (!std::isfinite(Pitch) || !std::isfinite(gain)) return false;
                    for (auto track : selected)
                    {
                        if (!AssetSearch::Matches(track.soundAssetPath, AudioSuffixes) ||
                            !AssetSearch::Normalize(track.soundAssetPath, true) ||
                            !std::isfinite(track.volumeScale) || !std::isfinite(track.delaySeconds)) return false;
                        Tracks.push_back({AssetSearch::DiskPath(track.soundAssetPath),
                            std::clamp(gain * track.volumeScale, 0.0f, 4.0f), std::max(0.0f, track.delaySeconds)});
                    }
                }
                return !Tracks.empty() && Tracks.size() <= Audio::kMaxPhysicalVoices;
            }

            bool Decode()
            {
                for (auto& track : Tracks)
                {
                    if (Cancelled.load()) return false;
                    track.Buffer = std::make_shared<Audio::AudioBuffer>();
                    auto& buffer = *track.Buffer;
                    // Use actual codec output for container formats. The generic OGG
                    // fallback can interpret compressed page bytes as PCM samples.
                    const auto path = track.Path.u8string();
                    if (AssetSearch::Matches(path, ".waudio"))
                    {
                        if (!DecodePcm(track.Path, true, buffer)) return false;
                    }
                    else if (!(AssetSearch::Matches(path, ".wav") && DecodePcm(track.Path, false, buffer)) &&
                        !Audio::AudioCooker::LoadMediaFoundationFile(path, buffer)) return false;
                    if (!buffer.GetFrameCount() || !buffer.GetChannels() || !buffer.GetSampleRate()) return false;
                    Duration = std::max(Duration, track.Delay + buffer.GetDurationSeconds() / Pitch);
                }
                if (!(Duration > 0 && std::isfinite(Duration))) return false;
                Envelope.fill(glm::vec2(0.0f));
                for (const auto& track : Tracks)
                {
                    const auto& buffer = *track.Buffer;
                    const double step = 1.0 / (double(buffer.GetSampleRate()) * Pitch);
                    const auto& samples = buffer.GetSamples();
                    size_t offset = 0;
                    for (uint32_t i = 0; i < buffer.GetFrameCount(); ++i)
                    {
                        if ((i & 4095u) == 0 && Cancelled.load()) return false;
                        const double bucket = (track.Delay + i * step) * Envelope.size() / Duration;
                        auto& range = Envelope[std::min(static_cast<size_t>(bucket), Envelope.size() - 1)];
                        for (uint32_t ch = 0; ch < buffer.GetChannels(); ++ch)
                        {
                            const float value = samples[offset++] * track.Gain;
                            if (!std::isfinite(value)) return false;
                            range.x = std::min(range.x, value);
                            range.y = std::max(range.y, value);
                        }
                    }
                }
                return true;
            }
        };

        // The scene pool can recycle a handle after a project switch. Keep the
        // preview pool private and let only the device callback touch running voices.
        class Audition
        {
        public:
            explicit Audition(const AudioData& audio) : data(audio) {}
            ~Audition()
            {
                if (backend) backend->Shutdown(); // joins before releasing the slots
                for (auto handle : handles) pool.StopVoice(handle, 0.0f);
            }

            bool Start(float start)
            {
                backend = std::make_unique<Audio::WasapiBackend>();
                if (!backend->Initialize(Audio::kDefaultSampleRate, Audio::kDefaultMixBlockFrames))
                {
                    backend = std::make_unique<Audio::WaveOutBackend>();
                    if (!backend->Initialize(Audio::kDefaultSampleRate, Audio::kDefaultMixBlockFrames)) return false;
                }
                rate = backend->GetSampleRate();
                if (!rate) return false;
                for (const auto& track : data.Tracks)
                {
                    const auto handle = pool.AllocateVoice(track.Buffer, Audio::kBusUi, track.Gain,
                        data.Pitch, false, 128, Audio::StealPolicy::StealReject);
                    if (handle == Audio::kInvalidVoiceHandle) return false;
                    handles.push_back(handle);
                }
                Seek(start);
                backend->SetRenderCallback([this](float* left, float* right, uint32_t frames)
                {
                    Render(left, right, frames);
                });
                return backend->Start();
            }

            void Seek(float seconds) { seek.store(seconds); }

            bool Poll(float& position, bool& error)
            {
                const double time = rendered.load();
                if (time != previous)
                {
                    previous = time;
                    lastProgress = Clock::now();
                }
                else if (Clock::now() - lastProgress > std::chrono::seconds(2))
                {
                    error = true;
                    return false;
                }
                const float pending = seek.load();
                if (pending >= 0) return true;
                position = std::min(static_cast<float>(time), data.Duration);
                // WinMM queues three blocks. Let the end reach the speakers before reset.
                return time < data.Duration + 3.0 * backend->GetBufferFrames() / rate;
            }

        private:
            void Render(float* left, float* right, uint32_t frames)
            {
                const float requested = seek.exchange(-1.0f);
                const double time = requested >= 0 ? requested : rendered.load();
                for (size_t i = 0; i < handles.size(); ++i)
                {
                    auto* voice = pool.FindVoice(handles[i]);
                    if (!voice) continue;
                    const auto& track = data.Tracks[i];
                    const double local = time - track.Delay;
                    if (requested >= 0)
                    {
                        voice->Setup(handles[i], track.Buffer, Audio::kBusUi, track.Gain, data.Pitch);
                        voice->SetCursorFrame(std::max(0.0, local) * track.Buffer->GetSampleRate() * data.Pitch);
                        voice->UpdateSpatial({}, {}, {}, {}, static_cast<float>(rate), false, 1.0f);
                    }
                    if (!voice->IsPlaying() || local * rate <= -double(frames)) continue;
                    const auto offset = static_cast<uint32_t>(std::ceil(std::max(0.0, -local * rate)));
                    voice->RenderBlock(left + offset, right + offset, frames - offset, static_cast<float>(rate));
                }
                rendered.store(time + double(frames) / rate);
            }

            const AudioData& data;
            Audio::VoicePool pool;
            std::vector<Audio::VoiceHandle> handles;
            std::unique_ptr<Audio::IAudioBackend> backend;
            uint32_t rate = 0;
            std::atomic<float> seek {-1};
            std::atomic<double> rendered {0};
            double previous = -1;
            Clock::time_point lastProgress {};
        };

        class AudioInspection final : public AssetInspection
        {
        public:
            explicit AudioInspection(const std::string& path)
            {
                try
                {
                    if (data->Prepare(path))
                    {
                        // No references to the picker, Path roots or this inspection
                        // escape to the worker. Closing can abandon an in-flight decode.
                        JobDecl job;
                        job.Emplace(data);
                        job.Entry = [](void* payload)
                        {
                            auto& audio = **static_cast<std::shared_ptr<AudioData>*>(payload);
                            try { audio.Valid = audio.Decode(); }
                            catch (const std::exception&) { audio.Valid = false; }
                            audio.Ready.store(true);
                        };
                        JobSystem::Kick(std::move(job), JobPriority::Low);
                        return;
                    }
                }
                catch (const std::exception&) {} // malformed event parameter or path
                data->Ready.store(true);
            }

            ~AudioInspection() override
            {
                data->Cancelled.store(true);
                playback.reset();
            }

            void Draw(WuiContext& ctx, WuiId id, const WuiRect& area, const WuiTheme& theme) override
            {
                if (!data->Ready.load())
                    return Notice(ctx, id, area, theme, Tr("asset.preview.loading", "Loading preview..."), false);
                if (!data->Valid)
                    return Notice(ctx, id, area, theme, Tr("asset.preview.audio_error",
                        "No playable audio. Check the source files and installed codecs."));
                if (playback && !playback->Poll(position, outputError)) playback.reset();
                const Layout layout(area, theme);
                if (ActionButton(ctx, id ^ HashId("media.play"), layout.Play,
                    playback ? Tr("asset.preview.pause", "Pause") : Tr("asset.preview.listen", "Listen"), theme))
                {
                    if (playback) playback.reset();
                    else
                    {
                        if (position >= data->Duration) position = 0;
                        try
                        {
                            playback = std::make_unique<Audition>(*data);
                            outputError = !playback->Start(position);
                        }
                        catch (const std::exception&) { outputError = true; }
                        if (outputError) playback.reset();
                    }
                }
                if (ActionButton(ctx, id ^ HashId("media.stop"), layout.Stop, Tr("asset.preview.stop", "Stop"),
                    theme, playback || position > 0.0f))
                {
                    playback.reset();
                    position = 0;
                }
                if (Scrub(ctx, id, layout, theme, position, data->Duration) && playback)
                    playback->Seek(position);

                const auto& first = *data->Tracks.front().Buffer;
                const bool mixed = std::any_of(data->Tracks.begin(), data->Tracks.end(), [&](const Track& track)
                {
                    return track.Buffer->GetChannels() != first.GetChannels() ||
                        track.Buffer->GetSampleRate() != first.GetSampleRate();
                });
                const std::string format = mixed ? Tr("asset.preview.mixed", "Mixed formats") :
                    TrFormat("asset.preview.format", "{channels} ch · {rate} Hz",
                        {{"channels", std::to_string(first.GetChannels())}, {"rate", std::to_string(first.GetSampleRate())}});
                Caption(ctx, id ^ HashId("media.format"), layout.Caption, theme,
                    outputError ? Tr("asset.preview.output_error", "Audio output unavailable.") :
                    TrFormat("asset.preview.tracks", "{format} · Tracks {count}",
                        {{"format", format}, {"count", std::to_string(data->Tracks.size())}}), outputError);

                const auto& r = layout.Canvas;
                if (r.H <= 2 * theme.Pad || r.W <= 2 * theme.Pad) return;
                BarSurface(ctx, r, theme.ContentBg, theme.Border);
                const float mid = r.Y + 0.5f * r.H, scale = 0.5f * r.H - theme.Pad;
                const float left = r.X + theme.PadSmall, width = r.W - 2 * theme.PadSmall;
                const float cursor = left + width * (position / data->Duration);
                LineSegment(ctx, {left, mid}, {left + width, mid}, theme.BorderStrong);
                const auto& wave = data->Envelope;
                const size_t columns = std::clamp(static_cast<size_t>(std::max(1.0f, width)), size_t(1), wave.size());
                const float dx = width / static_cast<float>(columns);
                for (size_t i = 0; i < columns; ++i)
                {
                    glm::vec2 range(0.0f);
                    for (size_t k = i * wave.size() / columns; k < (i + 1) * wave.size() / columns; ++k)
                    {
                        range.x = std::min(range.x, wave[k].x);
                        range.y = std::max(range.y, wave[k].y);
                    }
                    const float x = left + (static_cast<float>(i) + 0.5f) * dx;
                    if (range.y > range.x)
                        LineSegment(ctx, {x, mid - std::min(1.0f, range.y) * scale},
                            {x, mid - std::max(-1.0f, range.x) * scale}, x < cursor ? theme.Accent : theme.TextMuted, dx);
                }
                LineSegment(ctx, {cursor, mid - scale}, {cursor, mid + scale}, theme.TextBright);
            }

        private:
            std::shared_ptr<AudioData> data = std::make_shared<AudioData>();
            std::unique_ptr<Audition> playback;
            float position = 0.0f;
            bool outputError = false;
        };
    }

    InspectionPtr InspectMediaAsset(const AssetSearch::File& file)
    {
        if (AssetSearch::Matches(file.Path, ".wanim"))
            return std::make_shared<SpriteInspection>(file.Path);
        if (AssetSearch::Matches(file.Path, AudioSuffixes) || AssetSearch::Matches(file.Path, ".wsound"))
            return std::make_shared<AudioInspection>(file.Path);
        return nullptr;
    }
}
