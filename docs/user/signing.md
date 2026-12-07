# Image signing

fuz does not choose or require a signature type: that is the product's own choice, made in its
sysbuild configuration, independent of `CONFIG_FUZ`. This document is for whoever makes that
choice: the options, where they are set, how to generate and store the key, and the one place fuz
itself touches the signing chain, the board check TLV.

Signing protects against a device starting firmware that was not produced by whoever holds the
private key. Without it (`BOOT_SIGNATURE_TYPE_NONE`), MCUboot only checks that an image is
well-formed and matches its own stated hash, which anyone who can write to the second slot can
satisfy.

## Choosing a signature type

Chosen once, for every domain, at the sysbuild level: `choice BOOT_SIGNATURE_TYPE`
(`SB_CONFIG_BOOT_SIGNATURE_TYPE_NONE` / `_RSA` / `_ECDSA_P256` / `_ED25519`), for example in the
product's `sysbuild.conf`:

```
SB_CONFIG_BOOT_SIGNATURE_TYPE_ECDSA_P256=y
```

Set the type explicitly. Zephyr's default is `_RSA`, and some boards change it to `_NONE` in their
own `Kconfig.sysbuild`, so the default depends on the board. With `_RSA` and no key of the
product's own, the image is signed with MCUboot's public development key (`root-rsa-2048.pem`),
which anyone has.

