/*
 * libt4bootfix.so (2026-12-15): LD_PRELOAD for KitKat's /system/bin/bootanimation on the iPhone 4.
 * The phone runs Android at a logical 320x480 (settings global display_size_forced) on the 640x960 panel;
 * the window manager sets that display projection only once system_server is up. BootAnimation sizes its
 * surface from SurfaceComposerClient::getDisplayInfo (physical 640x960), so after WM's projection only
 * its top-left quarter showed, magnified. With ro.t4.logical_size=WxH this hook reports WxH and applies
 * the same projection WM will (W x H -> panel) right away, so the animation looks the same all boot long.
 * Without the property it changes nothing.
 */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/system_properties.h>

typedef struct { uint32_t w, h; float xdpi, ydpi, fps, density; } DisplayInfo;	/* KK layout, leading fields */
typedef struct { void *p; } sp;
typedef struct { int32_t l, t, r, b; } Rect;

#define GDI "_ZN7android21SurfaceComposerClient14getDisplayInfoERKNS_2spINS_7IBinderEEEPNS_11DisplayInfoE"

int _ZN7android21SurfaceComposerClient14getDisplayInfoERKNS_2spINS_7IBinderEEEPNS_11DisplayInfoE(const sp *tok, DisplayInfo *info)
{
	void *g = dlopen("libgui.so", RTLD_NOW);
	int (*real)(const sp *, DisplayInfo *) = g ? dlsym(g, GDI) : NULL;
	void (*proj)(const sp *, uint32_t, const Rect *, const Rect *) = g ? dlsym(g,
		"_ZN7android21SurfaceComposerClient20setDisplayProjectionERKNS_2spINS_7IBinderEEEjRKNS_4RectES8_") : NULL;
	void (*open_t)(void) = g ? dlsym(g, "_ZN7android21SurfaceComposerClient21openGlobalTransactionEv") : NULL;
	void (*close_t)(int) = g ? dlsym(g, "_ZN7android21SurfaceComposerClient22closeGlobalTransactionEb") : NULL;
	char v[PROP_VALUE_MAX] = "";
	unsigned lw = 0, lh = 0;

	if (!real || real == (void *)_ZN7android21SurfaceComposerClient14getDisplayInfoERKNS_2spINS_7IBinderEEEPNS_11DisplayInfoE)
		return -1;
	int r = real(tok, info);
	if (r || __system_property_get("ro.t4.logical_size", v) <= 0 || sscanf(v, "%ux%u", &lw, &lh) != 2 ||
	    !lw || !lh || (lw == info->w && lh == info->h) || !proj || !open_t || !close_t)
		return r;
	Rect ls = { 0, 0, (int32_t)lw, (int32_t)lh }, ds = { 0, 0, (int32_t)info->w, (int32_t)info->h };
	open_t();
	proj(tok, 0, &ls, &ds);
	close_t(1);
	info->density *= (float)lw / (float)info->w;
	info->w = lw;
	info->h = lh;
	return r;
}
