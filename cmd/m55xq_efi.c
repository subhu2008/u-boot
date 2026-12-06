// SPDX-License-Identifier: GPL-2.0+
/*
 * m55xq_uefi_scan - discover EFI applications on removable storage
 *
 * The nested UEFI boot menu has three fixed entries (EFI boot manager,
 * Debian GRUB on VTOYEFI and a plain USB ESP).  This command appends any
 * other .efi file it finds on the USB stick so a custom EFI application is
 * selectable with the phone buttons without typing a path.
 *
 * The scan is read-only.  It mounts each partition, walks a bounded part of
 * the directory tree and publishes "uefi_bootmenu_N" entries consumed by
 * cmd/bootmenu.c.  No block device is written.
 */

#include <command.h>
#include <env.h>
#include <fs.h>
#include <part.h>
#include <vsprintf.h>
#include <linux/string.h>

/* Fixed entries 0..2 live in the default environment. */
#define UEFI_CUSTOM_START	3
#define UEFI_CUSTOM_MAX		12
#define UEFI_SCAN_PART_MAX	8
#define UEFI_SCAN_ROOT_DEPTH	2
#define UEFI_SCAN_EFI_DEPTH	3
#define UEFI_PATH_MAX		160
#define UEFI_TITLE_MAX		112
#define UEFI_LABEL_MAX		64

/*
 * The EFI load window at 0xa0000000 ends at U-Boot's 0xa8000000 base.  Keep
 * a 512 KiB margin so a slightly oversized file cannot corrupt U-Boot before
 * bootefi gets a chance to reject it.  The value is also passed to load as
 * the byte count, so a file that grew after the scan is truncated instead of
 * overwriting U-Boot.
 */
#define UEFI_MAX_EFI_SIZE	0x780000

struct uefi_scan_ctx {
	const char *ifname;
	int dev;
	int part;
	int count;
	bool truncated;
	int parts[UEFI_CUSTOM_MAX];
	loff_t sizes[UEFI_CUSTOM_MAX];
	char paths[UEFI_CUSTOM_MAX][UEFI_PATH_MAX];
};

/* These already have dedicated menu entries and are not repeated. */
static const char *const uefi_builtin_paths[] = {
	"/EFI/BOOT/BOOTAA64.EFI",
	"/EFI/BOOT/M55XQ64.EFI",
};

static bool uefi_is_efi(const char *name)
{
	size_t len = strlen(name);

	return len > 4 && !strcasecmp(name + len - 4, ".efi");
}

static bool uefi_path_safe(const char *path)
{
	const char *p;

	/*
	 * Reject anything that would break the hush command or the
	 * "title=command" bootmenu encoding.  Ordinary FAT/exFAT names pass.
	 */
	for (p = path; *p; p++) {
		if (*p == '"' || *p == '=' || *p == '$' || *p == '\\' ||
		    *p == '`' || *p == '\n' || *p == '\r')
			return false;
	}

	return true;
}

static bool uefi_path_builtin(const char *path)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(uefi_builtin_paths); i++) {
		if (!strcasecmp(path, uefi_builtin_paths[i]))
			return true;
	}

	return false;
}

static bool uefi_path_seen(struct uefi_scan_ctx *ctx, const char *path)
{
	int i;

	for (i = 0; i < ctx->count; i++) {
		if (ctx->parts[i] == ctx->part &&
		    !strcasecmp(ctx->paths[i], path))
			return true;
	}

	return false;
}

static void uefi_add_path(struct uefi_scan_ctx *ctx, const char *path,
			  loff_t size)
{
	if (ctx->count >= UEFI_CUSTOM_MAX) {
		ctx->truncated = true;
		return;
	}

	if (!uefi_path_safe(path) || uefi_path_builtin(path))
		return;

	if (uefi_path_seen(ctx, path))
		return;

	strlcpy(ctx->paths[ctx->count], path, UEFI_PATH_MAX);
	ctx->parts[ctx->count] = ctx->part;
	ctx->sizes[ctx->count] = size;
	ctx->count++;
}

static struct fs_dir_stream *uefi_open_dir(struct uefi_scan_ctx *ctx,
					   const char *path)
{
	char devpart[16];

	snprintf(devpart, sizeof(devpart), "%d:%d", ctx->dev, ctx->part);
	if (fs_set_blk_dev(ctx->ifname, devpart, FS_TYPE_ANY))
		return NULL;

	return fs_opendir(path);
}

static void uefi_scan_dir(struct uefi_scan_ctx *ctx, const char *path,
			  int depth, int max_depth)
{
	struct fs_dir_stream *dirs;
	struct fs_dirent *dent;

	if (ctx->count >= UEFI_CUSTOM_MAX)
		return;

	/*
	 * fs_readdir() resets the global filesystem selection after every
	 * call, so re-mount the partition before each recursive opendir().
	 */
	dirs = uefi_open_dir(ctx, path);
	if (!dirs)
		return;

	while ((dent = fs_readdir(dirs))) {
		char child[UEFI_PATH_MAX];
		int n;

		if (!strcmp(dent->name, ".") || !strcmp(dent->name, ".."))
			continue;

		if (!strcmp(path, "/"))
			n = snprintf(child, sizeof(child), "/%s", dent->name);
		else
			n = snprintf(child, sizeof(child), "%s/%s", path,
				     dent->name);
		if (n < 0 || n >= sizeof(child))
			continue;

		if (dent->type == FS_DT_DIR) {
			if (depth < max_depth)
				uefi_scan_dir(ctx, child, depth + 1, max_depth);
		} else if (uefi_is_efi(dent->name)) {
			uefi_add_path(ctx, child, dent->size);
		}

		if (ctx->count >= UEFI_CUSTOM_MAX)
			break;
	}

	fs_closedir(dirs);
}

