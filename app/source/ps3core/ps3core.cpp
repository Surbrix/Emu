// ps3core.dll: RPCS3's emulation core (GPL-2.0, https://github.com/RPCS3/rpcs3, commit 10714e5) driven by our app with no
// rpcs3.exe and no Qt. This file replaces what rpcs3.exe's Qt apps (rpcs3/main_application.cpp,
// rpcs3/headless_application.cpp, rpcs3/rpcs3qt/gs_frame.cpp) give the core through g_emu_callbacks:
// * the game window: our_frame below hands RPCS3's Vulkan renderer an HWND we own (a child of our window);
// * "main thread" jobs: queued and run by ps3core_pump() from our frame loop (the thread that loaded the DLL);
// * sound: RPCS3's own Cubeb / XAudio2 backends; controllers: RPCS3's pad_thread (Qt keyboard pad removed,
//   see patch_pad_thread.py), keyboard/mouse: null handlers (our app owns the keyboard).
// Settings, firmware, saves: RPCS3's portable folder passed to ps3core_init (RPCS3_CONFIG_DIR).
#include "stdafx.h"
#include "ps3core.h"

#include "Emu/System.h"
#include "Emu/system_config.h"
#include "Emu/system_utils.hpp"
#include "Emu/emu_callbacks.h"
#include "Emu/IdManager.h"
#include "Emu/Cell/lv2/sys_net/lv2_socket.h"
#include "Emu/VFS.h"
#include "Emu/localized_string_id.h"
#include "Emu/vfs_config.h"
#include "Emu/system_progress.hpp"
#include "Loader/PUP.h"
#include "Loader/TAR.h"
#include "Loader/ISO.h"
#include "Loader/PSF.h"
#include "Crypto/unself.h"
#include "Crypto/unpkg.h"
#include "Crypto/key_vault.h"
#include "Crypto/utils.h"
#include "Emu/RSX/Overlays/overlay_utils.h"
#include "Emu/RSX/GSFrameBase.h"
#include "Emu/RSX/Core/RSXRendererFactory.h"
#include "Emu/Cell/Modules/cellOskDialog.h"
#include "Emu/Io/Null/NullKeyboardHandler.h"
#include "Emu/Io/Null/NullMouseHandler.h"
#include "Emu/Io/Null/null_camera_handler.h"
#include "Emu/Io/Null/null_music_handler.h"
#include "Emu/Io/KeyboardHandler.h"
#include "Emu/Io/MouseHandler.h"
#include "Emu/Audio/AudioBackend.h"
#include "Emu/Audio/Null/NullAudioBackend.h"
#include "Emu/Audio/Null/null_enumerator.h"
#include "Emu/Audio/Cubeb/CubebBackend.h"
#include "Emu/Audio/Cubeb/cubeb_enumerator.h"
#include "Emu/Audio/XAudio2/XAudio2Backend.h"
#include "Emu/Audio/XAudio2/xaudio2_enumerator.h"
#include "Input/pad_thread.h"
#include "Utilities/Thread.h"
#include "Utilities/File.h"
#include "Utilities/StrUtil.h"
#include "Emu/Io/pad_config.h"
#include "util/logs.hpp"
#include "util/sysinfo.hpp"
#include "util/video_source.h"
#include "util/video_provider.h"

#include <chrono>
#include <winsock2.h>
#include <windows.h>
#include <vulkan/vulkan.h>
#include <clocale>
#include <ctime>
#include <deque>
#include <filesystem>
#include <mutex>
#include <set>

LOG_CHANNEL(sys_log, "SYS");


namespace audio
{
	extern void configure_audio(bool force_reset = false);
	extern void configure_rsxaudio();
}
namespace rsx::overlays
{
	extern void reset_performance_overlay();
	extern void reset_debug_overlay();
}

// ---- things rpcs3.exe normally defines (rpcs3/rpcs3.cpp)
[[noreturn]] void report_fatal_error(std::string_view text, bool is_html, bool include_help_text)
{
	(void)is_html; (void)include_help_text;
	const std::string msg = fmt::format("PlayStation 3 core (RPCS3) fatal error:\n\n%s", text);
	sys_log.fatal("%s", text);
	logs::listener::sync_all();
	MessageBoxA(nullptr, msg.c_str(), "PlayStation 3", MB_ICONERROR);
	TerminateProcess(GetCurrentProcess(), 1);
	std::abort();
}

// ps3core_keys_pad.h: keyboard pad key states, set by ps3core_key
#include "ps3core_keys_pad.h"
std::array<atomic_t<u8>, 256> g_ps3core_keys{};
std::array<atomic_t<u32>, 8> g_ps3core_sticks{};
extern atomic_t<bool> g_game_window_focused;   // Emu/RSX/GSFrameBase.cpp: controllers are read only while set
extern atomic_t<bool> g_disable_frame_limit;   // rpcs3qt/gs_frame.cpp's Ctrl+F10 "boost mode"
namespace pad { extern atomic_t<bool> g_home_menu_requested; }   // Shift+F10: RPCS3's in-game menu

// rpcs3/rpcs3.cpp and rpcs3qt/pad_settings_dialog.cpp: controller config globals
std::string g_input_config_override;
cfg_input_configurations g_cfg_input_configs;

// rpcs3qt/curl_handle.cpp: UTF-8 file helpers WolfSSL (RPCS3's TLS library) calls, see 3rdparty/wolfssl/extra/win32/user_settings.h
extern "C" FILE* wolfSSL_fopen_utf8(const char* name, const char* mode)
{
	return _wfopen(utf8_to_wchar(name).c_str(), utf8_to_wchar(mode).c_str());
}

extern "C" int wolfSSL_stat_utf8(const char* path, struct _stat* buffer)
{
	return _wstat(utf8_to_wchar(path).c_str(), buffer);
}

// ---- RPCS3's "main thread" (Qt's GUI thread in rpcs3.exe) = the thread that loaded us; jobs run in ps3core_pump
namespace
{
	struct job { std::function<void()> func; atomic_t<u32>* wake_up; };
	std::mutex s_jobs_lock;
	std::deque<job> s_jobs;

	void run_jobs()
	{
		for (;;)
		{
			job j;
			{
				std::lock_guard lock(s_jobs_lock);
				if (s_jobs.empty()) return;
				j = std::move(s_jobs.front());
				s_jobs.pop_front();
			}
			j.func();
			if (j.wake_up)
			{
				*j.wake_up = true;
				j.wake_up->notify_one();
			}
		}
	}
}

