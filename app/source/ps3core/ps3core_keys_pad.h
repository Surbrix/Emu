#pragma once
// ps3core.dll: Qt-free stand-in for RPCS3's keyboard pad (rpcs3/Input/keyboard_pad_handler.cpp, a Qt QObject).
// Same config as RPCS3's: a player whose Handler is "Keyboard" maps PS3 buttons to key names ("K", "Up", "Space",
// "Shift+K", several choices split by commas). The keys come from our app with ps3core_key() (Windows virtual-key
// codes), not from a window, so co-op Player 2's keys reach the game while our window has the focus.
// No mouse bindings, no analog key ramps (a key gives a full press / full stick). ps3core_sticks gives a player real
// analog sticks (used while none of that stick's keys is held).
#include "Emu/Io/PadHandler.h"
#include "Emu/Io/pad_config.h"
#include "Input/product_info.h"
#include <array>
#include <set>
#include <string>
#include <vector>

// Key states set by ps3core_key (ps3core.cpp); index = Windows virtual-key code.
extern std::array<atomic_t<u8>, 256> g_ps3core_keys;
// Analog sticks set by ps3core_sticks (co-op Player 2's real sticks), per player; 0 = none
extern std::array<atomic_t<u32>, 8> g_ps3core_sticks;

class ps3core_keys_pad final : public PadHandlerBase
{
public:
	ps3core_keys_pad() : PadHandlerBase(pad_handler::keyboard)
	{
		init_configs();
		b_has_config = true;
	}

	// Qt key name (QKeySequence text, what RPCS3 writes in its config) -> Windows virtual-key code, 0 if unknown
	static u32 key_code(const std::string& name)
	{
		if (name.size() == 1)
		{
			const char c = name[0];
			if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return static_cast<u32>(c);
			if (c >= 'a' && c <= 'z') return static_cast<u32>(c - 'a' + 'A');
			switch (c)
			{
			case ',': return 0xBC; case '.': return 0xBE; case '/': return 0xBF; case ';': return 0xBA; case '\'': return 0xDE;
			case '[': return 0xDB; case ']': return 0xDD; case '\\': return 0xDC; case '-': return 0xBD; case '=': return 0xBB;
			case '`': return 0xC0; case '+': return 0xBB;
			default: return 0;
			}
		}
		if (name.size() >= 2 && name.size() <= 3 && name[0] == 'F' && name[1] >= '1' && name[1] <= '9')
		{
			const int n = std::stoi(name.substr(1));
			return n >= 1 && n <= 24 ? 0x70 + n - 1 : 0;
		}
		static const std::pair<const char*, u32> names[] =
		{
			{"Up", 0x26}, {"Down", 0x28}, {"Left", 0x25}, {"Right", 0x27}, {"Return", 0x0D}, {"Enter", 0x0D}, {"Space", 0x20},
			{"Backspace", 0x08}, {"Tab", 0x09}, {"Esc", 0x1B}, {"Escape", 0x1B}, {"Del", 0x2E}, {"Delete", 0x2E}, {"Ins", 0x2D},
			{"Insert", 0x2D}, {"Home", 0x24}, {"End", 0x23}, {"PgUp", 0x21}, {"PgDown", 0x22}, {"Shift", 0x10}, {"Ctrl", 0x11},
			{"Control", 0x11}, {"Alt", 0x12}, {"CapsLock", 0x14}, {"Num+0", 0x60}, {"Num+1", 0x61}, {"Num+2", 0x62}, {"Num+3", 0x63},
			{"Num+4", 0x64}, {"Num+5", 0x65}, {"Num+6", 0x66}, {"Num+7", 0x67}, {"Num+8", 0x68}, {"Num+9", 0x69},
		};
		for (const auto& [n, vk] : names) if (name == n) return vk;
		return 0;
	}

