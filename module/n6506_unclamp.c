// SPDX-License-Identifier: GPL-2.0-only
/*
 * n6506_unclamp - lift the EC "battery clamp" on the ASUS Vivobook Pro 15 OLED N6506MJ (BIOS 313, EC 18.239).
 *
 * The bug: at EC cold start the EC reads the CPU's RAPL power units over PECI. If that read times out, the EC
 * stores a power-unit multiplier of 1 instead of 8 (EC RAM 0x0423) and every power limit it sends to the CPU is
 * 8x too low (~400 MHz / ~8 W). The EC re-reads the units only when 0x0423 == 0. See README.md.
 *
 * What this module does:
 *  - loads only on N6506MJ with BIOS N6506MJ.313 and EC firmware 18.239 (DMI), otherwise -ENODEV;
 *  - by default (auto_unclamp=0) it only READS EC RAM: sysfs signature (0x0420-0x0423) and timeouts (0x0428);
 *  - with auto_unclamp=1, once per module load, in the background (never blocks init):
 *      signature 00 00 00 01 ? -> reset 0x0423 := 00, kick 0x91A2 |= 0x80 (the firmware's own "re-send power
 *      limits" flag) -> wait for 0x0423 = 08 (<= 10 s) and for the limit re-send (0x0410 changes, <= 3 s) ->
 *      verify units 03 0e 0a 08, PECI completion code 0x0405 = 40, sent limit within the firmware-table range;
 *      any deviation: 0x0423 -> 01 if still 00, status "failed".
 *  - result: /sys/devices/platform/n6506_unclamp/unclamp_status + one kernel log line.
 *
 * EC access: the EC's index/data interface ("AEI") at I/O 0x25C (data) / 0x25D (command/status).
 *   read : cmd 0x80, addr hi, addr lo, then one byte on 0x25C;
 *   write: cmd 0x81, addr hi, addr lo, value (no reply).
 * The only writes this module can ever issue are 0x0423 := 00/01 and 0x91A2 := (byte read under the same lock) | 0x80.
 * In this firmware's ACPI tables the same ports are used only by ASUS WMI methods (vendor software); the ports
 * are reserved with request_region, so the module refuses to load if another driver owns them.
 */
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/dmi.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/delay.h>
#include <linux/mutex.h>
#include <linux/workqueue.h>
#include <linux/sysfs.h>
#include <linux/string.h>

#define DRV_NAME	"n6506_unclamp"

#define AEI_DATA	0x25C
#define AEI_CMD		0x25D
#define AEI_OBF		0x01
#define AEI_IBF		0x02
#define AEI_POLL_US	100
#define AEI_IBF_TRIES	1000		/* ~100 ms */
#define AEI_OBF_TRIES	50		/* ~5 ms */
#define AEI_FLUSH_TRIES	16
#define AEI_ATTEMPTS	2

#define UNITS_ADDR	0x0420		/* 0x0420-0x0422 RAPL units reply, 0x0423 multiplier */
#define MULT_ADDR	0x0423
#define CC_ADDR		0x0405		/* PECI completion code of the last RdPkgConfig */
#define LIMIT_ADDR	0x0410		/* last WrPkgConfig data (limit, 1/8 W units, bit 15 = enable) */
#define TIMEOUT_ADDR	0x0428		/* PECI/eSPI-OOB timeout counter */
#define REQ_ADDR	0x91A2		/* power-limit manager request flags, bit 7 = re-send limits */

#define POLL_MS		200
#define REREAD_MS	10000
#define RESEND_MS	3000
/* Firmware target tables: PL1 25..58 W, PL2 31..66 W (sent with enable), other limit 63..75 W (without);
 * bounds = min -10 % / max +10 %, in 1/8 W units. */
#define PL_MIN		180
#define PL_MAX		581
#define OTHER_MIN	453
#define OTHER_MAX	660

static bool auto_unclamp;
module_param(auto_unclamp, bool, 0444);
MODULE_PARM_DESC(auto_unclamp, "1 = once per load, lift the clamp if the exact signature is present (default 0 = read-only)");

static DEFINE_MUTEX(aei_lock);

enum uc_state { UC_DISABLED, UC_PENDING, UC_NOT_NEEDED, UC_OK, UC_FAILED };
static const char * const uc_names[] = { "disabled", "pending", "not-needed", "ok", "failed" };
static enum uc_state uc_status = UC_DISABLED;
static bool uc_stop, uc_attempted;
static struct platform_device *uc_pdev;

/* ---------------- DMI gate ---------------- */

