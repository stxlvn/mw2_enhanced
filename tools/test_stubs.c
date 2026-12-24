// What src/dx needs from the rest of the mod, for the tests of the renderer that run without the game (tools/run_tests.py): no partner, no player's film size, no shader gate.
// With NAT_BACKEND_12 also what the Direct3D 12 back end takes from the Direct3D 11 one and from the settings: no upscaler, no forced filtering.
#include "../src/fpslog.h"
#include "../src/net.h"
#include "../src/shadergate.h"
#ifdef NAT_BACKEND_12
#include <stdarg.h>
#include <stdio.h>
#include "../src/dx/natdraw11.h"
#include "../src/log.h"
#include "../src/settings.h"
#endif

int native_nat_film_size(unsigned *w, unsigned *h);

shader_gate_t shader_gate;

void fpslog_tick(int present)
{
	(void)present;
}

int net_partner_known(void)
{
	return 0;
}

int native_nat_film_size(unsigned *w, unsigned *h)
{
	(void)w;
	(void)h;
	return 0;
}

#ifdef NAT_BACKEND_12
float nd_hud_scale[2];
int nd_atoc = 1;
int nd_aniso_override;
float nd_lod_bias;

void log_printf(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	printf("  log: ");
	vprintf(fmt, ap);
	printf("\n");
	va_end(ap);
}

int settings_fsr3(void)
{
	return 0;
}

const char *settings_fsr3_dir(void)
{
	return "";
}

int settings_fsr3_refine(void)
{
	return 0;
}

int settings_fsr3_reactive(void)
{
	return 0;
}

int settings_fsr3_sharpness(void)
{
	return 0;
}

int settings_fsr3_lodbias(float *bias)
{
	(void)bias;
	return 0;
}

int settings_dlss(void)
{
	return 0;
}

const char *settings_dlss_dir(void)
{
	return "";
}

const char *settings_dlss_preset(void)
{
	return "";
}

unsigned settings_dlss_preset_number(const char *want)
{
	(void)want;
	return 0;
}
#endif