// Used by Emu while it waits on the main thread (rpcs3.cpp defines it with Qt's event loop).
void qt_events_aware_op(int repeat_duration_ms, std::function<bool()> wrapped_op)
{
	while (!wrapped_op())
	{
		if (thread_ctrl::is_main()) run_jobs();
		std::this_thread::sleep_for(std::chrono::milliseconds(std::max(repeat_duration_ms, 1)));
	}
}

// ---- the game window: an HWND from our app (rpcs3qt/gs_frame.cpp does the same with a QWindow for Vulkan)
// Emulator app frame generation switch / counter (defined in RPCS3's RSXThread.cpp, our change)
extern atomic_t<int> g_emuapp_framegen;
extern atomic_t<u64> g_emuapp_fg_generated;

namespace
{
	HWND s_window = nullptr;
	atomic_t<bool> s_capture = false;
	std::mutex s_cap_lock;
	std::vector<u8> s_cap;
	u32 s_cap_pitch = 0, s_cap_w = 0, s_cap_h = 0;
	bool s_cap_bgra = true, s_cap_new = false;
	atomic_t<double> s_fps = 0.0;
	std::string s_title, s_serial;

	class our_frame final : public GSFrameBase
	{
	public:
		void close() override {}
		void reset() override {}
		video_renderer renderer() const override { return g_cfg.video.renderer; }
		bool shown() override { return s_window && IsWindowVisible(s_window); }
		void hide() override {}
		void show() override {}
		void toggle_fullscreen() override {}
		void delete_context(draw_context_t) override {}
		draw_context_t make_context() override { return nullptr; }
		void set_current(draw_context_t) override {}
		// Frames shown per second, like rpcs3qt/gs_frame.cpp's title (counted on every flip, updated twice a second).
		// Also writes "Emulator app: fps" into RPCS3's log once a second (fps, slowest frame, frames over 50 ms), so a
		// dip sits right next to whatever RPCS3 logged at that moment (SPU/shader compiles, sync waits). 2026-12-11.
		void flip(draw_context_t, bool) override
		{
			const auto now = std::chrono::steady_clock::now();
			if (m_frames++ == 0 && m_since == std::chrono::steady_clock::time_point{}) m_since = now;
			const double secs = std::chrono::duration<double>(now - m_since).count();
			if (secs >= 0.5)
			{
				s_fps = m_frames / secs;
				m_frames = 0;
				m_since = now;
			}
			if (m_last != std::chrono::steady_clock::time_point{})
			{
				const double gap_ms = std::chrono::duration<double, std::milli>(now - m_last).count();
				if (gap_ms > m_worst_ms) m_worst_ms = gap_ms;
				if (gap_ms > 50.0) m_slow++;
				if (gap_ms > 25.0) m_long++;
				if (gap_ms < 8.0) m_short++;
			}
			else
			{
				m_log_since = now;
			}
			m_last = now;
			m_log_frames++;
			const double log_secs = std::chrono::duration<double>(now - m_log_since).count();
			if (log_secs >= 1.0)
			{
				const u64 gen = g_emuapp_fg_generated.load();
				sys_log.warning("Emulator app: fps %.1f, slowest frame %.0f ms, frames over 50 ms: %u, generated %llu, gaps >25 ms: %u, <8 ms: %u", m_log_frames / log_secs, m_worst_ms, m_slow, gen - m_log_gen, m_long, m_short);
				m_long = 0; m_short = 0;
				m_log_gen = gen;
				m_log_frames = 0; m_worst_ms = 0.0; m_slow = 0;
				m_log_since = now;
			}
		}
		std::chrono::steady_clock::time_point m_since{}, m_last{}, m_log_since{};
		u32 m_frames = 0, m_log_frames = 0, m_slow = 0;
		double m_worst_ms = 0.0;
		u64 m_log_gen = 0;
		u32 m_long = 0, m_short = 0;
		int client_width() override { RECT r{}; return s_window && GetClientRect(s_window, &r) ? r.right - r.left : 1280; }
		int client_height() override { RECT r{}; return s_window && GetClientRect(s_window, &r) ? r.bottom - r.top : 720; }
		f64 client_display_rate() override
		{
			DEVMODEW mode{}; mode.dmSize = sizeof(mode);
			return EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1 ? mode.dmDisplayFrequency : 60.0;
		}
		bool has_alpha() override { return false; }
		display_handle_t handle() const override { return s_window; }
		// Co-op stream: while our app asks for frames, the Vulkan renderer copies each finished frame (the game's own
		// picture at its render size, no window, no black bars) and hands it here, like RPCS3's video recording.
		bool can_consume_frame() const override { return s_capture; }
		void present_frame(std::vector<u8>&& data, u32 pitch, u32 width, u32 height, bool is_bgra) const override
		{
			std::lock_guard lock(s_cap_lock);
			s_cap = std::move(data);
			s_cap_pitch = pitch; s_cap_w = width; s_cap_h = height; s_cap_bgra = is_bgra; s_cap_new = true;
		}
		void take_screenshot(std::vector<u8>&&, u32, u32, bool) override {}
		void update_title(double fps) override { s_fps = fps; }
	};

	std::string clean_path(std::string_view sv, bool must_exist)
	{
		if (sv.empty()) return {};
		std::error_code ec;
		const std::filesystem::path in(std::u8string(sv.begin(), sv.end()));
		if (must_exist && !std::filesystem::exists(in, ec)) return {};
		std::filesystem::path full = std::filesystem::absolute(in, ec);
		if (ec) full = in;
		const std::u8string u = full.lexically_normal().generic_u8string();
		std::string result(u.begin(), u.end());
		const bool is_root = (result.size() == 3 && result[1] == ':') || result == "/";
		if (!is_root && result.size() > 1 && result.back() == '/') result.pop_back();
		if (!must_exist && sv.starts_with("/") && !sv.starts_with("//") && result.size() >= 3 && result[1] == ':' && result[2] == '/')
			result.erase(0, 2);
		return result;
	}

	// Name of the first Vulkan GPU ("" if none), like rpcs3qt's render_creator. Discrete GPUs first.
	std::string first_vulkan_gpu()
	{
		VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
		app.pApplicationName = "ps3core";
		app.apiVersion = VK_API_VERSION_1_1;
		VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
		info.pApplicationInfo = &app;
		VkInstance instance = VK_NULL_HANDLE;
		if (vkCreateInstance(&info, nullptr, &instance) != VK_SUCCESS) return {};
		u32 count = 0;
		vkEnumeratePhysicalDevices(instance, &count, nullptr);
		std::vector<VkPhysicalDevice> devices(count);
		if (count) vkEnumeratePhysicalDevices(instance, &count, devices.data());
		std::string best;
		bool best_discrete = false;
		for (VkPhysicalDevice device : devices)
		{
			VkPhysicalDeviceProperties props{};
			vkGetPhysicalDeviceProperties(device, &props);
			const bool discrete = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
			if (best.empty() || (discrete && !best_discrete)) { best = props.deviceName; best_discrete = discrete; }
		}
		vkDestroyInstance(instance, nullptr);
		return best;
	}

