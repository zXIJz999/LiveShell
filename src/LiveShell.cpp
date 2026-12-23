#include "stdafx.h"
#include "LiveShell.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <algorithm>

namespace LiveShell
{
	enum class State { Waiting, Running, Failed };
	enum class Result { Retry, Fail, Ok };

	static State state = State::Waiting;
	static int frame = 0;
	static int attempts = 0;
	static int startFrame = 0;
	static bool loopSet = false;
	static int sizeTries = 0;
	static std::string currentClip;
	static bool hidden = false;

	static MonoDomain* domain = nullptr;
	static MonoClass* widgetClass = nullptr;
	static MonoClass* viewClass = nullptr;
	static MonoObject* view = nullptr;
	static MonoObject* player = nullptr;
	static MonoClass* playerClass = nullptr;
	static MonoClass* playOptionClass = nullptr;
	static MonoObject* view2 = nullptr;
	static MonoObject* player2 = nullptr;
	static MonoObject* rootWidget = nullptr;
	static MonoObject* anchorWidget = nullptr;
	static bool placedBelow = false;
	static MonoClass* imageBoxClass = nullptr;
	static MonoObject* imageBox = nullptr;
	static bool activeImage = false;
	static bool imageChecked = false;
	static int imageFrame = 0;
	static int loopPhase = 0;
	static int phaseFrame = 0;

	static void ApplyAudio();
	static bool ActivateClip(const std::string& clip);

	static void Log(const char* fmt, ...)
	{
		char text[256];
		va_list args;
		va_start(args, fmt);
		vsnprintf(text, sizeof(text), fmt, args);
		va_end(args);

		static const char* paths[] = { "/user/data/Fusion/LiveShell/liveshell_native.log", "/system_tmp/liveshell_native.log" };
		for (const char* path : paths)
		{
			FILE* f = fopen(path, "a");
			if (!f)
				continue;
			fseek(f, 0, SEEK_END);
			if (ftell(f) > 32768)
			{
				fclose(f);
				f = fopen(path, "w");
				if (!f)
					continue;
			}
			fputs(text, f);
			fputc('\n', f);
			fclose(f);
		}
		klog("[LiveShell] %s\n", text);
	}

	static bool Invoke(MonoMethod* method, void* instance, void** args, const char* what, MonoObject** result = nullptr)
	{
		if (!method)
		{
			Log("%s: method missing", what);
			return false;
		}

		MonoObject* exc = nullptr;
		MonoObject* res = mono_runtime_invoke(method, instance, args, &exc);
		if (exc)
		{
			MonoString* text = mono_object_to_string(exc, nullptr);
			char* utf8 = text ? mono_string_to_utf8(text) : nullptr;
			Log("%s threw: %s", what, utf8 ? utf8 : "?");
			return false;
		}

		if (result)
			*result = res;
		return true;
	}

	static MonoMethod* FindCtor(MonoClass* klass, int count, const char* typeContains)
	{
		void* iter = nullptr;
		while (MonoMethod* method = mono_class_get_methods(klass, &iter))
		{
			if (strcmp(mono_method_get_name(method), ".ctor") != 0)
				continue;

			int n = 0;
			bool match = typeContains == nullptr;
			gpointer paramIter = nullptr;
			MonoMethodSignature* sig = mono_method_signature(method);
			while (MonoType* type = mono_signature_get_params(sig, &paramIter))
			{
				n++;
				if (typeContains)
				{
					char* name = mono_type_get_name(type);
					if (name && strstr(name, typeContains))
						match = true;
					if (name)
						mono_free(name);
				}
			}

			if (n == count && match)
				return method;
		}
		return nullptr;
	}

	static MonoClass* FindNested(MonoClass* parent, const char* name)
	{
		gpointer iter = nullptr;
		while (MonoClass* nested = mono_class_get_nested_types(parent, &iter))
		{
			if (strcmp(mono_class_get_name(nested), name) == 0)
				return nested;
		}
		return nullptr;
	}

	static MonoObject* Construct(MonoClass* klass, MonoMethod* ctor, void** args, const char* what)
	{
		if (!klass || !ctor)
		{
			Log("%s: class or ctor missing", what);
			return nullptr;
		}

		MonoObject* object = mono_object_new(domain, klass);
		if (!object)
			return nullptr;
		mono_gchandle_new(object, 1);

		if (!Invoke(ctor, object, args, what))
			return nullptr;
		return object;
	}

	static bool SetProperty(MonoClass* klass, MonoObject* object, const char* name, void* value)
	{
		MonoProperty* prop = mono_class_get_property_from_name(klass, name);
		MonoMethod* setter = prop ? mono_property_get_set_method(prop) : nullptr;
		void* args[1] = { value };
		return Invoke(setter, object, args, name);
	}

