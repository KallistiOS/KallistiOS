# KallistiOS Utilities
This directory contains a number of PC-side tools used for a variety of purposes. Some are meant to be used directly by users, while others are called through KallistiOS Makefiles. These utilities are built automatically when KallistiOS is built, and many KallistiOS examples depend upon them to build properly. An example of this would be using `vqenc` to generate textures from image files at build time.

- [**bin2c**](bin2c/): Converts a binary file to a C integer array for inclusion in a source file
- [**bin2o**](bin2o/): Converts a binary file to an object file for linking into a project
- [**build_wrappers**](build_wrappers/): GCC wrapper scripts used by KallistiOS's build system
- [**cmake**](cmake/): CMake configuration files to build KOS projects using CMake
- [**kos-chain**](kos-chain/): Scripts to assist in building compiler toolchains for KallistiOS
- [**dcbumpgen**](dcbumpgen/): Generates PVR bumpmap textures from JPG and PNG files
- [**elf2bin**](elf2bin/): Script to convert ELF files to BIN programs
- [**font2txf**](font2txf/): Creates TXF font files from TTF or OTF fonts
- [**genexports**](genexports/): Scripts used by KallistiOS's build system to generate symbol exports
- [**genromfs**](genromfs/): Generates romfs filesystems for embedding into KOS binaries
- [**gentexfont**](gentexfont/): Creates TXF font files from X11 fonts
- [**kmgenc**](kmgenc/): Stores images as PVR textures in a KMG container
- [**ldscripts**](ldscripts/): Linker scripts used by KallistiOS's build system
- [**makeip**](makeip/): Generates Initial Program bootstrap files (IP.BIN)
- [**naomibintool**](naomibintool/): Builds a NAOMI ROM from ELF or BIN files
- [**naominetboot**](naominetboot/): Uploads a program to a NAOMI NetDIMM
- [**scramble**](scramble/): Scrambles Dreamcast binaries to prepare for loading from disc
- [**version**](version/): A utility to write the KallistiOS version to the header of project files
- [**vqenc**](vqenc/): Compresses image files using the Dreamcast's Vector Quantization algorithm
- [**wav2adpcm**](wav2adpcm/): Converts audio data between WAV and ADPCM formats
