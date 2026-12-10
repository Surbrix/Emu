// ps3core.dll: Qt-free stand-in for RPCS3's rpcs3/Input/mouse_gyro_handler.cpp (GPL-2.0).
// RPCS3's version turns right-mouse drags in its Qt game window into PS3 motion-sensor (gyro) input. ps3core has no
// Qt window, so mouse gyro stays off; real controllers with motion sensors (DualShock 4, DualSense) still report motion
// through their own pad handlers.
#include "stdafx.h"
#include "Input/mouse_gyro_handler.h"
#include "Emu/Io/pad_types.h"

void mouse_gyro_handler::clear()
{
	m_active = false;
	m_reset = false;
	m_gyro_x = DEFAULT_MOTION_X;
	m_gyro_y = DEFAULT_MOTION_Y;
	m_gyro_z = DEFAULT_MOTION_Z;
}

bool mouse_gyro_handler::toggle_enabled()
{
	return false;
}

void mouse_gyro_handler::set_enabled(bool)
{
	m_enabled = false;
	clear();
}

void mouse_gyro_handler::handle_event(QEvent*, const QWindow&)
{
}

void mouse_gyro_handler::apply_gyro(const std::shared_ptr<Pad>&)
{
}
