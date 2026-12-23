#include "stdafx.h"
#include "LiveShell.h"

DetourManager* Manager;

static Detour64* Detour_OnRender = nullptr;

static void OnRender_Hook(MonoObject* instance)
{
	static bool ready = false;
	if (ready)
		LiveShell::Tick();
	else
	{
		MonoClass* manager = Mono::Get_Class(Mono::App_exe, "Sce.Vsh.ShellUI.TopMenu", "ContentsAreaManager");
		MonoObject* area = manager ? Mono::Get_Instance(manager, "Instance") : nullptr;
		ready = area && Mono::Get_Field<MonoObject*>(manager, area, "m_scene");
	}

	Detour_OnRender->Invoke<void>(instance);
}

static void* init(void*)
{
	Logger::Init(true, Logger::LogLevelAll);
	Manager = new DetourManager();

	if (Mono::Init())
		Detour_OnRender = DetourMethod(Mono::UI_dll, Mono::PUI, "Application", "Update", 0, (void*)OnRender_Hook);
	else
		klog("[LiveShell] mono init failed\n");

	return nullptr;
}

extern "C"
{
	int __cdecl module_start(size_t argc, const void* args)
	{
		ScePthread thr;
		if (scePthreadCreate(&thr, nullptr, init, nullptr, "LiveShell") == 0)
			scePthreadDetach(thr);

		return 0;
	}

	int __cdecl module_stop(size_t argc, const void* args)
	{
		delete Manager;
		return 0;
	}
}