static const struct dmi_system_id uc_dmi[] = {
	{
		.ident = "ASUS Vivobook Pro 15 OLED N6506MJ",
		.matches = {
			DMI_MATCH(DMI_SYS_VENDOR, "ASUSTeK COMPUTER INC."),
			DMI_MATCH(DMI_BOARD_NAME, "N6506MJ"),
			DMI_EXACT_MATCH(DMI_BIOS_VERSION, "N6506MJ.313"),
			DMI_EXACT_MATCH(DMI_EC_FIRMWARE_RELEASE, "18.239"),
		},
	},
	{ }
};
/* No MODULE_DEVICE_TABLE on purpose: the module is never auto-loaded, only via modules-load.d / modprobe. */

/* ---------------- AEI port access ---------------- */

static void aei_delay(void)
{
	usleep_range(AEI_POLL_US, AEI_POLL_US + 50);
}

static int aei_wait_ibf_clear(void)
{
	int i;

	for (i = 0; i <= AEI_IBF_TRIES; i++) {
		if (!(inb(AEI_CMD) & AEI_IBF))
			return 0;
		aei_delay();
	}
	return -ETIMEDOUT;
}

static int aei_flush_obf(void)
{
	int i;

	for (i = 0; i < AEI_FLUSH_TRIES; i++) {
		if (!(inb(AEI_CMD) & AEI_OBF))
			return 0;
		(void)inb(AEI_DATA);
		aei_delay();
	}
	return (inb(AEI_CMD) & AEI_OBF) ? -ETIMEDOUT : 0;
}

static int aei_read_resp(u8 *out)
{
	int i;

	for (i = 0; i <= AEI_OBF_TRIES; i++) {
		if (inb(AEI_CMD) & AEI_OBF) {
			*out = inb(AEI_DATA);
			return 0;
		}
		aei_delay();
	}
	return -ETIMEDOUT;
}

static int aei_out(u8 val, u16 port)
{
	int ret = aei_wait_ibf_clear();

	if (!ret)
		outb(val, port);
	return ret;
}

/* Read one byte of EC RAM. Caller holds aei_lock. */
static int __ec_read(u16 addr, u8 *val)
{
	int attempt, ret;

	lockdep_assert_held(&aei_lock);
	for (attempt = 0; attempt < AEI_ATTEMPTS; attempt++) {
		ret = aei_flush_obf();
		if (!ret)
			ret = aei_out(0x80, AEI_CMD);
		if (!ret)
			ret = aei_out(addr >> 8, AEI_DATA);
		if (!ret)
			ret = aei_out(addr & 0xFF, AEI_DATA);
		if (!ret)
			ret = aei_wait_ibf_clear();
		if (!ret)
			ret = aei_read_resp(val);
		if (ret != -ETIMEDOUT)
			break;
	}
	return ret;
}

static int __ec_read_n(u16 addr, u8 *buf, int n)
{
	int k, ret = 0;

	for (k = 0; k < n && !ret; k++)
		ret = __ec_read(addr + k, &buf[k]);
	return ret;
}

static int ec_read_n(u16 addr, u8 *buf, int n)
{
	int ret;

	mutex_lock(&aei_lock);
	ret = __ec_read_n(addr, buf, n);
	mutex_unlock(&aei_lock);
	return ret;
}

/*
 * The ONLY write path. Allowed: 0x0423 := 00 or 01; 0x91A2 := read_val | 0x80 where read_val is the byte the
 * caller read under the same lock hold and bit 7 was clear. Everything else: -EINVAL. Caller holds aei_lock.
 */
static int __ec_write_fixed(u16 addr, u8 val, u8 read_val)
{
	int ret;

	lockdep_assert_held(&aei_lock);
	if (!((addr == MULT_ADDR && val <= 0x01) ||
	      (addr == REQ_ADDR && !(read_val & 0x80) && val == (read_val | 0x80))))
		return -EINVAL;
	ret = aei_flush_obf();
	if (!ret)
		ret = aei_out(0x81, AEI_CMD);
	if (!ret)
		ret = aei_out(addr >> 8, AEI_DATA);
	if (!ret)
		ret = aei_out(addr & 0xFF, AEI_DATA);
	if (!ret)
		ret = aei_out(val, AEI_DATA);
	if (!ret)
		ret = aei_wait_ibf_clear();
	return ret;
}

/* ---------------- auto_unclamp ---------------- */

static void uc_set(enum uc_state st)
{
	WRITE_ONCE(uc_status, st);
}

