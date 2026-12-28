#include "WUI/Common/AssetSearchIndex.h"
#include "WUI/Common/AssetThumbnailRenderer.h"
#include "WUI/Common/AssetReferenceField.h"
#include "World/Utils/Paths.h"
#include "World/Asset/AssetThumbnailCache.h"
#include <yaml-cpp/yaml.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <fstream>
#include <future>
#include <thread>
#include <cctype>
#include <unordered_set>

namespace World::Editor
{
    namespace fs = std::filesystem;
    std::string AssetExtensionsForType(const std::string& type)
    {
        static const std::unordered_map<std::string, std::string> types {
            {"material",".wmat"}, {"physicsmaterial",".wphysmat"}, {"physmat",".wphysmat"},
            {"physicalmaterial",".wphysmat"}, {"texture",".wtex"}, {"texture2d",".wtex"},
            {"textureasset",".wtex"}, {"texturesource",".png|.jpg|.jpeg|.tga|.bmp"},
            {"image",".wtex|.png|.jpg|.jpeg|.bmp|.tga"}, {"mesh",".wmodel"}, {"model",".wmodel"},
            {"staticmesh",".wmodel"}, {"wmodel",".wmodel"}, {"modelsource",".gltf|.glb|.fbx|.obj"},
            {"skeleton",".wskeleton"}, {"wskeleton",".wskeleton"}, {"animationclip",".wclip"},
            {"wanimationclip",".wclip"}, {"animation clip",".wclip"}, {"clip",".wclip"},
            {"animation",".wclip"}, {"animgraph",".wanimgraph"}, {"animationgraph",".wanimgraph"},
            {"motionmatching",".wmm"}, {"motionmatchingdb",".wmm"}, {"wmm",".wmm"},
            {"posespacedeformer",".wpsd"}, {"psd",".wpsd"}, {"wpsd",".wpsd"},
            {"spriteatlas",".watlas"}, {"atlas",".watlas"}, {"textureatlas",".watlas"},
            {"spriteanimation",".wanim"}, {"animation2d",".wanim"}, {"tilemap",".wtilemap"},
            {"ruletile",".wruletile"}, {"rule",".wruletile"}, {"autotile",".wruletile"},
            {"prefab",".wprefab"}, {"scene",".wlevel"}, {"level",".wlevel"}, {"shader",".slang"},
            {"materialshader",".slang"}, {"script",".lua|.luau"}, {"uidocument",".wui|.ui.luau"},
            {"ui",".wui|.ui.luau"}, {"uitheme",".wuitheme"}, {"curve",".wcurve"},
            {"levelsequence",".wseq"}, {"sequence",".wseq"}, {"wsequence",".wseq"},
            {"cloth",".wcloth"}, {"wcloth",".wcloth"}, {"foliage",".wfoliage"}, {"terrain",".wterrain"},
            {"pcg",".wpcg|.wpcggraph"}, {"pcgrule",".wpcg|.wpcggraph"}, {"input",".weinput"},
            {"behaviortree",".wbt|.wbehaviortree"}, {"bt",".wbt|.wbehaviortree"}, {"behaviortreeasset",".wbt|.wbehaviortree"},
            {"blackboard",".wbb|.wblackboard"}, {"bb",".wbb|.wblackboard"}, {"blackboardasset",".wbb|.wblackboard"},
            {"eqs",".weqs|.weqsquery"}, {"eqsquery",".weqs|.weqsquery"}, {"eqsasset",".weqs|.weqsquery"},
            {"envquery",".weqs|.weqsquery"}, {"vfx",".wvfx|.wparticle"}, {"particle",".wvfx|.wparticle"},
            {"visualeffect",".wvfx|.wparticle"}, {"effect",".wvfx|.wparticle"},
            {"audio",".waudio|.wav|.mp3|.ogg|.flac"}, {"sound",".wsound|.waudio|.wav|.mp3|.ogg|.flac"},
            {"soundevent",".wsound|.waudio|.wav|.mp3|.ogg|.flac"}, {"font",".ttf|.otf"}
        };
        auto key = AssetSearch::Lower(type);
        key.erase(std::remove(key.begin(),key.end(),' '),key.end());
        if (key=="beziercurve") key="curve";
        if (key=="gltf" || key=="fbx") key="modelsource";
        if (key == "asset")
        {
            static const std::string all = [] {
                std::string result;
                for (const auto& entry : types) result += entry.second + "|";
                return result;
            }();
            return all;
        }
        const auto it = types.find(key);
        return it == types.end() ? std::string() : it->second;
    }
}

