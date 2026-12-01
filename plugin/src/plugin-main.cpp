#include "discovery.hpp"
#include "net.hpp"

#include <obs-module.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("iphone_obs_camera", "en-US")
OBS_MODULE_AUTHOR("IphoneOBS")

void register_iphone_source(void);

bool obs_module_load(void)
{
	if (socket_startup() != 0)
		return false;
	Discovery::instance().start();
	register_iphone_source();
	blog(LOG_INFO, "[iphone_obs_camera] module loaded");
	return true;
}

void obs_module_unload(void)
{
	Discovery::instance().stop();
	socket_cleanup();
}

const char *obs_module_name(void)
{
	return "iPhone OBS Camera";
}

const char *obs_module_description(void)
{
	return "One H.264 camera source per iPhone running IphoneOBS. Video only.";
}
