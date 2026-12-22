# EDK2 MdePkg minimal header subset

- Source: minimal include closure of `MdePkg/Include` headers from TianoCore EDK2, imported verbatim from the repository author's prior UEFI application project (`uefi-application-with-Cmake/include`).
- License: `BSD-2-Clause-Patent` (see `License.txt` in this directory; individual headers retain their original copyright and SPDX headers).
- Included headers (29 headers + `License.txt`): only the closure required by `boards/x86_64_qemu/uefi/boot_loader.c` (`Uefi.h`, `Protocol/LoadedImage.h`, `Protocol/SimpleFileSystem.h`, `Guid/FileInfo.h`, `Guid/Acpi.h`).