	static MonoObject* GetProperty(MonoClass* klass, MonoObject* object, const char* name)
	{
		MonoProperty* prop = mono_class_get_property_from_name(klass, name);
		MonoMethod* getter = prop ? mono_property_get_get_method(prop) : nullptr;
		MonoObject* result = nullptr;
		Invoke(getter, object, nullptr, name, &result);
		return result;
	}

	static bool HasExtension(const std::string& name, const char* ext)
	{
		size_t len = strlen(ext);
		if (name.size() <= len)
			return false;

		const char* tail = name.c_str() + name.size() - len;
		for (size_t i = 0; i < len; i++)
		{
			char c = tail[i];
			if (c >= 'A' && c <= 'Z')
				c |= 32;
			if (c != ext[i])
				return false;
		}
		return true;
	}

	static bool IsImageClip(const std::string& name)
	{
		return HasExtension(name, ".gif") || HasExtension(name, ".webp") || HasExtension(name, ".apng");
	}

	static bool IsClipFile(const std::string& name)
	{
		return HasExtension(name, ".mp4") || IsImageClip(name);
	}

	static void LogSize(const char* what, MonoClass* klass, MonoObject* object)
	{
		MonoObject* x = GetProperty(klass, object, "X");
		MonoObject* y = GetProperty(klass, object, "Y");
		MonoObject* w = GetProperty(klass, object, "Width");
		MonoObject* h = GetProperty(klass, object, "Height");
		if (x && y && w && h)
			Log("%s x=%.0f y=%.0f w=%.0f h=%.0f", what, *(float*)mono_object_unbox(x), *(float*)mono_object_unbox(y), *(float*)mono_object_unbox(w), *(float*)mono_object_unbox(h));
		else
			Log("%s size unreadable", what);
	}

	static const char* IniFile = "/user/data/Fusion/LiveShell/background.ini";

	static std::vector<std::string> ListClips()
	{
		static const char* dirs[] =
		{
			"/user/data/Fusion/LiveShell/video",
			"/user/data/Fusion/LiveShell",
		};

		for (const char* dir : dirs)
		{
			std::vector<std::string> clips;
			for (const SceKernelDirent& entry : FileSystem::GetDentList(dir))
			{
				std::string name = entry.d_name;
				if (IsClipFile(name))
					clips.push_back(std::string(dir) + "/" + name);
			}

			if (!clips.empty())
			{
				std::sort(clips.begin(), clips.end());
				return clips;
			}
		}
		return {};
	}

	static std::string BaseName(const std::string& path)
	{
		size_t slash = path.find_last_of('/');
		return slash == std::string::npos ? path : path.substr(slash + 1);
	}

	struct Settings
	{
		bool enabled = true;
		std::string wallpaper;
		bool sound = false;
		int volume = 100;
		bool hideInGames = true;
		bool hideInSystemApps = false;
		std::string hideApps;
		std::string showApps;
		float opacity = 1.0f;
		int scale = 1;
		int loopMargin = 250;
		bool seamless = false;
	};

	static Settings settings;
	static std::string settingsRaw;

	static std::string Trim(std::string text)
	{
		while (!text.empty() && (text.back() == '\r' || text.back() == '\n' || text.back() == ' ' || text.back() == '\t'))
			text.pop_back();
		size_t start = 0;
		while (start < text.size() && (text[start] == ' ' || text[start] == '\t'))
			start++;
		return text.substr(start);
	}

	static std::string Lower(std::string text)
	{
		for (char& c : text)
			if (c >= 'A' && c <= 'Z')
				c |= 32;
		return text;
	}

	static bool Truthy(const std::string& value)
	{
		std::string v = Lower(value);
		return v == "1" || v == "true" || v == "yes" || v == "on";
	}

	static bool ReadIniFile(std::string& out)
	{
		FILE* f = fopen(IniFile, "rb");
		if (!f)
			return false;
		char buffer[4096];
		size_t got = fread(buffer, 1, sizeof(buffer) - 1, f);
		fclose(f);
		out.assign(buffer, got);
		return true;
	}

