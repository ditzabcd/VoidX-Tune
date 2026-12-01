# VoidX-Tune

CLI power tuner, SVI2 MSR CPU undervolter, and `amdgpu` DPM controller for AMD Stoney Ridge (A4-9125, Family 15h Model 70h) on Arch Linux.

Written in C with zero background daemons. Applies register and sysfs changes in a single oneshot execution and exits.

## Requirements

- Linux kernel with `CONFIG_X86_MSR=y`
- `acpi-cpufreq` scaling driver
- `amdgpu` DRM driver
- `gcc` and `make`

## Build and Install

```sh
make
sudo make install