	static std::vector<std::set<u32>> combos(const cfg::string& setting)
	{
		std::vector<std::set<u32>> result;
		for (const pad::combo& combo : cfg_pad::get_combos(setting.to_string()))
		{
			std::set<u32> keys;
			bool ok = true;
			for (const std::string& button : combo.buttons())
			{
				const u32 vk = key_code(button);
				if (!vk) { ok = false; break; }
				keys.insert(vk);
			}
			if (ok && !keys.empty()) result.push_back(std::move(keys));
		}
		return result;
	}

	static bool held(const std::vector<std::set<u32>>& choices)
	{
		for (const std::set<u32>& keys : choices)
		{
			bool all = true;
			for (u32 vk : keys) all = all && vk < 256 && g_ps3core_keys[vk];
			if (all) return true;
		}
		return false;
	}

	void init_config(cfg_pad* cfg) override
	{
		if (!cfg) return;
		cfg->ls_left.def = "A"; cfg->ls_down.def = "S"; cfg->ls_right.def = "D"; cfg->ls_up.def = "W";
		cfg->rs_left.def = "Del"; cfg->rs_down.def = "End"; cfg->rs_right.def = "PgDown"; cfg->rs_up.def = "Home";
		cfg->start.def = "Return"; cfg->select.def = "Space"; cfg->ps.def = "Backspace";
		cfg->square.def = "Z"; cfg->cross.def = "X"; cfg->circle.def = "C"; cfg->triangle.def = "V";
		cfg->left.def = "Left"; cfg->down.def = "Down"; cfg->right.def = "Right"; cfg->up.def = "Up";
		cfg->r1.def = "E"; cfg->r2.def = "T"; cfg->r3.def = "G"; cfg->l1.def = "Q"; cfg->l2.def = "R"; cfg->l3.def = "F";
		cfg->pressure_intensity_button.def = ""; cfg->analog_limiter_button.def = ""; cfg->orientation_reset_button.def = "";
		cfg->from_default();
	}

	std::vector<pad_list_entry> list_devices() override
	{
		std::vector<pad_list_entry> list;
		list.emplace_back(std::string(pad::keyboard_device_name), false);
		return list;
	}