	static void WriteDefaultIni()
	{
		std::string text =
			"# LiveShell Configuration\r\n"
			"#\r\n"
			"# This file lives at /data/Fusion/LiveShell/background.ini on the PS4\r\n"
			"# Wallpapers are .mp4 or animated .gif/.webp/.apng files in the same folder\r\n"
			"# mp4 should be 1920x1080 to fill the screen, images are scaled by the console\r\n"
			"# Saved changes apply within a couple of seconds, no restart needed\r\n"
			"# Values: true/false, 1/0, yes/no\r\n"
			"\r\n"
			"[LiveShell]\r\n"
			"\r\n"
			"# Enabled\r\n"
			"# Shows the live wallpaper behind the home screen, false hides and pauses it\r\n"
			"# Default: true\r\n"
			"Enabled = true\r\n"
			"\r\n"
			"# Wallpaper\r\n"
			"# File name of the active wallpaper, for example wall1080.mp4 or loop.gif\r\n"
			"# Blank or a name that does not exist plays the first file alphabetically\r\n"
			"# Default: (blank)\r\n"
			"Wallpaper = \r\n"
			"\r\n"
			"# Scale\r\n"
			"# How the video fills the screen: stretch, fill (crops the edges), fit (keeps aspect), center\r\n"
			"# Default: stretch\r\n"
			"Scale = stretch\r\n"
			"\r\n"
			"# Opacity\r\n"
			"# Video opacity from 0.0 to 1.0\r\n"
			"# Default: 1.0\r\n"
			"Opacity = 1.0\r\n"
			"\r\n"
			"# Hide In Games\r\n"
			"# Hides and pauses the wallpaper while a game or app is in front\r\n"
			"# Default: true\r\n"
			"HideInGames = true\r\n"
			"\r\n"
			"# Hide In System Apps\r\n"
			"# Hides the wallpaper in every system menu (settings, trophies, friends, notifications, quick menu, profile)\r\n"
			"# false keeps it showing behind them\r\n"
			"# Default: false\r\n"
			"HideInSystemApps = false\r\n"
			"\r\n"
			"# Hide In Apps\r\n"
			"# Comma separated ids that always hide the wallpaper, for example CUSA00000,NPXS20001\r\n"
			"# The id of the app in front is written to the log whenever focus changes\r\n"
			"# Default: (blank)\r\n"
			"HideInApps = \r\n"
			"\r\n"
			"# Show In Apps\r\n"
			"# Comma separated ids that always show the wallpaper, this beats the hide settings above\r\n"
			"# Default: (blank)\r\n"
			"ShowInApps = \r\n"
			"\r\n"
			"# Sound\r\n"
			"# Plays the audio track of the wallpaper\r\n"
			"# Default: false\r\n"
			"Sound = false\r\n"
			"\r\n"
			"# Volume\r\n"
			"# Audio volume from 0 to 100, only used when Sound is on\r\n"
			"# Default: 100\r\n"
			"Volume = 100\r\n"
			"\r\n"
			"# Seamless Loop\r\n"
			"# Experimental: keeps a second player ready and swaps views just before the clip ends\r\n"
			"# It is choppy on short clips, a long looped mp4 works better (see tools convert.ps1)\r\n"
			"# Default: false\r\n"
			"SeamlessLoop = false\r\n"
			"\r\n"
			"# Loop Margin\r\n"
			"# Milliseconds before the end where the next loop starts, raise it if you still see a pause\r\n"
			"# 0 uses the player's own loop\r\n"
			"# Default: 250\r\n"
			"LoopMargin = 250\r\n";

		FILE* f = fopen(IniFile, "wb");
		if (!f)
			return;
		fputs(text.c_str(), f);
		fclose(f);
	}

