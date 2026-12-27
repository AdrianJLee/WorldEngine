#include "wldpch.h"
#include "AiControl/UiArtJobs.h"
#include "AiControl/UiArtProvider.h"
#include "WUI/UiDocumentSession.h"
#include "World/Agent/WeAgentCore.h"
#include "World/Ai/WriteGuard.h"
#include "World/Renderer/TextureAtlas.h"
#include "World/UI/UiNodeRegistry.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiJson.h"

#include <algorithm>
#include <chrono>
#include <charconv>
#include <cmath>
#include <cctype>
#include <fstream>
#include <future>
#include <iterator>
#include <memory>
#include <set>
#include <sstream>
#include <system_error>

#include <windows.h>

namespace World
{
	namespace
	{
		namespace fs = std::filesystem;
		using Json = Wui::JsonValue;
		using Args = UiArtJobs::Args;
		using Doc = UI::UiDocument;
		using Node = UI::UiNode;
		using Clock = std::chrono::steady_clock;
		using Session = UiDocumentSession::Ptr;

		struct Snapshot
		{
			Session Draft;
			uint64_t Revision = 0;
			Doc Base;
		};

		struct Job
		{
			std::string Id, RequestId, Signature, Scope, State, Message;
			std::string Image, Atlas, Submission;
			std::string Title, Label, Action;
			fs::path Root, File, Preview;
			std::vector<std::string> Keys;
			std::vector<SubTexture2D> Sprites;
			Snapshot Original;
			Doc Candidate;
			UiArtImage Art;
			Clock::time_point Deadline;
			std::shared_ptr<std::atomic<bool>> Stop = std::make_shared<std::atomic<bool>>(false);
			std::future<UiArtImage> Task;
			bool Probe = false;
			bool External = false;
			uint64_t AppliedRevision = 0;
		};

		struct Store
		{
			fs::path Selection;
			std::vector<std::string> Keys;
			std::string Current;
			std::map<std::string, Job> Jobs;
			std::vector<std::string> JobOrder;
			std::vector<Snapshot> Snapshots;
			~Store()
			{
				for (auto& pair : Jobs)
					pair.second.Stop->store(true);
			}
		};

		Store& State()
		{
			static Store store;
			return store;
		}

		std::string Arg(const Args& args, const std::string& name, std::string fallback = {})
		{
			const auto found = args.find(name);
			return found == args.end() ? std::move(fallback) : found->second;
		}

		bool Fail(std::string& error, std::string message)
		{
			error = std::move(message);
			return false;
		}

		Json Object()
		{
			Json value;
			value.type = Json::Type::Object;
			return value;
		}

		Json Strings(const std::vector<std::string>& values)
		{
			Json json;
			json.type = Json::Type::Array;
			for (const auto& value : values)
				json.Array.push_back(Json::MakeString(value));
			return json;
		}

		fs::path AssetRoot()
		{
			return fs::canonical(Paths::AssetRoot());
		}

		bool Within(const fs::path& root, const fs::path& candidate)
		{
			const auto relative = candidate.lexically_relative(root);
			return !relative.empty() && !relative.is_absolute() && relative != "." && *relative.begin() != "..";
		}

		// Resolve symlinks and junctions as well as lexical traversal. No client
		// may select a workspace, absolute file, ADS or generated output path.
		bool ResolveInput(const fs::path& root, std::string name, fs::path& path, std::string& error)
		{
			std::replace(name.begin(), name.end(), '\\', '/');
			if (name.rfind("assets/", 0) == 0)
				name.erase(0, 7);
			if (name.empty() || name.size() > 1024 || name.find(':') != std::string::npos ||
				name.find('\0') != std::string::npos)
				return Fail(error, "Use a relative path under project assets.");
			const auto relative = fs::u8path(name);
			if (relative.has_root_path())
				return Fail(error, "Absolute paths are not accepted.");
			for (const auto& part : relative)
			{
				const auto partName = part.u8string();
				if (partName.empty() || partName.back() == '.' || partName.back() == ' ')
					return Fail(error, "Invalid path component.");
			}
			std::error_code ec;
			path = fs::canonical(root / relative, ec);
			if (ec || !Within(root, path) || !fs::is_regular_file(path, ec))
				return Fail(error, "Expected an existing project asset inside the active content root.");
			return true;
		}

		bool AllowWrite(const Args& args, const fs::path& file, std::string& error)
		{
			auto& core = Agent::WeAgentCore::Get();
			const auto token = Arg(args, "session");
			if (token.empty()) return true; // Local editor or a direct, project-scoped automation client.
			const auto* session = core.GetSession(token);
			if (!session)
				return Fail(error, "Unknown or expired authoring session.");
			auto role = session->roleId;
			std::transform(role.begin(), role.end(), role.begin(), [](unsigned char ch) { return char(std::tolower(ch)); });
			if (core.GetRoleState(session->roleId) != Agent::RoleRuntimeState::Active ||
				role.find("qa") != std::string::npos || role.find("tester") != std::string::npos)
				return Fail(error, "This authoring role is inactive.");
			const auto policy = core.GetPolicy();
			const auto relative = file.lexically_relative(fs::u8path(session->projectRoot)).generic_u8string();
			if (policy && !policy->CanRoleWritePath(session->roleId, session->activeStage, relative))
				return Fail(error, "The current role may not write this UI asset.");
			const auto permission = Ai::WriteGuard::GetDefaultPermissionForRole(session->roleId);
			return Ai::WriteGuard::Get().CanWrite(file.generic_u8string(), session->projectRoot, &permission, error);
		}

