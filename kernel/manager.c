// SPDX-License-Identifier: GPL-2.0-only
/*
 * NextSU manager authentication.
 *
 * The manager app is identified by three independent properties:
 *   1. its package name (CONFIG_NEXTSU_MANAGER_PACKAGE),
 *   2. the uid assigned to that package in /data/system/packages.list,
 *      which must equal the uid making the request, and
 *   3. the APK Signing Block v2 certificate SHA-256 of the installed APK
 *      (CONFIG_NEXTSU_MANAGER_CERT_SHA256).
 *
 * The APK location is read from /data/system/packages.xml.  Certificate
 * pinning relies on Android's package manager having verified the APK at
 * install time; we still parse the v2 block ourselves so the configured
 * certificate must be present in the installed artifact.
 */
#include "nextsu.h"

#include <linux/jiffies.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/time.h>
#include <linux/vmalloc.h>

#include "sha256.h"

#define NEXTSU_PKGS_LIST_MAX (1024 * 1024)
#define NEXTSU_PKGS_XML_MAX  (8 * 1024 * 1024)
#define NEXTSU_SIG_BLOCK_MAX (4 * 1024 * 1024)
#define NEXTSU_APK_V2_ID     0x7109871au

#define NEXTSU_MANAGER_REFRESH_TTL (5 * HZ)

struct nextsu_manager_state {
	bool valid;
	unsigned long refreshed;
	bool present;
	u32 uid;
	u32 appid;
	/* Cached result of the APK signing-certificate check for the
	 * manager candidate found in packages.list.  Reset whenever the
	 * package list is reloaded. */
	bool cert_checked;
	bool cert_ok;
	u32 cert_uid;
};

static int manager_find_apk_path(char *out, size_t outsz);
static int manager_apk_cert_matches(const char *path, bool *matches);

static DEFINE_MUTEX(nextsu_manager_lock);
static struct nextsu_manager_state nextsu_mgr;

static u16 get_le16(const u8 *p)
{
	return (u16)p[0] | ((u16)p[1] << 8);
}

static u32 get_le32(const u8 *p)
{
	return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) |
	       ((u32)p[3] << 24);
}

static u64 get_le64(const u8 *p)
{
	return (u64)get_le32(p) | ((u64)get_le32(p + 4) << 32);
}

static bool parse_u32_dec(const char **pp, u32 *out)
{
	const char *p = *pp;
	u64 value = 0;
	int digits = 0;

	while (*p >= '0' && *p <= '9') {
		value = value * 10 + (u32)(*p - '0');
		if (value > 0xffffffffULL)
			return false;
		p++;
		digits++;
	}
	if (!digits)
		return false;
	*pp = p;
	*out = (u32)value;
	return true;
}

bool nextsu_manager_configured(void)
{
	const char *p = CONFIG_NEXTSU_MANAGER_CERT_SHA256;

	if (!CONFIG_NEXTSU_MANAGER_PACKAGE[0])
		return false;
	while (*p) {
		if (*p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' &&
		    *p != ',')
			return true;
		p++;
	}
	return false;
}

