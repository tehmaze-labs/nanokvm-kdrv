<!-- SPDX-License-Identifier: GPL-2.0-only -->
# nanokvm-kdrv

Open-source builds of two kernel modules that the Sipeed NanoKVM ships only as
binaries: the HDMI capture receiver `soph_mipi_rx` and the video encoder driver
`soph_vc_driver`.

The NanoKVM runs on a Sophgo SG2002 with Linux 5.10.4. Both modules are based
on GPL source that Sophgo and Sipeed have published, but the exact source of
the shipped binaries is not public. This repository keeps that vendor source
unchanged and adds short patch series that reproduce what the shipped modules
do differently, so you can build both modules yourself.

> [!NOTE]
> This is an independent project. It is not affiliated with or endorsed by
> Sipeed or Sophgo.

| Driver | What it does | Status | Latest release |
|---|---|---|---|
| `soph_mipi_rx` | Receives the MIPI CSI-2 stream from the HDMI bridge; reports bridge interrupts through `/proc/lt_int` | Matches the stock module on a NanoKVM Cube | `mipi-rx-v1` |
| `soph_vc_driver` | H.264, H.265 and Motion JPEG encoder channels | Matches the stock module on a NanoKVM Cube, with fixes for failed creates | `vc-driver-v2` |

## Compatibility

The modules are built for the NanoKVM kernel, with vermagic
`5.10.4-tag- preempt mod_unload riscv`. They were tested on a NanoKVM Cube
running NanoKVM application 2.5.4, against the stock modules of that image.
Other NanoKVM models with the same kernel are likely to work but have not been
tested.

## Trying a release on a NanoKVM

These steps load a module from RAM, as in the tests on the Cube. Nothing on
the device's storage changes, so a restart brings back the stock module.
Permanent installation has not been tested and is not covered here.

> [!WARNING]
> The NanoKVM console is unavailable while the NanoKVM server is stopped. Try
> this on a device you can reach in another way, and not on one that manages a
> machine you depend on.

Before starting, you need:

