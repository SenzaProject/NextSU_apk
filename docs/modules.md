# NextSU module format

NextSU modules are directories under `/data/adb/nextsu/modules/<id>`,
installed from a ZIP archive by `nextsud`. Modules can run shell scripts at
install time and during boot stages. **Modules execute as root**; install only
archives you trust.

Module management is available through the root-only CLI / daemon socket:

```sh
nextsu module list [--json]
nextsu module install /path/to/module.zip
nextsu module enable <id>
nextsu module disable <id>
nextsu module remove <id>
```

The CLI talks to the running `nextsud` daemon over its `0600` Unix socket
(see [protocol.md](protocol.md)). There is no module management in the
manager app in v0.1.

## Directory layout

```text
/data/adb/nextsu/modules/<id>/
    module.prop          required metadata
    customize.sh         optional; run once during installation
    uninstall.sh         optional; run before removal
    post-fs-data.sh      optional; run at the post-fs-data boot stage
    service.sh           optional; run at the service boot stage
    ...                  any other module files
```

Presence of `<id>/.disable` disables the module (skips its boot scripts).
At most 256 modules are listed by the daemon.

## `module.prop`

A simple `key=value` text file, read up to 64 KiB. Lines starting with `#`
after trimming are ignored; unknown keys are ignored. Values are trimmed and
control characters are replaced by spaces. Recognized keys:

| Key | Required | Buffer | Default | Meaning |
| --- | --- | --- | --- | --- |
| `id` | yes | 64 bytes | — | Module ID; must match the rules below |
| `name` | no | 128 bytes | `id` | Display name |
| `version` | no | 64 bytes | `unknown` | Human version string |
| `versionCode` | no | 32 bytes | `0` | Version code string (not numerically validated) |
| `author` | no | 128 bytes | empty | Author |
| `description` | no | 256 bytes | empty | Description |

Example:

```ini
id=example-mod
name=Example Module
version=v1.0.0
versionCode=1
author=Your Name
description=Example module for NextSU
```

### Module ID rules

* 1–63 characters.
* First character: ASCII letter or digit.
* Remaining characters: ASCII letters, digits, `_`, `-`, `.`.

IDs are validated wherever they enter the daemon (install, remove, enable,
disable, scan) to prevent path traversal.

## Installation flow

`MODULE_INSTALL <zip-path>` (the CLI passes the path to the daemon; the path
must be readable by the daemon process):

1. The ZIP is validated and extracted into a temporary staging directory
   under `/data/adb/nextsu/modules/`.
2. `module.prop` is parsed and `id` validated.
3. If `<staging>/customize.sh` exists, it is executed. Its stdout/stderr is
   captured (truncated in logs); a non-zero exit (or spawn failure) aborts
   the install and deletes staging.
4. The staging directory is renamed to `<modules>/<id>`. Installing over an
   existing ID fails with `module <id> is already installed`.

Scripts run with:

* working directory: the module directory;
* environment additions: `MODPATH=<module dir>`, `NEXTSU_MODID=<id>`;
* shell: `$NEXTSU_SHELL` if set and executable, else `/system/bin/sh` (or
  `/bin/sh` for host tests);
* a small compatibility prelude defining `ui_print`, `abort`,
  `set_perm`, `set_perm_recursive`;
* stdout+stderr piped back to the daemon and truncated for logging
  (64 KiB capture limit in v0.1).

## ZIP archive restrictions

NextSU uses its own bounded ZIP reader (`userspace/nextsud/src/zip.c`), not
an external unzip tool. Rejections include:

* non-regular files or archives smaller than 22 bytes / larger than 512 MiB;
* missing or malformed end-of-central-directory record;
* ZIP64 archives;
* encrypted entries (general-purpose flag bit 0);
* compression methods other than stored (0) and deflate (8);
* corrupt/truncated deflate streams, size mismatches, or inflated data
  exceeding declared sizes;
* entry names empty, over 1024 bytes, absolute, containing NUL/backslash,
  `.`/`..` traversal components, or resolving outside the staging directory;
* symlink entries and special file types (FIFO, device nodes, sockets);
* per-file size over 128 MiB, total inflated size over 1 GiB.

Regular file permissions are preserved from Unix mode bits when present
(with at least owner read/write), otherwise `0644`. Directories are created
`0755`. Files are opened with `O_NOFOLLOW` in staging.

ZIP entries with non-ASCII names should be UTF-8; no charset conversion is
performed. Encrypted/unsupported archives and split archives are not
supported.

## Removal, enable, disable

* `MODULE_REMOVE <id>`: validates the ID and existence, runs
  `<module>/uninstall.sh` if present (output logged, failures do not block
  removal), then recursively deletes the module directory.
* `MODULE_DISABLE <id>`: creates `<module>/.disable` (empty file).
* `MODULE_ENABLE <id>`: removes `<module>/.disable`.

Changes take effect on the next boot-stage run; scripts currently running
are not signalled.

## Boot stages

`nextsud --stage <stage>` runs once and exits. Supported stages:

| Stage | Script executed for each enabled module |
| --- | --- |
| `post-fs-data` | `<module>/post-fs-data.sh` |
| `service` | `<module>/service.sh` |

Modules are scanned in directory order; each enabled module's script is run
if present, with the same cwd/env/shell rules as `customize.sh`. A failing
script is logged and does not stop later modules. v0.1's boot loader only
loads `nextsu.ko`; it does not start `nextsud` or run these stages. Device
integrators must call them from their boot integration (see
[installation.md](installation.md#step-5--start-the-daemon-and-boot-stages)).

## Limitations / roadmap

* No overlay mounting of module `system/` trees yet.
* No module update-in-place (remove then install).
* No enable/disable UI in the manager app.
* Scripts cannot request a reboot or perform magic mount operations in
  v0.1; only standard shell commands and the helper prelude are available.
