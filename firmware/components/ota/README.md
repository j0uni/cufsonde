<!-- SPDX-License-Identifier: GPL-3.0-or-later -->

# Firmware updates

The Firmware page can check GitHub Releases. Choose **Stable** for the latest
stable release or **Nightly** for the `nightly` prerelease. Stable checks every
seven days by default. Change the interval to any value from one to thirty days.
Nightly checks every day. The first automatic check after start waits at least five to fifteen minutes.
The receiver also remembers the last check for each channel when it has UTC
time, so a restart does not bring the next regular check forward.

**Check now** looks for a release even when **Update by itself** is off.
**Install now** installs an available release. Reception takes priority. The
receiver waits when it hears a sonde and stops a download if one is heard.
The same page accepts local `firmware.bin` and `webui.bin` uploads.

## What is verified

The updater starts at the repository's Stable or Nightly download URL. It
follows up to five HTTPS redirects to `github.com` and subdomains of
`githubusercontent.com`, using the ESP-IDF certificate bundle. A missing
manifest is shown as no release yet.

The four files for a target are `<target>-firmware.bin`,
`<target>-webui.bin`, `<target>-manifest.sig` and `<target>-manifest.txt`.
The manifest is one line with a final newline.

```text
CUF2 <variant> <prod|dev> <sequence> <version> <firmware size> <firmware SHA-256> <pages size> <pages SHA-256>
```

The sequence is UTC minutes since 1970 at build time. Both sizes count the
whole files. The signature is DER ECDSA P-256 over the SHA-256 of exactly
the manifest bytes. The device verifies it with the key built into the
firmware. Same-channel updates require a higher sequence. When changing
channels, the first valid image from the other channel can have a smaller
sequence. The updater skips the running image and digests recorded as failed.

The firmware download goes to the inactive app slot. The signed digest and
ESP image checks must pass before the boot selection changes. The device
restarts when idle. `App::checkTrial` keeps the updated image once it has run
for 60 seconds and its web server is reachable. A reset during the trial, or
failure to become reachable by five minutes, returns to the previous firmware.

The previous web pages remain available during the trial and the download of
the matching pages. The updater checks the signed full file before replacing
them. The web server pauses briefly while LittleFS is replaced. If the
download of the pages fails, the receiver retries about every 15 minutes while
online and idle. A failed check or firmware download is tried again after an hour. The Stable pages come from the firmware's version tag. Nightly pages
are archived separately by digest, so they can be fetched after the next
nightly is published.

## Provisioning the release key

Run `scripts/release-key.sh <directory outside the repository>` once and follow
its two printed steps. Commit only `firmware/release-key.pub.pem`, and put the
private key in the `CUF_RELEASE_KEY` GitHub Actions secret. A build without the
public file shows “This build cannot update itself.” Install a build with
that key over USB or use the existing Firmware upload first.

The Stable workflow runs on demand from `main` and takes a version such as
`0.3.0`. It publishes the tested build as `v0.3.0`, with generated release
notes. The Nightly workflow runs on a schedule or on demand from `main` when
there are new commits. It keeps the fixed `nightly` prerelease mutable. Each
workflow runs the test gate, builds the target packages, selects the installable
ones, signs them and verifies the manifests against the tracked public key.
Publishing puts the manifests in place last. Keep the digest-named Nightly
page archives for receivers that may still need them. GitHub's immutable
releases setting must allow replacement of the fixed Nightly assets.

For offline signing, pass the target package directory to
`scripts/fw-sign.py` with `--key`, `--pubkey` and `--out`. A package
contains both signed files. When signing a bare app image, pass its
`webui.bin` with `--pages`. To produce a build with a release sequence,
set `CONFIG_CUF_OTA_SEQUENCE` in a `CUF_EXTRA_DEFAULTS` fragment and use
a fresh `CUF_BUILD_ROOT`. Set `CONFIG_CUF_OTA_NIGHTLY=y` in the fragment
for a Nightly build, and use `CUF_RELEASE_VERSION` for the firmware version.

## Checks and limits

`scripts/cuf-test.sh` exercises the policy and transfers on the host. The
signing round trip uses throw-away keys. `scripts/fw-check-ota-build.sh`
builds and verifies a temporary keyed fixture. Never flash that fixture.

The updater uses one priority 1 worker with an 8192-byte stack. It runs only
during work. Before allocating the task, it requires 56 KiB of free internal
heap. It checks for 48 KiB free inside the task before each HTTPS connection,
including an 18 KiB contiguous block for TLS. The download uses a shared
4 KiB flash buffer and releases it before final verification and activation.
Only one TLS connection is open at a time.

The HTTPS path, real memory use, radio timing, trial and rollback, and
recovery from loss of power while writing the single LittleFS partition
still need device testing.