		const std::string& Key(const Node& node)
		{
			return node.NodeKey.empty() ? node.Id : node.NodeKey;
		}

		const Node* FindNode(const Doc& doc, const std::string& key)
		{
			const Node* result = nullptr;
			doc.ForEachNode([&](const Node& node, const std::string&) {
				if (Key(node) == key) result = &node;
			});
			return result;
		}

		bool Select(const Args& args, Session& draft, std::vector<std::string>& keys, std::string& error)
		{
			const auto root = AssetRoot();
			auto path = State().Selection;
			if (args.count("path") && !ResolveInput(root, Arg(args, "path"), path, error))
				return false;
			if (path.empty() || !Within(root, path) || fs::canonical(path) != path ||
				!UiDocumentSession::IsLayout(path) || fs::file_size(path) > 4 * 1024 * 1024)
				return Fail(error, "Select a project .wui or .ui.luau layout of at most 4 MiB.");
			draft = UiDocumentSession::Open(path, &error);
			if (!draft) return false;
			if (!draft->HasConflicts() && !draft->Refresh(&error) && !draft->HasConflicts())
				return false;
			if (!draft->Valid())
				return Fail(error, draft->Diagnostic());
			if (path == State().Selection)
				keys = State().Keys;
			const auto list = Arg(args, "nodeKeys");
			if (!list.empty())
			{
				keys.clear();
				if (list.front() == '[')
				{
					const auto parsed = Json::Parse(list, nullptr);
					if (!parsed || parsed->type != Json::Type::Array)
						return Fail(error, "nodeKeys must be an array of stable keys.");
					for (const auto& key : parsed->Array)
						keys.push_back(key.AsString());
				}
				else
				{
					std::istringstream stream(list);
					for (std::string key; std::getline(stream, key, ',');)
						keys.push_back(key);
				}
			}
			if (keys.size() > 128)
				return Fail(error, "Select at most 128 controls.");
			std::set<std::string> seen;
			for (const auto& key : keys)
				if (key.empty() || !seen.insert(key).second || !FindNode(draft->Document(), key))
					return Fail(error, "Unknown or duplicate selection key. Refresh the authoring snapshot.");
			return true;
		}

		Json Describe(const Session& draft, const std::vector<std::string>& keys)
		{
			Json info = Object();
			const auto& doc = draft->Document();
			info.Object.emplace_back("version", Json::MakeNumber(1));
			info.Object.emplace_back("project", Json::MakeString(fs::canonical(Paths::ProjectDir()).filename().u8string()));
			info.Object.emplace_back("path", Json::MakeString(fs::canonical(draft->File()).lexically_relative(AssetRoot()).generic_u8string()));
			info.Object.emplace_back("documentKey", Json::MakeString(doc.DocumentKey));
			info.Object.emplace_back("revision", Json::MakeString(std::to_string(draft->Revision())));
			info.Object.emplace_back("dirty", Json::MakeBool(draft->Dirty()));
			info.Object.emplace_back("canUndo", Json::MakeBool(draft->CanUndo()));
			info.Object.emplace_back("canRedo", Json::MakeBool(draft->CanRedo()));
			info.Object.emplace_back("conflicts", Json::MakeBool(draft->HasConflicts()));
			info.Object.emplace_back("primary", Json::MakeString(keys.empty() ? "" : keys.front()));
			info.Object.emplace_back("nodeKeys", Strings(keys));
			Json nodes;
			nodes.type = Json::Type::Array;
			doc.ForEachNode([&](const Node& node, const std::string& path) {
				auto entry = Object();
				entry.Object.emplace_back("nodeKey", Json::MakeString(Key(node)));
				entry.Object.emplace_back("id", Json::MakeString(node.Id));
				entry.Object.emplace_back("type", Json::MakeString(node.Type));
				entry.Object.emplace_back("displayName", Json::MakeString(node.DisplayName));
				entry.Object.emplace_back("path", Json::MakeString(path));
				entry.Object.emplace_back("selected", Json::MakeBool(std::find(keys.begin(), keys.end(), Key(node)) != keys.end()));
				nodes.Array.push_back(std::move(entry));
			});
			info.Object.emplace_back("nodes", std::move(nodes));
			info.Object.emplace_back("layout", Json::MakeString(UI::UiDocumentIO::Serialize(doc)));
			return info;
		}

		Job* Lookup(const std::string& id)
		{
			auto& jobs = State().Jobs;
			auto found = jobs.find(id);
			if (found == jobs.end()) return nullptr;
			std::error_code ec;
			const auto root = fs::canonical(Paths::AssetRoot(), ec);
			return !ec && found->second.Root == root ? &found->second : nullptr;
		}