	// rpcs3qt's qt_video_source plays a game's boot music (SND0.AT3) and background videos with Qt Multimedia.
	// Not available without Qt yet: silent, no picture (the XMB-style boot overlay shows without them).
	class null_video_source final : public video_source
	{
	public:
		void set_iso_path(const std::string&) override {}
		void set_video_path(const std::string&, bool) override {}
		void set_audio_path(const std::string&, bool) override {}
		void set_active(bool active) override { m_active = active; }
		bool get_active() const override { return m_active; }
		bool has_new() const override { return false; }
		void get_image(std::vector<u8>& data, int& w, int& h, int& ch, int& bpp) override { data.clear(); w = h = ch = bpp = 0; }
	private:
		bool m_active = false;
	};

	// RPCS3's English on-screen texts (generated from rpcs3qt/localized_emu.h by make_strings.py)
#include "ps3core_strings.inc"

	// Like Qt's QString::arg: the lowest %0..%9 marker becomes args
	std::string localized(localized_string_id id, const char* args)
	{
		std::string text = english_text(id);
		if (!args) return text;
		for (char n = '0'; n <= '9'; n++)
		{
			const std::string marker{'%', n};
			const usz at = text.find(marker);
			if (at != std::string::npos) { text.replace(at, 2, args); break; }
		}
		return text;
	}

	void create_callbacks()
	{
		emu_callbacks& cb = g_emu_callbacks;
		cb.call_from_main_thread = [](std::function<void()> func, atomic_t<u32>* wake_up)
		{
			// Like rpcs3qt's signal (Qt::AutoConnection): from the main thread itself it runs at once. Queuing it
			// would deadlock BlockingCallFromMainThread (Emu.Pause from our Settings panel hung the app, 2026-12-09).
			if (thread_ctrl::is_main())
			{
				func();
				if (wake_up)
				{
					*wake_up = true;
					wake_up->notify_one();
				}
				return;
			}
			std::lock_guard lock(s_jobs_lock);
			s_jobs.push_back({std::move(func), wake_up});
		};
		cb.try_to_quit = [](bool, std::function<void()> on_exit) -> bool { if (on_exit) on_exit(); return true; };
		// rpcs3qt main_application::OnEmuSettingsChange, minus Qt's display-sleep control
		cb.update_emu_settings = []()
		{
			Emu.CallFromMainThread([]()
			{
				rpcs3::utils::configure_logs(Emu.IsStopped());
				if (!Emu.IsStopped()) g_cfg.audio.provider.set(Emu.IsVsh() ? audio_provider::rsxaudio : audio_provider::cell_audio);
				audio::configure_audio();
				audio::configure_rsxaudio();
				rsx::overlays::reset_performance_overlay();
				rsx::overlays::reset_debug_overlay();
			});
		};
		cb.save_emu_settings = []() { Emulator::SaveSettings(g_cfg.to_string(), Emu.GetTitleID()); };
		cb.init_kb_handler = []() { ensure(g_fxo->init<KeyboardHandlerBase, NullKeyboardHandler>(Emu.DeserialManager())); };
		cb.init_mouse_handler = []() { ensure(g_fxo->init<MouseHandlerBase, NullMouseHandler>(Emu.DeserialManager())); };
		cb.init_pad_handler = [](std::string_view title_id)
		{
			ensure(g_fxo->init<named_thread<pad_thread>>(nullptr, nullptr, title_id));
			qt_events_aware_op(0, []() { return !!pad::g_started; });
		};
		cb.get_audio = []() -> std::shared_ptr<AudioBackend>
		{
			std::shared_ptr<AudioBackend> result;
			switch (g_cfg.audio.renderer.get())
			{
			case audio_renderer::xaudio: result = std::make_shared<XAudio2Backend>(); break;
			case audio_renderer::cubeb: result = std::make_shared<CubebBackend>(); break;
			default: result = std::make_shared<NullAudioBackend>(); break;
			}
			if (!result->Initialized())
			{
				sys_log.error("Audio renderer %s could not be initialized, using a Null renderer instead.", result->GetName());
				result = std::make_shared<NullAudioBackend>();
			}
			return result;
		};
		cb.get_audio_enumerator = [](u64 renderer) -> std::shared_ptr<audio_device_enumerator>
		{
			switch (static_cast<audio_renderer>(renderer))
			{
			case audio_renderer::xaudio: return std::make_shared<xaudio2_enumerator>();
			case audio_renderer::cubeb: return std::make_shared<cubeb_enumerator>();
			default: return std::make_shared<null_enumerator>();
			}
		};
		cb.init_gs_render = [](utils::serial* ar) { rsx::create_render_thread(ar); };
		cb.get_gs_frame = []() -> std::unique_ptr<GSFrameBase> { return std::make_unique<our_frame>(); };
		cb.close_gs_frame = []() {};
		cb.get_camera_handler = []() -> std::shared_ptr<camera_handler_base> { return std::make_shared<null_camera_handler>(); };
		cb.get_music_handler = []() -> std::shared_ptr<music_handler_base> { return std::make_shared<null_music_handler>(); };
		cb.get_osk_dialog = []() -> std::shared_ptr<OskDialogBase> { return {}; };
		cb.on_run = [](bool) {};
		cb.on_pause = []() {};
		cb.on_resume = []() {};
		cb.on_stop = []() {};
		cb.on_ready = []() {};
		cb.on_missing_fw = []() {};
		cb.on_emulation_stop_no_response = [](std::shared_ptr<atomic_t<bool>> closed, int)
		{
			if (!closed || !*closed) report_fatal_error("Stopping the PS3 game took too long (a thread is stuck).", false, false);
		};
		cb.on_save_state_progress = [](std::shared_ptr<atomic_t<bool>>, stx::shared_ptr<utils::serial>, stx::atomic_ptr<std::string>*, std::shared_ptr<void>) {};
		cb.enable_disc_eject = [](bool) {};
		cb.enable_disc_insert = [](bool) {};
		cb.handle_taskbar_progress = [](s32, s32) {};
		cb.get_localized_string = [](localized_string_id id, const char* args) -> std::string { return localized(id, args); };
		cb.get_localized_u32string = [](localized_string_id id, const char* args) -> std::u32string { return utf8_to_u32string(localized(id, args)); };
		cb.get_localized_setting = [](const cfg::_base*, u32) -> std::string { return {}; };
		cb.play_sound = [](const std::string&, std::optional<f32>) {};
		cb.add_breakpoint = [](u32) {};
		cb.display_sleep_control_supported = []() { return false; };
		cb.enable_display_sleep = [](bool) {};
		cb.check_microphone_permissions = []() {};
		cb.make_video_source = []() -> std::unique_ptr<video_source> { return std::make_unique<null_video_source>(); };
		cb.enable_gamemode = [](bool) {};
		cb.get_database_config = [](const std::string&) { return std::string(); };
		cb.on_install_pkgs = [](const std::vector<std::string>& pkgs, bool from_optical_drive)
		{
			for (const std::string& pkg : pkgs) if (!rpcs3::utils::install_pkg(pkg, from_optical_drive)) return false;
			return true;
		};
		// Qt versions use QFileInfo / QImageReader / QStandardPaths; plain std::filesystem / Windows here.
		// Same results as rpcs3qt's main_application.cpp: forward slashes, "." and ".." removed, no trailing slash
		// (except a root), "" from resolve_path when the path does not exist. resolve_path_may_not_exist is also
		// used on paths inside a disc image (ISO.cpp: "/./PS3_GAME"), so it must not need them to exist; and like
		// Qt's it drops the drive letter again from a "/..." path.
		cb.resolve_path = [](std::string_view sv) { return clean_path(sv, true); };
		cb.resolve_path_may_not_exist = [](std::string_view sv) { return clean_path(sv, false); };
		cb.get_font_dirs = []() { return std::vector<std::string>{ "C:/Windows/Fonts/" }; };
		cb.get_image_info = [](const std::string&, std::string&, s32&, s32&, s32&) { return false; };
		cb.get_scaled_image = [](const std::string&, s32, s32, s32&, s32&, u8*, bool) { return false; };
		cb.get_photo_path = [](std::string_view title)
		{
			const std::time_t now = std::time(nullptr);
			std::tm t{};
			localtime_s(&t, &now);
			return vfs::get(fmt::format("/dev_hdd0/photo/%04d/%02d/%02d/%s %02d-%02d-%02d.png", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday,
				vfs::escape(std::string(title), true), t.tm_hour, t.tm_min, t.tm_sec));
		};
	}