	bool bindPadToDevice(std::shared_ptr<Pad> pad) override
	{
		if (!pad || pad->m_player_id >= g_cfg_input.player.size()) return false;
		const cfg_player* player = g_cfg_input.player[pad->m_player_id];
		if (!player || player->device.to_string() != pad::keyboard_device_name) return false;
		m_pad_configs[pad->m_player_id].from_string(player->config.to_string());
		const cfg_pad* cfg = &m_pad_configs[pad->m_player_id];

		u32 pclass_profile = 0;
		for (const input::product_info& product : input::get_products_by_class(cfg->device_class_type))
			if (product.vendor_id == cfg->vendor_id && product.product_id == cfg->product_id) pclass_profile = product.pclass_profile;

		pad->Init(CELL_PAD_STATUS_DISCONNECTED,
			CELL_PAD_CAPABILITY_PS3_CONFORMITY | CELL_PAD_CAPABILITY_PRESS_MODE | CELL_PAD_CAPABILITY_HP_ANALOG_STICK | CELL_PAD_CAPABILITY_ACTUATOR | CELL_PAD_CAPABILITY_SENSOR_MODE,
			CELL_PAD_DEV_TYPE_STANDARD, cfg->device_class_type, pclass_profile, cfg->vendor_id, cfg->product_id, cfg->pressure_intensity);

		pad->m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL1, combos(cfg->left),     CELL_PAD_CTRL_LEFT);
		pad->m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL1, combos(cfg->down),     CELL_PAD_CTRL_DOWN);
		pad->m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL1, combos(cfg->right),    CELL_PAD_CTRL_RIGHT);
		pad->m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL1, combos(cfg->up),       CELL_PAD_CTRL_UP);
		pad->m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL1, combos(cfg->start),    CELL_PAD_CTRL_START);
		pad->m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL1, combos(cfg->r3),       CELL_PAD_CTRL_R3);
		pad->m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL1, combos(cfg->l3),       CELL_PAD_CTRL_L3);
		pad->m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL1, combos(cfg->select),   CELL_PAD_CTRL_SELECT);
		pad->m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL1, combos(cfg->ps),       CELL_PAD_CTRL_PS);
		pad->m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL2, combos(cfg->square),   CELL_PAD_CTRL_SQUARE);
		pad->m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL2, combos(cfg->cross),    CELL_PAD_CTRL_CROSS);
		pad->m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL2, combos(cfg->circle),   CELL_PAD_CTRL_CIRCLE);
		pad->m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL2, combos(cfg->triangle), CELL_PAD_CTRL_TRIANGLE);
		pad->m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL2, combos(cfg->r1),       CELL_PAD_CTRL_R1);
		pad->m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL2, combos(cfg->l1),       CELL_PAD_CTRL_L1);
		pad->m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL2, combos(cfg->r2),       CELL_PAD_CTRL_R2);
		pad->m_buttons.emplace_back(CELL_PAD_BTN_OFFSET_DIGITAL2, combos(cfg->l2),       CELL_PAD_CTRL_L2);

		pad->m_sticks[0] = AnalogStick(CELL_PAD_BTN_OFFSET_ANALOG_LEFT_X,  combos(cfg->ls_left), combos(cfg->ls_right));
		pad->m_sticks[1] = AnalogStick(CELL_PAD_BTN_OFFSET_ANALOG_LEFT_Y,  combos(cfg->ls_up),   combos(cfg->ls_down));
		pad->m_sticks[2] = AnalogStick(CELL_PAD_BTN_OFFSET_ANALOG_RIGHT_X, combos(cfg->rs_left), combos(cfg->rs_right));
		pad->m_sticks[3] = AnalogStick(CELL_PAD_BTN_OFFSET_ANALOG_RIGHT_Y, combos(cfg->rs_up),   combos(cfg->rs_down));

		pad->m_sensors[0] = AnalogSensor(CELL_PAD_BTN_OFFSET_SENSOR_X, 0, 0, 0, DEFAULT_MOTION_X);
		pad->m_sensors[1] = AnalogSensor(CELL_PAD_BTN_OFFSET_SENSOR_Y, 0, 0, 0, DEFAULT_MOTION_Y);
		pad->m_sensors[2] = AnalogSensor(CELL_PAD_BTN_OFFSET_SENSOR_Z, 0, 0, 0, DEFAULT_MOTION_Z);
		pad->m_sensors[3] = AnalogSensor(CELL_PAD_BTN_OFFSET_SENSOR_G, 0, 0, 0, DEFAULT_MOTION_G);
		pad->m_vibrate_motors[0] = VibrateMotor(true);
		pad->m_vibrate_motors[1] = VibrateMotor(false);

		m_bindings.emplace_back(pad, nullptr, nullptr);
		return true;
	}

	void process() override
	{
		for (pad_ensemble& binding : m_bindings)
		{
			const std::shared_ptr<Pad>& pad = binding.pad;
			if (!pad) continue;
			if (!(pad->m_port_status & CELL_PAD_STATUS_CONNECTED))
			{
				pad->m_port_status |= CELL_PAD_STATUS_CONNECTED | CELL_PAD_STATUS_ASSIGN_CHANGES;
			}
			for (Button& button : pad->m_buttons)
			{
				button.m_pressed = held(button.m_key_combos);
				button.m_value = button.m_pressed ? 255 : 0;
			}
			const u32 analog = pad->m_player_id < g_ps3core_sticks.size() ? g_ps3core_sticks[pad->m_player_id].load() : 0;
			for (usz i = 0; i < pad->m_sticks.size(); i++)
			{
				AnalogStick& stick = pad->m_sticks[i];
				const bool low = held(stick.m_key_combos_min), high = held(stick.m_key_combos_max);
				stick.m_value = low != high ? (low ? 0 : 255) : analog && i < 4 ? static_cast<u16>(analog >> (i * 8) & 0xFF) : 128;
			}
		}
	}
};