		Json Describe(const Job& job, bool preview)
		{
			Json info = Object();
			info.Object.emplace_back("version", Json::MakeNumber(1));
			info.Object.emplace_back("jobId", Json::MakeString(job.Id));
			info.Object.emplace_back("requestId", Json::MakeString(job.RequestId));
			info.Object.emplace_back("status", Json::MakeString(job.State));
			info.Object.emplace_back("diagnostic", Json::MakeString(job.Message));
			info.Object.emplace_back("scope", Json::MakeString(job.Scope));
			if (!job.Probe)
			{
				info.Object.emplace_back("path", Json::MakeString(job.File.lexically_relative(job.Root).generic_u8string()));
				info.Object.emplace_back("revision", Json::MakeString(std::to_string(job.Original.Revision)));
				info.Object.emplace_back("dirty", Json::MakeBool(job.Original.Draft && job.Original.Draft->Dirty()));
				info.Object.emplace_back("documentKey", Json::MakeString(job.Original.Base.DocumentKey));
				info.Object.emplace_back("nodeKeys", Strings(job.Keys));
				info.Object.emplace_back("width", Json::MakeNumber(job.Art.Width));
				info.Object.emplace_back("height", Json::MakeNumber(job.Art.Height));
				if (!job.Preview.empty())
					info.Object.emplace_back("preview", Json::MakeString(job.Preview.lexically_relative(Paths::ProjectDir()).generic_u8string()));
				if (!job.Image.empty())
					info.Object.emplace_back("image", Json::MakeString(job.Image));
				if (!job.Atlas.empty())
					info.Object.emplace_back("atlas", Json::MakeString(job.Atlas));
				if (preview && !job.Image.empty() && job.State != "cancelled")
					info.Object.emplace_back("candidate", Json::MakeString(UI::UiDocumentIO::Serialize(job.Candidate)));
			}
			return info;
		}

		bool ReadImage(const fs::path& path, UiArtImage& image, std::string& error)
		{
			std::error_code ec;
			const auto size = fs::file_size(path, ec);
			if (ec || size == 0 || size > UiArtProvider::MaxImageBytes)
				return Fail(error, "Image must contain between 1 byte and 16 MiB.");
			std::ifstream stream(path, std::ios::binary);
			image.Bytes.resize(static_cast<size_t>(size));
			if (!stream.read(reinterpret_cast<char*>(image.Bytes.data()), std::streamsize(size)) ||
				stream.peek() != std::char_traits<char>::eof())
				return Fail(error, "Image changed while reading.");
			if (!UiArtProvider::Validate(image))
				return Fail(error, image.Error);
			return true;
		}

