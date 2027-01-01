#include "WUI/Common/AssetReferenceField.h"
#include "WUI/Common/AssetFavoritesService.h"
#include "WUI/Common/AssetInspection.h"
#include "WUI/Common/AssetThumbnailRenderer.h"
#include "WUI/Common/EditorAssetTypes.h"
#include "WUI/Common/EditorPanel.h"
#include "World/Core/KeyCodes.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLayoutStore.h"
#include "World/WUI/WuiLocalization.h"
#include "World/Utils/Paths.h"
#include <yaml-cpp/yaml.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <optional>
#include <sstream>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace World::Editor
{
namespace
{
    using namespace Wui;
    using namespace AssetSearch;
    using Clock = std::chrono::steady_clock;
    namespace fs = std::filesystem;
    std::string TrAsset(const char* id, const char* fallback)
    {
        return Tr(std::string("asset.field.") + id, fallback);
    }
    struct Preferences
    {
        fs::path Path, Project;
        std::string Layout;
        std::vector<std::string> Recent;
        bool Grid = false;
        unsigned Scale = 1;
        void Load()
        {
            const char* layout = std::getenv("WLD_WUI_LAYOUT_PATH");
            if (Project == Paths::AssetRoot() && Layout==(layout?layout:"") && !Path.empty()) return;
            // Have the shared store import legacy favorites before any view-setting write.
            AssetFavoritesService::Get();
            Project = Paths::AssetRoot();
            Layout=layout?layout:"";
            const auto paths = WuiLayoutStore::PathsFor(WLD_LOCAL_DIR, Paths::ProjectDir(),
                layout && *layout ? fs::u8path(layout) : fs::path{});
            Path = paths.Browser.parent_path() / "asset-picker.json";
            Recent.clear(); Grid = false; Scale = 1;
            std::ifstream in(Path);
            if (!in) return;
            try
            {
                auto doc = YAML::Load(in);
                Grid = doc["grid"].as<bool>(false);
                Scale = std::min(2u, doc["size"].as<unsigned>(1));
                for (auto item : doc["recent"]) if (item.IsScalar() && Recent.size()<32) Recent.push_back(item.as<std::string>());
            }
            catch (const YAML::Exception&) { Recent.clear(); }
        }
        void Save(PanelHost& host) const
        {
            const auto& favorites = AssetFavoritesService::Get();
            if (favorites.MigrationPending())
            {
                host.Notify(favorites.Error());
                return;
            }
            std::ostringstream stream;
            stream << "{\"grid\":" << (Grid ? "true" : "false") << ",\"size\":" << Scale << ",\"recent\":[";
            for (size_t i=0; i<Recent.size(); ++i) stream << (i ? "," : "") << std::quoted(Recent[i]);
            stream << "]}";
            std::string error;
            if (!WuiLayoutStore::SaveJson(Path,stream.str(),&error)) host.Notify(error);
        }
        void Remember(const Choice& c, PanelHost& host)
        {
            if (c.Local || c.Path.empty()) return;
            const auto key = c.Key();
            Recent.erase(std::remove(Recent.begin(),Recent.end(),key),Recent.end());
            Recent.insert(Recent.begin(), key);
            if (Recent.size()>32) Recent.resize(32);
            Save(host);
        }
    };
    Preferences& Prefs() { static Preferences prefs; prefs.Load(); return prefs; }
    enum class Page { List, Filters, Groups, Context, Path, Preview };
    enum class Scope { All, Project, Engine, Recent, Favorites, Group, Folder, Atlas, FavoriteFolder };
    struct Result
    {
        const Choice* Item;
        bool Folder = false;
    };
    struct FileVersion
    {
        std::int64_t Stamp;
        std::uintmax_t Size;
        bool Matches(const File& file) const { return Stamp==file.Stamp && Size==file.Size; }
    };
    struct Picker
    {
        WuiId Id = 0;
        WuiContext::EditBinding Binding {};
        uint64_t Frame = 0, Generation = 0, FavoriteRevision = 0;
        std::string Owner, Original, OriginalSprite, Folder, Query, PreviousQuery, Error, Draft;
        std::string Group, FolderQuery;
        // Result pointers borrow from these two owners until the next Search.
        std::shared_ptr<const Snapshot> ResultsSnapshot;
        std::vector<Choice> LocalItems;
        std::vector<Result> Items;
        std::vector<std::string> Folders;
        Page Mode = Page::List;
        Scope Where = Scope::All, FolderParent = Scope::Favorites;
        Choice Target;
        // Keep the original file record alive while the index publishes new snapshots.
        View TargetView;
        std::optional<FileVersion> PendingVersion;
        bool TargetStale = false;
        Clock::time_point NextPreviewCheck {};
        bool FromField = false, Rebuild = true, WantFocus = false, LostSelection = false;
        float Scroll = 0, FilterScroll = 0, MenuScroll = 0;
        int Cursor = 0;
        std::string Hover;
        Clock::time_point Since {};
        InspectionPtr Preview;
        uint64_t Opened = 0;
        void Switch(Page mode)
        {
            Preview.reset(); Hover.clear(); Error.clear(); Mode = mode;
            if (mode!=Page::Preview && mode!=Page::Context)
            {
                TargetView={};
                PendingVersion.reset();
                TargetStale=false;
            }
            FilterScroll=MenuScroll=0;
            WantFocus = true;
        }
        void FilterBy(Scope scope, const std::string& key = {})
        {
            if (scope==Scope::FavoriteFolder)
            {
                FolderParent=Where;
                FolderQuery=Query;
                Query.clear();
            }
            if (scope==Scope::Group) Group=key;
            Where=scope;
            Folder=(scope==Scope::Folder || scope==Scope::FavoriteFolder || scope==Scope::Atlas) ? key : "";
            Scroll=0; Cursor=0; LostSelection=false; Rebuild=true;
            Switch(Page::List);
        }
    };
    struct Tracked { WuiContext* Context; std::weak_ptr<Picker> State; };
    std::vector<Tracked>& Sessions() { static std::vector<Tracked> sessions; return sessions; }

    std::string BaseName(const std::string& path)
    {
        const auto first = path.find_last_of("/\\");
        const auto name = path.substr(first == std::string::npos ? 0 : first+1);
        if (name.size()>8 && Lower(name.substr(name.size()-8))==".ui.luau") return name.substr(0,name.size()-8);
        const auto dot = name.find_last_of('.');
        return dot == 0 ? name : name.substr(0,dot);
    }
    bool Contains(const std::vector<std::string>& values,const std::string& value)
    {
        return std::find(values.begin(),values.end(),value)!=values.end();
    }
    bool Accept(const AssetFieldOptions& options, const std::string& path)
    {
        if (!options.BoundAtlas.empty()) return path == LogicalPath(options.BoundAtlas);
        return Matches(path,options.Extensions) && (!options.AcceptPath || options.AcceptPath(path));
    }
    Choice Describe(const std::string& path,const std::string& sprite,const AssetFieldOptions& options)
    {
        bool local = Contains(options.LocalValues,path);
        return {local ? path : LogicalPath(path),sprite,!sprite.empty()?sprite:local?path:BaseName(path),sprite.empty()?"":BaseName(path),local};
    }
    const Slice* FindSlice(const File& file, const std::string& name)
    {
        auto it = std::find_if(file.Slices.begin(), file.Slices.end(),[&](const Slice& s){return s.Name==name;});
        return it==file.Slices.end()?nullptr:&*it;
    }
    std::optional<FileVersion> DiskVersion(const std::string& path)
    {
        std::error_code error;
        const auto disk=DiskPath(path);
        const auto stamp=fs::last_write_time(disk,error);
        if(error)return {};
        const auto size=fs::file_size(disk,error);
        if(error)return {};
        return FileVersion{stamp.time_since_epoch().count(),size};
    }
    bool IsCurrent(const File& file)
    {
        const auto version=DiskVersion(file.Path);
        return version && version->Matches(file);
    }
    bool SameVersion(const File& original,const File* current)
    {
        return current && original.Path==current->Path && original.Stamp==current->Stamp && original.Size==current->Size;
    }
    uint64_t FileBinding(uint64_t key,const File* file)
    {
        return file ? (key ^ uint64_t(file->Stamp)) * 1099511628211ull ^ uint64_t(file->Size) : key;
    }
    std::string ChangedAsset()
    {
        return TrAsset("changed","Asset changed. Choose it again after refresh.");
    }

    bool InFavorites(Scope scope)
    {
        return scope==Scope::Favorites || scope==Scope::Group;
    }
    std::string ScopeName(Scope scope,const std::string& key,const AssetFavoritesService& favorites)
    {
        switch (scope)
        {
        case Scope::All: return TrAsset("all","All compatible assets");
        case Scope::Project: return TrAsset("project","Project");
        case Scope::Engine: return TrAsset("engine","Engine");
        case Scope::Recent: return TrAsset("recent","Recently used");
        case Scope::Favorites: return TrAsset("favorites","Favorites");
        case Scope::Group:
            if (key.empty()) return Wui::Tr("asset.field.ungrouped","Ungrouped");
            for (const auto& group:favorites.Groups()) if (group.Id==key) return group.Name;
            return TrAsset("favorites","Favorites");
        case Scope::Atlas: return TrAsset("atlas","Atlas")+" · "+BaseName(key);
        default: return key;
        }
    }
    void Search(Picker& picker,const View& view,const AssetFieldOptions& options,const Preferences& prefs,
                const AssetFavoritesService& favorites)
    {
        const bool newQuery = picker.Query != picker.PreviousQuery;
        const bool favoriteChange=picker.FavoriteRevision!=favorites.Revision();
        if (!picker.Rebuild && !newQuery && picker.Generation==view.Generation && !favoriteChange) return;
        if (newQuery) { picker.Scroll=0; picker.Cursor=0; picker.LostSelection=false; }
        if ((picker.Rebuild||favoriteChange) && picker.Where==Scope::Group && !picker.Group.empty() &&
            std::none_of(favorites.Groups().begin(),favorites.Groups().end(),[&](const auto& g){return g.Id==picker.Group;}))
            picker.FilterBy(Scope::Favorites);
        const Choice* focused = !picker.Rebuild && !newQuery && picker.Cursor>=0 && picker.Cursor<int(picker.Items.size())
            ? picker.Items[picker.Cursor].Item : nullptr;
        const std::string focusKey=focused?focused->Key():std::string{};
        if (focused && !focused->Local && picker.ResultsSnapshot && view.Data && picker.ResultsSnapshot!=view.Data)
        {
            const auto* old=picker.ResultsSnapshot->Find(focused->Path);
            const auto* next=view.Data->Find(focused->Path);
            if (old && !SameVersion(*old,next)) picker.LostSelection=true;
        }
        picker.FavoriteRevision=favorites.Revision();
        picker.Generation=view.Generation; picker.PreviousQuery=picker.Query; picker.Rebuild=false;
        picker.Items.clear(); picker.Folders.clear(); picker.LocalItems.clear();
        picker.ResultsSnapshot=view.Data;
        std::unordered_set<std::string> folders;
        std::vector<std::string> terms;
        std::istringstream input(Lower(picker.Query));
        for (std::string term;input>>term;) terms.push_back(term);
        std::array<std::vector<Result>,4> buckets;
        std::unordered_map<std::string,size_t> order;
        if (picker.Where==Scope::Recent)
            for (const auto& key:prefs.Recent) order.emplace(key,order.size());
        else if (InFavorites(picker.Where))
        {
            picker.LocalItems.reserve(favorites.Entries().size());
            for (const auto& entry:favorites.Entries())
            {
                if (picker.Where==Scope::Group && entry.Group!=picker.Group) continue;
                if (!options.AllowEngine && entry.Key.rfind("engine/",0)==0) continue;
                if (favorites.Missing(entry.Key)) continue;
                // The service compares paths case-insensitively, but sprite names exactly.
                const auto suffix=entry.Key.find('#');
                const auto* indexed=view.Data&&!entry.Folder?view.Data->Find(entry.Key.substr(0,suffix)):nullptr;
                const auto key=indexed?indexed->Path+(suffix==std::string::npos?"":entry.Key.substr(suffix)):entry.Key;
                order.emplace(key,order.size());
                if (entry.Folder)
                    picker.LocalItems.push_back({entry.Key,{},fs::u8path(entry.Key).filename().generic_u8string(),
                        Wui::Tr("asset.field.favoriteFolder","Favorite folder")});
            }
        }
        auto add=[&](const Choice& item,const std::string& name,const std::string& path,bool folder=false) {
            for (const auto& term:terms)
                if (name.find(term)==std::string::npos && path.find(term)==std::string::npos) return;
            if ((picker.Where==Scope::Recent || InFavorites(picker.Where)) && !order.count(item.Key())) return;
            int rank=item.Local?0:1;
            if (!terms.empty())
            {
                const auto at=name.find(terms.front());
                rank=name==terms.front()?0:at==0?1:at!=std::string::npos?2:3;
            }
            buckets[rank].push_back({&item,folder});
        };
        if (picker.Where==Scope::All)
        {
            picker.LocalItems.reserve(options.LocalValues.size());
            for (const auto& local:options.LocalValues)
                if (!local.empty()) picker.LocalItems.push_back({local,{},local,TrAsset("local","Local"),true});
            for (const auto& item:picker.LocalItems) add(item,Lower(item.Name),{});
        }
        else if (InFavorites(picker.Where))
            for (const auto& item:picker.LocalItems) add(item,Lower(item.Name),Lower(item.Path),true);
        if (view.Data)
        {
            // Run panel-specific acceptance once per file, never once per sprite.
            std::vector<uint8_t> allowed(view.Data->Files.size());
            for (size_t i=0;i<view.Data->Files.size();++i)
            {
                const auto& file=view.Data->Files[i];
                if ((file.Engine&&!options.AllowEngine) || !Accept(options,file.Path)) continue;
                if (!file.Folder.empty()) folders.insert(file.Folder);
                if ((picker.Where==Scope::Engine&&!file.Engine)||(picker.Where==Scope::Project&&file.Engine)) continue;
                if ((picker.Where==Scope::Folder || picker.Where==Scope::FavoriteFolder) &&
                    file.Folder!=picker.Folder && file.Folder.rfind(picker.Folder+"/",0)!=0) continue;
                if (picker.Where==Scope::Atlas && file.Path!=picker.Folder) continue;
                allowed[i]=file.Extension==".watlas" && (options.Sprite || !options.BoundAtlas.empty())?2:
                    options.BoundAtlas.empty()?1:0;
            }
            for (const auto& row:view.Data->Rows)
                if (allowed[row.FileIndex]==(row.Item.Sprite.empty()?1:2))
                    add(row.Item,row.FoldedName,view.Data->Files[row.FileIndex].Search);
        }
        picker.Folders.assign(folders.begin(),folders.end());
        std::sort(picker.Folders.begin(),picker.Folders.end());
        for (const auto& bucket:buckets) picker.Items.insert(picker.Items.end(),bucket.begin(),bucket.end());
        if (!order.empty() && terms.empty())
            std::sort(picker.Items.begin(),picker.Items.end(),[&](const auto& a,const auto& b){
                return order.at(a.Item->Key()) < order.at(b.Item->Key());
            });
        if (!focusKey.empty())
        {
            bool found=false;
            for (size_t i=0;i<picker.Items.size();++i)
                if (picker.Items[i].Item->Key()==focusKey){picker.Cursor=int(i);found=true;break;}
            // Never turn Enter on a vanished item into a commit of its successor.
            if (!found) picker.LostSelection=true;
        }
        picker.Cursor=std::clamp(picker.Cursor,0,std::max(0,int(picker.Items.size())-1));
    }
    void Access(WuiContext& ctx,WuiId id,const char* kind,const WuiRect& box,const std::string& label,
                const std::string& value,bool enabled=true,bool interactive=true,const std::string& tooltip={})
    {
        auto& tree=WuiAccessibility::Get();
        if (!tree.Enabled()) return;
        WuiAccessNode node;
        node.Id=id; node.Window=ctx.WindowKey(); node.Panel=ctx.PanelId(); node.Kind=kind; node.Rect=box;
        node.Label=label; node.Value=value; node.Tooltip=tooltip; node.Enabled=enabled; node.Interactive=enabled&&interactive;
        node.Localized=true;
        node.Focused=ctx.Focus()==id; node.Visible=ctx.ClipAllows(box);
        tree.Register(node);
    }
    void Text(WuiContext& ctx,const WuiRect& box,const std::string& value,const WuiColor& color,float size)
    {
        if (box.W>4) LiteralLabel(ctx,box,value,color,size);
    }
    void Thumbnail(WuiContext& ctx,WuiRect box,const Choice& choice,const View& index,const WuiTheme& theme)
    {
        if (choice.Path.empty()||choice.Local||box.W<8||box.H<8) return;
        const auto* file=index.Data?index.Data->Find(choice.Path):nullptr;
        const auto* part=file&&!choice.Sprite.empty()?FindSlice(*file,choice.Sprite):nullptr;
        ClipScope clip(ctx,box);
        if (part && file->Width && file->Height)
        {
            const auto texture=AssetThumbnailCache::Get().GetOrCreateTextureId(file->Texture);
            if (texture)
            {
                const float scale=std::min(box.W/part->W,box.H/part->H);
                const float w=part->W*scale,h=part->H*scale;
                Image(ctx,{box.X+(box.W-w)/2,box.Y+(box.H-h)/2,w,h},texture,
                    {part->X/file->Width,part->Y/file->Height,part->W/file->Width,part->H/file->Height},theme);
            }
        }
        else if (file)
        {
            const auto cat=AssetThumbnailCache::DetectCategory(file->Path);
            if (cat==AssetCategory::Texture || cat==AssetCategory::Material || cat==AssetCategory::Mesh || cat==AssetCategory::Prefab)
                AssetThumbnailRenderer::DrawThumbnail(ctx,box,file->Path,cat,theme);
            else
            {
                PanelBackground(ctx,box,theme.PanelHeader,2);
                Text(ctx,box,file->Extension.substr(1),theme.TextMuted,theme.FontSizeCaption);
            }
        }
    }
    // At compact widths the toolbar buttons remain identifiable without a caption.
    bool IconAction(WuiContext& ctx,WuiId id,WuiRect r,int icon,const std::string& label,bool active,const WuiTheme& theme)
    {
        const bool clicked=ButtonEx(ctx,id,r,"",theme,true,active,label);
        Access(ctx,id,"button",r,label,active?"on":"off");
        const float x=r.X+r.W/2-7,y=r.Y+r.H/2-7;
        auto bar=[&](float a,float b,float w,float h){PanelBackground(ctx,{x+a,y+b,w,h},active?theme.WindowBg:theme.TextBright,0.5f);};
        if(icon==0){bar(0,1,14,2);bar(3,6,8,2);bar(6,11,2,2);}
        else if(icon==1){for(int i=0;i<3;++i){bar(0,1+5.f*i,2,2);bar(4,1+5.f*i,10,2);}}
        else for(int i=0;i<4;++i)bar((i%2)*8.f,(i/2)*8.f,6,6);
        return clicked;
    }
    WuiRect PopupArea(WuiContext& ctx,WuiRect rect,float width,float height)
    {
        auto vp=ctx.ViewportSize();
        if(vp.x<16||vp.y<16)vp=ctx.Input().ViewportSize;
        width=std::min(width,std::max(1.f,vp.x-8));
        height=std::min(height,std::max(1.f,vp.y-8));
        const float x=std::clamp(rect.X,4.f,std::max(4.f,vp.x-width-4.f));
        const float down=rect.Y+rect.H+4;
        float y=down+height<=vp.y-4?down:rect.Y-height-4;
        if(y<4)y=std::clamp(down,4.f,std::max(4.f,vp.y-height-4));
        return {x,y,width,height};
    }
    bool CanInspect(const std::string& path)
    {
        // Match the image, media and scene inspectors without constructing them on hover.
        return Matches(path,".wtex|.png|.jpg|.jpeg|.tga|.bmp|.watlas|.wui|.ui.luau|.lua|.luau|.slang|.hlsl|.glsl|.txt|"
            ".json|.yaml|.yml|.wanim|.waudio|.wav|.mp3|.ogg|.flac|.wsound|.wmodel|.wmat|.wprefab|.wclip|.wskeleton|.wvfx|.wparticle");
    }
    struct Action
    {
        const char* Id;
        std::string Label, Icon, Shortcut;
        bool Enabled=true, Separator=false, Danger=false;
        bool UsesTarget() const
        {
            const std::string_view tag(Id);
            return tag!="paste" && tag!="edit" && tag!="clear";
        }
    };
    struct ReferenceMenu
    {
        std::vector<Action> Commands;
        std::string Title, Subtitle;
        float Width=272, Height=0;
        static constexpr float Row=28, Divider=8, Header=52;
        void Build(WuiContext& ctx,const Picker& picker,const View& view,const AssetFieldOptions& options,
                   const AssetFavoritesService& favorites,const std::string& none,const WuiTheme& theme)
        {
            const auto& item=picker.Target;
            const bool hasValue=!item.Path.empty() && (!picker.FromField || !picker.Original.empty());
            const bool valid=hasValue && !item.Local;
            const auto* file=valid&&view.Data?view.Data->Find(item.Path):nullptr;
            const bool available=file && (item.Sprite.empty() || FindSlice(*file,item.Sprite));
            const bool favorite=valid && favorites.Contains(item.Key());
            const auto type=available?DescribeAssetType(fs::u8path(file->Path),false):EditorAssetType{};
            Title=hasValue ? item.Name+(item.Source.empty()?"":" · "+item.Source) : none;
            if (!hasValue) Subtitle=Wui::Tr("asset.field.unassigned","No asset assigned");
            else if (item.Local) Subtitle=TrAsset("local","Local");
            else
            {
                if (!available) Subtitle=view.Pending?TrAsset("loading","Indexing assets..."):TrAsset("missing","Missing");
                else if (!item.Sprite.empty()) Subtitle=Wui::Tr("asset.field.atlasSprite","Atlas sprite");
                else Subtitle=type.LocalizationKey?Tr(type.LocalizationKey,type.Name):LocalizeLiteral(type.Name);
                Subtitle+=" · "+item.Path;
            }
            if (available)
            {
                if (type.Kind!=EditorAssetKind::Unknown)
                {
                    const bool source=type.Kind==EditorAssetKind::TextureSource || type.Kind==EditorAssetKind::ModelSource;
                    Commands.push_back({"open",!item.Sprite.empty()?Wui::Tr("asset.field.openAtlas","Open containing atlas"):
                        source?Wui::Tr("asset.field.importOpen","Import or open"):Wui::Tr("asset.field.open","Open"),"open",{}});
                }
                if (CanInspect(item.Path)) Commands.push_back({"inspect",TrAsset("preview","Preview"),"preview","Space"});
                Commands.push_back({"reveal",TrAsset("locate","Locate in content browser"),"locate",{}});
            }
            if (available || favorite)
                Commands.push_back({"favorite",favorite?TrAsset("unstar","Remove from favorites"):TrAsset("star","Add to favorites"),
                    favorite?"unstar":"star",{}});
            if (!picker.FromField && available && !item.Sprite.empty() && options.BoundAtlas.empty())
                Commands.push_back({"atlasOnly",TrAsset("onlyAtlas","Only this atlas"),"folder",{}});
            if (valid && ctx.SetClipboard)
                Commands.push_back({"copy",Wui::Tr("asset.field.copyReference","Copy reference"),"copy","Ctrl+C",true,!Commands.empty()});
            if (picker.FromField)
            {
                if (ctx.GetClipboard) Commands.push_back({"paste",TrAsset("paste","Paste path"),"paste","Ctrl+V",true,
                    !Commands.empty() && !ctx.SetClipboard});
                Commands.push_back({"edit",TrAsset("edit","Edit path..."),"edit","F2"});
                if (hasValue) Commands.push_back({"clear",TrAsset("clear","Clear reference"),"clear","Del",options.AllowClear,true,true});
            }
            Height=16+Header;
            for (auto& action:Commands)
            {
                if (picker.TargetStale && action.UsesTarget()) action.Enabled=false;
                Height+=Row+(action.Separator?Divider:0);
                Width=std::max(Width,ctx.MeasureTextWidth(action.Label,theme.FontSizeBody)+88+
                    (action.Shortcut.empty()?0:ctx.MeasureTextWidth(action.Shortcut,theme.FontSizeCaption)+24));
            }
            Width=std::max(Width,std::min(408.f,ctx.MeasureTextWidth(Title,theme.FontSizeBody)+80));
            if (!picker.Error.empty()) Height+=28;
        }
    };
    void StaticPreview(WuiContext& ctx,const WuiRect& anchor,const Choice& item,const View& view,const WuiTheme& theme)
    {
        const auto* file=view.Data?view.Data->Find(item.Path):nullptr;
        if(!file)return;
        auto area=PopupArea(ctx,anchor,276,100);
        if(anchor.X>=area.W+8)area.X=anchor.X-area.W-4;
        else if(anchor.X+anchor.W+area.W+8<ctx.ViewportSize().x)area.X=anchor.X+anchor.W+4;
        DrawPanelSurface(ctx,area,theme);
        Thumbnail(ctx,{area.X+8,area.Y+8,84,84},item,view,theme);
        const auto* part=FindSlice(*file,item.Sprite);
        auto info=file->Extension+"  ·  "+std::to_string((file->Size+1023)/1024)+" KiB";
        if(part)info=std::to_string(int(part->W))+" × "+std::to_string(int(part->H))+" px";
        Text(ctx,{area.X+100,area.Y+12,area.W-108,24},item.Name,theme.Text,theme.FontSizeBody);
        Text(ctx,{area.X+100,area.Y+38,area.W-108,24},info,theme.TextMuted,theme.FontSizeSmall);
        Text(ctx,{area.X+100,area.Y+64,area.W-108,24},item.Source.empty()?BaseName(file->Folder):item.Source,theme.TextMuted,theme.FontSizeSmall);
    }
}

void FinishAssetFields(Wui::WuiContext& ctx)
{
    auto& sessions=Sessions();
    sessions.erase(std::remove_if(sessions.begin(),sessions.end(),[&](auto& tracked){
        auto state=tracked.State.lock();
        if(!state||!state->Id)return true;
        if(tracked.Context!=&ctx)return false;
        if(state->Frame==ctx.Frame()&&ctx.IsPopupOpen(AssetFieldPopupId(state->Id)))return false;
        ctx.ClosePopup(AssetFieldPopupId(state->Id));
        *state={};
        return true;
    }),sessions.end());
}

bool AssetReferenceField(WuiContext& ctx, WuiId id, const WuiRect& bounds,
    const std::string& label, std::string& value, const AssetFieldOptions& opt, PanelHost& host)
{
    // One rectangle for rendering, keyboard focus, both drop paths and the picker anchor.
    const auto rect=SelectorRect(bounds,SelectorUse::Reference);
    if (!id || rect.W<=0 || rect.H<=0 || !ctx.ClipAllows(rect)) return false;
    const auto& theme=host.Theme();
    const auto index=AssetSearch::Current();
    const auto popup=AssetFieldPopupId(id);
    const auto sub=[&](const char* tag){return id^HashId(tag);};
    const auto edit=ctx.CurrentEditBinding();
    const bool bound=!opt.BoundAtlas.empty();
    const auto& sprite=bound?value:(opt.Sprite?*opt.Sprite:std::string{});
    const auto current=Describe(bound?opt.BoundAtlas:value,sprite,opt);
    const auto* source=index.Data&&!current.Local ? index.Data->Find(current.Path) : nullptr;
    const bool missing=!current.Local && !value.empty() && index.Data && !index.Pending &&
        (!source || (!sprite.empty() && !FindSlice(*source,sprite)));
    auto& handle=ctx.Persist(HashId("asset-field.session"),std::shared_ptr<Picker>{});
    if (!handle) handle=std::make_shared<Picker>();
    auto& p=*handle;
    const auto owner=opt.Owner+"|"+opt.BoundAtlas+"|"+opt.Extensions+(opt.AllowEngine?"|engine":"|project")+
        (opt.Sprite?"|paired|":"|single|")+Paths::AssetRoot().generic_u8string();
    auto owns=[&]{return p.Id==id && ctx.IsPopupOpen(popup);};
    const auto close=[&] {
        if (p.Id) ctx.ClosePopup(AssetFieldPopupId(p.Id));
        p={};
        ctx.SetFocus(id);
    };
    if (p.Id==id && (!opt.Enabled || !owns() || p.Binding!=edit || p.Owner!=owner ||
        p.Original!=value || p.OriginalSprite!=sprite || p.Frame+1<ctx.Frame()))
    {
        ctx.ClosePopup(popup);
        p={};
    }
    const auto start=[&](Page mode) {
        if(p.Id)ctx.ClosePopup(AssetFieldPopupId(p.Id));
        p={}; p.Id=id; p.Owner=owner; p.Original=value; p.OriginalSprite=sprite; p.Binding=edit;
        p.Opened=p.Frame=ctx.Frame(); p.Target=current; p.FromField=mode==Page::Context;
        if(p.FromField)
        {
            p.TargetView=index;
            if(!source && index.Pending && !current.Local && !value.empty())
            {
                auto logical=current.Path;
                if(Normalize(logical,opt.AllowEngine))p.PendingVersion=DiskVersion(logical);
            }
        }
        p.Switch(mode); ctx.OpenPopup(popup);
        auto& sessions=Sessions();
        if(std::none_of(sessions.begin(),sessions.end(),[&](auto& s){return s.Context==&ctx&&s.State.lock()==handle;}))
            sessions.push_back({&ctx,handle});
    };
    const auto none=opt.EmptyLabel.empty()?TrAsset("none","None"):opt.EmptyLabel;
    const auto display=value.empty()?none:current.Name+(current.Source.empty()?"":"  ·  "+current.Source);
    // A field opens the picker for an editable reference. Its identity must
    // survive the first background scan finishing between down and up. File
    // commands and list rows still validate the specific indexed version.
    const auto currentKey=current.Key();
    const auto identity=HashId((owner+"|"+currentKey).c_str());
    const auto help=value.empty()||currentKey==opt.Tooltip?opt.Tooltip:
        currentKey+(opt.Tooltip.empty()?"":"\n"+opt.Tooltip);
    const bool hover=ctx.IsHovered(rect);
    const bool focused=ctx.Focus()==id;
    const auto press=ctx.RouteActionTarget(id,rect,"asset-reference",opt.Enabled,identity);
    const auto context=ctx.RouteActionTarget(id,rect,"context-release",opt.Enabled,identity,1);
    if(opt.Enabled) ctx.RegisterFocusable(id,rect);
    PanelBackground(ctx,rect,press.Held?theme.ActiveBg:hover&&opt.Enabled?theme.HoverBg:theme.ButtonBg,theme.Radius);
    HighlightOutline(ctx,rect,missing?theme.Warning:owns()||focused?theme.Accent:theme.Border,theme.Radius,1);
    if(hover&&opt.Enabled)ctx.SetCursor(WuiCursor::Hand);
    float offset=8;
    if(!value.empty()&&!current.Local&&rect.W>72&&rect.H>=12&&!missing)
    {
        float side=std::min(24.f,rect.H-4.f);
        Thumbnail(ctx,{rect.X+4,rect.Y+(rect.H-side)*.5f,side,side},current,index,theme);
        offset=side+8;
    }
    Text(ctx,{rect.X+offset,rect.Y,rect.W-offset-20,rect.H},(missing?TrAsset("missing","Missing")+" · ":"")+display,
        !opt.Enabled?theme.TextDisabled:missing?theme.Warning:value.empty()?theme.TextMuted:theme.Text,theme.FontSizeBody);
    if(rect.W>24&&rect.H>=8)
    {
        const float x=rect.X+rect.W-12,y=rect.Y+rect.H*.5f;
        LineSegment(ctx,{x-4,y-2},{x,y+2},theme.TextMuted,1.4f);
        LineSegment(ctx,{x,y+2},{x+4,y-2},theme.TextMuted,1.4f);
    }
    Access(ctx,id,"asset-reference",rect,label,value,opt.Enabled,true,help);
    if(!opt.Enabled)
    {
        if(hover&&!help.empty())Tooltip(ctx,rect,help);
        return false;
    }
    const bool menuKey=ctx.Input().Shift&&ctx.WasKeyPressed(KeyCodes::F10);
    const bool keyboardOpen=!owns()&&focused&&(ctx.WasKeyPressed(KeyCodes::Enter)||ctx.WasKeyPressed(KeyCodes::Space));
    if(!owns() && (context.Activated||(focused&&menuKey)))start(Page::Context);
    else if(press.Activated||keyboardOpen)
    {
        if(owns()){close();return false;}
        start(Page::List);
    }
    bool changed=false;
    auto report=[&](const std::string& text) {
        if(!owns())start(Page::List);
        if(p.Mode==Page::Path)p.WantFocus=true;
        p.Error=text;
    };
    const auto commit=[&](Choice item, bool explicitClear=false) {
        const bool clear=item.Path.empty();
        const bool local=Contains(opt.LocalValues,item.Path);
        if(clear && !explicitClear){report(TrAsset("wrong","Missing or incompatible asset"));return;}
        if(clear&&!opt.AllowClear){report(TrAsset("required","This reference is required."));return;}
        if(!clear&&!local)
        {
            if(!Normalize(item.Path,opt.AllowEngine)||!Accept(opt,item.Path))
            {
                report(TrAsset("wrong","Missing or incompatible asset")+"  "+(bound?std::string(".watlas"):opt.Extensions));
                return;
            }
            if((opt.Sprite||bound)&&Matches(item.Path,".watlas"))
            {
                const auto* atlas=index.Data?index.Data->Find(item.Path):nullptr;
                // A reimport may move or remove a sprite while an old row is on screen.
                if(atlas&&!IsCurrent(*atlas))
                {
                    AssetSearch::Invalidate();
                    report(TrAsset("changed","Asset changed. Choose it again after refresh."));
                    return;
                }
                if(item.Sprite.empty()&&atlas&&!sprite.empty()&&FindSlice(*atlas,sprite))item.Sprite=sprite;
                if(item.Sprite.empty()&&!bound)
                {
                    if(!owns())start(Page::List);
                    p.FromField=false;p.FilterBy(Scope::Atlas,item.Path);p.Query.clear();
                    p.Error=TrAsset("pickSprite","Choose a sprite from this atlas");
                    return;
                }
                if(!atlas||!FindSlice(*atlas,item.Sprite)){report(TrAsset("badSprite","Sprite not found in this atlas."));return;}
            }
            else if(!item.Sprite.empty()){report(TrAsset("badSprite","Sprite not found in this atlas."));return;}
        }
        const auto next=bound?item.Sprite:item.Path;
        if(next!=value||(opt.Sprite&&*opt.Sprite!=item.Sprite))
        {
            if(opt.ValidateCommit&&!opt.ValidateCommit(next)){report(TrAsset("rejected","This asset cannot be applied here."));return;}
            value=next;
            if(opt.Sprite)*opt.Sprite=item.Sprite;
            item.Local=local; Prefs().Remember(item,host); changed=true;
        }
        if(owns())close();
    };

    const auto submitPath=[&](const std::string& text) {
        const auto split=text.find('#');
        if(split!=std::string::npos && (split==0 || split+1==text.size() || text.find('#',split+1)!=std::string::npos))
        {
            report(TrAsset("badSprite","Sprite not found in this atlas."));
            return;
        }
        commit(Describe(text.substr(0,split),split==std::string::npos?"":text.substr(split+1),opt));
    };
    const auto dropKey=std::to_string(id)+":"+std::to_string(identity)+":"+std::to_string(edit[0])+":"+
        std::to_string(edit[1])+":"+std::to_string(edit[2]);
    auto& bridge=AssetDropBridge::Get();
    float ox=0,oy=0;
    if(host.PanelWindowScreenOrigin(ctx,&ox,&oy))
    {
        const float scale=std::max(.1f,UiScale());
        const auto hit=ctx.ClippedRect(rect);
        if(!ctx.HasOpenPopup())
            bridge.Register(ctx.WindowKey(),{ctx.PanelId(),"asset-field",dropKey,"file:",ox+hit.X*scale,oy+hit.Y*scale,hit.W*scale,hit.H*scale});
    }
    std::string payload;
    AssetDropBridge::Drop drop;
    if(bridge.TakeDrop(ctx.PanelId(),"asset-field",dropKey,&drop))payload=drop.Payload;
    else if(hover)
    {
        std::string drag;
        if(ctx.IsDragActive(&drag)&&drag.rfind("file:",0)==0)
        {
            const auto split=drag.find('#',5);
            const auto path=LogicalPath(drag.substr(5,split==std::string::npos?split:split-5));
            const bool supported=Accept(opt,path) && (opt.AllowEngine || path.rfind("engine/",0)!=0) &&
                (split==std::string::npos ? !bound : (bound||opt.Sprite)&&Matches(path,".watlas"));
            HighlightOutline(ctx,rect,supported?theme.Success:theme.Danger,theme.Radius,2);
        }
        ctx.DropTarget(rect,"file:");ctx.AcceptDrop(&payload,"file:");
    }
    if(payload.rfind("file:",0)==0)
    {
        const auto path=payload.substr(5);
        if(bound && path.find('#')==std::string::npos)report(TrAsset("fixedAtlas","Choose a sprite in the bound atlas."));
        else submitPath(path);
        if(changed)return true;
    }
    if(!owns())
    {
        if(hover&&!p.Id)
        {
            const std::string token=std::to_string(id)+currentKey;
            if(p.Hover!=token||p.Frame+1<ctx.Frame()){p.Hover=token;p.Since=Clock::now();}
            p.Frame=ctx.Frame();
            if(!value.empty()&&Clock::now()-p.Since>std::chrono::milliseconds(420))
            {
                WuiWidgetsDetail::WuiDeferredPopupScope layer(ctx);
                StaticPreview(ctx,rect,current,index,theme);
            }
            if(!help.empty())Tooltip(ctx,rect,help);
        }
        return false;
    }
    p.Frame=ctx.Frame();
    auto& prefs=Prefs();
    auto& favorites=AssetFavoritesService::Get();
    const auto searchId=sub("asset.search"),pathId=sub("asset.path");
    WuiWidgetsDetail::WuiDeferredPopupScope layer(ctx);
    const auto mode=p.Mode;
    const bool preview=mode==Page::Preview, menu=mode==Page::Context, path=mode==Page::Path;
    const auto stale=[&](bool rescan) {
        if(rescan && !index.Pending) AssetSearch::Invalidate();
        if(menu||preview)
        {
            p.TargetStale=true;
            p.Preview.reset();
        }
        else p.LostSelection=true;
        report(ChangedAsset());
    };
    // The first index can still be decoding atlases when the field menu opens.
    // Adopt that result only if it describes the file we saw at menu creation.
    if(menu && p.TargetView.Pending && !p.TargetStale && !p.Target.Local && !p.Target.Path.empty() &&
        (p.TargetView.Data!=index.Data || !index.Pending))
    {
        const auto* before=p.TargetView.Data?p.TargetView.Data->Find(p.Target.Path):nullptr;
        const auto* after=index.Data?index.Data->Find(p.Target.Path):nullptr;
        if(before ? SameVersion(*before,after) :
            (p.PendingVersion ? after && p.PendingVersion->Matches(*after) : !after))
        {
            p.TargetView=index;
            p.PendingVersion.reset();
        }
        else stale(false);
    }
    const auto* pinned=(menu||preview) && !p.Target.Local && p.TargetView.Data
        ?p.TargetView.Data->Find(p.Target.Path):nullptr;
    const auto checkChoice=[&](const Choice& item,bool folder=false) {
        if(item.Local)return true;
        if(menu && !pinned && p.PendingVersion)
        {
            const auto disk=DiskVersion(item.Path);
            if(disk && disk->Stamp==p.PendingVersion->Stamp && disk->Size==p.PendingVersion->Size)return true;
            stale(true);
            return false;
        }
        const auto* file=(menu||preview)?pinned:(index.Data?index.Data->Find(item.Path):nullptr);
        if(!folder && (!file || p.TargetStale || !IsCurrent(*file)))
        {
            stale(!p.TargetStale);
            return false;
        }
        // Only a saved result carries a favorite's identity. Children of a
        // favorite folder and ordinary path references are independent choices.
        if(InFavorites(p.Where) && !favorites.ValidateTarget(item.Key(),folder))
        {
            stale(false);
            return false;
        }
        return true;
    };
    // Compare snapshots in memory. Only an explicit action, or a bounded check
    // of the one live preview, needs to query the filesystem.
    if(pinned && !p.TargetStale)
    {
        if(!SameVersion(*pinned,index.Data?index.Data->Find(p.Target.Path):nullptr)) stale(false);
        else if(preview && Clock::now()>=p.NextPreviewCheck)
        {
            p.NextPreviewCheck=Clock::now()+std::chrono::milliseconds(250);
            checkChoice(p.Target);
        }
    }
    ReferenceMenu actions;
    if(menu)actions.Build(ctx,p,p.TargetView,opt,favorites,none,theme);
    const float height=menu?actions.Height:path?144.f:preview?404.f:348.f;
    const auto area=PopupArea(ctx,rect,menu?actions.Width:preview?508.f:408.f,height);
    const auto back=[&] {
        if(p.FromField||mode==Page::List)close();
        else {p.Switch(Page::List);ctx.SetFocus(searchId);}
    };
    if(ctx.Frame()!=p.Opened && ctx.WasKeyPressed(KeyCodes::Escape)){back();return false;}
    if(ctx.Frame()!=p.Opened && ctx.ClosePopupsOnOutsideClick({popup},area))
    {
        p={}; ctx.SetFocus(0);
        return false;
    }
    if(menu) MenuSurface(ctx,area,theme);
    else DrawPanelSurface(ctx,area,theme);
    Wui::ClipScope clip(ctx,area);
    const float x=area.X+8,y=area.Y+8,w=area.W-16,bottom=area.Y+area.H-8;
    auto button=[&](const char* tag,WuiRect r,const std::string& text,bool enabled=true,bool active=false) {
        return ButtonEx(ctx,sub(tag),r,text,theme,enabled,active);
    };
    auto inspect=[&](Choice item) {
        if(item.Local || item.Path.empty() || (!menu && !checkChoice(item)))return;
        if(!menu)p.TargetView=index;
        const auto* file=p.TargetView.Data->Find(item.Path);
        p.Target=item;p.Switch(Page::Preview);ctx.SetFocus(sub("back"));
        p.NextPreviewCheck=Clock::now()+std::chrono::milliseconds(250);
        try
        {
            p.Preview=InspectImageAsset(*file,item.Sprite);
            if(!p.Preview)p.Preview=InspectMediaAsset(*file);
            if(!p.Preview)p.Preview=InspectSceneAsset(*file);
        }
        catch(const std::exception&){p.Error=TrAsset("failed","Preview unavailable");}
    };
    if(menu)
    {
        const auto item=p.Target;
        const WuiRect title{x,y,w,44};
        const bool thumb=pinned && !p.TargetStale && (!p.FromField||!value.empty());
        if(thumb) Thumbnail(ctx,{x+4,y+4,36,36},item,p.TargetView,theme);
        const float offset=thumb?48.f:4.f;
        Text(ctx,{x+offset,y,w-offset-4,24},actions.Title,theme.TextBright,theme.FontSizeBody);
        Text(ctx,{x+offset,y+24,w-offset-4,20},actions.Subtitle,theme.TextMuted,theme.FontSizeSmall);
        Access(ctx,sub("menu.title"),"label",title,actions.Title,actions.Subtitle,true,false);
        Tooltip(ctx,title,actions.Subtitle);
        ContextMenuSeparator(ctx,{x,y+44,w,8},theme);
        const WuiRect body{x,y+ReferenceMenu::Header,w,std::max(1.f,bottom-y-ReferenceMenu::Header-(p.Error.empty()?0:28))};
        const float content=actions.Height-16-ReferenceMenu::Header-(p.Error.empty()?0:28);
        const bool scroll=content>body.H;
        const auto& commands=actions.Commands;
        const int n=int(commands.size());
        const int step=ctx.WasKeyTriggered(KeyCodes::Down)?1:ctx.WasKeyTriggered(KeyCodes::Up)?-1:
            ctx.WasKeyPressed(KeyCodes::Tab)?(ctx.Input().Shift?-1:1):0;
        int focus=-1;
        for(int i=0;i<n;++i) if(ctx.Focus()==sub(commands[i].Id)) focus=i;
        const bool move=p.WantFocus || step || ctx.WasKeyPressed(KeyCodes::Home) || ctx.WasKeyPressed(KeyCodes::End);
        if(move && n)
        {
            if(p.WantFocus || ctx.WasKeyPressed(KeyCodes::Home)) focus=0;
            else if(ctx.WasKeyPressed(KeyCodes::End)) focus=n-1;
            else focus=focus<0?(step<0?n-1:0):(focus+step+n)%n;
            const int direction=step<0||ctx.WasKeyPressed(KeyCodes::End)?-1:1;
            for(int i=0;i<n && !commands[focus].Enabled;++i)focus=(focus+direction+n)%n;
            ctx.SetFocus(sub(commands[focus].Id));
            float at=0;
            for(int i=0;i<=focus;++i)
                at+=(commands[i].Separator?ReferenceMenu::Divider:0)+ReferenceMenu::Row;
            p.MenuScroll=std::clamp(p.MenuScroll,std::max(0.f,at-body.H),std::max(at-ReferenceMenu::Row,at-body.H));
            p.WantFocus=false;
        }
        std::string request;
        if(ctx.WasKeyPressed(KeyCodes::Space))request="inspect";
        else if(ctx.Input().Ctrl && ctx.WasKeyPressed(KeyCodes::C))request="copy";
        else if(ctx.Input().Ctrl && ctx.WasKeyPressed(KeyCodes::V))request="paste";
        else if(ctx.WasKeyPressed(KeyCodes::F2))request="edit";
        else if(ctx.WasKeyPressed(KeyCodes::Delete))request="clear";
        std::string chosen;
        BeginScrollArea(ctx,body,content,p.MenuScroll,theme,0);
        float next=body.Y-p.MenuScroll;
        for(const auto& command:commands)
        {
            if(command.Separator)
            {
                ContextMenuSeparator(ctx,{x,next,w,ReferenceMenu::Divider},theme);
                next+=ReferenceMenu::Divider;
            }
            WuiRect row{x,next,std::max(1.f,w-(scroll?12:0)),ReferenceMenu::Row};
            next+=ReferenceMenu::Row;
            const bool clicked=MenuCommand(ctx,sub(command.Id),row,command.Label,theme,command.Icon,command.Shortcut,
                command.Enabled,command.Danger);
            if(!command.Enabled)Tooltip(ctx,row,command.UsesTarget()?ChangedAsset():TrAsset("required","This reference is required."));
            // An already missing field may still be copied or removed from favorites.
            // An indexed file, by contrast, must still match the original selection.
            if(command.Enabled && (request.empty()?clicked:request==command.Id) &&
                (!command.UsesTarget() || (!pinned && !p.PendingVersion) || checkChoice(item)))
                chosen=command.Id;
        }
        EndScrollArea(ctx);
        if(scroll)ScrollBar(ctx,sub("menu.scroll"),{x+w-8,body.Y,8,body.H},content,body.H,p.MenuScroll,theme,false);
        if(chosen=="inspect")inspect(item);
        else if(chosen=="open" || chosen=="reveal")
        {
            if(chosen=="open")
            {
                // Activating another document may retire the owner of this field.
                const auto snapshot=p.TargetView.Data;
                const bool fromFavorites=InFavorites(p.Where);
                close();
                ctx.QueueCommand([&host,snapshot,item,fromFavorites] {
                    const auto* original=snapshot?snapshot->Find(item.Path):nullptr;
                    if(original && IsCurrent(*original) &&
                        (!fromFavorites || AssetFavoritesService::Get().ValidateTarget(item.Key())))host.OpenAsset(item.Key());
                    else {AssetSearch::Invalidate();host.Notify(ChangedAsset());}
                });
            }
            else if(host.RevealAssetInContentBrowser(item.Path))close();
            else report(Wui::Tr("asset.field.locateFailed","Could not locate this asset in the content browser."));
        }
        else if(chosen=="copy")
        {
            if(ctx.SetClipboard(item.Key()))back();
            else report(Wui::Tr("asset.field.copyFailed","Could not copy the reference to the clipboard."));
        }
        else if(chosen=="favorite")
        {
            if(favorites.Toggle(item.Key()))back();
            else report(favorites.Error());
        }
        else if(chosen=="paste")
        {
            std::string text;
            if(ctx.GetClipboard(text)&&!text.empty())submitPath(text);
            else report(TrAsset("emptyClipboard","Clipboard is empty."));
        }
        else if(chosen=="edit")
        {
            p.Draft=value.empty()?"":item.Key();
            p.Switch(Page::Path);
        }
        else if(chosen=="clear")commit({},true);
        else if(chosen=="atlasOnly")p.FilterBy(Scope::Atlas,item.Path);
    }
    else if(path)
    {
        Text(ctx,{x,y,w,24},label,theme.Text,theme.FontSizeBody);
        if(p.WantFocus){ctx.SetFocus(pathId);p.WantFocus=false;}
        TextFieldA11y a11y{TrAsset("edit","Edit path..."),"materials/example.wmat"};
        const bool submit=TextField(ctx,pathId,{x,y+28,w,28},p.Draft,theme,nullptr,&a11y);
        if(button("cancel",{x+w-168,bottom-28,80,28},TrAsset("cancel","Cancel")))back();
        else if(button("apply",{x+w-84,bottom-28,84,28},TrAsset("apply","Apply"),true,true)||submit)
        {
            submitPath(p.Draft);
        }
    }
    else if(preview)
    {
        const auto item=p.Target;
        if(button("back",{x,y,84,24},TrAsset("back","Back")))back();
        else
        {
            Text(ctx,{x+92,y,w-96,24},item.Name+(item.Source.empty()?"":" · "+item.Source),theme.TextBright,theme.FontSizeBody);
            WuiRect canvas{x,y+32,w,std::max(4.f,area.H-92)};
            ctx.PushClipRect(canvas);
            if(p.Preview)p.Preview->Draw(ctx,sub("inspection"),canvas,theme);
            else if(!p.TargetStale)
            {
                Thumbnail(ctx,{canvas.X,canvas.Y,canvas.W,canvas.H-32},item,p.TargetView,theme);
                Text(ctx,{x,bottom-60,w,24},TrAsset("noInteractive","No interactive preview available"),theme.TextMuted,theme.FontSizeSmall);
            }
            ctx.PopClipRect();
            if(!p.FromField && button("use",{x+w-104,bottom-28,104,28},TrAsset("use","Use asset"),!p.TargetStale,true)
                && checkChoice(item))commit(item);
        }
    }
    else if(mode==Page::Filters || mode==Page::Groups)
    {
        const bool groups=mode==Page::Groups;
        if(button("back",{x,y,80,24},TrAsset("back","Back")))back();
        else
        {
            Text(ctx,{x+88,y,w-88,24},groups?Wui::Tr("asset.field.groups","Favorite groups"):
                TrAsset("filters","Filters"),theme.Text,theme.FontSizeBody);
            struct Filter { Scope Kind; WuiId Id; std::string Key, Name; };
            std::vector<Filter> filters;
            const auto add=[&](Scope scope,const std::string& tag,const std::string& key={},const std::string& name={}) {
                filters.push_back({scope,sub(("filter:"+tag).c_str()),key,name.empty()?ScopeName(scope,key,favorites):name});
            };
            if(!groups)
            {
                add(Scope::All,"all");
                add(Scope::Recent,"recent");
            }
            add(Scope::Favorites,"favorites");
            if(groups)
            {
                add(Scope::Group,"ungrouped");
                for(const auto& group:favorites.Groups()) add(Scope::Group,"group:"+group.Id,group.Id,group.Name);
            }
            else
            {
                add(Scope::Project,"project");
                if(opt.AllowEngine)add(Scope::Engine,"engine");
                if(index.Data&&!bound&&opt.Sprite)for(const auto& file:index.Data->Files)
                    if(file.Extension==".watlas"&&(!file.Engine||opt.AllowEngine)&&Accept(opt,file.Path))
                        add(Scope::Atlas,"atlas:"+file.Path,file.Path,
                            TrAsset("atlas","Atlas")+" · "+file.Name+(file.Source.empty()?"":" · "+file.Source));
                for(const auto& folder:p.Folders)add(Scope::Folder,"folder:"+folder,folder);
            }
            const WuiRect list{x,y+32,w,std::max(1.f,area.H-48)};
            const int count=int(filters.size());
            constexpr float pitch=28;
            const float content=pitch*count;
            const int step=ctx.WasKeyTriggered(KeyCodes::Down)?1:ctx.WasKeyTriggered(KeyCodes::Up)?-1:0;
            const auto selected=[&](const Filter& f) {
                return p.Where==f.Kind && f.Key==(f.Kind==Scope::Group?p.Group:p.Folder);
            };
            if(p.WantFocus || step || ctx.WasKeyPressed(KeyCodes::Home) || ctx.WasKeyPressed(KeyCodes::End))
            {
                int cursor=0;
                for(int i=0;i<count;++i)
                    if(p.WantFocus?selected(filters[i]):ctx.Focus()==filters[i].Id){cursor=i;break;}
                cursor=(cursor+step+count)%count;
                if(ctx.WasKeyPressed(KeyCodes::Home))cursor=0;
                if(ctx.WasKeyPressed(KeyCodes::End))cursor=count-1;
                p.FilterScroll=std::max(0.f,std::min(cursor*pitch,std::max(p.FilterScroll,(cursor+1)*pitch-list.H)));
                ctx.SetFocus(filters[cursor].Id);
                p.WantFocus=false;
            }
            BeginScrollArea(ctx,list,content,p.FilterScroll,theme,0);
            for(size_t i=size_t(p.FilterScroll/pitch);i<filters.size();++i)
            {
                const float top=list.Y+pitch*i-p.FilterScroll;
                if(top>=bottom)break;
                const auto& f=filters[i];
                const bool active=selected(f);
                const WuiRect row{x,top,w-(content>list.H?16:0),24};
                const bool apply=ButtonEx(ctx,f.Id,row,"",theme,true,active);
                Text(ctx,{row.X+8,row.Y,row.W-16,row.H},f.Name,active?theme.WindowBg:theme.Text,theme.FontSizeBody);
                Access(ctx,f.Id,"button",row,f.Name,active?"on":"off");
                if(apply)
                {
                    p.FilterBy(f.Kind,f.Key);
                    ctx.SetFocus(searchId);
                    break;
                }
            }
            EndScrollArea(ctx);
            if(content>list.H)ScrollBar(ctx,sub("scope.scroll"),{x+w-12,list.Y,12,list.H},content,list.H,p.FilterScroll,theme,false);
        }
    }
    else
    {
        // Give the search box focus after processing the key which opened it.
        // Enter must not submit the blank query, and Space is not search text.
        if((p.WantFocus&&!keyboardOpen) || (ctx.Input().Ctrl&&ctx.WasKeyPressed(KeyCodes::F)))
        {ctx.SetFocus(searchId);p.WantFocus=false;}
        TextFieldA11y a11y{TrAsset("search","Search assets"),TrAsset("search","Search assets")};
        const bool wasSearching=ctx.Focus()==searchId;
        const bool compact=w<232;
        const float toolY=compact?y+32:y;
        const bool submitted=TextField(ctx,searchId,{x,y,std::max(1.f,compact?w:w-128),28},p.Query,theme,nullptr,&a11y);
        if(keyboardOpen){ctx.SetFocus(searchId);p.WantFocus=false;}
        if(p.Query!=p.PreviousQuery)p.Error.clear();
        const bool saved=InFavorites(p.Where)||p.Where==Scope::FavoriteFolder;
        if(FavoriteButton(ctx,sub("favorites"),{x+w-124,toolY,28,28},saved,theme,TrAsset("favorites","Favorites")))
            p.FilterBy(saved?Scope::All:Scope::Favorites);
        if(IconAction(ctx,sub("filters"),{x+w-92,toolY,28,28},0,TrAsset("filters","Filters"),p.Where!=Scope::All,theme))
            p.Switch(Page::Filters);
        if(IconAction(ctx,sub("list"),{x+w-60,toolY,28,28},1,TrAsset("list","List"),!prefs.Grid,theme)&&prefs.Grid)
        {prefs.Grid=false;p.Scroll=0;prefs.Save(host);ctx.SetFocus(searchId);}
        if(IconAction(ctx,sub("grid"),{x+w-28,toolY,28,28},2,TrAsset("grid","Thumbnails"),prefs.Grid,theme)&&!prefs.Grid)
        {prefs.Grid=true;p.Scroll=0;prefs.Save(host);ctx.SetFocus(searchId);}
        Search(p,index,opt,prefs,favorites);
        float top=toolY+36;
        if(p.Where!=Scope::All)
        {
            const bool grouped=InFavorites(p.Where);
            const bool inside=p.Where==Scope::FavoriteFolder;
            const auto caption=ScopeName(p.Where,p.Where==Scope::Group?p.Group:p.Folder,favorites);
            const float groupWidth=grouped?std::min(w*.5f,124.f):0.f;
            if(grouped && button("groups",{x+w-groupWidth,top,groupWidth,24},Wui::Tr("asset.field.groups","Favorite groups")))
                p.Switch(Page::Groups);
            const WuiRect chip{x,top,w-(grouped?groupWidth+4:0),24};
            const bool reset=ButtonEx(ctx,sub("reset"),chip,"",theme);
            const auto chipText=inside?TrAsset("back","Back")+"  ·  "+caption:caption;
            Text(ctx,{x+8,top,chip.W-32,24},chipText,theme.Text,theme.FontSizeSmall);
            Text(ctx,{x+chip.W-20,top,16,24},inside?"‹":"×",theme.TextMuted,theme.FontSizeBody);
            Access(ctx,sub("reset"),"button",chip,chipText,"on");
            if(reset)
            {
                if(inside){p.Query=p.FolderQuery;p.FilterBy(p.FolderParent,p.Group);}
                else p.FilterBy(Scope::All);
                Search(p,index,opt,prefs,favorites);
            }
            top+=28;
        }
        const WuiRect viewport{x,top,w,std::max(12.f,bottom-top-32)};
        const float row=prefs.Grid?92.f+prefs.Scale*20.f:32.f;
        const int cols=prefs.Grid?std::max(1,int((w-16)/(84+prefs.Scale*20))):1;
        const float cell=(w-16)/cols;
        const int count=int(p.Items.size());
        const int rows=(count+cols-1)/cols;
        const int direction=ctx.WasKeyTriggered(KeyCodes::Down)?cols:ctx.WasKeyTriggered(KeyCodes::Up)?-cols:
            !wasSearching&&ctx.WasKeyTriggered(KeyCodes::Right)?1:!wasSearching&&ctx.WasKeyTriggered(KeyCodes::Left)?-1:0;
        if(direction&&count)
        {
            p.LostSelection=false;
            p.Cursor=std::clamp(wasSearching?0:p.Cursor+direction,0,count-1);
            const float at=(p.Cursor/cols)*row;
            p.Scroll=std::max(0.f,std::min(at,std::max(p.Scroll,at+row-viewport.H)));
            ctx.SetFocus(sub("results"));
        }
        std::string over;
        Choice hovered;
        WuiRect hoveredBox;
        bool select=false,menuRequested=false,folderChosen=false;
        Choice actionItem;
        BeginScrollArea(ctx,viewport,rows*row,p.Scroll,theme,sub("results.scroll"));
        const int begin=std::max(0,int(p.Scroll/row)*cols);
        for(int i=begin;i<count;++i)
        {
            const float ry=top+(i/cols)*row-p.Scroll;
            if(ry>=viewport.Y+viewport.H)break;
            WuiRect box{x+(i%cols)*cell,ry,cell-4,row-4};
            const auto& item=*p.Items[i].Item;const auto key=item.Key();
            const bool folder=p.Items[i].Folder;
            const WuiId itemId=id^HashId(("choice:"+key).c_str());
            const WuiRect star{box.X+box.W-26,box.Y+2,24,24};
            const bool pointed=ctx.IsHovered(box) && (item.Local||!ctx.IsHovered(star));
            const bool active=currentKey==key;
            if(pointed)
            {
                ctx.SetCursor(WuiCursor::Hand);
                if(!folder){over=key;hovered=item;hoveredBox=box;}
                else Tooltip(ctx,box,item.Path);
            }
            const bool keyboard=!p.LostSelection&&p.Cursor==i&&ctx.Focus()==sub("results");
            PanelBackground(ctx,box,pointed?theme.HoverBg:active?theme.Selection:theme.ContentBg,4);
            if(active||keyboard)HighlightOutline(ctx,box,keyboard?theme.FocusRing:theme.Accent,4,1);
            const float side=prefs.Grid?std::max(12.f,std::min(box.H-44,box.W-8)):24.f;
            const WuiRect thumb{prefs.Grid?box.X+(box.W-side)/2:box.X+4,box.Y+(prefs.Grid?4:2),side,side};
            if(folder)
            {
                const float size=std::min(thumb.W,40.f);
                const float fx=thumb.X+(thumb.W-size)/2,fy=thumb.Y+(thumb.H-size)/2;
                PanelBackground(ctx,{fx,fy+size*.15f,size*.48f,size*.3f},theme.Warning,theme.Radius);
                PanelBackground(ctx,{fx,fy+size*.3f,size,size*.56f},theme.Warning,theme.Radius);
            }
            else Thumbnail(ctx,thumb,item,index,theme);
            const auto title=(active?"✓  ":"")+item.Name;
            if(prefs.Grid)
            {
                Text(ctx,{box.X+4,box.Y+box.H-38,box.W-8,20},title,theme.Text,theme.FontSizeSmall);
                Text(ctx,{box.X+4,box.Y+box.H-19,box.W-8,16},item.Source,theme.TextMuted,theme.FontSizeCaption);
            }
            else
            {
                const float usable=box.W-(item.Local?0:28);
                const float right=item.Source.empty()?0:std::min(usable*.42f,ctx.MeasureTextWidth(item.Source,theme.FontSizeSmall)+12);
                Text(ctx,{box.X+36,box.Y,usable-40-right,box.H},title,theme.Text,theme.FontSizeBody);
                if(right)Text(ctx,{box.X+usable-right,box.Y,right-4,box.H},item.Source,theme.TextMuted,theme.FontSizeSmall);
            }
            const WuiRect hit{box.X,box.Y,box.W-(prefs.Grid||item.Local?0:28),box.H};
            Access(ctx,itemId,folder?"asset-folder":"asset-option",hit,item.Name,key);
            const auto* file=index.Data&&!folder&&!item.Local?index.Data->Find(item.Path):nullptr;
            const auto binding=FileBinding(HashId(key.c_str()),file);
            if(ctx.RouteActionTarget(itemId,hit,folder?"asset-folder":"asset-option",true,binding).Activated)
            {select=true;actionItem=item;folderChosen=folder;}
            if(!folder && !item.Local && ctx.RouteActionTarget(itemId,hit,"context-release",true,binding,1).Activated)
            {menuRequested=true;actionItem=item;p.Cursor=i;p.LostSelection=false;}
            if(!item.Local)
            {
                const bool favorite=favorites.Contains(key);
                if(prefs.Grid)PanelBackground(ctx,star,theme.PanelBg,theme.Radius);
                // Preserve the public star ID, but retire a held gesture when
                // the underlying asset is replaced between press and release.
                ctx.SetEditBinding(edit[0],edit[1],edit[2]^binding);
                const bool toggle=FavoriteButton(ctx,sub(("star:"+key).c_str()),star,favorite,theme,
                    favorite?TrAsset("unstar","Remove from favorites"):TrAsset("star","Add to favorites"));
                ctx.SetEditBinding(edit);
                if(toggle && checkChoice(item,folder))
                {
                    if(!favorites.Toggle(key,folder))report(favorites.Error());
                    else p.Error.clear();
                    ctx.SetFocus(searchId);
                }
            }
        }
        EndScrollArea(ctx);
        if(rows*row>viewport.H)ScrollBar(ctx,sub("results.bar"),{x+w-12,top,12,viewport.H},rows*row,viewport.H,p.Scroll,theme,false);
        if(!count)Text(ctx,{x+8,top+8,w-16,28},index.Failed?TrAsset("indexFailed","Index unavailable"):
            index.Pending?TrAsset("loading","Indexing assets..."):TrAsset("empty","No matching assets"),theme.TextMuted,theme.FontSizeBody);
        if(over!=p.Hover){p.Since=Clock::now();p.Hover=over;p.NextPreviewCheck={};}
        if(!over.empty()&&Clock::now()-p.Since>std::chrono::milliseconds(420))
        {
            if(InFavorites(p.Where) && Clock::now()>=p.NextPreviewCheck)
            {
                p.NextPreviewCheck=Clock::now()+std::chrono::milliseconds(250);
                if(!favorites.ValidateTarget(over))p.Hover.clear();
            }
            if(!p.Hover.empty())
            {
                // The card belongs beside the picker, outside the result viewport.
                WuiWidgetsDetail::WuiDeferredPopupScope card(ctx);
                StaticPreview(ctx,hoveredBox,hovered,index,theme);
            }
        }
        const float fy=bottom-24;
        if(p.Error.empty())
        {
            const auto status=index.Pending && count?TrAsset("loading","Indexing assets..."):TrAsset("assets","assets");
            Text(ctx,{x,fy,w-174,24},std::to_string(count)+"  "+status,theme.TextMuted,theme.FontSizeSmall);
        }
        if(prefs.Grid&&button("scale",{x+w-168,fy,40,24},prefs.Scale==0?"S":prefs.Scale==1?"M":"L"))
        {prefs.Scale=(prefs.Scale+1)%3;p.Scroll=0;prefs.Save(host);ctx.SetFocus(searchId);}
        const bool clear=button("clear",{x+w-124,fy,60,24},TrAsset("clearShort","Clear"),opt.AllowClear&&!value.empty());
        const bool cancel=button("cancel",{x+w-60,fy,60,24},TrAsset("cancel","Cancel"));
        if(p.Mode==Page::List)
        {
            const auto activate=[&](const Choice& item,bool folder) {
                if(!checkChoice(item,folder))return;
                if(folder)p.FilterBy(Scope::FavoriteFolder,item.Path);
                else commit(item);
            };
            if(clear)commit({},true);
            else if(cancel)close();
            else if(select)activate(actionItem,folderChosen);
            else if(count && ctx.Frame()!=p.Opened)
            {
                const auto& result=p.Items[p.Cursor];
                const auto& item=*result.Item;
                const bool keyboardResults=ctx.Focus()==sub("results");
                if(p.LostSelection && (submitted || menuKey || (keyboardResults&&
                    (ctx.WasKeyPressed(KeyCodes::Space)||ctx.WasKeyPressed(KeyCodes::Enter)))))
                {
                    report(TrAsset("changed","Asset changed. Choose it again after refresh."));
                    ctx.SetFocus(searchId);
                }
                else if(menuRequested || (menuKey&&!result.Folder&&!item.Local))
                {
                    const auto& target=menuRequested?actionItem:item;
                    if(!InFavorites(p.Where) || checkChoice(target))
                    {
                        p.Target=target;
                        p.TargetView=index;
                        p.FromField=false;p.Switch(Page::Context);ctx.SetFocus(0);
                    }
                }
                else if(keyboardResults&&ctx.WasKeyPressed(KeyCodes::Space)&&!result.Folder&&!item.Local&&CanInspect(item.Path))inspect(item);
                else if(submitted || (keyboardResults&&ctx.WasKeyPressed(KeyCodes::Enter)))
                    activate(item,result.Folder);
            }
            else if(submitted)ctx.SetFocus(searchId);
        }
    }
    if(owns())
    {
        if(!p.Error.empty())
        {
            const float width=mode==Page::List?w-172:path?w-174:preview&&!p.FromField?w-112:w;
            const WuiRect error{x,bottom-24,std::max(32.f,width),24};
            PanelBackground(ctx,error,theme.PanelBg,theme.Radius);
            Text(ctx,error,p.Error,theme.Warning,theme.FontSizeSmall); Tooltip(ctx,error,p.Error);
            Access(ctx,sub("error"),"label",error,p.Error,p.Error,true,false);
        }
        ctx.SetTextInputActive(true,!menu);
        ctx.PushHoverBlocker(area);ctx.RegisterOverlayRect(area);
    }
    return changed;
}
}