* **ECDSA P-256** and **Ed25519** both run on MCUboot's bundled TinyCrypt by default: no mbedTLS or
  other crypto library needs to be built in. Ed25519 adds a fixed 144 bytes of TLV overhead to the
  image; ECDSA P-256 adds about 150, varying by a couple of bytes because its DER-encoded signature
  depends on the sign bit of two 256-bit integers (see `ecdsa.md` in MCUboot's own `docs/` folder).
  A product that needs the exact figure can read it from a signed image with `imgtool dumpinfo`.
  ECDSA P-256 is the more established of the two in this ecosystem and
  the more likely to have a hardware accelerator on a given MCU, since it is also the common curve
  for TLS; Ed25519 signing is deterministic (no RNG involved), which removes a class of
  implementation mistakes elsewhere, but is newer to MCUboot and needs its own (small, bundled)
  implementation either way.
* **RSA**, at 2048 or 3072 bits (`BOOT_SIGNATURE_TYPE_RSA_LEN`), always needs mbedTLS built in —
  TinyCrypt has no RSA path — and costs the most flash, RAM and verify time of the three, with the
  largest TLV overhead (336 or 464 bytes).

Whichever is chosen, `west build --sysbuild` with `CONFIG_BOOTLOADER_MCUBOOT=y` signs the
application on every build, not only on demand: a product building with `_NONE` already goes
through this step (a hash only); turning on a signature type only changes what goes into the
signature TLV.

## Generating a keypair

The key is a single PEM file, generated once with `imgtool` (it comes with the `mcuboot` west
module, as `scripts/imgtool.py`, or `pip install imgtool`):

```
imgtool keygen -k signing-key.pem -t ecdsa-p256
```

`-t` is `ecdsa-p256`, `ed25519`, `rsa-2048` or `rsa-3072`, matching the chosen signature type. The
file holds the private key, from which imgtool also derives the public key when it needs it;
nothing else needs generating or storing separately. `-p` prompts for a password to encrypt the
file at rest.

Point the build at it, again in `sysbuild.conf`:

```
SB_CONFIG_BOOT_SIGNATURE_KEY_FILE="<path to signing-key.pem>"
```

If this is left unset after turning on a signature type, the build falls back to one of MCUboot's
own sample keys (`root-ec-p256.pem` and similar, inside the `mcuboot` module). These are public,
checked into MCUboot's own repository, and the build prints `WARNING: Using default MCUboot
signing key file, this file is for debug use only and is not secure!` if it detects one of them.
Never ship a build that prints that warning.

## Storing the private key safely

The PEM file is the one thing that lets an image boot on the device: anyone holding it can sign an
image indistinguishable from the product's own. It never belongs in the repository, encrypted or
not (if the repository is ever exposed, the key goes with it), and never only on a developer's
laptop as its one copy.

* Keep the one working copy in a secrets manager, or an HSM or signing service that produces a
  signature without ever exporting the key (see *CI and the build environment* below for what that
  changes in the build).
* If a plain key file is unavoidable, such as a backup copy, encrypt it with `imgtool keygen -p`
  and keep the password secret, apart from the key file. The encrypted key file is for storage
  only. Since imgtool asks for the password at a prompt and has no option for it, an automated
  build, such as CI, cannot sign with it. Decrypt it to a temporary file before the build, and
  delete that file afterwards.
* Watch for it ending up somewhere by accident: the build step that reads it (`imgtool getpub`,
  for MCUboot's own build) only prints the public key, but a build directory that gets archived or
  attached to a bug report can still contain the PEM file itself.

## CI and the build environment

A normal `west build --sysbuild` reads the private key file twice, for two different reasons:
MCUboot's own build reads it once to extract the public half, which it compiles into itself
(`imgtool getpub`, never the private half); the application's build reads it again to
actually sign the application image (`imgtool sign --key`, the private half). Both happen on
whatever machine runs the build, a developer's machine or a CI runner.

GitHub Actions and GitLab CI both keep the key out of the repository and the job's own log, but
need a small step to get it from there to a file `SB_CONFIG_BOOT_SIGNATURE_KEY_FILE` can point at:

* **GitHub Actions**: add the PEM file's content as a repository secret (Settings → Secrets and
  variables → Actions → New repository secret), then add a step to the job's workflow file that
  writes the key to a temporary file before building:

  ```yaml
  - name: Write signing key
    env:
      SIGNING_KEY: ${{ secrets.SIGNING_KEY }}
    run: printf '%s\n' "$SIGNING_KEY" > signing-key.pem
  - name: Build
    run: west build --sysbuild -- -DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=\"$PWD/signing-key.pem\"
  ```

  GitHub masks the secret if it appears in a log, and withholds repository secrets entirely from
  workflows triggered by a pull request from a fork.

* **GitLab CI**: add a CI/CD variable of type **File** (Settings → CI/CD → Variables), with
  **Protected** on. GitLab writes its content to a temporary file for the job and sets the variable
  to that file's path, so no separate write step is needed:

  ```yaml
  build:
    script:
      - west build --sysbuild -- -DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=\"$SIGNING_KEY_FILE\"
  ```

  GitLab cannot mask a PEM file: it masks only values on a single line with no spaces (see
  [Mask a CI/CD variable](https://docs.gitlab.com/ci/variables/#mask-a-cicd-variable)). The job's
  environment holds only the file's path, so the key stays out of the log unless something prints
  the file. To have it masked too, store the key base64-encoded on one line, as a masked variable,
  and decode it to a file in the job (not tested here).

Either still puts the private key on the runner's filesystem for the signing step. Neither snippet
deletes the file afterwards: on a GitHub-hosted or GitLab SaaS runner that doesn't matter, since
the whole virtual machine is destroyed when the job ends. A self-hosted runner is not guaranteed
to clean its workspace between jobs, so add an explicit, unconditional cleanup step there (an `rm
-f` of the file, or of the path in GitLab's `$SIGNING_KEY_FILE`) after the build step, so it also
runs if the build fails. Either way, a later step that uploads the whole workspace as a build
artifact, not just the build output, re-exposes the file even after it has been removed from the
runner.

If the key must never touch the build machine at all, `imgtool sign` also supports signing outside
the build: `--vector-to-sign digest` writes out what needs to be signed instead of a signed image,
and a later `imgtool sign --fix-sig <signature> --fix-sig-pubkey <public key>` run assembles the
final image from a signature produced elsewhere. The runner authenticates to that HSM, KMS or
signing service with a short-lived token instead of holding the key itself — GitHub's and GitLab's
own OIDC federation to a cloud KMS or Vault is the common way to get one. This needs its own build
step, and is only worth the extra complexity once a CI runner holding the key is itself judged too
large a risk.

## Key rotation and compromise

MCUboot (the bootloader) checks a running image's signature against the public key compiled into
it at its own build time. Rotating the key means rebuilding and redeploying MCUboot with the new
public key everywhere the old one runs, before any image signed with the new key can boot
anywhere: there is no revocation list and no second trusted key in this setup, one key baked in at
MCUboot's build time. (Some chips support `BOOT_HW_KEY`, verifying a key appended to each image
against a hash provisioned in hardware instead, which allows more than one key without rebuilding
MCUboot — but that depends on the board having the hardware for it.)

This means treating a suspected key compromise as needing an MCUboot rollout, not only a re-sign
of the application, and keeping MCUboot itself updatable in the field, since that is where the
trust anchor lives.

## How the key flows through the process

One PEM file, set once (`SB_CONFIG_BOOT_SIGNATURE_KEY_FILE`), reaches two different build steps
with two different halves of it:

1. The product's `sysbuild.conf` names the key file and the signature type.
2. Building the **bootloader domain**: MCUboot's own build runs `imgtool getpub` on the key file
   and compiles only the public key into the bootloader binary. This is the trust anchor that ends
   up on the device.
3. Building the **application domain**: after the application links, the build's signing step runs
   `imgtool sign --key <file> ...` on it, using the private half to write the signature TLV. This
   produces the image that gets uploaded to slot 1.
4. At boot, MCUboot reads the signature TLV from whichever slot it is about to start, verifies it
   against the public key from step 2, and only starts (or test-runs) the image if it matches.

fuz plays no part in any of these four steps: it starts after step 4, once an image is already
running.

## The board-check TLV

The one place fuz meets signing is its board check (`CONFIG_FUZ_BOARD_CHECK`, on by default with
mcumgr's image management). Every image carries its board target as a TLV of type `0xa0`
(`CONFIG_FUZ_BOARD_TLV`), added at the same signing step as step 3 above through the application's
own (not sysbuild) Kconfig. fuz makes it the default:

```
CONFIG_MCUBOOT_EXTRA_IMGTOOL_ARGS="--custom-tlv 0xa0 <board target>"
```

with the board target as Zephyr gives `CONFIG_BOARD_TARGET`, for example
`nucleo_g0b1re/stm32g0b1xx`. imgtool puts the TLV in the protected TLV area, so the hash and, with a
signature type, the signature cover it. Unsigned images get it too.

A product that sets `CONFIG_MCUBOOT_EXTRA_IMGTOOL_ARGS` itself must keep
`--custom-tlv 0xa0 <board target>` in it. The build stops if it does not, since fuz erases every
image without it.

When a whole image has been uploaded, fuz compares the TLV with the running firmware's
`CONFIG_BOARD_TARGET`, all of it, the revision included. An image for another board, or without the
TLV (for example one built before the board check), has the sector with its header erased, and fuz
logs a warning (`Image in slot 1 is for <board>, not <board>: erased`). The upload itself has
already succeeded by then, since mcumgr does not let the check refuse it; the client's
`image test` is rejected, as slot 1 holds no image. So an image built without the TLV cannot be
uploaded to a board that has the board check.