	// ---- installs (rpcs3qt main_window::HandlePupInstallation and rpcs3::utils::install_pkg, without Qt dialogs)
	std::unique_ptr<std::thread> s_install_thread;
	atomic_t<int> s_install_state = PS3CORE_INSTALL_IDLE;   // RUNNING while the worker works, OK when it is done
	atomic_t<int> s_install_percent = 0;
	std::mutex s_install_lock;
	std::string s_install_message;
	bool s_install_ok = false;

	void install_result(bool ok, std::string message)
	{
		if (ok) sys_log.success("%s", message);
		else sys_log.error("%s", message);
		std::lock_guard lock(s_install_lock);
		s_install_ok = ok;
		s_install_message = std::move(message);
	}

	void install_firmware(const std::string& path)
	{
		fs::file pup_f(path);
		if (!pup_f) return install_result(false, "The firmware file could not be opened.");
		pup_object pup(std::move(pup_f));
		switch (pup.operator pup_error())
		{
		case pup_error::ok: break;
		case pup_error::header_magic: return install_result(false, "This file is not a PS3 firmware file (PUP).");
		case pup_error::expected_size: return install_result(false, "The firmware file is incomplete. Download it again.");
		case pup_error::hash_mismatch: return install_result(false, "The firmware file is damaged (hash check failed). Download it again.");
		default: return install_result(false, "The firmware file is damaged or empty. " + pup.get_formatted_error());
		}
		fs::file update_files_f = pup.get_file(0x300);
		if (!update_files_f || !update_files_f.size()) return install_result(false, "The firmware file is damaged (no package list).");

		fs::device_stat dev_stat{};
		if (fs::statfs(g_cfg_vfs.get_dev_flash(), dev_stat) && dev_stat.avail_free < update_files_f.size())
			return install_result(false, "Not enough free disk space for the firmware.");

		tar_object update_files(update_files_f);
		std::vector<std::string> names = update_files.get_filenames();
		names.erase(std::remove_if(names.begin(), names.end(), [](const std::string& n) { return n.find("dev_flash_") == umax; }), names.end());
		if (names.empty()) return install_result(false, "The firmware file is damaged (no dev_flash packages).");

		std::string version;
		if (fs::file v = pup.get_file(0x100)) version = v.to_string();
		if (const usz eol = version.find('\n'); eol != umax) version.erase(eol);
		if (version.empty()) return install_result(false, "The firmware file is damaged (no version).");
		if (const std::string installed = utils::get_firmware_version(); !installed.empty())
			sys_log.warning("Reinstalling firmware: old=%s, new=%s", installed, version);

		vfs::mount("/dev_flash", g_cfg_vfs.get_dev_flash());   // destination of tar_object::extract()
		for (usz i = 0; i < names.size(); i++)
		{
			auto stream = update_files.get_file(names[i]);
			if (stream->m_file_handler) stream->m_file_handler->handle_file_op(*stream, 0, stream->get_size(umax), nullptr);
			fs::file update_file = fs::make_stream(std::move(stream->data));
			SCEDecrypter decrypter(update_file);
			decrypter.LoadHeaders();
			decrypter.LoadMetadata(SCEPKG_ERK, SCEPKG_RIV);
			decrypter.DecryptData();
			auto parts = decrypter.MakeFile();
			if (parts.size() < 3) return install_result(false, "The firmware could not be unpacked (" + names[i] + ").");
			tar_object dev_flash_tar(parts[2]);
			if (!dev_flash_tar.extract())
				return install_result(false, "The firmware files could not be written (" + names[i] + "). An anti-virus program may be blocking it.");
			s_install_percent = static_cast<int>((i + 1) * 100 / names.size());
		}
		install_result(true, "PS3 firmware " + version + " installed.");
	}