static void uc_rollback(const char *why)
{
	u8 cur = 0xEE, after = 0xEE;
	int ret = -EIO;

	mutex_lock(&aei_lock);
	if (!__ec_read(MULT_ADDR, &cur) && cur == 0x00) {
		ret = __ec_write_fixed(MULT_ADDR, 0x01, cur);
		__ec_read(MULT_ADDR, &after);
	}
	mutex_unlock(&aei_lock);
	pr_warn(DRV_NAME ": FAILED (%s); rollback 0x0423: was %02x, write ret %d, now %02x\n", why, cur, ret, after);
	uc_set(UC_FAILED);
}

static bool is_clamp_sig(const u8 u[4])
{
	return !u[0] && !u[1] && !u[2] && u[3] == 0x01;
}

static void uc_work_fn(struct work_struct *w)
{
	u8 u[4], p0[4], p[4], cc = 0xEE, mult = 0xEE, req = 0xEE, cnt = 0xEE;
	unsigned int t, val, en;
	int ret;

	/* 1. signature, read-only */
	if (ec_read_n(UNITS_ADDR, u, 4)) {
		pr_warn(DRV_NAME ": cannot read the signature - nothing written\n");
		uc_set(UC_FAILED);
		return;
	}
	if (!is_clamp_sig(u)) {
		pr_info(DRV_NAME ": not needed (0x0420-0x0423 = %02x %02x %02x %02x)\n", u[0], u[1], u[2], u[3]);
		uc_set(UC_NOT_NEEDED);
		return;
	}

	/* 2. reset + kick in one lock hold, everything re-checked under the lock */
	mutex_lock(&aei_lock);
	ret = __ec_read_n(UNITS_ADDR, u, 4) ?: __ec_read_n(LIMIT_ADDR, p0, 4);
	if (ret || uc_attempted || !is_clamp_sig(u)) {
		mutex_unlock(&aei_lock);
		pr_warn(DRV_NAME ": state changed or already attempted (ret %d) - nothing written\n", ret);
		uc_set(UC_FAILED);
		return;
	}
	uc_attempted = true;
	ret = __ec_write_fixed(MULT_ADDR, 0x00, u[3]);
	if (!ret)
		ret = __ec_read(MULT_ADDR, &mult);
	if (!ret && mult == 0x00) {
		ret = __ec_read(REQ_ADDR, &req);
		if (!ret && !(req & 0x80))
			ret = __ec_write_fixed(REQ_ADDR, req | 0x80, req);
	}
	mutex_unlock(&aei_lock);
	if (ret || mult != 0x00) {
		uc_rollback(ret ? "reset/kick write error" : "0x0423 read-back is not 00");
		return;
	}
	pr_info(DRV_NAME ": clamp signature found; reset 0x0423 01->00, kick 0x91A2 %02x->%02x\n", req, req | 0x80);

	/* 3. wait for the EC to re-read the units */
	for (t = 0; ; t += POLL_MS) {
		if (READ_ONCE(uc_stop)) {
			uc_rollback("module unload");
			return;
		}
		msleep(POLL_MS);
		if (ec_read_n(MULT_ADDR, &mult, 1))
			mult = 0xEE;
		if (mult != 0x00 || t >= REREAD_MS)
			break;
	}
	if (mult == 0x00) {
		uc_rollback("EC did not re-read the units within 10 s");
		return;
	}
	if (mult != 0x08) {
		pr_warn(DRV_NAME ": FAILED: EC set 0x0423 = %02x (01 = PECI read failed again) - full reset needed\n", mult);
		uc_set(UC_FAILED);
		return;
	}

	/* 4. wait for the limit re-send, then verify */
	for (t = 0; t < RESEND_MS && !READ_ONCE(uc_stop); t += POLL_MS) {
		if (!ec_read_n(LIMIT_ADDR, p, 4) && memcmp(p, p0, 4))
			break;
		msleep(POLL_MS);
	}
	if (ec_read_n(UNITS_ADDR, u, 4) || ec_read_n(CC_ADDR, &cc, 1) || ec_read_n(LIMIT_ADDR, p, 4) ||
	    ec_read_n(TIMEOUT_ADDR, &cnt, 1)) {
		pr_warn(DRV_NAME ": FAILED: EC read error during verification - full reset needed\n");
		uc_set(UC_FAILED);
		return;
	}
	val = (p[1] & 0x7f) << 8 | p[0];
	en = p[1] >> 7;
	if (!memcmp(p, p0, 4) || u[0] != 0x03 || u[1] != 0x0e || u[2] != 0x0a || u[3] != 0x08 || cc != 0x40 ||
	    (en && (val < PL_MIN || val > PL_MAX)) || (!en && (val < OTHER_MIN || val > OTHER_MAX))) {
		pr_warn(DRV_NAME ": FAILED verification - full reset needed: units %02x %02x %02x %02x, cc %02x, 0x0410 = %02x %02x (%u units, en %u, %s), 0x0428 = %02x\n",
			u[0], u[1], u[2], u[3], cc, p[0], p[1], val, en, memcmp(p, p0, 4) ? "re-sent" : "NOT re-sent", cnt);
		uc_set(UC_FAILED);
		return;
	}
	pr_info(DRV_NAME ": OK: units %02x %02x %02x %02x, cc %02x, last sent %u.%03u W (%s), 0x0428 = %02x\n",
		u[0], u[1], u[2], u[3], cc, val / 8, (val % 8) * 125, en ? "PL1/PL2" : "other limit", cnt);
	uc_set(UC_OK);
}
static DECLARE_DELAYED_WORK(uc_work, uc_work_fn);

