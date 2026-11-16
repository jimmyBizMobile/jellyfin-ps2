/*
 * IOP modules. Resets the IOP, patches it to accept modules from EE
 * memory, and loads the drivers embedded in the ELF: USB storage,
 * keyboard, network and sound.
 */

#include "mods.h"
#include "config.h"

#include <kernel.h>
#include <sifrpc.h>
#include <loadfile.h>
#include <iopcontrol.h>
#include <iopheap.h>
#include <sbv_patches.h>
#include <libkbd.h>
#include <stdio.h>
#include <string.h>

/*
 * Module set and load order taken from
 * $PS2SDK/samples/network/tcpip-basic/ps2ip.c
 *
 * Three network modules only. There is no ps2ip.irx or ps2ips.irx: lwIP
 * runs on the EE side and is linked in with -lps2ip.
 */

#define IRX_DECL(n) extern unsigned char n[]; extern unsigned int size_##n;

IRX_DECL(usbd_irx)
IRX_DECL(ps2kbd_irx)
IRX_DECL(bdm_irx)
IRX_DECL(bdmfs_fatfs_irx)
IRX_DECL(usbmass_bd_irx)
IRX_DECL(ata_bd_irx)
IRX_DECL(dev9_irx)
IRX_DECL(netman_irx)
IRX_DECL(smap_irx)
IRX_DECL(libsd_irx)
IRX_DECL(audsrv_irx)

static int  g_kbd = 0;
static int  g_ata = 0;      /* the internal drive's driver stayed resident */
static char g_failed[160] = "";

static ModsProgress g_progress;

/* Report a loading step through the progress callback, if any. */
static void say(const char *msg)
{
	if (g_progress)
		g_progress(msg);
}

/*
 * Add a module's name to the list of those that failed to load, shown on
 * the connect screen.
 */
static void note_failure(const char *name)
{
	if (strlen(g_failed) + strlen(name) + 2 >= sizeof(g_failed))
		return;
	if (g_failed[0])
		strcat(g_failed, " ");
	strcat(g_failed, name);
}

/*
 * Load one IOP module from a buffer embedded in the ELF (bin2c), noting a
 * failure. Returns the module id, or negative.
 */
static int load(const char *name, unsigned char *buf, unsigned int size)
{
	char msg[64];
	snprintf(msg, sizeof(msg), "loading %s", name);
	say(msg);

	int ret = 0;
	int id  = SifExecModuleBuffer(buf, size, 0, NULL, &ret);

	if (id < 0)
		note_failure(name);

	return id;
}

/*
 * Reset the IOP, patch it so modules can be loaded from EE memory, and
 * load every module the app needs: USB (bdm, FAT, mass storage), keyboard,
 * network (dev9, netman, smap), sound (libsd, audsrv).
 */
void mods_load(ModsProgress progress)
{
	g_progress = progress;

#if IOP_RESET
	/*
	 * A fresh IOP. Required so sbv_patch_enable_lmb can take effect, which
	 * in turn is what allows SifExecModuleBuffer to load modules out of EE
	 * memory. Without this, module loading silently wedges.
	 *
	 * Note: this also tears down ps2link's host: filesystem, so if you
	 * launch over ps2client, settings.txt must live on mass:.
	 */
	say("resetting IOP");
	sceSifInitRpc(0);
	while (!SifIopReset("", 0)) {}
	while (!SifIopSync()) {}
#endif

	say("sif services");
	sceSifInitRpc(0);
	SifLoadFileInit();
	SifInitIopHeap();
	sbv_patch_enable_lmb();

	/* Pad, from the BIOS. padInit and padPortOpen hang without these. */
	say("rom0:SIO2MAN");
	if (SifLoadModule("rom0:SIO2MAN", 0, NULL) < 0)
		note_failure("sio2man");

	say("rom0:PADMAN");
	if (SifLoadModule("rom0:PADMAN", 0, NULL) < 0)
		note_failure("padman");

	/* USB: the keyboard and mass storage both sit on top of usbd. */
	load("usbd",    usbd_irx,        size_usbd_irx);
	load("bdm",     bdm_irx,         size_bdm_irx);
	load("fatfs",   bdmfs_fatfs_irx, size_bdmfs_fatfs_irx);
	load("usbmass", usbmass_bd_irx,  size_usbmass_bd_irx);

	/* Sound. audsrv sits on top of libsd, so the order matters. */
	load("libsd",  libsd_irx,  size_libsd_irx);
	load("audsrv", audsrv_irx, size_audsrv_irx);

	if (load("ps2kbd", ps2kbd_irx, size_ps2kbd_irx) >= 0 &&
	    PS2KbdInit() >= 0) {
		PS2KbdSetReadmode(PS2KBD_READMODE_NORMAL);
		g_kbd = 1;
	}

	/*
	 * DEV9 first: the network adapter's base driver, which both the
	 * internal drive and the network sit on.
	 */
	load("dev9", dev9_irx, size_dev9_irx);

	/*
	 * The internal drive (v62), through BDM like USB storage, so an exFAT
	 * drive appears as another massN: device - how OPL reads it, and how
	 * settings.txt is found when jfps2 is launched from OPL's Apps list.
	 * Most consoles have no internal drive (slims, fats without one): the
	 * driver then finds nothing, which is not a failure worth showing.
	 */
	say("loading ata");
	{
		int ret = 0;
		g_ata = SifExecModuleBuffer(ata_bd_irx, size_ata_bd_irx, 0, NULL, &ret) >= 0 &&
		        ret != 1;
	}

#if SKIP_NETWORK
	say("network skipped (SKIP_NETWORK=1)");
	note_failure("network-skipped");
#else
	/* The sample's set and order: DEV9 (above), NETMAN, then SMAP. */
	load("netman", netman_irx, size_netman_irx);
	load("smap",   smap_irx,   size_smap_irx);
#endif

	say("settling");
	for (int i = 0; i < 120; i++)
		nopdelay();

	g_progress = NULL;
}

/* Whether the internal drive's driver stayed resident (a drive answered). */
int         mods_have_ata(void)      { return g_ata; }

/* Whether a USB keyboard driver was loaded. */
int         mods_have_keyboard(void) { return g_kbd; }

/* Space-separated names of modules that failed to load, or ''. */
const char *mods_failures(void)      { return g_failed; }