	void install_package(const std::string& path)
	{
		std::deque<package_reader> readers;
		readers.emplace_back(path);
		if (!readers.front().is_valid()) return install_result(false, "This file is not a valid PS3 package (.pkg), or it is damaged.");
		std::deque<std::string> bootables;
		package_install_result result;
		named_thread worker("PKG Installer", [&] { result = package_reader::extract_data(readers, bootables, false); });
		while (worker <= thread_state::aborting)
		{
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
			s_install_percent = readers.front().get_progress(100);
		}
		worker();
		if (result.error == package_install_result::error_type::app_version)
			return install_result(false, fmt::format("This update needs game version %s first (installed: %s).", result.version.expected,
				result.version.installed.empty() ? "none" : result.version.installed));
		if (result.error != package_install_result::error_type::no_error)
			return install_result(false, "The package could not be installed (see RPCS3.log).");
		install_result(true, bootables.empty() ? "Package installed." : "Game installed: " + bootables.front());
	}

	std::unique_ptr<logs::listener> s_log_file;
	bool s_ready;
}

extern "C" {

PS3CORE_API int ps3core_init(const char* config_dir)
{
	if (s_ready) return PS3CORE_API_VERSION;
	if (!thread_ctrl::is_main()) return 0;   // must be the thread that loaded the DLL
	// RPCS3's folder (config.yml, dev_hdd0, dev_flash, savestates). fs::get_config_dir() reads this once; our app also
	// sets it before LoadLibrary in case anything asks earlier.
	if (config_dir && *config_dir) SetEnvironmentVariableA("RPCS3_CONFIG_DIR", config_dir);

	WSADATA wsa{};
	WSAStartup(MAKEWORD(2, 2), &wsa);
	SetProcessWorkingSetSize(GetCurrentProcess(), 0x80000000, 0xC0000000);   // RPCS3 asks for 2-3 GiB like rpcs3.exe
	static_cast<void>(named_thread("", [](int) {}));                          // thread pool finalizer
	s_log_file = logs::make_file_listener(fs::get_log_dir() + "RPCS3.log", 1024ull * 1024 * 1024);
	sys_log.always()("RPCS3 core inside Emulator (ps3core.dll, api %d)", static_cast<int>(PS3CORE_API_VERSION));
	std::setlocale(LC_NUMERIC, "C");

	create_callbacks();
	// rpcs3qt main_application's constructor asks Qt's render_creator which renderers work; Vulkan (with the GPU
	// driver's vulkan-1.dll) and OpenGL are always built in here, and the Vulkan renderer itself reports a missing GPU.
	const std::string gpu = first_vulkan_gpu();
	if (!gpu.empty())
	{
		sys_log.notice("Setting the default renderer to Vulkan. Default GPU: '%s'", gpu);
		Emu.SetSupportedRenderers({video_renderer::null, video_renderer::opengl, video_renderer::vulkan});
		Emu.SetDefaultRenderer(video_renderer::vulkan);
		Emu.SetDefaultGraphicsAdapter(gpu);
	}
	else
	{
		sys_log.error("No Vulkan GPU found; using OpenGL");
		Emu.SetSupportedRenderers({video_renderer::null, video_renderer::opengl});
		Emu.SetDefaultRenderer(video_renderer::opengl);
	}
	Emu.SetHasGui(false);
	Emu.SetUsr("00000001");
	Emu.Init();
	const std::string firmware = utils::get_firmware_version();
	sys_log.always()("%s", firmware.empty() ? "Missing Firmware" : "Firmware version: " + firmware);
	rpcs3::utils::configure_logs(true);
	s_ready = true;
	return PS3CORE_API_VERSION;
}

PS3CORE_API int ps3core_boot(const char* path, void* window, char* error, int error_size)
{
	if (error && error_size > 0) error[0] = 0;
	if (!s_ready || !path) return 0;
	s_window = static_cast<HWND>(window);
	s_fps = 0.0;   // our_frame is made again for each boot, so its frame counter starts over too
	Emu.SetForceBoot(true);
	// The firmware's dev_flash folder (or dev_flash/vsh/module) = RPCS3's cache builder (its "Create firmware cache"):
	// compiles vsh.self, every XMB plugin and the system libraries, then stops; nothing runs. Our app does this once before the first System Menu
	// boot: RPCS3 itself only checks one tiny plugin (eseibrd.sprx) to decide the firmware is compiled, so a first
	// compile that was cut short left the rest to compile while the XMB loads them, freezing it for 10-40 s each.
	// Nothing else runs meanwhile, so it may use every CPU thread (our smooth play setting caps games to a quarter).
	// Forward slashes: RPCS3 names a game's PPU cache folder after the part of the path after the last '/', so a
	// Windows path (backslashes) put the whole path in the folder name and no cache could be saved (Black Ops 2 PSN
	// install, 2026-12-11: 144 "Failed to create module file", full recompile every start).
	std::string boot_path = path;
	std::replace(boot_path.begin(), boot_path.end(), '\\', '/');
	while (!boot_path.empty() && (boot_path.back() == '/' || boot_path.back() == '\\')) boot_path.pop_back();
	const bool cache_build = fs::is_dir(boot_path) && (boot_path.ends_with("dev_flash") || boot_path.ends_with("vsh/module"));
	const game_boot_result result = cache_build
		? Emu.BootGame(boot_path, "", true, cfg_mode::custom, "", std::string("Core:\n  Max LLVM Compile Threads: 0\n"))
		: Emu.BootGame(boot_path, "", false, cfg_mode::custom);
	if (result != game_boot_result::no_errors)
	{
		const std::string text = fmt::format("%s", result);
		sys_log.error("Boot '%s' failed: %s", path, text);
		if (error && error_size > 0) snprintf(error, static_cast<size_t>(error_size), "%s", text.c_str());
		return 0;
	}
	s_title = Emu.GetTitle();
	s_serial = Emu.GetTitleID();
	return 1;
}

PS3CORE_API void ps3core_pump(void) { if (s_ready) run_jobs(); }

PS3CORE_API int ps3core_state(void)
{
	if (!s_ready || Emu.IsStopped(true)) return PS3CORE_STOPPED;
	if (Emu.IsStopped()) return PS3CORE_BOOTING;   // still stopping: a new boot would fail with "Game is still running"
	if (Emu.IsPaused()) return PS3CORE_PAUSED;
	if (Emu.IsRunning()) return PS3CORE_RUNNING;
	return PS3CORE_BOOTING;
}

PS3CORE_API void ps3core_stop(void)
{
	if (!s_ready || Emu.IsStopped()) return;
	Emu.GracefulShutdown(false, true);
}

PS3CORE_API void ps3core_pause(int paused)
{
	if (!s_ready || !(Emu.IsRunning() || Emu.IsPaused())) return;   // not while loading
	if (paused) Emu.Pause();
	else Emu.Resume();
}

// Like the game window's Ctrl+S in rpcs3.exe (rpcs3qt/gs_frame.cpp): save, and with reload continue from that state
// at once, which boots again and so re-reads the game's config (our Settings panel's Apply).
//
// Returns 0 = not possible now, 1 = saving, 2 = restarted the game fresh instead (reload only, see below).
PS3CORE_API int ps3core_savestate(int reload)
{
	if (!s_ready || !(Emu.IsRunning() || Emu.IsPaused())) return 0;   // a loading game can't be saved
	// RPCS3 cannot load back a state with the game's network sockets in it: Black Ops 2 crashed in lv2_socket::load
	// (unknown socket type -> null, 2026-12-11). With sockets open, Apply restarts the game cleanly instead.
	if (const u32 sockets = idm::select<lv2_socket>([](u32, lv2_socket&) {}))
	{
		if (!reload) return 0;
		sys_log.warning("Emulator app: %u network socket(s) open, save states would not load; restarting the game to apply settings", sockets);
		Emu.Restart(false, false);   // this game, not back to the System Menu it may have been started from
		return 2;
	}
	if (reload)
	{
		Emu.after_kill_callback = []() { Emu.Restart(true, false); };
		Emu.SetContinuousMode(true);
	}
	Emu.Kill(false, true);
	return 1;
}

PS3CORE_API double ps3core_fps(void) { return s_fps; }
// Live: a game started from the System Menu replaces it in the same session (exitspawn)
PS3CORE_API const char* ps3core_title(void) { if (s_ready && !Emu.IsStopped()) s_title = Emu.GetTitle(); return s_title.c_str(); }
PS3CORE_API const char* ps3core_serial(void) { if (s_ready && !Emu.IsStopped()) s_serial = Emu.GetTitleID(); return s_serial.c_str(); }

// A file of a disc: inside the image, or inside the disc folder
static bool disc_file(iso_archive* image, const std::string& folder, const std::string& name, std::vector<u8>& out)
{
	fs::file f;
	if (image)
	{
		if (auto in = image->open(name)) f = fs::file(std::move(in));
	}
	else f.open(folder + "/" + name);
	if (!f) return false;
	out = f.to_vector<u8>();
	return true;
}

PS3CORE_API int ps3core_decrypt(const char* in, const char* out)
{
	if (!s_ready || !in || !out) return 0;
	const fs::file elf = decrypt_self(fs::file(in));
	if (!elf) { sys_log.error("Decrypt: could not decrypt '%s'", in); return 0; }
	return fs::write_file(out, fs::rewrite, elf.to_vector<u8>()) ? 1 : 0;
}

// The EBOOT.BIN of a System Menu entry for a disc: a SELF header with a PSN license block (NPD) of type free, which is
// all the menu reads before it starts a hard drive game (vsh.self 0x257bf4: 80029530 when there is no NPD block)
static std::vector<u8> menu_eboot_stub(const std::string& title_id)
{
	std::vector<u8> f(0x200);
	auto put32 = [&](usz at, u32 v) { const be_t<u32> b = v; std::memcpy(f.data() + at, &b, 4); };
	auto put16 = [&](usz at, u16 v) { const be_t<u16> b = v; std::memcpy(f.data() + at, &b, 2); };
	auto put64 = [&](usz at, u64 v) { const be_t<u64> b = v; std::memcpy(f.data() + at, &b, 8); };
	// SCE header
	put32(0x00, 0x53434500); put32(0x04, 2); put16(0x08, 0x000a); put16(0x0a, 1);
	put32(0x0c, 0x1a0); put64(0x10, 0x200); put64(0x18, 0);
	// Extended header: app info 0x70, ELF header 0x90, program headers 0xd0, supplemental headers 0x108 (0x90)
	put64(0x20, 3); put64(0x28, 0x70); put64(0x30, 0x90); put64(0x38, 0xd0); put64(0x58, 0x108); put64(0x60, 0x90);
	// App info: NPDRM application
	put64(0x70, 0x1010000001000003); put32(0x78, 0x01000002); put32(0x7c, 8); put64(0x80, 0x0001000000000000);
	// ELF header (PPC64, big endian, lv2) and one program header
	put32(0x90, 0x7f454c46); f[0x94] = 2; f[0x95] = 2; f[0x96] = 1; f[0x97] = 0x66;
	put16(0xa0, 2); put16(0xa2, 0x15); put32(0xa4, 1); put64(0xa8, 0x10200); put64(0xb0, 0x40);
	put16(0xc4, 0x40); put16(0xc6, 0x38); put16(0xc8, 1);
	put32(0xd0, 1); put32(0xd4, 5); put64(0xe0, 0x10000); put64(0xe8, 0x10000); put64(0x108 - 0x10, 0x10000);
	// Supplemental header: NPDRM, last
	put32(0x108, 3); put32(0x10c, 0x90); put64(0x110, 0);
	const usz npd = 0x118;
	put32(npd + 0x00, 0x4e504400); put32(npd + 0x04, 3); put32(npd + 0x08, 3 /* free */); put32(npd + 0x0c, 1 /* executable */);
	const std::string content_id = "UP0000-" + title_id + "_00-0000000000000000";
	std::memcpy(f.data() + npd + 0x10, content_id.data(), std::min<usz>(content_id.size(), 0x30));
	// title hash: content id and file name; dev hash: the first 0x60 bytes, with the free license key
	std::vector<u8> title(f.begin() + npd + 0x10, f.begin() + npd + 0x40);
	for (char c : std::string_view("EBOOT.BIN")) title.push_back(static_cast<u8>(c));
	aes_context ctx;
	aes_setkey_enc(&ctx, NP_OMAC_KEY_3, 128);
	aes_cmac(&ctx, title.size(), title.data(), f.data() + npd + 0x50);
	u8 key[0x10];
	for (int i = 0; i < 0x10; i++) key[i] = NP_KLIC_FREE[i] ^ NP_OMAC_KEY_2[i];
	aes_setkey_enc(&ctx, key, 128);
	aes_cmac(&ctx, 0x60, f.data() + npd, f.data() + npd + 0x60);
	return f;
}

PS3CORE_API int ps3core_menu_games(const char* list)
{
	if (!s_ready) return 0;
	const std::string game_dir = rpcs3::utils::get_hdd0_game_dir();
	std::set<std::string> keep;
	bool changed = false;   // the System Menu's game database must be rebuilt to show the change
	for (std::string disc : fmt::split(list ? list : "", {"\n"}))
	{
		while (!disc.empty() && (disc.back() == '\r' || disc.back() == '/' || disc.back() == '\\')) disc.pop_back();
		if (disc.empty()) continue;
		std::unique_ptr<iso_archive> image;
		if (fs::is_file(disc))
		{
			if (!is_iso_file(disc)) { sys_log.error("System Menu game: not a disc image: '%s'", disc); continue; }
			image = std::make_unique<iso_archive>(disc);
			if (!image->is_valid()) { sys_log.error("System Menu game: the disc image can not be read: '%s'", disc); continue; }
		}
		std::vector<u8> bytes;
		if (!disc_file(image.get(), disc, "PS3_GAME/PARAM.SFO", bytes))
		{
			sys_log.error("System Menu game: no PS3_GAME/PARAM.SFO on '%s'", disc);
			continue;
		}
		psf::registry sfo = psf::load_object(fs::make_stream(std::move(bytes)), disc);
		const std::string title_id(psf::get_string(sfo, "TITLE_ID"));
		if (title_id.size() != 9 || psf::get_string(sfo, "CATEGORY") != "DG")
		{
			sys_log.error("System Menu game: '%s' is not a PS3 game disc (TITLE_ID '%s', CATEGORY '%s')", disc, title_id, psf::get_string(sfo, "CATEGORY"));
			continue;
		}
		// An HDD game for the System Menu. Folder: not the title id itself, which may hold the game's own data
		std::string folder;
		for (char first : std::string_view("EFGHJK"))
		{
			const std::string name = first + title_id.substr(1);
			const std::string marker = game_dir + name + "/EMULATOR_DISC.TXT";
			if (keep.count(name)) continue;
			if (!fs::is_dir(game_dir + name) || (fs::is_file(marker) && fs::file(marker).to_string() == disc)) { folder = name; break; }
		}
		if (folder.empty()) { sys_log.error("System Menu game: no free folder for '%s'", disc); continue; }
		const std::string dir = game_dir + folder + "/";
		// A hard drive game (HG), like a PSN copy of the disc
		sfo.insert_or_assign("CATEGORY", psf::string(4, "HG"));
		const std::vector<u8> new_sfo = psf::save_object(sfo);
		if (fs::file old_sfo{dir + "PARAM.SFO"}; !old_sfo || old_sfo.to_vector<u8>() != new_sfo) changed = true;
		if (!fs::create_path(dir + "USRDIR") || !fs::write_file(dir + "PARAM.SFO", fs::rewrite, new_sfo))
		{
			sys_log.error("System Menu game: could not write '%s' (%s)", dir, fs::g_tls_error);
			continue;
		}
		for (const char* media : {"ICON0.PNG", "ICON1.PAM", "PIC0.PNG", "PIC1.PNG", "PIC2.PNG", "SND0.AT3"})
		{
			if (disc_file(image.get(), disc, std::string("PS3_GAME/") + media, bytes)) fs::write_file(dir + media, fs::rewrite, bytes);
			else fs::remove_file(dir + media);
		}
		// The System Menu opens the game's EBOOT.BIN before it starts it (80010006 without one) and wants a PSN
		// (NPDRM) one: a disc EBOOT.BIN gives 80029530. Ours is a stub with a free license, never run: started from
		// the menu, the emulator boots the disc instead (sys_process.cpp, EMULATOR_DISC.TXT)
		{
			const std::vector<u8> stub = menu_eboot_stub(title_id);
			if (fs::file have{dir + "USRDIR/EBOOT.BIN"}; !have || have.to_vector<u8>() != stub)
			{
				if (!fs::write_file(dir + "USRDIR/EBOOT.BIN", fs::rewrite, stub))
					sys_log.error("System Menu game: could not write EBOOT.BIN in '%s' (%s)", dir, fs::g_tls_error);
				changed = true;
			}
		}
		// The game's own data folders (CATEGORY GD): RPCS3 writes only 4 keys in their PARAM.SFO, which the System
		// Menu lists as "Corrupted Data". Add the ones a PS3 writes, from the disc (the old file is kept as .bak).
		for (const fs::dir_entry& entry : fs::dir(game_dir))
		{
			if (!entry.is_directory || !entry.name.starts_with(title_id)) continue;
			const std::string data_sfo = game_dir + entry.name + "/PARAM.SFO";
			psf::registry data = psf::load_object(data_sfo);
			if (psf::get_string(data, "CATEGORY") != "GD" || data.contains("PARENTAL_LEVEL")) continue;
			fs::copy_file(data_sfo, data_sfo + ".bak", false);
			data.insert_or_assign("ATTRIBUTE", psf::entry(0));
			data.insert_or_assign("PARENTAL_LEVEL", psf::entry(psf::get_integer(sfo, "PARENTAL_LEVEL", 0)));
			data.insert_or_assign("RESOLUTION", psf::entry(psf::get_integer(sfo, "RESOLUTION", 0x3f)));
			data.insert_or_assign("SOUND_FORMAT", psf::entry(psf::get_integer(sfo, "SOUND_FORMAT", 1)));
			if (fs::write_file(data_sfo, fs::rewrite, psf::save_object(data)))
			{
				sys_log.notice("System Menu game: completed the PARAM.SFO of the game data '%s'", entry.name);
				changed = true;
			}
		}
		fs::write_file(dir + "EMULATOR_DISC.TXT", fs::rewrite, disc);
		keep.insert(folder);
		sys_log.notice("System Menu game: %s %s -> %s", title_id, psf::get_string(sfo, "TITLE"), dir);
	}
	// Our entries whose disc is gone
	for (const fs::dir_entry& entry : fs::dir(game_dir))
	{
		if (!entry.is_directory || entry.name == "." || entry.name == ".." || keep.count(entry.name)) continue;
		if (fs::is_file(game_dir + entry.name + "/EMULATOR_DISC.TXT"))
		{
			sys_log.notice("System Menu game: removing '%s' (its disc is no longer in the library)", entry.name);
			fs::remove_all(game_dir + entry.name);
			changed = true;
		}
	}
	// The System Menu lists games from its database (dev_hdd0/mms/db), which it only rebuilds from the hard drive
	// when dev_hdd0/mms/db.err holds 0x3E9 (it deletes the file after), like a PS3's "Rebuild Database"
	if (changed)
	{
		const u8 rebuild[4] = {0x00, 0x00, 0x03, 0xE9};
		const std::string err = rpcs3::utils::get_hdd0_dir() + "mms/db.err";
		fs::create_path(rpcs3::utils::get_hdd0_dir() + "mms");
		if (fs::write_file(err, fs::rewrite, static_cast<const void*>(rebuild), sizeof(rebuild))) sys_log.notice("System Menu game: database rebuild asked (%s)", err);
	}
	return static_cast<int>(keep.size());
}

PS3CORE_API void ps3core_shutdown(void)
{
	if (!s_ready) return;
	if (!Emu.IsStopped()) Emu.Kill(false);
	run_jobs();
	logs::listener::sync_all();
}

PS3CORE_API void ps3core_key(int vk, int down)
{
	if (vk > 0 && vk < 256) g_ps3core_keys[vk] = down ? 1 : 0;
}

PS3CORE_API void ps3core_sticks(int player, unsigned packed)
{
	if (player >= 0 && player < 8) g_ps3core_sticks[player] = packed;
}

PS3CORE_API void ps3core_focus(int focused)
{
	g_game_window_focused = focused != 0;
	if (!focused) for (auto& key : g_ps3core_keys) key = 0;
}

// Frame generation lives in RPCS3's Vulkan present code (VKPresent.cpp, our change); this only switches it.
// fps = pictures a second to show (0 = off, 1 = 60); -1 only reads the generated-picture count.
PS3CORE_API unsigned long long ps3core_framegen(int fps)
{
	if (fps >= 0 && g_emuapp_framegen.exchange(fps) != fps)
	{
		if (fps) sys_log.notice("Emulator app: frame generation on, locked to %d fps", fps == 1 ? 60 : fps);
		else sys_log.notice("Emulator app: frame generation off");
	}
	return g_emuapp_fg_generated.load();
}

// The same setting as RPCS3's Audio > Master Volume; the audio thread reads it every buffer.
PS3CORE_API void ps3core_volume(int percent)
{
	g_cfg.audio.volume.set(std::clamp(percent, 0, 200));
}

PS3CORE_API int ps3core_hotkey(int which)
{
	if (which == PS3CORE_FRAME_LIMIT_TOGGLE)
	{
		g_disable_frame_limit = !g_disable_frame_limit;
		sys_log.warning("%s boost mode", g_disable_frame_limit.load() ? "Enabled" : "Disabled");
		return g_disable_frame_limit ? 1 : 0;
	}
	if (which == PS3CORE_HOME_MENU)
	{
		pad::g_home_menu_requested = true;
		return 1;
	}
	return 0;
}

PS3CORE_API int ps3core_install_start(const char* path)
{
	if (!s_ready || !path || s_install_state != PS3CORE_INSTALL_IDLE || !Emu.IsStopped()) return 0;
	std::string file = path;
	const bool firmware = file.size() >= 4 && fmt::to_lower(file.substr(file.size() - 4)) == ".pup";
	s_install_percent = 0;
	{
		std::lock_guard lock(s_install_lock);
		s_install_message.clear();
		s_install_ok = false;
	}
	s_install_state = PS3CORE_INSTALL_RUNNING;
	sys_log.success("Installing %s: %s", firmware ? "firmware" : "package", file);
	s_install_thread = std::make_unique<std::thread>([file, firmware]()
	{
		// RPCS3's file and crypto code expects to run on one of its own threads
		named_thread worker(firmware ? "Firmware Installer" : "Package Installer", [&]
		{
			if (firmware) install_firmware(file);
			else install_package(file);
		});
		worker();
		s_install_state = PS3CORE_INSTALL_OK;   // finished; ps3core_install_poll reports the result on our thread
	});
	return 1;
}

// RPCS3's compile progress (files = modules, parts = their compile chunks), as its "Compiling PPU Modules" screen
// shows it. The cache builder (see ps3core_boot) starts no PS3 GPU, so our toolbar shows this instead. Any thread.
PS3CORE_API void ps3core_progress(int* files_done, int* files_total, int* parts_done, int* parts_total)
{
	if (files_done) *files_done = static_cast<int>(g_progr_fdone.load());
	if (files_total) *files_total = static_cast<int>(g_progr_ftotal.load());
	if (parts_done) *parts_done = static_cast<int>(g_progr_pdone.load());
	if (parts_total) *parts_total = static_cast<int>(g_progr_ptotal.load());
}

PS3CORE_API int ps3core_install_poll(int* percent, char* message, int message_size)
{
	if (percent) *percent = s_install_percent;
	if (s_install_state != PS3CORE_INSTALL_OK) return s_install_state;
	// Finished: tidy up on our (RPCS3's main) thread, like the Qt installer's closing Emu.Init() (unmounts dev_flash)
	if (s_install_thread) { s_install_thread->join(); s_install_thread.reset(); }
	Emu.Init();
	s_install_state = PS3CORE_INSTALL_IDLE;
	std::lock_guard lock(s_install_lock);
	if (message && message_size > 0) snprintf(message, static_cast<size_t>(message_size), "%s", s_install_message.c_str());
	return s_install_ok ? PS3CORE_INSTALL_OK : PS3CORE_INSTALL_FAILED;
}

} // extern "C\"