namespace World::Editor::AssetSearch
{
    using Clock = std::chrono::steady_clock;
    std::string Lower(std::string value)
    {
        for (char& c : value)
            if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        return value;
    }

    bool Matches(const std::string& path, const std::string& suffixes)
    {
        const auto name = Lower(path);
        for (size_t begin = 0; begin < suffixes.size();)
        {
            const size_t end = suffixes.find('|', begin);
            const auto len = (end == std::string::npos ? suffixes.size() : end) - begin;
            if (len && len <= name.size() && name.compare(name.size() - len, len, suffixes, begin, len) == 0)
                return true;
            if (end == std::string::npos) break;
            begin = end + 1;
        }
        return false;
    }

    fs::path DiskPath(const std::string& logical)
    {
        return logical.rfind("engine/", 0) == 0
            ? Paths::EngineContentRoot() / fs::u8path(logical.substr(7))
            : Paths::AssetRoot() / fs::u8path(logical);
    }

    std::string LogicalPath(std::string value)
    {
        std::replace(value.begin(), value.end(), '\\', '/');
        if (value.rfind("assets/", 0) == 0) value.erase(0,7);
        if (value.rfind("Engine/content/",0) == 0 || value.rfind("engine/content/",0) == 0)
            value = "engine/" + value.substr(15);
        else if (value.rfind("Engine/",0) == 0) value.replace(0,7,"engine/");
        return value;
    }
    bool Normalize(std::string& value, bool allowEngine)
    {
        value = LogicalPath(std::move(value));
        if (value.empty() || value.front() == '/' || value.find(':') != std::string::npos ||
            value.find_first_of("\r\n\t") != std::string::npos || value.find('\0') != std::string::npos)
            return false;
        const auto path = fs::u8path(value);
        for (const auto& component : path)
            if (component == ".." || component == "." || component.empty()) return false;
        value = path.generic_u8string();
        const bool engine = value.rfind("engine/",0) == 0;
        if (engine && !allowEngine) return false;
        const auto& root = engine ? Paths::EngineContentRoot() : Paths::AssetRoot();
        if (root.empty()) return false;
        std::error_code ec;
        const auto file = DiskPath(value);
        if (!fs::is_regular_file(file,ec)) return false;
        const auto relative = fs::relative(file,root,ec);
        return !ec && !relative.empty() && !relative.is_absolute() && *relative.begin() != "..";
    }
    const File* Snapshot::Find(const std::string& path) const
    {
        const auto it = Lookup.find(Lower(path));
        return it == Lookup.end() ? nullptr : &Files[it->second];
    }