		bool WriteNew(const fs::path& root, const fs::path& path, const void* data, size_t size, std::string& error)
		{
			std::error_code ec;
			auto parent = fs::weakly_canonical(path.parent_path(), ec);
			if (ec || !Within(root, parent))
				return Fail(error, "Output directory escapes the active project.");
			fs::create_directories(parent, ec);
			if (ec || fs::canonical(parent, ec) != parent || ec)
				return Fail(error, "Cannot prepare a project-local output directory.");
			const auto target = parent / path.filename();
			HANDLE file = CreateFileW(target.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (file == INVALID_HANDLE_VALUE)
				return Fail(error, "The art output already exists or is not writable.");
			DWORD written = 0;
			const bool ok = WriteFile(file, data, DWORD(size), &written, nullptr) && written == size && FlushFileBuffers(file);
			CloseHandle(file);
			if (!ok)
			{
				fs::remove(target, ec);
				return Fail(error, "Cannot finish writing the new art version.");
			}
			return true;
		}


		bool ParseSprites(Job& job, const std::string& sprites, std::string& error)
		{
			job.Sprites.clear();
			if (sprites.empty()) return true;
			const auto array = Json::Parse(sprites, nullptr);
			if (!array || array->type != Json::Type::Array || array->Array.empty() ||
				(array->Array.size() != 1 && array->Array.size() != job.Keys.size()) || job.Scope == "page")
				return Fail(error, "A selection needs one sprite shared by all controls, or one per selected key.");
			std::set<std::string> names;
			for (const auto& region : array->Array)
			{
				const auto* name = region.Find("name");
				if (!name || name->String.empty() || name->String.size() > 96 || !names.insert(name->String).second ||
					name->String.find_first_of("/\\#:\r\n") != std::string::npos)
					return Fail(error, "Atlas sprite names must be unique, nonempty local names.");
				const auto number = [&](const char* key) {
					const auto* member = region.Find(key);
					const double n = member ? member->AsNumber(-1.0) : -1.0;
					return n >= 0 && n <= 4096 && std::floor(n) == n ? int(n) : -1;
				};
				const int x = number("x"), y = number("y"), width = number("width"), height = number("height");
				if (x < 0 || y < 0 || width <= 0 || height <= 0 ||
					x + width > int(job.Art.Width) || y + height > int(job.Art.Height))
					return Fail(error, "Atlas sprite lies outside the decoded image.");
				job.Sprites.emplace_back(name->String, glm::vec4(x, y, width, height), job.Art.Width, job.Art.Height);
			}
			return true;
		}

		bool SupportsArt(const Node& node)
		{
			return node.Type == "Image" || node.Type == "Panel" || node.Type == "Button";
		}

		void SetArt(Node& node, const Job& job, size_t index)
		{
			const bool image = node.Type == "Image";
			auto& props = node.Props;
			props.erase(std::remove_if(props.begin(), props.end(), [image](const UI::UiProp& p) {
				return p.Name == "sprite" || p.Name == "atlas" ||
					(image ? p.Name == "texture" || p.Name == "textureId" : p.Name == "skin");
			}), props.end());
			if (job.Atlas.empty())
				props.push_back({ image ? "texture" : "skin", job.Image });
			else
			{
				props.push_back({ image ? "atlas" : "skin", job.Atlas });
				props.push_back({ "sprite", job.Sprites[job.Sprites.size() == 1 ? 0 : index].Name });
			}
		}

		bool BuildCandidate(Job& job, std::string& error)
		{
			job.Candidate = job.Original.Base;
			auto& doc = job.Candidate;
			const auto stem = "textures/ui/generated/" + job.Id;
			job.Image = stem + job.Art.Extension;
			job.Atlas = job.Sprites.empty() ? "" : stem + ".watlas";
			if (job.Scope == "page")
			{
				// Art is only a background. Existing authored controls, actions and
				// bindings stay separate. Supply real editable controls if absent.
				bool title = false, button = false;
				const auto fillsParent = [](const Node& node) {
					return node.Anchor.Min == glm::vec2(0.0f) && node.Anchor.Max == glm::vec2(1.0f) &&
						node.Anchor.Offset == glm::vec2(0.0f) && node.Anchor.Size == glm::vec2(0.0f);
				};
				doc.ForEachNode([&](Node& node, const std::string&) {
					if (node.Type == "Label") title = true;
					if (node.Type == "Button") button = true;
				});
				// A generated texture can also belong to an item card or icon.
				// Reuse only an explicitly reserved page surface, never a descendant
				// of a smaller panel or an image driven by a binding.
				const auto reserved = [&](const Node& node) {
					const auto* role = node.FindProp("artRole");
					return node.Type == "Image" && fillsParent(node) && role && role->Value == "backdrop" &&
						std::none_of(node.Bind.begin(), node.Bind.end(), [](const auto& binding) {
							return binding.Target == "texture" || binding.Target == "atlas" || binding.Target == "sprite";
						});
				};
				auto* roots = &doc.Nodes;
				Node* backdrop = nullptr;
				for (auto& root : doc.Nodes)
				{
					if (reserved(root))
					{
						backdrop = &root;
						break;
					}
					if (root.Type != "Panel" || !fillsParent(root) || root.Layout.Kind != UI::UiLayoutKind::Absolute)
						continue;
					if (roots == &doc.Nodes) roots = &root.Children;
					const auto found = std::find_if(root.Children.begin(), root.Children.end(), reserved);
					if (found != root.Children.end())
					{
						backdrop = &*found;
						break;
					}
				}
				const auto identify = [&](Node& node, const std::string& alias) {
					node.Id = alias;
					while (doc.FindNode(node.Id)) node.Id = alias + "_" + UI::NewUiKey().substr(0, 8);
					node.NodeKey = doc.FormatVersion == UI::kUiDocumentIdentityVersion ? UI::NewUiKey() : "";
					node.DisplayName.clear();
				};
				if (backdrop)
					SetArt(*backdrop, job, 0);
				else
				{
					Node image;
					image.Type = "Image";
					identify(image, "ui_art_backdrop");
					image.Anchor.Min = { 0, 0 };
					image.Anchor.Max = { 1, 1 };
					image.Anchor.Size = { 0, 0 };
					image.Props.push_back({ "allowOverlap", "true" });
					image.Props.push_back({ "artRole", "backdrop" });
					SetArt(image, job, 0);
					roots->insert(roots->begin(), std::move(image));
				}
				if (!title || !button)
				{
					auto menu = UiDocumentSession::Starter(true);
					auto panel = menu.Nodes.front();
					identify(panel, "ui_art_menu");
					auto& heading = panel.Children[0];
					auto& action = panel.Children[1];
					identify(heading, "ui_art_title");
					identify(action, "ui_art_action");
					if (!job.Title.empty() || button)
						heading.Props[0].Value = job.Title.empty() ? doc.Screen : job.Title;
					if (!job.Label.empty()) action.Props[0].Value = job.Label;
					if (!job.Action.empty()) action.On[0].Command = job.Action;
					if (title)
					{
						action.Anchor.Offset.y = 16.0f;
						panel.Anchor.Size.y = action.Anchor.Size.y + 32.0f;
						panel.Children.erase(panel.Children.begin());
					}
					else if (button)
					{
						panel.Anchor.Size.y = heading.Anchor.Size.y + 32.0f;
						panel.Anchor.Min.y = panel.Anchor.Max.y = panel.Anchor.Pivot.y = 0.0f;
						panel.Anchor.Offset.y = 24.0f;
						panel.Children.pop_back();
					}
					doc.Nodes.push_back(std::move(panel));
				}
			}
			else
			{
				doc.ForEachNode([&](Node& node, const std::string&) {
					const auto target = std::find(job.Keys.begin(), job.Keys.end(), Key(node));
					if (target != job.Keys.end())
						SetArt(node, job, size_t(target - job.Keys.begin()));
				});
			}
			Doc check;
			if (!UI::UiDocumentIO::Parse(UI::UiDocumentIO::Serialize(doc), check, &error) ||
				!UI::UiDocumentsEquivalent(doc, check))
				return Fail(error, "Generated layout failed the independent round-trip check.");
			return true;
		}

		bool Prepare(Job& job, const std::string& sprites, std::string& error)
		{
			if (!ParseSprites(job, sprites, error) || !BuildCandidate(job, error))
				return false;
			const auto project = fs::canonical(Paths::ProjectDir());
			const auto target = project / ".we" / "ai" / "ui-art" / (job.Id + job.Art.Extension);
			if (!WriteNew(project, target, job.Art.Bytes.data(), job.Art.Bytes.size(), error))
				return false;
			job.Preview = target;
			job.Message.clear();
			job.State = "ready";
			return true;
		}

		bool Publish(Job& job, const Args& args, std::string& error)
		{
			const auto image = job.Root / job.Image;
			const auto atlasPath = job.Root / job.Atlas;
			if (!AllowWrite(args, image, error) || (!job.Atlas.empty() && !AllowWrite(args, atlasPath, error)))
				return false;
			if (!fs::exists(image) && !WriteNew(job.Root, image, job.Art.Bytes.data(), job.Art.Bytes.size(), error))
				return false;
			UiArtImage verified;
			if (fs::canonical(image) != image || !ReadImage(image, verified, error) || verified.Bytes != job.Art.Bytes)
				return Fail(error, "Published image failed readback. The layout is unchanged.");
			if (job.Atlas.empty()) return true;
			TextureAtlas atlas(job.Image, job.Art.Width, job.Art.Height);
			for (const auto& sprite : job.Sprites) atlas.AddSubTexture(sprite);
			const auto text = atlas.SerializeYaml();
			if (!fs::exists(atlasPath) && !WriteNew(job.Root, atlasPath, text.data(), text.size(), error))
				return false;
			if (fs::canonical(atlasPath) != atlasPath || fs::file_size(atlasPath) != text.size())
				return Fail(error, "Published atlas failed validation.");
			std::ifstream input(atlasPath, std::ios::binary);
			const std::string readback((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
			TextureAtlas parsed;
			if (readback != text || !parsed.DeserializeYaml(readback) || parsed.GetTexturePath() != job.Image ||
				parsed.GetSubTextureCount() != job.Sprites.size() || parsed.GetWidth() != job.Art.Width ||
				parsed.GetHeight() != job.Art.Height)
				return Fail(error, "The published atlas failed its independent readback.");
			for (const auto& sprite : job.Sprites)
			{
				const auto* actual = parsed.FindSubTexture(sprite.Name);
				if (!actual || actual->PixelRect != sprite.PixelRect)
					return Fail(error, "A published sprite failed its bounds check.");
			}
			return true;
		}

		void DropPreview(Job& job)
		{
			std::error_code ec;
			if (!job.Preview.empty())
			{
				const auto root = fs::canonical(Paths::ProjectDir(), ec);
				if (!ec && job.Preview.parent_path() == root / ".we" / "ai" / "ui-art" &&
					fs::canonical(job.Preview, ec) == job.Preview && !ec)
					fs::remove(job.Preview, ec);
			}
			job.Preview.clear();
			job.Art.Bytes.clear();
		}

		bool SaveRequested(const Args& args)
		{
			return Arg(args, "save") == "true" || Arg(args, "save") == "1";
		}

		bool Apply(Job& job, const Args& args, std::string& error)
		{
			if (job.Probe || (job.State != "ready" && job.State != "applied"))
				return Fail(error, "A completed image preview is required before applying.");
			if (!args.count("session") && !State().Selection.empty() && State().Selection != job.File)
				return Fail(error, "Switch back to the original document before applying this preview.");
			const auto draft = job.Original.Draft;
			if (!draft || !AllowWrite(args, job.File, error)) return false;
			if (job.State == "applied")
			{
				if (!SaveRequested(args) || !draft->Dirty()) return true;
				if (draft->Revision() != job.AppliedRevision)
					return Fail(error, "The merged draft has changed. Review it before saving.");
				if (!draft->Save(&error)) return false;
				job.Message.clear();
				return true;
			}
			if (fs::canonical(job.File) != job.File || fs::canonical(draft->File()) != job.File ||
				!draft->Refresh(&error) || !draft->Valid() || draft->HasConflicts())
				return Fail(error, "The source has changed or needs review. Resolve it in the designer first.");
			const auto& current = draft->Document();
			const auto& original = job.Original.Base;
			if (original.FormatVersion == UI::kUiDocumentFormatVersion && draft->Revision() != job.Original.Revision)
				return Fail(error, "The v1 layout changed. Request a fresh preview before applying by alias.");
			if (current.DocumentKey != original.DocumentKey || current.FormatVersion != original.FormatVersion ||
				(current.DocumentKey.empty() && current.Screen != original.Screen))
				return Fail(error, "The original document was replaced.");
			for (const auto& key : job.Keys)
			{
				const auto* before = FindNode(original, key);
				const auto* after = FindNode(current, key);
				if (!before || !after || before->Type != after->Type)
					return Fail(error, "A selected control was removed or changed type. Request a new preview.");
			}
			if (!Publish(job, args, error)) return false;
			if (!draft->Propose(original, job.Candidate, &error))
			{
				if (draft->HasConflicts()) job.State = "conflict";
				job.Message = error;
				return false;
			}
			job.State = "applied";
			job.AppliedRevision = draft->Revision();
			job.Message.clear();
			job.Art.Bytes.clear();
			if (SaveRequested(args) && !draft->Save(&error))
			{
				job.Message = "Merged into the draft, but saving failed. " + error;
				return Fail(error, job.Message);
			}
			return true;
		}


		bool Proposal(const Args& args, const Session& draft, std::string& result, std::string& error)
		{
			if (!AllowWrite(args, draft->File(), error)) return false;
			const auto revision = Arg(args, "revision");
			const auto content = Arg(args, "content");
			const auto& snapshots = State().Snapshots;
			const auto base = std::find_if(snapshots.rbegin(), snapshots.rend(), [&](const Snapshot& saved) {
				return saved.Draft == draft && revision == std::to_string(saved.Revision) &&
					Arg(args, "documentKey") == saved.Base.DocumentKey;
			});
			if (!args.count("path") || !args.count("documentKey") || base == snapshots.rend())
				return Fail(error, "The proposal needs a matching ui.authoring.snapshot revision.");
			if (base->Base.FormatVersion == UI::kUiDocumentFormatVersion && draft->Revision() != base->Revision)
				return Fail(error, "The v1 layout changed. Refresh the snapshot before proposing by alias.");
			if (content.empty() || content.size() > 1024 * 1024)
				return Fail(error, "Submit the layout from the snapshot, up to 1 MiB.");
			Doc candidate;
			if (!UI::UiDocumentIO::Parse(content, candidate, &error))
				return false;
			if (candidate.FormatVersion != base->Base.FormatVersion || candidate.DocumentKey != base->Base.DocumentKey ||
				(candidate.DocumentKey.empty() && candidate.Screen != base->Base.Screen))
				return Fail(error, "Layout identity changed. Refresh the snapshot.");
			// The snapshot transmits only declarative layout, never arbitrary Luau.
			// Disallow introducing out-of-project resource references through props.
			bool valid = true;
			candidate.ForEachNode([&](const Node& node, const std::string&) {
				if (!UI::UiNodeRegistry::Find(node.Type))
				{
					valid = false;
					error = "The layout contains an unregistered control type.";
					return;
				}
				for (const auto& prop : node.Props)
				{
					if (!valid || prop.Value.empty() || (prop.Name != "skin" && prop.Name != "texture" &&
						prop.Name != "atlas" && prop.Name != "fontPath")) continue;
					const auto* old = FindNode(base->Base, Key(node));
					const auto* existing = old ? old->FindProp(prop.Name) : nullptr;
					if (existing && existing->Value == prop.Value) continue;
					fs::path checked;
					if (prop.Value.rfind("engine/ui/", 0) == 0)
						valid = ResolveInput(fs::canonical(Paths::EngineContentRoot() / "ui"),
							prop.Value.substr(10), checked, error);
					else
						valid = ResolveInput(AssetRoot(), prop.Value, checked, error);
				}
			});
			if (!valid || !draft->Propose(base->Base, candidate, &error)) return false;
			if (SaveRequested(args) && !draft->Save(&error)) return false;
			result = Describe(draft, {}).Dump();
			return true;
		}

		bool Request(const Args& args, bool probe, std::string& result, std::string& error)
		{
			const auto root = AssetRoot();
			const auto scope = probe ? "check" : Arg(args, "scope", "selection");
			const auto provider = probe ? "service" : Arg(args, "provider", "service");
			const auto prompt = Arg(args, "prompt");
			const auto requestId = Arg(args, "requestId");
			if (requestId.size() > 128 || prompt.size() > 4096 || (!probe && scope != "page" && scope != "selection") ||
				(provider != "service" && provider != "external"))
				return Fail(error, "Invalid provider, scope, request ID or prompt length.");
			if (!probe && provider == "service" && prompt.empty())
				return Fail(error, "Enter the art prompt to send.");
			if (provider == "service" && !UiArtProvider::Configured())
				return Fail(error, "Configure WLD_UI_ART_URL or choose provider=external and submit a local image.");
			Json signature = Object();
			for (const auto& entry : args)
				if (entry.first != "session" && entry.first != "seq" && entry.first != "cmd")
					signature.Object.emplace_back(entry.first, Json::MakeString(entry.second));
			const auto signatureText = signature.Dump();
			auto& store = State();
			size_t live = 0;
			for (auto& entry : store.Jobs)
			{
				const auto& job = entry.second;
				if (job.Task.valid() || job.State == "queued" || job.State == "ready" || job.State == "conflict") ++live;
				if (!requestId.empty() && job.Root == root && job.RequestId == requestId)
				{
					if (job.Signature != signatureText || job.Probe != probe)
						return Fail(error, "This requestId already identifies different art parameters.");
					store.Current = job.Id;
					result = Describe(job, false).Dump();
					return true;
				}
			}
			if (live >= 8)
				return Fail(error, "Finish or cancel an existing art job before requesting another.");
			while (store.Jobs.size() >= 64)
			{
				auto expired = std::find_if(store.JobOrder.begin(), store.JobOrder.end(), [&](const auto& id) {
					const auto& job = store.Jobs.at(id);
					return !job.Task.valid() && (job.State == "failed" || job.State == "applied" ||
						job.State == "cancelled" || job.State == "checked");
				});
				if (expired == store.JobOrder.end()) return Fail(error, "The project art history is full.");
				DropPreview(store.Jobs.at(*expired));
				store.Jobs.erase(*expired);
				store.JobOrder.erase(expired);
			}
			Job job;
			job.Id = UI::NewUiKey();
			job.RequestId = requestId.empty() ? job.Id : requestId;
			job.Signature = signatureText;
			job.Scope = scope;
			job.Root = root;
			job.Probe = probe;
			job.External = provider == "external";
			if (!probe)
			{
				Session draft;
				if (!Select(args, draft, job.Keys, error) || !AllowWrite(args, draft->File(), error)) return false;
				if (draft->HasConflicts())
					return Fail(error, "Resolve the pending UI proposal before generating art.");
				const auto& doc = draft->Document();
				if ((args.count("revision") && Arg(args, "revision") != std::to_string(draft->Revision())) ||
					(args.count("documentKey") && Arg(args, "documentKey") != doc.DocumentKey))
					return Fail(error, "The authoring snapshot is stale. Review it before generating.");
				if (scope == "page")
					job.Keys.clear();
				else
				{
					if (job.Keys.empty()) return Fail(error, "Select an Image, Panel or Button.");
					for (const auto& key : job.Keys)
					{
						const auto* node = FindNode(doc, key);
						if (!node || !SupportsArt(*node) || (node->NodeKey.empty() && node->IdWasGenerated))
							return Fail(error, "Selection requires Image, Panel or Button controls with stable keys.");
						for (const auto& binding : node->Bind)
							if (binding.Target == "texture" || binding.Target == "skin" ||
								binding.Target == "atlas" || binding.Target == "sprite")
								return Fail(error, "Review the selected control's bound image property before replacing it.");
					}
				}
				job.File = fs::canonical(draft->File());
				job.Original = { draft, draft->Revision(), doc };
				job.Title = Arg(args, "title");
				job.Label = Arg(args, "label");
				job.Action = Arg(args, "action");
				if (job.Title.size() > 256 || job.Label.size() > 128 || job.Action.size() > 127)
					return Fail(error, "Menu title, button label or action is too long.");
			}
			const int maximumMs = probe ? 20000 : job.External ? 1800000 : 120000;
			int timeoutMs = maximumMs;
			if (args.count("timeoutMs"))
			{
				const auto ms = Arg(args, "timeoutMs");
				const auto parsed = std::from_chars(ms.data(), ms.data() + ms.size(), timeoutMs);
				if (parsed.ec != std::errc() || parsed.ptr != ms.data() + ms.size() ||
					timeoutMs < 100 || timeoutMs > maximumMs)
					return Fail(error, "Timeout must be 100 to " + std::to_string(maximumMs) + " milliseconds.");
			}
			job.Deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
			job.State = job.External ? "queued" : "running";
			if (!job.External)
			{
				job.Task = std::async(std::launch::async, [prompt, scope, stop = job.Stop, probe] {
					return UiArtProvider::Fetch(prompt, scope, *stop, probe);
				});
			}
			const auto id = job.Id;
			auto stored = store.Jobs.emplace(id, std::move(job));
			store.JobOrder.push_back(id);
			store.Current = id;
			result = Describe(stored.first->second, false).Dump();
			return true;
		}
	}

	void UiArtJobs::SetSelection(const fs::path& path, const std::vector<std::string>& nodeKeys)
	{
		std::error_code ec;
		auto& store = State();
		const auto resolved = path.empty() ? fs::path() : fs::canonical(path, ec);
		store.Selection = ec ? fs::path() : resolved;
		store.Keys = nodeKeys;
	}

	std::string UiArtJobs::CurrentJobId()
	{
		const auto& id = State().Current;
		return Lookup(id) ? id : std::string();
	}

	std::vector<std::string> UiArtJobs::ProjectJobs()
	{
		std::vector<std::string> jobs;
		const auto& store = State();
		std::error_code ec;
		const auto root = fs::canonical(Paths::AssetRoot(), ec);
		if (ec) return jobs;
		for (auto it = store.JobOrder.rbegin(); it != store.JobOrder.rend(); ++it)
		{
			const auto& job = store.Jobs.at(*it);
			if (!job.Probe && job.Root == root) jobs.push_back(*it);
		}
		return jobs;
	}

	std::string UiArtJobs::TargetLabel(const std::string& jobId)
	{
		const auto* job = Lookup(jobId);
		if (!job || job->Probe) return {};
		std::string label = job->File.filename().u8string() + " / ";
		if (job->Keys.empty()) return label + "Page";
		const auto* first = FindNode(job->Original.Base, job->Keys.front());
		label += first && !first->Id.empty() ? first->Id : job->Keys.front();
		if (job->Keys.size() > 1) label += " +" + std::to_string(job->Keys.size() - 1);
		return label;
	}

	fs::path UiArtJobs::PreviewPath(const std::string& jobId)
	{
		const auto* job = Lookup(jobId);
		return job ? job->Preview : fs::path();
	}

	std::string UiArtJobs::Status(const std::string& jobId)
	{
		const auto* job = Lookup(jobId);
		return job ? job->State : std::string();
	}

	std::string UiArtJobs::Diagnostic(const std::string& jobId)
	{
		const auto* job = Lookup(jobId);
		return job ? job->Message : std::string();
	}

	bool UiArtJobs::ServiceConfigured() { return UiArtProvider::Configured(); }

	void UiArtJobs::Poll()
	{
		for (auto& entry : State().Jobs)
		{
			auto& job = entry.second;
			try
			{
				if (job.State == "conflict" && job.Original.Draft && !job.Original.Draft->HasConflicts())
				{
					bool referenced = false;
					job.Original.Draft->Document().ForEachNode([&](const Node& node, const std::string&) {
						for (const auto& prop : node.Props)
							if (prop.Value == job.Image || (!job.Atlas.empty() && prop.Value == job.Atlas))
								referenced = true;
					});
					job.State = referenced ? "applied" : "cancelled";
					job.AppliedRevision = job.Original.Draft->Revision();
					job.Message.clear();
					if (!referenced) DropPreview(job);
				}
				const bool pending = job.State == "running" || job.State == "queued";
				if (pending && (Clock::now() >= job.Deadline || !Lookup(job.Id)))
				{
					job.Stop->store(true);
					job.State = "failed";
					job.Message = "The request timed out or its project closed.";
				}
				if (!job.Task.valid() || job.Task.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
					continue;
				auto image = job.Task.get();
				if (job.State != "running" || job.Stop->load()) continue;
				if (!image.Error.empty())
				{
					job.Message = std::move(image.Error);
					job.State = "failed";
				}
				else if (job.Probe)
				{
					job.State = "checked";
					job.Message = "Art service reached.";
				}
				else
				{
					job.Art = std::move(image);
					if (!Prepare(job, {}, job.Message))
						job.State = "failed";
				}
			}
			catch (const std::exception&)
			{
				if (job.State != "cancelled")
				{
					job.State = "failed";
					job.Message = "Art operation failed. Check image validity and project storage.";
				}
			}
		}
	}

	bool UiArtJobs::Execute(const std::string& cmd, const Args& args, std::string& result, std::string& error)
	{
		result.clear();
		error.clear();
		try
		{
			Poll();
			if (args.count("version") && Arg(args, "version") != "1")
				return Fail(error, "Unsupported UI authoring protocol version.");
			if (cmd == "ui.authoring.snapshot" || cmd == "ui.authoring.propose" ||
				cmd == "ui.authoring.undo" || cmd == "ui.authoring.redo")
			{
				Session draft;
				std::vector<std::string> keys;
				if (!Select(args, draft, keys, error)) return false;
				if (cmd == "ui.authoring.propose") return Proposal(args, draft, result, error);
				if (cmd == "ui.authoring.undo" || cmd == "ui.authoring.redo")
				{
					if (!AllowWrite(args, draft->File(), error)) return false;
					if (!args.count("path") || !args.count("documentKey") || draft->HasConflicts() ||
						Arg(args, "revision") != std::to_string(draft->Revision()) ||
						Arg(args, "documentKey") != draft->Document().DocumentKey)
						return Fail(error, "Review the current snapshot and resolve pending changes before navigating history.");
					if (cmd == "ui.authoring.undo" ? !draft->Undo(&error) : !draft->Redo(&error)) return false;
					if (SaveRequested(args) && !draft->Save(&error)) return false;
					keys.clear();
				}
				auto& history = State().Snapshots;
				if (history.size() >= 16) history.erase(history.begin());
				history.push_back({ draft, draft->Revision(), draft->Document() });
				result = Describe(draft, keys).Dump();
				return true;
			}
			if (cmd == "ui.art.status" && !args.count("jobId"))
			{
				Json info = Object();
				info.Object.emplace_back("version", Json::MakeNumber(1));
				info.Object.emplace_back("configured", Json::MakeBool(ServiceConfigured()));
				info.Object.emplace_back("external", Json::MakeBool(true));
				info.Object.emplace_back("jobId", Json::MakeString(CurrentJobId()));
				result = info.Dump();
				return true;
			}
			if (cmd == "ui.art.request" || cmd == "ui.art.check")
				return Request(args, cmd == "ui.art.check", result, error);

			auto* job = Lookup(Arg(args, "jobId"));
			if (!job) return Fail(error, "Unknown job in the active project.");
			if (cmd == "ui.art.submit")
			{
				if (!job->External || (job->State != "queued" && job->State != "ready" && job->State != "applied"))
					return Fail(error, "This job is not accepting external results.");
				if (!AllowWrite(args, job->File, error)) return false;
				const auto image = Arg(args, "image");
				const auto sprites = Arg(args, "sprites");
				const auto submission = image + "\n" + sprites;
				if (job->Submission.empty())
				{
					fs::path source;
					if (!ResolveInput(job->Root, image, source, error) || !ReadImage(source, job->Art, error) ||
						!Prepare(*job, sprites, error))
					{
						job->Message = error;
						job->Image.clear();
						job->Atlas.clear();
						job->Art = {};
						return false;
					}
					job->Submission = submission;
				}
				else if (job->Submission != submission)
					return Fail(error, "This job already accepted a different candidate.");
			}
			else if (cmd == "ui.art.apply")
			{
				if (!Apply(*job, args, error)) return false;
			}
			else if (cmd == "ui.art.cancel")
			{
				if (!job->Probe && !AllowWrite(args, job->File, error)) return false;
				if (job->State == "conflict" || job->State == "applied")
					return Fail(error, "The draft owns this proposal. Resolve or undo it in the designer.");
				job->Stop->store(true);
				job->State = "cancelled";
				job->Message.clear();
				DropPreview(*job);
			}
			else if (cmd != "ui.art.preview" && cmd != "ui.art.status")
				return Fail(error, "Unknown UI authoring operation.");
			result = Describe(*job, cmd == "ui.art.preview").Dump();
			return true;
		}
		catch (const std::exception&)
		{
			return Fail(error, "UI operation failed. Verify the project, layout, and asset paths.");
		}
	}
}