- SSH access as root to the NanoKVM.
- The release assets from the
  [releases page](https://github.com/tehmaze-labs/nanokvm-kdrv/releases):
  the module (`.ko`) and `SHA256SUMS`.

1. Check the download on your computer:

   ```sh
   sha256sum -c --ignore-missing SHA256SUMS
   ```

2. Copy the module to the NanoKVM's RAM disk:

   ```sh
   scp soph_vc_driver.ko root@NANOKVM_ADDRESS:/tmp/
   ```

3. On the NanoKVM, keep the software watchdog fed. When `/etc/kvm/watchdog` or
   `/tmp/watchdog` exists, the `kvm_system` service restarts the device once
   `/tmp/nanokvm_wd` has been missing for about 10 seconds, and the NanoKVM
   server normally recreates it. This loop takes over while the server is
   stopped:

   ```sh
   ( while :; do : > /tmp/nanokvm_wd; sleep 1; done ) &
   ```

4. Stop the NanoKVM server, which holds the video devices open:

   ```sh
   killall -INT NanoKVM-Server
   ```

5. Swap the module. For the encoder driver, pass the stock parameters:

   ```sh
   rmmod soph_vc_driver
   insmod /tmp/soph_vc_driver.ko MaxVencChnNum=9 MaxVdecChnNum=9
   ```

   For the capture receiver:

   ```sh
   rmmod soph_mipi_rx
   insmod /tmp/soph_mipi_rx.ko
   ```

   `dmesg` shows the module loading. `lsmod` lists it with the same name as the
   stock module.

6. Run your tests. To return to the stock module, restart the NanoKVM.

## soph_mipi_rx

The NanoKVM's `soph_mipi_rx` is the vendor's camera interface driver
(`osdrv/interdrv/v2/cif` in Sipeed's LicheeRV-Nano-Build) with two additions.

The HDMI-to-MIPI bridge signals changes on GPIO 353 ("LT-INT"). The module
counts its edges, adding 10 when the line reads low and 1 when it reads high,
and the NanoKVM software reads and resets the counter through `/proc/lt_int`.
The second addition is the sensor reset for link 0, which the module fixes at
GPIO 361.

The series also fixes a vendor bug. The driver never released the reset GPIO,
so a reload of the module silently skipped the MIPI PHY reset setup. The fix
uses `devm_gpio_request`, which the kernel releases on unload. It cannot be
observed on a NanoKVM: the stock module loads at boot and keeps the line for as
long as the device runs.

On a NanoKVM Cube, this module behaved the same as the stock module in every
check: interrupt and GPIO setup, the `/proc/lt_int` format and write handling,
the counter values on a real HDMI unplug and replug, and clean removal and
reload.

| Parameter | Default | Description |
|---|---|---|
| `lt_int_gpio` | `353` | Global GPIO number of the bridge interrupt line. Read-only. |
| `lt_int_log` | `Y` | Log each bridge interrupt (`LT6911--:-- INT!!##`), rate-limited. |
| `snsr_rst_gpio` | `361` | Link 0 sensor reset GPIO, or `-1` for none. Read-only. |

## soph_vc_driver

The NanoKVM's `soph_vc_driver` is Sophgo's open-source video codec driver
(`interdrv/v2/cvi_vc_drv` in osdrv) with Sipeed's changes. It drives the H.264,
H.265 and Motion JPEG encoders.

Patches 1 to 9 make the vendor source match the shipped module. They set the
module name, remove the vendor's smart-coding and smart-ROI features, switch
to Sipeed's motion-information layout, add the H.265 ROI functions, and match
the JPEG wait, poll and stop behaviour.

Patches 10 to 13 depart from the shipped module on purpose, and only where
something has already failed. On the shipped module, a Motion JPEG get-stream
that times out (after 2 seconds without a picture) leaves the channel's JPEG
instance pending, and destroying the channel does not release it. Every later
Motion JPEG create then fails inside the driver with error 0x9 ("Open Encode
Device fail, ret 9" in the kernel log) but still returns 0, and destroying
that channel oopses the kernel.

- Patch 10 stops the oops on destroy.
- Patch 11 makes a failed JPEG encoder open return an error from the create.
- Patch 12 makes any create whose encoder open fails leave no channel behind,
  so the channel number can be created again. This also covers H.264 and
  H.265 creates, for example when the encoder firmware is missing.
- Patch 13 releases the pending instance when its channel is destroyed, so
  the next create works.

Patch 14 sets the module version. `/sys/module/soph_vc_driver/version` reads
`nanokvm-vc-driver-v2`; the shipped module has no version file. Software
that works around the half-failed create can check this file and skip its
workaround.

On a NanoKVM Cube with live HDMI input, `vc-driver-v1` behaved the same as
the stock module:

- Every encoder request returned the same result code and copied the same
  number of bytes, including unknown requests and empty channels.
- Motion JPEG pictures had byte-identical sizes.
- H.264 streams had the same structure, SPS and VUI.
- Request IDR from a second process worked the same way.
- `poll` readiness matched, including the shipped module's JPEG behaviour.
- With the firmware file missing, channel creation failed the same way.
- Get-stream latency stayed within the stock module's spread.

`vc-driver-v2` changes only failure paths and the version, and its request
results matched the stock module again. A test build that forces the JPEG open to fail confirmed the failure paths:
the create returns an error, every request on that channel number returns
"not created", a recreate works, and nothing oopses. One difference remains:
after a channel is destroyed while its instance is pending, the next
channel's first get-stream without a picture returns the timeout error at
once instead of after 2 seconds. Later get-streams wait as usual.

The module needs the stock `soph_vcodec`, `soph_jpeg`, `soph_base` and
`soph_sys` modules, which stay loaded. Load it with the stock parameters
`MaxVencChnNum=9 MaxVdecChnNum=9`.

## Building from source

The build runs in a Docker container with the cross compiler, and produces
modules with the NanoKVM kernel's vermagic. It is reproducible: a release
module comes out byte for byte the same from the public LicheeRV Nano
defconfig as from the NanoKVM image's own kernel config.

Before starting, you need:

- Docker.
- A sparse checkout of Sipeed's
  [LicheeRV-Nano-Build](https://github.com/sipeed/LicheeRV-Nano-Build) at
  commit `a4d86224`, with `linux_5.10`, `build/boards` and `osdrv`, in
  `third_party/LicheeRV-Nano-Build`.

To build `soph_mipi_rx`:

1. Build the container image (Debian bullseye, gcc 10.2 riscv64 cross
   compiler):

   ```sh
   tools/build-env.sh image
   ```

2. Prepare the kernel tree (5.10.4-tag-, from the LicheeRV Nano defconfig):

   ```sh
   tools/build-env.sh prepare
   ```

3. Check out the vendor and patch branches as worktrees:

   ```sh
   git worktree add build/wt/sipeed vendor/sipeed-interdrv
   git worktree add build/wt/mipi-rx nanokvm/mipi-rx
   ```

4. Build the vendor `base` module, whose symbols the driver needs:

   ```sh
   tools/build-env.sh module build/wt/sipeed/osdrv/interdrv/v2/base CHIP_CODE=mars CVIARCH_L=mars
   ```

5. Build the driver:

   ```sh
   tools/build-env.sh module build/wt/mipi-rx/osdrv/interdrv/v2/cif CHIP_CODE=mars CVIARCH_L=mars \
       "KBUILD_EXTRA_SYMBOLS='/work/build/wt/sipeed/osdrv/interdrv/v2/base/Module.symvers'"
   ```

   The result is `build/wt/mipi-rx/osdrv/interdrv/v2/cif/soph_mipi_rx.ko`.

To build `soph_vc_driver`, do steps 1 to 4 above, then:

1. Check out the patch branch:

   ```sh
   git worktree add build/wt/vc-driver nanokvm/vc-driver
   ```

2. Build the vendor `sys` and `vcodec` modules:

   ```sh
   tools/build-env.sh module build/wt/sipeed/osdrv/interdrv/v2/sys CHIP_CODE=mars CVIARCH_L=mars
   tools/build-env.sh module build/wt/sipeed/osdrv/interdrv/v2/vcodec CHIP_CODE=mars CVIARCH_L=mars
   ```

3. Build the `jpeg` module. Only its symbol list is used; the build script
   renames the module to `soph_jpeg`, the name of the stock module:

   ```sh
   tools/build-env.sh module build/wt/vc-driver/osdrv/interdrv/v2/jpeg CVIARCH_L=cv181x
   ```

4. Build the driver:

   ```sh
   tools/build-vc-driver.sh
   ```

   The result is `build/wt/vc-driver/osdrv/interdrv/v2/cvi_vc_drv/soph_vc_driver.ko`.

## Repository layout

| Branch | Content |
|---|---|
| `main` | This README, the licence, the build tools and the test programs |
| `vendor/sipeed-interdrv` | Sipeed's `osdrv/interdrv/v2`, imported unchanged |
| `vendor/sophgo-osdrv-5ed7cc2` | Sophgo's osdrv at commit `5ed7cc28`, imported unchanged |
| `vendor/sophgo-osdrv-5ed7cc2-sipeed` | The same, with its shared headers replaced by Sipeed's, unchanged |
| `nanokvm/mipi-rx` | The `soph_mipi_rx` patches, on `vendor/sipeed-interdrv` |
| `nanokvm/vc-driver` | The `soph_vc_driver` patches, on `vendor/sophgo-osdrv-5ed7cc2-sipeed` |

The commit message of each vendor import names its origin and commit. To see
exactly what this project changed:

```sh
git diff vendor/sipeed-interdrv nanokvm/mipi-rx
git diff vendor/sophgo-osdrv-5ed7cc2-sipeed nanokvm/vc-driver
```

Each release carries the patch series as `git format-patch` files, the built
module, `BUILD.txt` (branches, commits, toolchain and vermagic) and
`SHA256SUMS`. The patches apply with `git am` on the matching vendor branch.

## Test programs

`tools/vctest` holds the test programs used to compare `soph_vc_driver` with
the stock module. Build them statically with the cross compiler in the
container, run them on the NanoKVM, and compare the output from each module.

| Program | What it checks |
|---|---|
| `vctest.c` | Request sizes and result codes, unknown requests, empty channels, and the channel lifecycle |
| `idrpoke.c` | Request IDR and the H.264 VUI on a channel that another process is streaming |
| `pollpoke.c` | `poll` on a channel that another process is streaming |
| `polltest.c` | `poll` readiness, with a frame sent by the test itself |
| `jpgfail.c` | Failed Motion JPEG creates: the timeout that causes them, and recovery |

`polltest.c` includes the vendor's uapi headers. Add
`-I build/wt/vc-driver/osdrv/interdrv/v2/include/common/uapi` and
`-I build/wt/vc-driver/osdrv/interdrv/v2/include/chip/mars/uapi` when you
compile it.

## How the patches were made

The patches follow a clean-room process. An analyst examined the shipped
modules and wrote behavioural specifications. The patches were then written
from those specifications and the public GPL source, never from disassembly.
Code comments and commit messages cite the specifications by name and section
(KD-S1, KD-S2). The specifications themselves are not published.

## Licence

GPL-2.0-only, the licence of the vendor code that these patches change. See
[LICENSE.md](LICENSE.md). The vendor files keep their own copyright notices.