    namespace
    {
        void ReadSlices(File& file, const fs::path& disk)
        {
            // This worker never touches the live atlas cache or the renderer's string pool.
            std::ifstream in(disk, std::ios::binary);
            if (!in) return;
            try
            {
                auto doc = YAML::Load(in);
                const int width = doc["Width"].as<int>(), height = doc["Height"].as<int>();
                if (width <= 0 || height <= 0 || !doc["Sprites"].IsSequence()) return;
                file.Width = width; file.Height = height;
                file.Texture = LogicalPath(doc["TexturePath"].as<std::string>());
                std::unordered_set<std::string> seen;
                for (auto node : doc["Sprites"])
                {
                    auto rect = node["Rect"];
                    if (!rect.IsSequence() || rect.size() < 4) continue;
                    Slice part {node["Name"].as<std::string>(), rect[0].as<float>(), rect[1].as<float>(),
                        rect[2].as<float>(), rect[3].as<float>()};
                    if (part.Name.empty() || !seen.insert(part.Name).second || !(part.X >= 0 && part.Y >= 0 &&
                        part.W > 0 && part.H > 0 && part.X+part.W <= width && part.Y+part.H <= height)) continue;
                    file.Slices.push_back(std::move(part));
                }
            }
            catch (const YAML::Exception&) { file.Slices.clear(); }
        }
        struct ScanProgress
        {
            std::atomic<bool> Cancelled{false};
            std::shared_ptr<const Snapshot> Early;
        };
        struct Index
        {
            fs::path Project, Engine;
            std::future<std::shared_ptr<const Snapshot>> Job;
            std::shared_ptr<ScanProgress> Scan;
            std::shared_ptr<const Snapshot> Data, Preview;
            uint64_t Epoch = 0, Started = 0, Generation = 0;
            Clock::time_point Next {};
            bool Dirty = true, Failed = false;
        };
        Index& State() { static Index index; return index; }
        // Build the order once on the index worker. A keystroke only filters the
        // existing rows and buckets them by match quality, even for large atlases.
        void BuildRows(Snapshot& snapshot)
        {
            std::unordered_map<std::string, size_t> names, parents;
            size_t count = snapshot.Files.size();
            for (const auto& file : snapshot.Files)
            {
                ++names[Lower(file.Name)];
                ++parents[Lower(fs::u8path(file.Folder).filename().generic_u8string()+"/"+file.Name)];
                count += file.Slices.size();
            }
            snapshot.Rows.reserve(count);
            for (size_t i=0;i<snapshot.Files.size();++i)
            {
                auto& file=snapshot.Files[i];
                file.Source.clear();
                if (names[Lower(file.Name)]>1)
                {
                    auto parent=fs::u8path(file.Folder).filename().generic_u8string();
                    if (parents[Lower(parent+"/"+file.Name)]>1) parent=file.Folder;
                    file.Source=(parent.empty()?"":parent+" ")+file.Extension;
                }
                snapshot.Rows.push_back({i,{file.Path,{},file.Name,file.Source},Lower(file.Name)});
                if (file.Slices.empty()) continue;
                const auto source=file.Source.empty()?file.Name:file.Source.substr(0,file.Source.size()-file.Extension.size())+"· "+file.Name;
                for (const auto& slice : file.Slices)
                    snapshot.Rows.push_back({i,{file.Path,slice.Name,slice.Name,source},Lower(slice.Name)});
            }
            std::sort(snapshot.Rows.begin(),snapshot.Rows.end(),[](const SearchRow& a,const SearchRow& b){
                return a.Item.Name!=b.Item.Name?a.Item.Name<b.Item.Name:a.Item.Path<b.Item.Path;
            });
        }
        std::shared_ptr<const Snapshot> Build(fs::path project, fs::path engine, std::shared_ptr<const Snapshot> old,
            std::shared_ptr<ScanProgress> scan)
        {
            auto next = std::make_shared<Snapshot>();
            std::vector<std::pair<size_t,fs::path>> atlases;
            bool modified = false;
            for (bool fromEngine : {false,true})
            {
                const auto& root = fromEngine ? engine : project;
                if (root.empty()) continue;
                std::error_code ec;
                fs::recursive_directory_iterator it(root,fs::directory_options::skip_permission_denied,ec), last;
                while (it != last)
                {
                    if (scan->Cancelled.load(std::memory_order_relaxed)) return {};
                    const auto entry = *it;
                    const auto& path = entry.path();
                    const auto filename = path.filename().generic_u8string();
                    if (filename.empty() || filename[0] == '.' || entry.is_symlink(ec))
                        it.disable_recursion_pending();
                    else if (entry.is_regular_file(ec) && path.has_extension())
                    {
                        auto logical = (fromEngine ? "engine/" : "") + path.lexically_relative(root).generic_u8string();
                        auto lower = Lower(logical);
                        const auto ext = Lower(path.extension().generic_u8string());
                        if (ext != ".entity" && ext != ".bak" && ext != ".tmp" && ext != ".meta" && ext != ".wtexc" &&
                            !Matches(lower,".wmat.png|.wmodel.png|.wprefab.png|.wlevel.png|.wvfx.png|.wui.png"))
                        {
                            const auto stamp = entry.last_write_time(ec).time_since_epoch().count();
                            const auto size = entry.file_size(ec);
                            if (!ec && next->Lookup.emplace(lower,next->Files.size()).second)
                            {
                                const auto* prior = old ? old->Find(logical) : nullptr;
                                if (prior && prior->Stamp == stamp && prior->Size == size && prior->Path == logical)
                                    next->Files.push_back(*prior);
                                else
                                {
                                    modified = true;
                                    File file;
                                    file.Path = logical; file.Name = path.stem().generic_u8string();
                                    file.Folder = fs::u8path(logical).parent_path().generic_u8string();
                                    file.Engine = fromEngine; file.Stamp = stamp; file.Size = size;
                                    file.Extension = ext; file.Search = std::move(lower);
                                    if (ext == ".watlas") atlases.emplace_back(next->Files.size(),path);
                                    next->Files.push_back(std::move(file));
                                }
                            }
                        }
                    }
                    it.increment(ec);
                    if (ec) ec.clear();
                }
            }
            if (old && !modified && old->Files.size()==next->Files.size()) return old;

            // A large atlas library must not delay ordinary file results. Publish
            // a separate immutable snapshot with the first decoded sprites while
            // the remaining files load. During a refresh keep the last good index.
            constexpr size_t firstBatch = 8;
            size_t begin = 0;
            auto decode = [&](size_t i) {
                const auto& [index,path] = atlases[i];
                ReadSlices(next->Files[index],path);
            };
            if (!old && atlases.size()>firstBatch)
            {
                for (;begin<firstBatch && !scan->Cancelled;++begin) decode(begin);
                if (scan->Cancelled) return {};
                auto early = std::make_shared<Snapshot>(*next);
                BuildRows(*early);
                std::atomic_store(&scan->Early,std::shared_ptr<const Snapshot>(std::move(early)));
            }
            // Only the index worker joins these jobs. Each file has one writer,
            // and the file vector is no longer resized during decoding.
            std::atomic<size_t> cursor{begin};
            const auto decodeBatch = [&] {
                while (!scan->Cancelled.load(std::memory_order_relaxed))
                {
                    const auto i=cursor.fetch_add(1,std::memory_order_relaxed);
                    if (i>=atlases.size()) break;
                    decode(i);
                }
            };
            std::vector<std::future<void>> helpers;
            const auto workers = std::min(4u,std::max(1u,std::thread::hardware_concurrency()/4));
            for (unsigned i=1;i<workers && atlases.size()-begin>i*firstBatch;++i)
                helpers.emplace_back(std::async(std::launch::async,decodeBatch));
            decodeBatch();
            for (auto& helper:helpers) helper.get();
            if (scan->Cancelled) return {};
            BuildRows(*next);
            return next;
        }
    }
    void Invalidate()
    {
        auto& s=State();
        if (s.Scan) s.Scan->Cancelled=true;
        if (s.Preview) { s.Preview.reset(); ++s.Generation; }
        s.Dirty=true;
        ++s.Epoch;
    }
    View Current()
    {
        auto& s = State();
        const auto now = Clock::now();
        if (s.Project != Paths::AssetRoot() || s.Engine != Paths::EngineContentRoot())
        {
            s.Project = Paths::AssetRoot(); s.Engine = Paths::EngineContentRoot();
            s.Data.reset(); s.Failed = false; Invalidate(); ++s.Generation;
            AssetThumbnailCache::Get().Clear();
            AssetThumbnailRenderer::Invalidate();
        }
        if (s.Scan && !s.Data && !s.Preview && s.Started==s.Epoch)
        {
            s.Preview=std::atomic_load(&s.Scan->Early);
            if (s.Preview) ++s.Generation;
        }
        if (s.Job.valid() && s.Job.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        {
            s.Scan.reset();
            if (s.Preview) { s.Preview.reset(); ++s.Generation; }
            try
            {
                auto data = s.Job.get();
                if (s.Started == s.Epoch && data)
                {
                    if (s.Data && s.Data!=data)
                        for (const auto& file : s.Data->Files)
                        {
                            const auto* fresh = data->Find(file.Path);
                            if (!fresh || file.Path != fresh->Path || file.Stamp != fresh->Stamp || file.Size != fresh->Size)
                            {
                                AssetThumbnailRenderer::Invalidate(file.Path);
                                if (auto* thumb = AssetThumbnailCache::Get().GetThumbnail(file.Path))
                                {
                                    *thumb = {};
                                    thumb->Path = file.Path;
                                    thumb->Category = AssetThumbnailCache::DetectCategory(file.Path);
                                }
                            }
                        }
                    if (s.Data!=data) { s.Data = std::move(data); ++s.Generation; }
                    s.Failed = false;
                }
            }
            catch (...) { s.Failed = true; }
            s.Next = now + std::chrono::seconds(10);
        }
        if (!s.Job.valid() && (s.Dirty || now >= s.Next))
        {
            s.Started = s.Epoch; s.Dirty = false;
            s.Scan=std::make_shared<ScanProgress>();
            s.Job = std::async(std::launch::async, Build, s.Project,s.Engine,s.Data,s.Scan);
        }
        return {s.Data?s.Data:s.Preview, s.Job.valid(), s.Failed, s.Generation};
    }
}