/* ---------------- sysfs ---------------- */

static ssize_t signature_show(struct device *dev, struct device_attribute *a, char *buf)
{
	u8 u[4];
	int ret = ec_read_n(UNITS_ADDR, u, 4);

	if (ret)
		return ret;
	return sysfs_emit(buf, "%02x %02x %02x %02x %s\n", u[0], u[1], u[2], u[3],
			  is_clamp_sig(u) ? "clamped" : (u[0] && u[3] >= 0x02) ? "normal" : "unknown");
}
static DEVICE_ATTR_ADMIN_RO(signature);

static ssize_t timeouts_show(struct device *dev, struct device_attribute *a, char *buf)
{
	u8 c;
	int ret = ec_read_n(TIMEOUT_ADDR, &c, 1);

	return ret ?: sysfs_emit(buf, "%u\n", c);
}
static DEVICE_ATTR_ADMIN_RO(timeouts);

static ssize_t unclamp_status_show(struct device *dev, struct device_attribute *a, char *buf)
{
	return sysfs_emit(buf, "%s\n", uc_names[READ_ONCE(uc_status)]);
}
static DEVICE_ATTR_RO(unclamp_status);

static struct attribute *uc_attrs[] = {
	&dev_attr_signature.attr,
	&dev_attr_timeouts.attr,
	&dev_attr_unclamp_status.attr,
	NULL
};
ATTRIBUTE_GROUPS(uc);

/* ---------------- driver ---------------- */

static int __init uc_probe(struct platform_device *pdev)
{
	u8 u[4];
	int ret;

	if (!devm_request_region(&pdev->dev, AEI_DATA, 2, DRV_NAME)) {
		dev_err(&pdev->dev, "EC ports 0x25C-0x25D are in use by another driver - not loading\n");
		return -EBUSY;
	}
	ret = ec_read_n(UNITS_ADDR, u, 4);
	if (ret) {
		dev_err(&pdev->dev, "EC does not answer on 0x25C/0x25D (%d) - not loading\n", ret);
		return ret;
	}
	dev_info(&pdev->dev, "signature 0x0420-0x0423 = %02x %02x %02x %02x (%s); auto_unclamp=%d\n",
		 u[0], u[1], u[2], u[3], is_clamp_sig(u) ? "clamped" : "not clamped", auto_unclamp);
	if (auto_unclamp) {
		WRITE_ONCE(uc_stop, false);
		uc_set(UC_PENDING);
		queue_delayed_work(system_long_wq, &uc_work, 0);
	}
	return 0;
}

static void uc_remove(struct platform_device *pdev)
{
	WRITE_ONCE(uc_stop, true);
	cancel_delayed_work_sync(&uc_work);	/* a running attempt rolls back and exits on uc_stop */
}

static struct platform_driver uc_driver = {
	.driver = {
		.name = DRV_NAME,
		.dev_groups = uc_groups,
	},
	.remove = uc_remove,
};

static int __init uc_init(void)
{
	if (!dmi_check_system(uc_dmi)) {
		pr_info(DRV_NAME ": not an N6506MJ with BIOS N6506MJ.313 / EC 18.239 - not loading\n");
		return -ENODEV;
	}
	/* device + driver, probe runs now; if it fails (ports busy, EC silent) the module does not load */
	uc_pdev = platform_create_bundle(&uc_driver, uc_probe, NULL, 0, NULL, 0);
	return PTR_ERR_OR_ZERO(uc_pdev);
}

static void __exit uc_exit(void)
{
	platform_device_unregister(uc_pdev);
	platform_driver_unregister(&uc_driver);
}

module_init(uc_init);
module_exit(uc_exit);

MODULE_DESCRIPTION("Lift the EC battery power clamp on ASUS Vivobook Pro 15 OLED N6506MJ (BIOS 313, EC 18.239)");
MODULE_LICENSE("GPL");
MODULE_VERSION("0.1.0");