	static Settings ParseIni(const std::string& raw)
	{
		Settings s;
		size_t pos = 0;
		while (pos <= raw.size())
		{
			size_t end = raw.find('\n', pos);
			if (end == std::string::npos)
				end = raw.size();
			std::string line = Trim(raw.substr(pos, end - pos));
			pos = end + 1;

			if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[')
				continue;
			size_t eq = line.find('=');
			if (eq == std::string::npos)
				continue;

			std::string key = Lower(Trim(line.substr(0, eq)));
			std::string value = Trim(line.substr(eq + 1));

			if (key == "enabled")
				s.enabled = Truthy(value);
			else if (key == "wallpaper")
				s.wallpaper = value;
			else if (key == "sound")
				s.sound = Truthy(value);
			else if (key == "hideingames")
				s.hideInGames = Truthy(value);
			else if (key == "hideinsystemapps")
				s.hideInSystemApps = Truthy(value);
			else if (key == "hideinapps")
				s.hideApps = Lower(value);
			else if (key == "showinapps")
				s.showApps = Lower(value);
			else if (key == "volume")
				s.volume = std::max(0, std::min(100, atoi(value.c_str())));
			else if (key == "opacity")
				s.opacity = std::max(0.0f, std::min(1.0f, (float)atof(value.c_str())));
			else if (key == "seamlessloop")
				s.seamless = Truthy(value);
			else if (key == "loopmargin")
				s.loopMargin = std::max(0, std::min(5000, atoi(value.c_str())));
			else if (key == "scale")
			{
				std::string v = Lower(value);
				s.scale = v == "fill" ? 3 : v == "fit" ? 2 : v == "center" ? 0 : 1;
			}
		}
		return s;
	}

	static bool RefreshSettings()
	{
		std::string raw;
		if (!ReadIniFile(raw))
		{
			WriteDefaultIni();
			if (!ReadIniFile(raw))
				return false;
		}

		if (raw == settingsRaw)
			return false;

		settingsRaw = raw;
		settings = ParseIni(raw);
		Log("settings: enabled=%d wallpaper=%s scale=%d opacity=%.2f games=%d system=%d sound=%d volume=%d seamless=%d margin=%d", settings.enabled, settings.wallpaper.c_str(), settings.scale, settings.opacity, settings.hideInGames, settings.hideInSystemApps, settings.sound, settings.volume, settings.seamless, settings.loopMargin);
		return true;
	}

	static std::string PickClip()
	{
		std::vector<std::string> clips = ListClips();
		if (clips.empty())
			return "";

		std::string wanted = Lower(settings.wallpaper);
		for (const std::string& clip : clips)
		{
			if (Lower(BaseName(clip)) == wanted)
				return clip;
		}
		return clips[0];
	}

	static MonoObject* MakePlayer(const std::string& clip)
	{
		MonoClass* createOption = FindNested(playerClass, "CreateOptionParam");
		if (!createOption)
		{
			Log("create option class missing");
			return nullptr;
		}

		MonoString* uri = mono_string_new(domain, clip.c_str());
		MonoString* contentType = mono_string_new(domain, "video/mp4");
		MonoString* userAgent = mono_string_new(domain, "");
		int coreType = 1, createMode = 1, frameSize = 1, renderBuffer = 0, coreResource = 3;
		int onActive = 4, onInactive = 2, handlerMode = 0;
		void* createArgs[11] = { uri, &coreType, &createMode, &frameSize, &renderBuffer, &coreResource, contentType, &onActive, &onInactive, &handlerMode, userAgent };

		MonoObject* create = Construct(createOption, FindCtor(createOption, 11, nullptr), createArgs, "CreateOptionParam");
		if (!create)
			return nullptr;

		void* playerArgs[1] = { create };
		return Construct(playerClass, FindCtor(playerClass, 1, "CreateOptionParam"), playerArgs, "VideoPlayer");
	}

	static MonoObject* GetBgScene(MonoObject** pluginOut)
	{
		MonoClass* themeManager = Mono::Get_Class(Mono::App_exe, "Sce.Vsh.ShellUI.Theme", "ThemeManager");
		MonoObject* instance = themeManager ? Mono::Get_Instance(themeManager, "Instance") : nullptr;
		if (!instance)
			return nullptr;

		MonoObject* plugin = nullptr;
		Invoke(mono_class_get_method_from_name(themeManager, "GetBGLayerPlugin", 0), instance, nullptr, "GetBGLayerPlugin", &plugin);
		if (!plugin)
			return nullptr;

		MonoClass* pluginClass = mono_object_get_class(plugin);
		MonoClassField* field = mono_class_get_field_from_name(pluginClass, "m_bgScene");
		MonoObject* scene = nullptr;
		if (field)
			mono_field_get_value(plugin, field, &scene);

		*pluginOut = plugin;
		return scene;
	}

	static bool Attach(MonoObject* widget)
	{
		bool placed = false;
		if (anchorWidget)
		{
			void* belowArgs[2] = { widget, anchorWidget };
			placed = Invoke(mono_class_get_method_from_name(widgetClass, "InsertChildBelow", 2), rootWidget, belowArgs, "InsertChildBelow");
		}
		if (!placed)
		{
			void* appendArgs[1] = { widget };
			if (!Invoke(mono_class_get_method_from_name(widgetClass, "AppendChild", 1), rootWidget, appendArgs, "AppendChild"))
				return false;
		}
		placedBelow = placed;
		return true;
	}

	static MonoObject* BuildView(MonoObject* videoPlayer, float opacity)
	{
		MonoObject* option = Construct(playOptionClass, FindCtor(playOptionClass, 0, nullptr), nullptr, "PlayOptionParam");
		if (!option)
			return nullptr;

		void* viewArgs[1] = { option };
		MonoObject* created = Construct(viewClass, FindCtor(viewClass, 1, "PlayOptionParam"), viewArgs, "VideoView");
		if (!created)
			return nullptr;

		float zero = 0.0f, width = 1920.0f, height = 1080.0f;
		SetProperty(widgetClass, created, "X", &zero);
		SetProperty(widgetClass, created, "Y", &zero);
		SetProperty(widgetClass, created, "Width", &width);
		SetProperty(widgetClass, created, "Height", &height);
		SetProperty(widgetClass, created, "Opacity", &opacity);
		SetProperty(viewClass, created, "ImageScaleType", &settings.scale);

		bool updatePlayer = true;
		void* setPlayerArgs[2] = { videoPlayer, &updatePlayer };
		if (!Invoke(mono_class_get_method_from_name(viewClass, "SetPlayer", 2), created, setPlayerArgs, "SetPlayer"))
			return nullptr;

		if (!Attach(created))
			return nullptr;

		SetProperty(widgetClass, created, "Width", &width);
		SetProperty(widgetClass, created, "Height", &height);
		return created;
	}

	static MonoObject* BuildImageBox(float opacity)
	{
		MonoObject* created = Construct(imageBoxClass, FindCtor(imageBoxClass, 0, nullptr), nullptr, "ImageBox");
		if (!created)
			return nullptr;

		float zero = 0.0f, width = 1920.0f, height = 1080.0f;
		SetProperty(widgetClass, created, "X", &zero);
		SetProperty(widgetClass, created, "Y", &zero);
		SetProperty(widgetClass, created, "Width", &width);
		SetProperty(widgetClass, created, "Height", &height);
		SetProperty(widgetClass, created, "Opacity", &opacity);
		SetProperty(imageBoxClass, created, "ImageScaleType", &settings.scale);

		bool loop = true;
		SetProperty(imageBoxClass, created, "Loop", &loop);

		if (!Attach(created))
			return nullptr;

		SetProperty(widgetClass, created, "Width", &width);
		SetProperty(widgetClass, created, "Height", &height);
		return created;
	}

	static void LoadImageClip(const std::string& clip)
	{
		MonoString* uri = mono_string_new(domain, clip.c_str());
		void* args[1] = { uri };
		Invoke(mono_class_get_method_from_name(imageBoxClass, "LoadAsync", 1), imageBox, args, "LoadAsync");
		imageChecked = false;
		imageFrame = frame;
	}

	static void PrepareStandby(const std::string& clip)
	{
		if (!settings.seamless || settings.loopMargin == 0)
			return;

		MonoObject* fresh = MakePlayer(clip);
		if (!fresh)
		{
			Log("standby player failed, using single player loop");
			return;
		}

		MonoObject* oldPlayer = player2;
		if (view2)
		{
			bool updatePlayer = true;
			void* setPlayerArgs[2] = { fresh, &updatePlayer };
			if (!Invoke(mono_class_get_method_from_name(viewClass, "SetPlayer", 2), view2, setPlayerArgs, "SetPlayer standby"))
				return;
			float zero = 0.0f;
			SetProperty(widgetClass, view2, "Opacity", &zero);
		}
		else
		{
			view2 = BuildView(fresh, 0.0f);
			if (!view2)
			{
				Log("standby view failed, using single player loop");
				return;
			}
		}
		player2 = fresh;

		bool load = true;
		void* initArgs[1] = { &load };
		Invoke(mono_class_get_method_from_name(playerClass, "Init", 1), player2, initArgs, "Init standby");

		bool loop = true;
		void* loopArgs[1] = { &loop };
		Invoke(mono_class_get_method_from_name(playerClass, "SetLoop", 1), player2, loopArgs, "SetLoop standby");

		if (oldPlayer)
			Invoke(mono_class_get_method_from_name(playerClass, "Stop", 0), oldPlayer, nullptr, "Stop old standby");

		loopPhase = 0;
		Log("standby ready");
	}

	static std::string FocusAppName()
	{
		static MonoClass* layerManager = nullptr;
		static MonoClassField* field = nullptr;
		if (!layerManager)
		{
			layerManager = Mono::Get_Class(Mono::App_exe, "Sce.Vsh.ShellUI.AppSystem", "LayerManager");
			field = layerManager ? mono_class_get_field_from_name(layerManager, "s_logFocusApplicationName") : nullptr;
		}
		if (!field)
			return "";

		MonoString* value = nullptr;
		mono_field_static_get_value(mono_class_vtable(domain, layerManager), field, &value);
		char* utf8 = value ? mono_string_to_utf8(value) : nullptr;
		std::string text = utf8 ? utf8 : "";
		if (utf8)
			mono_free(utf8);
		return text;
	}

	static Result Start()
	{
		RefreshSettings();

		std::string clip = PickClip();
		if (clip.empty())
		{
			Log("no mp4 found in /user/data/Fusion/LiveShell");
			return Result::Fail;
		}

		MonoObject* plugin = nullptr;
		MonoObject* scene = GetBgScene(&plugin);
		if (!scene)
			return Result::Retry;

		domain = mono_domain_get();
		MonoImage* pui = Mono::UI_dll;
		MonoImage* video = Mono::Get_Image("/%s/common/lib/Sce.Vsh.VideoPlayer.dll", sceKernelGetFsSandboxRandomWord());
		if (!pui || !video)
		{
			Log("images missing");
			return Result::Fail;
		}

		viewClass = Mono::Get_Class(pui, Mono::PUI_UI2, "VideoView");
		widgetClass = Mono::Get_Class(pui, Mono::PUI_UI2, "Widget");
		MonoClass* sceneClass = Mono::Get_Class(pui, Mono::PUI_UI2, "Scene");
		playerClass = Mono::Get_Class(video, "Sce.Vsh.Video", "VideoPlayer");
		if (!viewClass || !widgetClass || !sceneClass || !playerClass)
		{
			Log("classes missing");
			return Result::Fail;
		}

		playOptionClass = FindNested(viewClass, "PlayOptionParam");
		if (!playOptionClass)
		{
			Log("option classes missing");
			return Result::Fail;
		}

		rootWidget = GetProperty(sceneClass, scene, "RootWidget");
		if (!rootWidget)
		{
			Log("root widget missing");
			return Result::Fail;
		}
		mono_gchandle_new(rootWidget, 1);

		MonoClassField* dimmerField = mono_class_get_field_from_name(mono_object_get_class(scene), "m_dimmerForHomeScreen");
		if (dimmerField)
			mono_field_get_value(scene, dimmerField, &anchorWidget);

		imageBoxClass = Mono::Get_Class(pui, Mono::PUI_UI2, "ImageBox");
		if (!imageBoxClass)
		{
			Log("image box class missing");
			return Result::Fail;
		}

		LogSize("root", widgetClass, rootWidget);
		if (anchorWidget)
			LogSize("dimmer", widgetClass, anchorWidget);

		return ActivateClip(clip) ? Result::Ok : Result::Fail;
	}

	static void ApplyAudio()
	{
		bool muted = !settings.sound;
		int volume = settings.volume;
		void* muteArgs[1] = { &muted };
		void* volumeArgs[1] = { &volume };

		for (MonoObject* target : { player, player2 })
		{
			if (!target)
				continue;
			Invoke(mono_class_get_method_from_name(playerClass, "SetIsMuted", 1), target, muteArgs, "SetIsMuted");
			Invoke(mono_class_get_method_from_name(playerClass, "SetVolume", 1), target, volumeArgs, "SetVolume");
		}
	}

	static void SwitchClip(const std::string& clip)
	{
		MonoObject* fresh = MakePlayer(clip);
		if (!fresh)
			return;

		MonoObject* old = player;
		bool updatePlayer = true;
		void* setPlayerArgs[2] = { fresh, &updatePlayer };
		if (!Invoke(mono_class_get_method_from_name(viewClass, "SetPlayer", 2), view, setPlayerArgs, "SetPlayer"))
			return;
		player = fresh;

		bool load = true;
		void* initArgs[1] = { &load };
		Invoke(mono_class_get_method_from_name(playerClass, "Init", 1), player, initArgs, "Init");
		Invoke(mono_class_get_method_from_name(viewClass, "Play", 0), view, nullptr, "Play");
		ApplyAudio();

		if (old)
			Invoke(mono_class_get_method_from_name(playerClass, "Stop", 0), old, nullptr, "Stop old");

		loopSet = false;
		sizeTries = 0;
		startFrame = frame;
		currentClip = clip;
		if (!hidden)
			SetProperty(widgetClass, view, "Opacity", &settings.opacity);
		PrepareStandby(clip);
		ApplyAudio();
		Log("switched to %s", clip.c_str());
	}

	static void HideWidget(MonoClass* klass, MonoObject* widget)
	{
		float zero = 0.0f;
		SetProperty(widgetClass, widget, "Opacity", &zero);
		Invoke(mono_class_get_method_from_name(klass, "Pause", 0), widget, nullptr, "Pause");
	}

	static bool ActivateClip(const std::string& clip)
	{
		if (IsImageClip(clip))
		{
			if (!imageBox)
			{
				imageBox = BuildImageBox(settings.opacity);
				if (!imageBox)
					return false;
			}
			else if (!hidden)
			{
				SetProperty(widgetClass, imageBox, "Opacity", &settings.opacity);
			}

			if (view)
				HideWidget(viewClass, view);
			if (view2)
				HideWidget(viewClass, view2);

			LoadImageClip(clip);
			activeImage = true;
			currentClip = clip;
			Log("playing image %s (%s)", clip.c_str(), placedBelow ? "below dimmer" : "appended");
			return true;
		}

		if (imageBox)
			HideWidget(imageBoxClass, imageBox);
		activeImage = false;

		if (view)
		{
			SwitchClip(clip);
			return true;
		}

		player = MakePlayer(clip);
		if (!player)
			return false;

		view = BuildView(player, settings.opacity);
		if (!view)
			return false;
		LogSize("view", widgetClass, view);

		bool load = true;
		void* initArgs[1] = { &load };
		Invoke(mono_class_get_method_from_name(playerClass, "Init", 1), player, initArgs, "Init");

		if (!Invoke(mono_class_get_method_from_name(viewClass, "Play", 0), view, nullptr, "Play"))
			return false;

		startFrame = frame;
		currentClip = clip;
		PrepareStandby(clip);
		ApplyAudio();
		Log("playing %s (%s)", clip.c_str(), placedBelow ? "below dimmer" : "appended");
		return true;
	}

	static int CurrentLayer()
	{
		static MonoClass* layerManager = nullptr;
		static MonoClassField* field = nullptr;
		if (!layerManager)
		{
			layerManager = Mono::Get_Class(Mono::App_exe, "Sce.Vsh.ShellUI.AppSystem", "LayerManager");
			field = layerManager ? mono_class_get_field_from_name(layerManager, "s_curFocusLayer") : nullptr;
		}
		if (!field)
			return 0;

		int layer = 0;
		mono_field_static_get_value(mono_class_vtable(domain, layerManager), field, &layer);
		return layer;
	}

	static bool Listed(const std::string& list, const std::string& name)
	{
		if (list.empty() || name.empty())
			return false;

		size_t pos = 0;
		while (pos <= list.size())
		{
			size_t end = list.find(',', pos);
			if (end == std::string::npos)
				end = list.size();
			std::string item = Trim(list.substr(pos, end - pos));
			pos = end + 1;

			if (!item.empty() && name.find(item) != std::string::npos)
				return true;
		}
		return false;
	}

	static bool ShouldHide()
	{
		if (!settings.enabled)
			return true;

		static int lastLayer = -1;
		static std::string lastName;
		int layer = CurrentLayer();
		std::string current = FocusAppName();
		if (layer != lastLayer || current != lastName)
		{
			lastLayer = layer;
			lastName = current;
			Log("focus layer %d app %s", layer, current.c_str());
		}

		std::string name = Lower(current);
		bool hide = false;
		if (layer == 1)
			hide = settings.hideInGames;
		else if (layer == 3)
			hide = settings.hideInSystemApps;

		if (Listed(settings.hideApps, name))
			hide = true;
		if (Listed(settings.showApps, name))
			hide = false;
		return hide;
	}

	static void SetHidden(bool hide)
	{
		float opacity = hide ? 0.0f : settings.opacity;
		MonoObject* target = activeImage ? imageBox : view;
		MonoClass* targetClass = activeImage ? imageBoxClass : viewClass;
		if (target)
		{
			SetProperty(widgetClass, target, "Opacity", &opacity);
			Invoke(mono_class_get_method_from_name(targetClass, hide ? "Pause" : "Play", 0), target, nullptr, hide ? "Pause" : "Play");
		}
		hidden = hide;
	}

	static bool ReadTimes(MonoObject* target, uint64_t& pos, uint64_t& dur)
	{
		MonoObject* position = GetProperty(viewClass, target, "Position");
		MonoObject* duration = GetProperty(viewClass, target, "Duration");
		if (!position || !duration)
			return false;
		pos = *(uint64_t*)mono_object_unbox(position);
		dur = *(uint64_t*)mono_object_unbox(duration);
		return true;
	}

	static void SeamlessTick()
	{
		static int swaps = 0;
		if (hidden)
			return;

		uint64_t pos = 0, dur = 0;
		if (loopPhase == 0)
		{
			if (frame % 2 != 0 || !ReadTimes(view, pos, dur))
				return;

			if (dur > 1000 && pos + settings.loopMargin >= dur)
			{
				Invoke(mono_class_get_method_from_name(viewClass, "Play", 0), view2, nullptr, "Play standby");
				loopPhase = 1;
				phaseFrame = frame;
			}
		}
		else if (loopPhase == 1)
		{
			uint64_t standbyPos = 0, standbyDur = 0;
			bool started = ReadTimes(view2, standbyPos, standbyDur) && standbyPos > 0;
			if (started || frame - phaseFrame > 90)
			{
				SetProperty(widgetClass, view2, "Opacity", &settings.opacity);
				float zero = 0.0f;
				SetProperty(widgetClass, view, "Opacity", &zero);
				Invoke(mono_class_get_method_from_name(viewClass, "Pause", 0), view, nullptr, "Pause old");

				std::swap(view, view2);
				std::swap(player, player2);
				loopPhase = 2;
				phaseFrame = frame;
				if (swaps++ < 5)
					Log("seamless swap, standby was at %llu ms", (unsigned long long)standbyPos);
			}
		}
		else
		{
			if (frame - phaseFrame < 60)
				return;

			uint64_t zeroPos = 0;
			void* loadArgs[1] = { &zeroPos };
			Invoke(mono_class_get_method_from_name(playerClass, "Load", 1), player2, loadArgs, "Load standby");
			loopPhase = 0;
			if (swaps <= 5 && ReadTimes(view2, pos, dur))
				Log("standby reset to %llu of %llu", (unsigned long long)pos, (unsigned long long)dur);
		}
	}

	static void ImageTick()
	{
		static int tries = 0;
		if (imageChecked || hidden || (frame - imageFrame) % 60 != 0 || frame == imageFrame)
			return;

		MonoObject* animated = GetProperty(imageBoxClass, imageBox, "IsAnimatedImage");
		MonoObject* count = GetProperty(imageBoxClass, imageBox, "FrameCount");
		int frames = count ? *(int*)mono_object_unbox(count) : 0;
		bool isAnimated = animated && *(bool*)mono_object_unbox(animated);

		if (frames <= 0 && ++tries < 10)
			return;

		tries = 0;
		imageChecked = true;
		Log("image animated=%d frames=%d", isAnimated, frames);
		if (frames > 1)
		{
			bool loop = true;
			SetProperty(imageBoxClass, imageBox, "Loop", &loop);
			Invoke(mono_class_get_method_from_name(imageBoxClass, "Play", 0), imageBox, nullptr, "Play image");
		}
		else
		{
			Log("not animated or failed to decode, check the file");
		}
	}

	static void KeepLooping()
	{
		if (activeImage)
		{
			ImageTick();
			return;
		}

		if (!loopSet && frame - startFrame >= 45)
		{
			MonoObject* inner = GetProperty(viewClass, view, "VideoPlayer");
			bool loop = true;
			void* args[1] = { &loop };
			if (inner && Invoke(mono_class_get_method_from_name(playerClass, "SetLoop", 1), inner, args, "SetLoop"))
				Log("loop on");

			loopSet = true;
		}

		if (sizeTries < 20 && frame - startFrame >= 45 && frame % 30 == 0)
		{
			MonoObject* inner = GetProperty(viewClass, view, "VideoPlayer");
			MonoObject* w = nullptr;
			MonoObject* h = nullptr;
			if (inner && Invoke(mono_class_get_method_from_name(playerClass, "GetVideoWidth", 0), inner, nullptr, "GetVideoWidth", &w) &&
				Invoke(mono_class_get_method_from_name(playerClass, "GetVideoHeight", 0), inner, nullptr, "GetVideoHeight", &h) && w && h)
			{
				int vw = *(int*)mono_object_unbox(w), vh = *(int*)mono_object_unbox(h);
				sizeTries++;
				if (vw > 0 && vh > 0)
				{
					Log("video %dx%d%s", vw, vh, (vw != 1920 || vh != 1080) ? " (not 1920x1080, convert it to fill the screen)" : "");
					sizeTries = 20;
				}
			}
		}

		if (settings.seamless && settings.loopMargin > 0 && view2 && player2)
		{
			SeamlessTick();
			return;
		}

		static int lastRestart = -1000;
		static int restarts = 0;
		if (settings.loopMargin == 0 || frame % 3 != 0 || hidden || frame - lastRestart < 120)
			return;

		MonoObject* position = GetProperty(viewClass, view, "Position");
		MonoObject* duration = GetProperty(viewClass, view, "Duration");
		if (!position || !duration)
			return;

		uint64_t pos = *(uint64_t*)mono_object_unbox(position);
		uint64_t dur = *(uint64_t*)mono_object_unbox(duration);
		if (dur > 1000 && pos + settings.loopMargin >= dur)
		{
			uint64_t zero = 0;
			void* args[1] = { &zero };
			Invoke(mono_class_get_method_from_name(viewClass, "Play", 1), view, args, "Play(0)");
			lastRestart = frame;
			if (restarts++ < 5)
				Log("early restart at %llu of %llu", (unsigned long long)pos, (unsigned long long)dur);
		}
	}

	bool OnHome()
	{
		return state == State::Running && domain && CurrentLayer() == 2 && FocusAppName() == "TopMenuPlugin";
	}

	void Tick()
	{
		frame++;

		if (state == State::Waiting)
		{
			if (frame % 60 != 0)
				return;

			Result result = Start();
			if (result == Result::Ok)
				state = State::Running;
			else if (result == Result::Fail || ++attempts >= 30)
				state = State::Failed;
			return;
		}

		if (state != State::Running)
			return;

		if (frame % 90 == 0 && RefreshSettings())
		{
			if (view)
				SetProperty(viewClass, view, "ImageScaleType", &settings.scale);
			if (view2)
				SetProperty(viewClass, view2, "ImageScaleType", &settings.scale);
			if (imageBox)
				SetProperty(imageBoxClass, imageBox, "ImageScaleType", &settings.scale);
			if (!hidden)
			{
				MonoObject* shown = activeImage ? imageBox : view;
				if (shown)
					SetProperty(widgetClass, shown, "Opacity", &settings.opacity);
			}
			ApplyAudio();

			std::string wanted = PickClip();
			if (!wanted.empty() && wanted != currentClip)
				ActivateClip(wanted);
		}

		if (frame % 15 == 0)
		{
			bool hide = ShouldHide();
			if (hide != hidden)
				SetHidden(hide);
		}

		KeepLooping();
	}
}