static void uefi_scan_partition(struct uefi_scan_ctx *ctx, int part)
{
	ctx->part = part;

	/* Root files, plus two levels below root. */
	uefi_scan_dir(ctx, "/", 0, UEFI_SCAN_ROOT_DEPTH);
	/* EFI vendor trees such as /EFI/Microsoft/Boot/. */
	uefi_scan_dir(ctx, "/EFI", 0, UEFI_SCAN_EFI_DEPTH);
	uefi_scan_dir(ctx, "/efi", 0, UEFI_SCAN_EFI_DEPTH);
	/* Keep a custom build next to the tested Debian payload. */
	uefi_scan_dir(ctx, "/m55xq", 0, 2);
	uefi_scan_dir(ctx, "/M55XQ", 0, 2);
}

static void uefi_publish(struct uefi_scan_ctx *ctx)
{
	char name[32];
	char label[UEFI_LABEL_MAX];
	char title[UEFI_TITLE_MAX];
	/* Two full paths plus the messages and the load command. */
	char value[2 * UEFI_PATH_MAX + 512];
	size_t len;
	int n;
	int i;

	for (i = 0; i < UEFI_CUSTOM_MAX; i++) {
		snprintf(name, sizeof(name), "uefi_bootmenu_%d",
			 UEFI_CUSTOM_START + i);

		if (i >= ctx->count) {
			env_set(name, NULL);
			continue;
		}

		/*
		 * Keep the panel line readable.  The full path still goes into
		 * the command, so a shortened label cannot boot the wrong
		 * file; keep the tail because it holds the file name.
		 */
		len = strlen(ctx->paths[i]);
		if (len < sizeof(label)) {
			strlcpy(label, ctx->paths[i], sizeof(label));
		} else {
			snprintf(label, sizeof(label), "...%s",
				 ctx->paths[i] + len - (sizeof(label) - 4));
		}
		snprintf(title, sizeof(title), "Custom EFI: %s", label);
		n = snprintf(value, sizeof(value),
			     "%s (usb %d:%d)=if test %llu -gt 0x%x; then "
			     "echo \"UEFI: %s is %llu bytes; the custom EFI limit is 7.5 MiB\"; "
			     "else echo \"UEFI: loading custom EFI %s\"; "
			     "load usb %d:%d ${uefi_loadaddr} \"%s\" 0x%x && "
			     "bootefi ${uefi_loadaddr}; fi",
			     title, ctx->dev, ctx->parts[i],
			     (unsigned long long)ctx->sizes[i], UEFI_MAX_EFI_SIZE,
			     ctx->paths[i], (unsigned long long)ctx->sizes[i],
			     ctx->paths[i], ctx->dev, ctx->parts[i], ctx->paths[i],
			     UEFI_MAX_EFI_SIZE);
		if (n < 0 || n >= (int)sizeof(value)) {
			/* Never publish a truncated hush command. */
			printf("UEFI: menu entry for %s is too long\n",
			       ctx->paths[i]);
			env_set(name, NULL);
			continue;
		}
		env_set(name, value);
	}

	env_set_ulong("m55xq_efi_count", ctx->count);
}

static int do_m55xq_uefi_scan(struct cmd_tbl *cmdtp, int flag, int argc,
			      char *const argv[])
{
	struct uefi_scan_ctx ctx = { 0 };
	struct blk_desc *desc;
	struct disk_partition info;
	const char *ifname = "usb";
	const char *dev_str = "0";
	int dev, part;

	if (argc > 3)
		return CMD_RET_USAGE;

	if (argc > 1)
		ifname = argv[1];
	if (argc > 2)
		dev_str = argv[2];

	dev = hextoul(dev_str, NULL);
	ctx.ifname = ifname;
	ctx.dev = dev;

	if (blk_get_device_by_str(ifname, dev_str, &desc)) {
		uefi_publish(&ctx);
		printf("UEFI: no %s %s block device\n", ifname, dev_str);
		return CMD_RET_FAILURE;
	}

	for (part = 1; part <= UEFI_SCAN_PART_MAX; part++) {
		if (part_get_info(desc, part, &info))
			continue;

		uefi_scan_partition(&ctx, part);
		if (ctx.count >= UEFI_CUSTOM_MAX)
			break;
	}

	uefi_publish(&ctx);

	if (ctx.count)
		printf("UEFI: %d custom EFI file(s) found\n", ctx.count);
	else
		printf("UEFI: no .efi files found (USB root, /EFI or /m55xq)\n");
	if (ctx.truncated)
		printf("UEFI: list truncated at %d entries\n",
		       UEFI_CUSTOM_MAX);

	return CMD_RET_SUCCESS;
}

U_BOOT_CMD(
	m55xq_uefi_scan, 3, 0, do_m55xq_uefi_scan,
	"scan a USB stick for custom EFI applications",
	"[interface [dev]]\n"
	"    - publish up to 12 .efi files as uefi_bootmenu_N entries\n"
	"      (default: usb 0); the scan is read-only"
);