static int hex_value(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

/* Compare a SHA-256 digest against the comma-separated pinned values. */
static bool cert_digest_matches(const u8 digest[NEXTSU_SHA256_DIGEST_SIZE])
{
	const char *p = CONFIG_NEXTSU_MANAGER_CERT_SHA256;

	while (*p) {
		u8 cand[NEXTSU_SHA256_DIGEST_SIZE];
		int nibbles = 0;
		bool bad = false;
		u8 diff = 0;
		int i;

		while (*p && *p != ',') {
			char c = *p++;
			int v;

			if (c == ':' || c == ' ' || c == '\t' ||
			    c == '\r' || c == '\n')
				continue;
			v = hex_value(c);
			if (v < 0 || nibbles >= 2 * NEXTSU_SHA256_DIGEST_SIZE) {
				bad = true;
				continue;
			}
			if ((nibbles & 1) == 0)
				cand[nibbles / 2] = (u8)(v << 4);
			else
				cand[nibbles / 2] |= (u8)v;
			nibbles++;
		}
		if (*p == ',')
			p++;

		if (bad || nibbles != 2 * NEXTSU_SHA256_DIGEST_SIZE)
			continue;
		for (i = 0; i < NEXTSU_SHA256_DIGEST_SIZE; i++)
			diff |= cand[i] ^ digest[i];
		if (!diff)
			return true;
	}
	return false;
}

/* ------------------------------------------------------------------ */
/* packages.list and packages.xml parsing                              */
/* ------------------------------------------------------------------ */

static void manager_refresh_locked(void)
{
	char *buf;
	size_t len = 0;
	const char *pkg = CONFIG_NEXTSU_MANAGER_PACKAGE;
	size_t pkg_len = strlen(pkg);
	char *line;
	int ret;

	nextsu_mgr.valid = true;
	nextsu_mgr.refreshed = jiffies;
	nextsu_mgr.present = false;
	nextsu_mgr.uid = 0;
	nextsu_mgr.appid = NEXTSU_INVALID_APPID;
	nextsu_mgr.cert_checked = false;
	nextsu_mgr.cert_ok = false;
	nextsu_mgr.cert_uid = 0;

	buf = vmalloc(NEXTSU_PKGS_LIST_MAX + 1);
	if (!buf)
		return;

	ret = nextsu_read_file(NEXTSU_MANAGER_LIST_PATH, buf,
			       NEXTSU_PKGS_LIST_MAX + 1, &len);
	if (ret) {
		if (ret != -ENOENT)
			pr_warn(NEXTSU_LOGTAG "manager: cannot read %s: %d\n",
				NEXTSU_MANAGER_LIST_PATH, ret);
		vfree(buf);
		return;
	}

	line = buf;
	while (line && *line) {
		char *nl = strchr(line, '\n');
		const char *p = line;

		if (nl) {
			*nl = '\0';
			line = nl + 1;
		} else {
			line = NULL;
		}

		if (strncmp(p, pkg, pkg_len) != 0)
			continue;
		p += pkg_len;
		if (*p != ' ' && *p != '\t')
			continue;
		while (*p == ' ' || *p == '\t')
			p++;
		{
			u32 uid;

			if (!parse_u32_dec(&p, &uid))
				continue;
			if (*p != '\0' && *p != ' ' && *p != '\t' &&
			    *p != '\r')
				continue;
			nextsu_mgr.present = true;
			nextsu_mgr.uid = uid;
			nextsu_mgr.appid = uid % NEXTSU_PER_USER_RANGE;
			break;
		}
	}
	vfree(buf);
}

static void manager_ensure_locked(bool force)
{
	if (!nextsu_mgr.valid || force ||
	    time_after(jiffies, nextsu_mgr.refreshed +
		       NEXTSU_MANAGER_REFRESH_TTL))
		manager_refresh_locked();
}

void nextsu_manager_init(void)
{
	mutex_lock(&nextsu_manager_lock);
	memset(&nextsu_mgr, 0, sizeof(nextsu_mgr));
	nextsu_mgr.appid = NEXTSU_INVALID_APPID;
	mutex_unlock(&nextsu_manager_lock);
}

void nextsu_manager_refresh(void)
{
	mutex_lock(&nextsu_manager_lock);
	manager_refresh_locked();
	mutex_unlock(&nextsu_manager_lock);
}

void nextsu_manager_info(u32 *appid, u32 *present)
{
	mutex_lock(&nextsu_manager_lock);
	manager_ensure_locked(false);
	if (appid)
		*appid = nextsu_mgr.present ? nextsu_mgr.appid :
			NEXTSU_INVALID_APPID;
	if (present)
		*present = nextsu_mgr.present ? 1 : 0;
	mutex_unlock(&nextsu_manager_lock);
}

static bool is_xml_space(char c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

/* Extract an attribute value from a tag body [start, end). */
static int xml_attr(const char *start, const char *end, const char *attr,
		    char *out, size_t outsz)
{
	size_t alen = strlen(attr);
	const char *p = start;

	while (p < end) {
		const char *key;
		size_t klen;
		char quote;
		const char *vstart, *vend, *v;
		size_t vlen;

		while (p < end && is_xml_space(*p))
			p++;
		if (p >= end)
			break;

		key = p;
		while (p < end && *p != '=' && !is_xml_space(*p) && *p != '/')
			p++;
		klen = p - key;
		while (p < end && is_xml_space(*p))
			p++;
		if (p >= end || *p != '=')
			continue;
		p++;
		while (p < end && is_xml_space(*p))
			p++;
		if (p >= end)
			break;

		if (*p == '"' || *p == '\'') {
			quote = *p++;
			vstart = p;
			while (p < end && *p != quote)
				p++;
			if (p >= end)
				break;
			vend = p++;
		} else {
			vstart = p;
			while (p < end && !is_xml_space(*p))
				p++;
			vend = p;
		}

		if (klen != alen || strncmp(key, attr, alen) != 0)
			continue;
		vlen = vend - vstart;
		if (vlen + 1 > outsz)
			return -ENOSPC;
		for (v = vstart; v < vend; v++)
			*out++ = *v;
		*out = '\0';
		return 0;
	}
	return -ENOENT;
}

static int manager_find_apk_path(char *out, size_t outsz)
{
	const char *pkg = CONFIG_NEXTSU_MANAGER_PACKAGE;
	char *buf;
	size_t len = 0;
	char *p;
	int ret;

	buf = vmalloc(NEXTSU_PKGS_XML_MAX + 1);
	if (!buf)
		return -ENOMEM;

	ret = nextsu_read_file(NEXTSU_MANAGER_XML_PATH, buf,
			       NEXTSU_PKGS_XML_MAX + 1, &len);
	if (ret) {
		pr_warn(NEXTSU_LOGTAG "manager: cannot read %s: %d\n",
			NEXTSU_MANAGER_XML_PATH, ret);
		vfree(buf);
		return ret;
	}

	p = buf;
	while ((p = strstr(p, "<package")) != NULL) {
		char *tag_end;
		char name[160];
		char path[600];
		char code[512];

		/* <package ...> only; ignore tags such as <package-restrictions>. */
		if (p[8] != ' ' && p[8] != '\t' && p[8] != '\r' &&
		    p[8] != '\n' && p[8] != '>') {
			p += 8;
			continue;
		}
		tag_end = strchr(p + 8, '>');
		if (!tag_end)
			break;

		if (xml_attr(p + 8, tag_end, "name", name, sizeof(name)) ||
		    strcmp(name, pkg) != 0) {
			p = tag_end + 1;
			continue;
		}

		if (xml_attr(p + 8, tag_end, "path", path,
			     sizeof(path)) == 0 && path[0] == '/') {
			if (strlen(path) + 1 > outsz) {
				ret = -ENOSPC;
				goto out;
			}
			strscpy(out, path, outsz);
			ret = 0;
			goto out;
		}

		if (xml_attr(p + 8, tag_end, "codePath", code,
			     sizeof(code)) == 0 && code[0] == '/') {
			size_t clen = strlen(code);
			int n = snprintf(out, outsz, "%s%sbase.apk", code,
					 (clen && code[clen - 1] == '/') ?
					 "" : "/");
			if (n < 0 || (size_t)n >= outsz) {
				ret = -ENOSPC;
				goto out;
			}
			ret = 0;
			goto out;
		}
		p = tag_end + 1;
	}
	ret = -ENOENT;
out:
	vfree(buf);
	return ret;
}

/* ------------------------------------------------------------------ */
/* APK Signing Block v2 certificate extraction                         */
/* ------------------------------------------------------------------ */

static int apk_read_exact(struct file *file, void *buf, size_t len, loff_t pos)
{
	char *p = buf;

	while (len) {
		ssize_t n = kernel_read(file, p, len, &pos);

		if (n == -EINTR)
			continue;
		if (n < 0)
			return (int)n;
		if (n == 0)
			return -EIO;
		p += n;
		len -= (size_t)n;
	}
	return 0;
}

static int apk_extract_v2_cert(const u8 *value, size_t value_len,
			       u8 digest[NEXTSU_SHA256_DIGEST_SIZE])
{
	u32 signers_len, signer_len, signed_len, digests_len, certs_len;
	u32 cert_len;
	size_t pos = 0, end;

	if (value_len < 4)
		return -EINVAL;
	signers_len = get_le32(value);
	pos = 4;
	if (signers_len > value_len - pos || signers_len < 4)
		return -EINVAL;
	end = pos + signers_len;

	/* First signer. */
	if (end - pos < 4)
		return -EINVAL;
	signer_len = get_le32(value + pos);
	pos += 4;
	if (signer_len > end - pos || signer_len < 4)
		return -EINVAL;
	end = pos + signer_len;

	/* Signer signed-data blob. */
	if (end - pos < 4)
		return -EINVAL;
	signed_len = get_le32(value + pos);
	pos += 4;
	if (signed_len > end - pos || signed_len < 8)
		return -EINVAL;
	end = pos + signed_len;

	/* Skip digest sequence. */
	if (end - pos < 4)
		return -EINVAL;
	digests_len = get_le32(value + pos);
	pos += 4;
	if (digests_len > end - pos)
		return -EINVAL;
	pos += digests_len;

	/* Certificate sequence: we pin the first certificate. */
	if (end - pos < 4)
		return -EINVAL;
	certs_len = get_le32(value + pos);
	pos += 4;
	if (certs_len > end - pos || certs_len < 4)
		return -EINVAL;
	end = pos + certs_len;

	cert_len = get_le32(value + pos);
	pos += 4;
	if (cert_len == 0 || cert_len > end - pos)
		return -EINVAL;

	nextsu_sha256(value + pos, cert_len, digest);
	return 0;
}

static int manager_apk_cert_matches(const char *path, bool *matches)
{
	struct nextsu_root_scope scope;
	struct file *file;
	loff_t file_size;
	size_t tail_len;
	u8 *tail = NULL;
	u8 *block = NULL;
	const u8 *sig_value = NULL;
	size_t sig_value_len = 0;
	int ret;
	int i;
	int eocd = -1;
	u32 cd_offset, cd_size;
	loff_t eocd_abs;
	u64 block_size, total;
	const u8 *block_start;
	size_t pos, end;
	u8 digest[NEXTSU_SHA256_DIGEST_SIZE];

	*matches = false;
	ret = nextsu_root_begin(&scope);
	if (ret)
		return ret;

	file = filp_open(path, O_RDONLY | O_LARGEFILE, 0);
	if (IS_ERR(file)) {
		ret = PTR_ERR(file);
		goto out_scope;
	}
	if (!S_ISREG(file_inode(file)->i_mode)) {
		ret = -EINVAL;
		goto out_file;
	}
	file_size = i_size_read(file_inode(file));
	if (file_size < 32 || file_size > (loff_t)1 << 34) {
		ret = -EINVAL;
		goto out_file;
	}

	/* Read the tail and locate the End of Central Directory record. */
	tail_len = (size_t)min_t(loff_t, file_size, 65535 + 22);
	tail = kmalloc(tail_len, GFP_KERNEL);
	if (!tail) {
		ret = -ENOMEM;
		goto out_file;
	}
	ret = apk_read_exact(file, tail, tail_len, file_size - tail_len);
	if (ret)
		goto out_tail;

	for (i = (int)tail_len - 22; i >= 0; i--) {
		if (get_le32(tail + i) == 0x06054b50u &&
		    (u32)i + 22u + get_le16(tail + i + 20) == tail_len) {
			eocd = i;
			break;
		}
	}
	if (eocd < 0) {
		ret = -EINVAL;
		goto out_tail;
	}

	cd_size = get_le32(tail + eocd + 12);
	cd_offset = get_le32(tail + eocd + 16);
	eocd_abs = file_size - (loff_t)tail_len + eocd;
	if (cd_offset == 0xffffffffu || cd_size == 0xffffffffu ||
	    (loff_t)cd_offset > eocd_abs ||
	    (loff_t)cd_offset + (loff_t)cd_size != eocd_abs ||
	    cd_offset < 32) {
		ret = -ENOENT;
		goto out_tail;
	}

	/* The APK Signing Block ends exactly where the central directory starts. */
	{
		u8 footer_buf[24];

		ret = apk_read_exact(file, footer_buf, sizeof(footer_buf),
				     (loff_t)cd_offset - 24);
		if (ret)
			goto out_tail;
		if (memcmp(footer_buf + 8, "APK Sig Block 42", 16) != 0) {
			ret = -ENOENT;
			goto out_tail;
		}
		block_size = get_le64(footer_buf);
		if (block_size < 24 || block_size > NEXTSU_SIG_BLOCK_MAX ||
		    block_size > (u64)cd_offset - 8) {
			ret = -EINVAL;
			goto out_tail;
		}
		total = block_size + 8;
		if ((loff_t)total > (loff_t)cd_offset) {
			ret = -EINVAL;
			goto out_tail;
		}
	}

	block = vmalloc((size_t)total);
	if (!block) {
		ret = -ENOMEM;
		goto out_tail;
	}
	ret = apk_read_exact(file, block, (size_t)total,
			     (loff_t)cd_offset - (loff_t)total);
	if (ret)
		goto out_block;

	block_start = block;
	if (get_le64(block_start) != block_size ||
	    memcmp(block_start + total - 16, "APK Sig Block 42", 16) != 0) {
		ret = -EINVAL;
		goto out_block;
	}

	pos = 8;
	end = (size_t)total - 24;
	while (pos + 8 <= end) {
		u64 pair_len = get_le64(block_start + pos);
		u32 id;

		pos += 8;
		if (pair_len < 4 || pair_len > end - pos) {
			ret = -EINVAL;
			goto out_block;
		}
		id = get_le32(block_start + pos);
		if (id == NEXTSU_APK_V2_ID) {
			sig_value = block_start + pos + 4;
			sig_value_len = (size_t)pair_len - 4;
			break;
		}
		pos += (size_t)pair_len;
	}
	if (!sig_value) {
		ret = -ENOENT;
		goto out_block;
	}

	ret = apk_extract_v2_cert(sig_value, sig_value_len, digest);
	if (ret)
		goto out_block;

	*matches = cert_digest_matches(digest);
	ret = 0;

out_block:
	vfree(block);
out_tail:
	kfree(tail);
out_file:
	filp_close(file, NULL);
out_scope:
	nextsu_root_end(&scope);
	return ret;
}

/*
 * Verify the installed APK certificate for the manager candidate.
 * Called with nextsu_manager_lock held.  A negative result is cached for
 * the lifetime of the current packages.list snapshot so that an
 * unprivileged caller cannot repeatedly force multi-megabyte reads.
 */
static int manager_verify_cert_locked(u32 uid, bool *matches)
{
	int ret;

	*matches = false;
	if (nextsu_mgr.cert_checked && nextsu_mgr.cert_uid == uid) {
		*matches = nextsu_mgr.cert_ok;
		return 0;
	}

	nextsu_mgr.cert_checked = true;
	nextsu_mgr.cert_uid = uid;
	nextsu_mgr.cert_ok = false;

	{
		char path[600];
		bool ok = false;

		ret = manager_find_apk_path(path, sizeof(path));
		if (!ret)
			ret = manager_apk_cert_matches(path, &ok);
		if (!ret) {
			nextsu_mgr.cert_ok = ok;
			*matches = ok;
		}
	}
	return ret;
}

int nextsu_manager_authenticate(uid_t caller_uid)
{
	bool matches = false;
	u32 uid = (u32)caller_uid;
	int ret;

	if (!nextsu_manager_configured())
		return -EACCES;

	mutex_lock(&nextsu_manager_lock);
	manager_ensure_locked(false);
	if (!nextsu_mgr.present || nextsu_mgr.uid != uid) {
		ret = -EACCES;
		goto out_unlock;
	}

	ret = manager_verify_cert_locked(uid, &matches);
	if (!ret && !matches)
		ret = -EACCES;
out_unlock:
	mutex_unlock(&nextsu_manager_lock);

	if (ret == 0) {
		nextsu_log_emit(NEXTSU_LOG_MANAGER, uid,
				"manager authenticated");
	} else {
		nextsu_log_emit(NEXTSU_LOG_DENIED, uid,
				"manager auth failed (%d)", ret);
	}
	return ret;
}

/*
 * Quiet certificate-verified check used by the su redirect and fake
 * metadata hooks.  Unlike nextsu_manager_authenticate() this does not
 * log failures; callers log their own access decisions.
 */
bool nextsu_manager_uid_trusted(uid_t uid)
{
	bool trusted = false;
	bool matches = false;

	if (!nextsu_manager_configured())
		return false;

	mutex_lock(&nextsu_manager_lock);
	manager_ensure_locked(false);
	if (nextsu_mgr.present && nextsu_mgr.uid == (u32)uid &&
	    manager_verify_cert_locked((u32)uid, &matches) == 0 && matches)
		trusted = true;
	mutex_unlock(&nextsu_manager_lock);
	return trusted;
}
