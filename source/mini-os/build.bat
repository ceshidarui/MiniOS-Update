@echo off
setlocal enabledelayedexpansion

REM MiniOS Windows build script.
REM Required tools in PATH: nasm, gcc, ld, objcopy, python, qemu-img.

if not exist build mkdir build

echo [1/7] Assembling MBR...
nasm -f bin src\mbr.asm -o build\mbr.bin
if errorlevel 1 goto :error

echo [2/7] Assembling kernel objects...
nasm -f elf32 src\kernel_entry.asm -o build\kernel_entry.o
if errorlevel 1 goto :error
nasm -f elf32 src\idt.asm -o build\idt_asm.o
if errorlevel 1 goto :error

echo [3/7] Compiling freestanding C objects...
for %%F in (idt kernel vga keyboard ata fat12 shell editor mouse system string) do (
    gcc -m32 -ffreestanding -nostdlib -nostdinc -fno-pic -fno-pie ^
        -fno-stack-protector -fno-builtin -Wall -Wextra -O2 ^
        -Isrc -Isrc\compat ^
        -c src\%%F.c -o build\%%F.o
    if errorlevel 1 goto :error
)

echo [4/7] Linking kernel...
ld -m elf_i386 -T src\kernel.ld -o build\kernel.elf ^
    build\kernel_entry.o build\idt_asm.o build\idt.o build\kernel.o build\vga.o ^
    build\keyboard.o build\ata.o build\fat12.o build\shell.o ^
    build\editor.o build\mouse.o build\system.o build\string.o
if errorlevel 1 goto :error

objcopy -O binary build\kernel.elf build\kernel.bin
if errorlevel 1 goto :error

echo [5/7] Creating FAT12 partitions...
python tools\make_fat12.py --drive C --out build\c.img
if errorlevel 1 goto :error
python tools\make_fat12.py --drive D --out build\d.img
if errorlevel 1 goto :error

echo [6/7] Assembling raw disk...
python tools\build_image.py --mbr build\mbr.bin --kernel build\kernel.bin ^
    --c-image build\c.img --d-image build\d.img --out build\mini-os.raw
if errorlevel 1 goto :error

echo [7/7] Converting to VHDX...
qemu-img convert -f raw -O vhdx -o subformat=fixed ^
    build\mini-os.raw build\mini-os.vhdx
if errorlevel 1 goto :error

echo.
echo Build complete:
echo   build\mini-os.raw
echo   build\mini-os.vhdx
exit /b 0

:error
echo.
echo Build failed. Check the error above.
exit /b 1
