all: os.iso

boot.o: boot.asm
	nasm -f elf64 boot.asm -o boot.o

kernel.o: kernel.c
	x86_64-elf-gcc -ffreestanding -mno-red-zone -mcmodel=kernel -fno-pie -O2 -c kernel.c -o kernel.o

kernel.bin: boot.o kernel.o linker.ld
	x86_64-elf-ld -n -T linker.ld -o kernel.bin boot.o kernel.o

os.iso: kernel.bin iso/boot/grub/grub.cfg
	cp kernel.bin iso/boot/kernel.bin
	x86_64-elf-grub-mkrescue -o os.iso iso

run: os.iso
	qemu-system-x86_64 -drive if=pflash,format=raw,readonly=on,file=/opt/homebrew/share/qemu/edk2-x86_64-code.fd -drive format=raw,file=os.iso -m 512M -display cocoa,zoom-to-fit=on

clean:
	rm -f *.o kernel.bin os.iso iso/boot/kernel.bin
