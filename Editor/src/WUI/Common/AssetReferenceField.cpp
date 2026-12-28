#include "WUI/Common/AssetReferenceField.h"
#include "WUI/Common/AssetInspection.h"
#include "WUI/Common/AssetThumbnailRenderer.h"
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
#include <sstream>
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
        std::vector<std::string> Favorites, Recent;
        bool Grid = false;
        unsigned Scale = 1;
        void Load()
        {
            if (Project == Paths::AssetRoot() && !Path.empty()) return;
            Project = Paths::AssetRoot();
            const char* layout = std::getenv("WLD_WUI_LAYOUT_PATH");
            const auto paths = WuiLayoutStore::PathsFor(WLD_LOCAL_DIR, Paths::ProjectDir(),
                layout && *layout ? fs::u8path(layout) : fs::path{});
            Path = paths.Browser.parent_path() / "asset-picker.json";
            Favorites.clear(); Recent.clear(); Grid = false; Scale = 1;
            std::ifstream in(Path);
            if (!in) return;
            try
            {
                auto doc = YAML::Load(in);
                Grid = doc["grid"].as<bool>(false);
                Scale = std::min(2u, doc["size"].as<unsigned>(1));
                for (auto item : doc["favorites"]) if (item.IsScalar()) Favorites.push_back(item.as<std::string>());
                for (auto item : doc["recent"]) if (item.IsScalar() && Recent.size()<32) Recent.push_back(item.as<std::string>());
            }
            catch (const YAML::Exception&) { Favorites.clear(); Recent.clear(); }
        }
        void Save() const
        {
            std::ostringstream stream;
            stream << "{\"grid\":" << (Grid ? "true" : "false") << ",\"size\":" << Scale;
            auto write = [&](const char* key, const std::vector<std::string>& items) {
                stream << ",\"" << key << "\":[";
                for (size_t i=0; i<items.size(); ++i) stream << (i ? "," : "") << std::quoted(items[i]);
                stream << "]";
            };
            write("favorites",Favorites); write("recent",Recent); stream << "}";
            WuiLayoutStore::SaveJson(Path,stream.str(),nullptr);
        }
        void Remember(const Choice& c)
        {
            if (c.Local || c.Path.empty()) return;
            const auto key = c.Key();
            Recent.erase(std::remove(Recent.begin(),Recent.end(),key),Recent.end());
            Recent.insert(Recent.begin(), key);
            if (Recent.size()>32) Recent.resize(32);
            Save();
        }
    };
    Preferences& Prefs() { static Preferences prefs; prefs.Load(); return prefs; }
    enum class Page { List, Filters, Context, Path, Preview };
    enum class Scope { All, Project, Engine, Recent, Favorites, Folder, Atlas };
    struct Picker
    {
        WuiId Id = 0;
        WuiContext::EditBinding Binding {};
        uint64_t Frame = 0, Generation = 0;
        std::string Owner, Original, OriginalSprite, Filter, Folder, Query, PreviousQuery, Error, Draft;
        // Result pointers borrow from these two owners until the next Search.
        std::shared_ptr<const Snapshot> ResultsSnapshot;
        std::vector<Choice> LocalItems;
        std::vector<const Choice*> Items;
        std::vector<std::string> Folders;
        Page Mode = Page::List;
        Scope Where = Scope::All;
        Choice Target;
        bool FromField = false, Rebuild = true, WantFocus = false;
        float Scroll = 0, FilterScroll = 0;
        int Cursor = 0;
        std::string Hover;
        Clock::time_point Since {};
        InspectionPtr Preview;
        std::int64_t PreviewStamp = 0;
        uint64_t Opened = 0;
        void Switch(Page mode)
        {
            Preview.reset(); Hover.clear(); Error.clear(); Mode = mode;
            WantFocus = mode == Page::Path || mode == Page::List;
        }
    };
    struct Tracked { WuiContext* Context; std::weak_ptr<Picker> State; };
    std::vector<Tracked>& Sessions() { static std::vector<Tracked> sessions; return sessions; }

    std::string BaseName(const std::string& path)
    {
        const auto first = path.find_last_of("/\\");
        const auto name = path.substr(first == std::string::npos ? 0 : first+1);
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
    bool IsCurrent(const File& file)
    {
        std::error_code error;
        const auto stamp = fs::last_write_time(DiskPath(file.Path), error);
        return !error && stamp.time_since_epoch().count() == file.Stamp;
    }

    void Search(Picker& picker,const View& view,const AssetFieldOptions& options,const Preferences& prefs)
    {
        const bool newQuery = picker.Query != picker.PreviousQuery;
        if (!picker.Rebuild && !newQuery && picker.Generation == view.Generation) return;
        if (newQuery) { picker.Scroll=0; picker.Cursor=0; }
        const Choice* focused = !newQuery && picker.Cursor>=0 && picker.Cursor<int(picker.Items.size())
            ? picker.Items[picker.Cursor] : nullptr;
        const std::string focusKey=focused?focused->Key():std::string{};
        picker.Generation=view.Generation; picker.PreviousQuery=picker.Query; picker.Rebuild=false;
        picker.Items.clear(); picker.Folders.clear(); picker.LocalItems.clear();
        picker.ResultsSnapshot=view.Data;
        std::unordered_set<std::string> folders;
        std::vector<std::string> terms;
        std::istringstream input(Lower(picker.Query));
        for (std::string term;input>>term;) terms.push_back(term);
        std::array<std::vector<const Choice*>,4> buckets;
        auto add=[&](const Choice& item,const std::string& name,const std::string& path) {
            for (const auto& term:terms)
                if (name.find(term)==std::string::npos && path.find(term)==std::string::npos) return;
            if (picker.Where==Scope::Recent && !Contains(prefs.Recent,item.Key())) return;
            if (picker.Where==Scope::Favorites && !Contains(prefs.Favorites,item.Key())) return;
            int rank=item.Local?0:1;
            if (!terms.empty())
            {
                const auto at=name.find(terms.front());
                rank=name==terms.front()?0:at==0?1:at!=std::string::npos?2:3;
            }
            buckets[rank].push_back(&item);
        };
        if (picker.Where==Scope::All)
        {
            picker.LocalItems.reserve(options.LocalValues.size());
            for (const auto& local:options.LocalValues)
                if (!local.empty()) picker.LocalItems.push_back({local,{},local,TrAsset("local","Local"),true});
            for (const auto& item:picker.LocalItems) add(item,Lower(item.Name),{});
        }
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
                if (picker.Where==Scope::Folder && file.Folder!=picker.Folder && file.Folder.rfind(picker.Folder+"/",0)!=0) continue;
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
        if (picker.Where==Scope::Recent)
        {
            const auto rank=[&](const Choice* item){return std::find(prefs.Recent.begin(),prefs.Recent.end(),item->Key());};
            std::sort(picker.Items.begin(),picker.Items.end(),[&](const auto* a,const auto* b){return rank(a)<rank(b);});
        }
        if (!focusKey.empty())
            for (size_t i=0;i<picker.Items.size();++i)
                if (picker.Items[i]->Key()==focusKey){picker.Cursor=int(i);break;}
        picker.Cursor=std::clamp(picker.Cursor,0,std::max(0,int(picker.Items.size())-1));
    }
    void Access(WuiContext& ctx,WuiId id,const char* kind,const WuiRect& box,const std::string& label,
                const std::string& value,bool enabled=true)
    {
        auto& tree=WuiAccessibility::Get();
        if (!tree.Enabled()) return;
        WuiAccessNode node;
        node.Id=id; node.Window=ctx.WindowKey(); node.Panel=ctx.PanelId(); node.Kind=kind; node.Rect=box;
        node.Label=label; node.Value=value; node.Enabled=enabled; node.Interactive=enabled;
        node.Focused=ctx.Focus()==id; node.Visible=ctx.ClipAllows(box);
        tree.Register(node);
    }
    void Text(WuiContext& ctx,const WuiRect& box,const std::string& value,const WuiColor& color,float size)
    {
        if (box.W>4) Label(ctx,{box.X,box.Y+(box.H-size)*0.5f},EllipsizeMiddleToWidth(ctx,value,box.W,size),color,size);
    }
    void Thumbnail(WuiContext& ctx,WuiRect box,const Choice& choice,const View& index,const WuiTheme& theme)
    {
        if (choice.Path.empty()||choice.Local||box.W<8||box.H<8) return;
        const auto* file=index.Data?index.Data->Find(choice.Path):nullptr;
        const auto* part=file&&!choice.Sprite.empty()?FindSlice(*file,choice.Sprite):nullptr;
        ctx.PushClipRect(box);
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
        ctx.PopClipRect();
    }
    // At compact widths the three buttons remain identifiable without a caption.
    bool IconAction(WuiContext& ctx,WuiId id,WuiRect r,int icon,const std::string& label,bool active,const WuiTheme& theme)
    {
        const bool clicked=ButtonEx(ctx,id,r,"",theme,true,active,label);
        Access(ctx,id,"button",r,label,active?"on":"off");
        const float x=r.X+r.W/2-7,y=r.Y+r.H/2-7;
        auto bar=[&](float a,float b,float w,float h){PanelBackground(ctx,{x+a,y+b,w,h},theme.TextBright,0.5f);};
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

bool AssetReferenceField(WuiContext& ctx, WuiId id, const WuiRect& rect,
    const std::string& label, std::string& value, const AssetFieldOptions& opt, PanelHost& host)
{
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
    const auto owner=opt.Owner+"|"+opt.BoundAtlas+"|"+opt.Extensions+"|"+Paths::AssetRoot().generic_u8string();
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
        p.Switch(mode); ctx.OpenPopup(popup);
        auto& sessions=Sessions();
        if(std::none_of(sessions.begin(),sessions.end(),[&](auto& s){return s.Context==&ctx&&s.State.lock()==handle;}))
            sessions.push_back({&ctx,handle});
    };
    const auto none=opt.EmptyLabel.empty()?TrAsset("none","None"):opt.EmptyLabel;
    const auto display=value.empty()?none:current.Name+(current.Source.empty()?"":"  ·  "+current.Source);
    const auto identity=HashId((owner+"|"+current.Key()).c_str());
    const bool hover=ctx.IsHovered(rect);
    const bool focused=ctx.Focus()==id;
    const auto press=ctx.RouteActionTarget(id,rect,"asset-reference",opt.Enabled,identity);
    const auto context=ctx.RouteActionTarget(sub("field.context"),rect,"asset-menu",opt.Enabled,identity,1);
    if(opt.Enabled) ctx.RegisterFocusable(id,rect);
    PanelBackground(ctx,rect,press.Held?theme.ActiveBg:hover&&opt.Enabled?theme.HoverBg:theme.ButtonBg,theme.Radius);
    HighlightOutline(ctx,rect,missing?theme.Warning:owns()||focused?theme.Accent:theme.Border,theme.Radius,1);
    if(hover&&opt.Enabled)ctx.SetCursor(WuiCursor::Hand);
    float offset=8;
    if(!value.empty()&&!current.Local&&rect.W>72&&!missing)
    {
        float side=std::min(24.f,rect.H-4.f);
        Thumbnail(ctx,{rect.X+4,rect.Y+(rect.H-side)*.5f,side,side},current,index,theme);
        offset=side+8;
    }
    Text(ctx,{rect.X+offset,rect.Y,rect.W-offset-20,rect.H},(missing?TrAsset("missing","Missing")+" · ":"")+display,
        !opt.Enabled?theme.TextDisabled:missing?theme.Warning:value.empty()?theme.TextMuted:theme.Text,theme.FontSizeBody);
    if(rect.W>24)
    {
        const float x=rect.X+rect.W-12,y=rect.Y+rect.H*.5f;
        LineSegment(ctx,{x-4,y-2},{x,y+2},theme.TextMuted,1.4f);
        LineSegment(ctx,{x,y+2},{x+4,y-2},theme.TextMuted,1.4f);
    }
    Access(ctx,id,"asset-reference",rect,label,value,opt.Enabled);
    if(!opt.Enabled)
    {
        if(hover&&!opt.Tooltip.empty())Tooltip(ctx,rect,opt.Tooltip);
        return false;
    }
    const bool menuKey=ctx.Input().Shift&&ctx.WasKeyPressed(KeyCodes::F10);
    const bool keyboardOpen=!owns()&&focused&&(ctx.WasKeyPressed(KeyCodes::Enter)||ctx.WasKeyPressed(KeyCodes::Space));
    if(context.Activated||(focused&&menuKey))start(Page::Context);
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
                    p.Switch(Page::List);p.Where=Scope::Atlas;p.Folder=item.Path;p.Query.clear();
                    p.Scroll=0;p.Rebuild=true;p.Error=TrAsset("pickSprite","Choose a sprite from this atlas");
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
            item.Local=local; Prefs().Remember(item); changed=true;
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
            HighlightOutline(ctx,rect,Accept(opt,drag.substr(5))?theme.Success:theme.Danger,theme.Radius,2);
        ctx.DropTarget(rect,"file:");ctx.AcceptDrop(&payload,"file:");
    }
    if(payload.rfind("file:",0)==0)
    {
        const auto path=payload.substr(5);
        if(bound)report(TrAsset("fixedAtlas","Choose a sprite in the bound atlas."));
        else commit(Describe(path,{},opt));
        if(changed)return true;
    }
    if(!owns())
    {
        if(hover&&!p.Id)
        {
            if(!opt.Tooltip.empty())Tooltip(ctx,rect,opt.Tooltip);
            const std::string token=std::to_string(id)+current.Key();
            if(p.Hover!=token||p.Frame+1<ctx.Frame()){p.Hover=token;p.Since=Clock::now();}
            p.Frame=ctx.Frame();
            if(!value.empty()&&Clock::now()-p.Since>std::chrono::milliseconds(420))
            {
                WuiWidgetsDetail::WuiDeferredPopupScope layer(ctx);
                StaticPreview(ctx,rect,current,index,theme);
            }
        }
        return false;
    }
    p.Frame=ctx.Frame();
    auto& prefs=Prefs();
    const auto searchId=sub("asset.search"),pathId=sub("asset.path");
    WuiWidgetsDetail::WuiDeferredPopupScope layer(ctx);
    ctx.SetTextInputActive(true);
    const auto mode=p.Mode;
    const bool preview=mode==Page::Preview, menu=mode==Page::Context, path=mode==Page::Path;
    const float height=menu?(p.FromField?252.f:196.f):path?144.f:preview?404.f:348.f;
    const auto area=PopupArea(ctx,rect,menu?252.f:std::max(rect.W,preview?508.f:408.f),height);
    const auto back=[&] {
        if(p.FromField||mode==Page::List)close();
        else {p.Switch(Page::List);ctx.SetFocus(searchId);}
    };
    if(ctx.Frame()!=p.Opened && ctx.WasKeyPressed(KeyCodes::Escape)){back();return false;}
    if(ctx.Frame()!=p.Opened && ctx.ClosePopupsOnOutsideClick({popup},area))
    {
        p={}; if(ctx.Focus()==searchId||ctx.Focus()==pathId)ctx.SetFocus(0);
        return false;
    }
    DrawPanelSurface(ctx,area,theme);
    ctx.PushClipRect(area);
    const float x=area.X+8,y=area.Y+8,w=area.W-16,bottom=area.Y+area.H-8;
    auto button=[&](const char* tag,WuiRect r,const std::string& text,bool enabled=true,bool active=false) {
        return ButtonEx(ctx,sub(tag),r,text,theme,enabled,active);
    };
    auto inspect=[&](Choice item) {
        if(!index.Data||item.Local||item.Path.empty())return;
        const auto* file=index.Data->Find(item.Path);
        if(!file||!IsCurrent(*file))
        {
            AssetSearch::Invalidate();
            report(TrAsset("changed","Asset changed. Choose it again after refresh."));
            return;
        }
        p.Target=item;p.Switch(Page::Preview);ctx.SetFocus(0);
        p.PreviewStamp=file->Stamp;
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
        const bool valid=!item.Path.empty()&&!item.Local;
        const bool favorite=Contains(prefs.Favorites,item.Key());
        Text(ctx,{x+4,y,w-8,24},item.Name.empty()?none:item.Name,theme.TextBright,theme.FontSizeBody);
        float next=y+28;
        const auto action=[&](const char* tag,const std::string& title,bool enabled=true) {
            WuiRect r{x,next,w,24};next+=26;
            return MenuItem(ctx,sub(tag),r,title,enabled,theme);
        };
        const bool available=valid&&index.Data&&index.Data->Find(item.Path);
        if(action("inspect",TrAsset("preview","Preview")+"    Space",available))inspect(item);
        else if(action("reveal",TrAsset("locate","Locate in content browser"),available))
        {close();host.RevealAssetInContentBrowser(item.Path);}
        else if(action("copy",TrAsset("copy","Copy path"),valid&&bool(ctx.SetClipboard)))
        {ctx.SetClipboard(item.Key());back();}
        else if(action("favorite",favorite?TrAsset("unstar","Remove from favorites"):TrAsset("star","Add to favorites"),valid))
        {
            if(favorite)prefs.Favorites.erase(std::remove(prefs.Favorites.begin(),prefs.Favorites.end(),item.Key()),prefs.Favorites.end());
            else prefs.Favorites.push_back(item.Key());
            prefs.Save();p.Rebuild=true;back();
        }
        else if(p.FromField)
        {
            if(action("paste",TrAsset("paste","Paste path"),bool(ctx.GetClipboard)))
            {
                std::string text;
                if(ctx.GetClipboard(text)&&!text.empty())
                {
                    submitPath(text);
                }
                else report(TrAsset("emptyClipboard","Clipboard is empty."));
            }
            else if(action("edit",TrAsset("edit","Edit path...")))
            {p.Draft=valid?item.Key():"";p.Switch(Page::Path);}
            else if(action("clear",TrAsset("clear","Clear reference"),opt.AllowClear&&!value.empty()))commit({},true);
        }
        else if(!item.Sprite.empty()&&!bound&&action("atlasOnly",TrAsset("onlyAtlas","Only this atlas")))
        {p.Where=Scope::Atlas;p.Folder=item.Path;p.Filter.clear();p.Query.clear();p.Scroll=0;p.Rebuild=true;back();}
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
        const auto* file=index.Data?index.Data->Find(item.Path):nullptr;
        const bool stale=!file||file->Stamp!=p.PreviewStamp;
        if(stale)
        {
            p.Preview.reset();
            p.Error=TrAsset("changed","Asset changed. Choose it again after refresh.");
        }
        if(button("back",{x,y,84,24},TrAsset("back","Back")))back();
        else
        {
            Text(ctx,{x+92,y,w-96,24},item.Name+(item.Source.empty()?"":" · "+item.Source),theme.TextBright,theme.FontSizeBody);
            WuiRect canvas{x,y+32,w,std::max(4.f,area.H-92)};
            ctx.PushClipRect(canvas);
            if(p.Preview)p.Preview->Draw(ctx,sub("inspection"),canvas,theme);
            else
            {
                Thumbnail(ctx,{canvas.X,canvas.Y,canvas.W,canvas.H-32},item,index,theme);
                Text(ctx,{x,bottom-60,w,24},TrAsset("noInteractive","No interactive preview available"),theme.TextMuted,theme.FontSizeSmall);
            }
            ctx.PopClipRect();
            if(!p.FromField && button("use",{x+w-104,bottom-28,104,28},TrAsset("use","Use asset"),!stale,true))
            {
                if(IsCurrent(*file))commit(item);
                else
                {
                    AssetSearch::Invalidate();
                    report(TrAsset("changed","Asset changed. Choose it again after refresh."));
                }
            }
        }
    }
    else if(mode==Page::Filters)
    {
        if(button("back",{x,y,80,24},TrAsset("back","Back")))back();
        else
        {
            Text(ctx,{x+88,y,w-88,24},TrAsset("filters","Filters"),theme.Text,theme.FontSizeBody);
            struct Filter {Scope Kind;std::string Name,Value;};
            std::vector<Filter> filters{{Scope::All,TrAsset("all","All compatible assets"),{}},
                {Scope::Recent,TrAsset("recent","Recently used"),{}},{Scope::Favorites,TrAsset("favorites","Favorites"),{}},
                {Scope::Project,TrAsset("project","Project"),{}}};
            if(opt.AllowEngine)filters.push_back({Scope::Engine,TrAsset("engine","Engine"),{}});
            if(index.Data&&!bound&&opt.Sprite)for(auto& file:index.Data->Files)
                if(file.Extension==".watlas"&&(!file.Engine||opt.AllowEngine)&&Accept(opt,file.Path))
                    filters.push_back({Scope::Atlas,TrAsset("atlas","Atlas")+" · "+file.Name+(file.Source.empty()?"":" · "+file.Source),file.Path});
            for(const auto& folder:p.Folders)filters.push_back({Scope::Folder,folder,folder});
            const WuiRect list{x,y+32,w,area.H-48};
            BeginScrollArea(ctx,list,26.f*filters.size(),p.FilterScroll,theme,sub("scope.scroll"));
            for(size_t i=size_t(std::max(0.f,p.FilterScroll)/26);i<filters.size();++i)
            {
                const float top=list.Y+26.f*i-p.FilterScroll;
                if(top>=bottom)break;
                auto& f=filters[i];
                if(MenuItem(ctx,id^HashId(("filter:"+f.Name+f.Value).c_str()),{x,top,w-16,24},f.Name,p.Where==f.Kind&&p.Folder==f.Value,true,theme))
                {
                    p.Where=f.Kind;p.Folder=f.Value;p.Filter=f.Kind==Scope::All?"":f.Name;
                    p.Scroll=0;p.Cursor=0;p.Rebuild=true;if(f.Kind==Scope::Atlas)p.Query.clear();back();break;
                }
            }
            EndScrollArea(ctx);
        }
    }
    else
    {
        // Give the search box focus after processing the key which opened it.
        // Enter must not submit the blank query, and Space is not search text.
        if(p.WantFocus&&!keyboardOpen){ctx.SetFocus(searchId);p.WantFocus=false;}
        TextFieldA11y a11y{TrAsset("search","Search assets"),TrAsset("search","Search assets")};
        const bool wasSearching=ctx.Focus()==searchId;
        const bool submitted=TextField(ctx,searchId,{x,y,std::max(32.f,w-96),28},p.Query,theme,nullptr,&a11y);
        if(keyboardOpen){ctx.SetFocus(searchId);p.WantFocus=false;}
        Search(p,index,opt,prefs);
        if(IconAction(ctx,sub("filters"),{x+w-92,y,28,28},0,TrAsset("filters","Filters"),p.Where!=Scope::All,theme))
            p.Switch(Page::Filters);
        if(IconAction(ctx,sub("list"),{x+w-60,y,28,28},1,TrAsset("list","List"),!prefs.Grid,theme)&&prefs.Grid)
        {prefs.Grid=false;p.Scroll=0;prefs.Save();}
        if(IconAction(ctx,sub("grid"),{x+w-28,y,28,28},2,TrAsset("grid","Thumbnails"),prefs.Grid,theme)&&!prefs.Grid)
        {prefs.Grid=true;p.Scroll=0;prefs.Save();}
        float top=y+36;
        if(p.Where!=Scope::All)
        {
            const auto caption=p.Filter.empty()?BaseName(p.Folder):p.Filter;
            if(button("reset",{x,top,w,24},EllipsizeMiddleToWidth(ctx,caption,w-36,theme.FontSizeBody)+"   ×"))
            {p.Where=Scope::All;p.Filter.clear();p.Folder.clear();p.Rebuild=true;p.Scroll=0;p.Cursor=0;Search(p,index,opt,prefs);}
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
            p.Cursor=std::clamp(wasSearching?0:p.Cursor+direction,0,count-1);
            const float at=(p.Cursor/cols)*row;
            p.Scroll=std::max(0.f,std::min(at,std::max(p.Scroll,at+row-viewport.H)));
            ctx.SetFocus(sub("results"));
        }
        std::string over;
        Choice hovered;
        WuiRect hoveredBox;
        bool select=false,menuRequested=false;
        Choice actionItem;
        BeginScrollArea(ctx,viewport,rows*row,p.Scroll,theme,sub("results.scroll"));
        const int begin=std::max(0,int(p.Scroll/row)*cols);
        for(int i=begin;i<count;++i)
        {
            const float ry=top+(i/cols)*row-p.Scroll;
            if(ry>=viewport.Y+viewport.H)break;
            WuiRect box{x+(i%cols)*cell,ry,cell-4,row-4};
            const auto& item=*p.Items[i];const auto key=item.Key();
            const WuiId itemId=id^HashId(("choice:"+key).c_str());
            const bool pointed=ctx.IsHovered(box);
            const bool active=current.Key()==key;
            if(pointed){over=key;hovered=item;hoveredBox=box;}
            const bool keyboard=p.Cursor==i&&ctx.Focus()==sub("results");
            PanelBackground(ctx,box,pointed?theme.HoverBg:active?theme.Selection:theme.ContentBg,4);
            if(active||keyboard)HighlightOutline(ctx,box,keyboard?theme.FocusRing:theme.Accent,4,1);
            const float side=prefs.Grid?std::max(12.f,std::min(box.H-44,box.W-8)):24.f;
            const WuiRect thumb{prefs.Grid?box.X+(box.W-side)/2:box.X+4,box.Y+(prefs.Grid?4:2),side,side};
            Thumbnail(ctx,thumb,item,index,theme);
            const auto title=(active?"✓  ":"")+item.Name;
            if(prefs.Grid)
            {
                Text(ctx,{box.X+4,box.Y+box.H-38,box.W-8,20},title,theme.Text,theme.FontSizeSmall);
                Text(ctx,{box.X+4,box.Y+box.H-19,box.W-8,16},item.Source,theme.TextMuted,theme.FontSizeCaption);
            }
            else
            {
                const float right=item.Source.empty()?0:std::min(box.W*.42f,ctx.MeasureTextWidth(item.Source,theme.FontSizeSmall)+12);
                Text(ctx,{box.X+36,box.Y,box.W-40-right,box.H},title,theme.Text,theme.FontSizeBody);
                if(right)Text(ctx,{box.X+box.W-right,box.Y,right-4,box.H},item.Source,theme.TextMuted,theme.FontSizeSmall);
            }
            Access(ctx,itemId,"asset-option",box,item.Name,key);
            if(ctx.RouteActionTarget(itemId,box,"asset-option",true,HashId(key.c_str())).Activated)
            {select=true;actionItem=item;}
            if(ctx.RouteActionTarget(itemId^HashId("right"),box,"asset-context",true,HashId(key.c_str()),1).Activated)
            {menuRequested=true;actionItem=item;p.Cursor=i;}
        }
        EndScrollArea(ctx);
        if(!count)Text(ctx,{x+8,top+8,w-16,28},index.Failed?TrAsset("indexFailed","Index unavailable"):
            index.Pending?TrAsset("loading","Indexing assets..."):TrAsset("empty","No matching assets"),theme.TextMuted,theme.FontSizeBody);
        if(over!=p.Hover){p.Since=Clock::now();p.Hover=over;}
        if(!over.empty()&&Clock::now()-p.Since>std::chrono::milliseconds(420))
        {
            // The card belongs beside the picker, outside the result viewport.
            WuiWidgetsDetail::WuiDeferredPopupScope card(ctx);
            StaticPreview(ctx,hoveredBox,hovered,index,theme);
        }
        const float fy=bottom-24;
        if(p.Error.empty())
        {
            const auto status=index.Pending && count?TrAsset("loading","Indexing assets..."):TrAsset("assets","assets");
            Text(ctx,{x,fy,w-174,24},std::to_string(count)+"  "+status,theme.TextMuted,theme.FontSizeSmall);
        }
        if(prefs.Grid&&button("scale",{x+w-168,fy,40,24},prefs.Scale==0?"S":prefs.Scale==1?"M":"L"))
        {prefs.Scale=(prefs.Scale+1)%3;p.Scroll=0;prefs.Save();}
        const bool clear=button("clear",{x+w-124,fy,60,24},TrAsset("clearShort","Clear"),opt.AllowClear&&!value.empty());
        const bool cancel=button("cancel",{x+w-60,fy,60,24},TrAsset("cancel","Cancel"));
        if(p.Mode==Page::List)
        {
            if(clear)commit({},true);
            else if(cancel)close();
            else if(select)commit(actionItem);
            else if(menuRequested||(count&&menuKey))
            {p.Target=menuRequested?actionItem:*p.Items[p.Cursor];p.FromField=false;p.Switch(Page::Context);ctx.SetFocus(0);}
            else if(count&&ctx.Frame()!=p.Opened)
            {
                if(ctx.Focus()==sub("results")&&ctx.WasKeyPressed(KeyCodes::Space))inspect(*p.Items[p.Cursor]);
                else if(submitted||(ctx.Focus()==sub("results")&&ctx.WasKeyPressed(KeyCodes::Enter)))commit(*p.Items[p.Cursor]);
            }
        }
    }
    if(owns())
    {
        if(!p.Error.empty())
        {
            const float width=mode==Page::List?w-172:path?w-174:preview&&!p.FromField?w-112:w;
            const WuiRect error{x,bottom-24,std::max(32.f,width),24};
            Text(ctx,error,p.Error,theme.Warning,theme.FontSizeSmall); Tooltip(ctx,error,p.Error);
        }
        ctx.PushHoverBlocker(area);ctx.RegisterOverlayRect(area);
    }
    ctx.PopClipRect();
    return changed;
}
}