// Co-op stream frames (any thread). on = 1 makes the renderer copy every finished frame (costs a GPU wait per frame).
PS3CORE_API void ps3core_capture(int on)
{
	s_capture = on != 0;
	// RPCS3's recording mode is left alone: VKPresent asks our frame (can_consume_frame) instead. Setting it made
	// cellAudio write into RPCS3's recorder, which is destroyed whenever a game stops or reloads (assertion crash).
	if (!on)
	{
		std::lock_guard lock(s_cap_lock);
		s_cap = {};
		s_cap_new = false;
	}
}

// Newest frame as BGRA (4 bytes per pixel, rows packed) into dst. Returns 1 when a new frame was copied.
PS3CORE_API int ps3core_frame(void* dst, int dst_size, int* width, int* height)
{
	std::lock_guard lock(s_cap_lock);
	if (!s_cap_new || !dst || !width || !height) return 0;
	const usz row = static_cast<usz>(s_cap_w) * 4;
	if (row * s_cap_h > static_cast<usz>(dst_size) || s_cap.size() < static_cast<usz>(s_cap_pitch) * s_cap_h) return 0;
	u8* out = static_cast<u8*>(dst);
	for (u32 y = 0; y < s_cap_h; y++)
	{
		const u8* in = s_cap.data() + static_cast<usz>(y) * s_cap_pitch;
		u8* o = out + y * row;
		if (s_cap_bgra) std::memcpy(o, in, row);
		else for (u32 x = 0; x < s_cap_w; x++) { o[x * 4] = in[x * 4 + 2]; o[x * 4 + 1] = in[x * 4 + 1]; o[x * 4 + 2] = in[x * 4]; o[x * 4 + 3] = 255; }
	}
	*width = static_cast<int>(s_cap_w);
	*height = static_cast<int>(s_cap_h);
	s_cap_new = false;
	return 1;
}
