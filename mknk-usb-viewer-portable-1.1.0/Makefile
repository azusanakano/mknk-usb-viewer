.PHONY: all build check clean

all: build

build:
	./portable/build_portable.sh

check: build
	./dist/mknk-usb-viewer-portable-x86_64 --version
	./dist/mknk-usb-viewer-portable-x86_64 --json | python3 -m json.tool >/dev/null
	file ./dist/mknk-usb-viewer-portable-x86_64

clean:
	rm -f ./dist/mknk-usb-viewer-portable-x86_64

