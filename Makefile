-include codesign.env

CC = clang
CFLAGS = -Wall -Wextra -O2 -fPIC -std=c11
LDFLAGS = -bundle -framework CoreAudio -framework CoreFoundation
ARCH_FLAGS = -arch x86_64 -arch arm64
CODESIGN_IDENTITY ?= -

SRC = src/vudio.c
DRIVER_NAME = Vudio
DRIVER_BUNDLE = $(DRIVER_NAME).driver
INSTALL_DIR = /Library/Audio/Plug-Ins/HAL
BUILD_DIR = build

.PHONY: all clean install uninstall

all: $(BUILD_DIR)/$(DRIVER_BUNDLE)

$(BUILD_DIR)/$(DRIVER_BUNDLE): $(SRC) resources/Info.plist
	@mkdir -p $(BUILD_DIR)/$(DRIVER_BUNDLE)/Contents/MacOS
	@cp resources/Info.plist $(BUILD_DIR)/$(DRIVER_BUNDLE)/Contents/
	$(CC) $(CFLAGS) $(ARCH_FLAGS) $(LDFLAGS) -o $(BUILD_DIR)/$(DRIVER_BUNDLE)/Contents/MacOS/$(DRIVER_NAME) $(SRC)
	codesign --force --deep --options runtime --sign "$(CODESIGN_IDENTITY)" $(BUILD_DIR)/$(DRIVER_BUNDLE)

clean:
	rm -rf $(BUILD_DIR)

install: all
	sudo mkdir -p $(INSTALL_DIR)
	sudo rm -rf $(INSTALL_DIR)/$(DRIVER_BUNDLE)
	sudo cp -R $(BUILD_DIR)/$(DRIVER_BUNDLE) $(INSTALL_DIR)/
	sudo chown -R root:wheel $(INSTALL_DIR)/$(DRIVER_BUNDLE)
	sudo killall coreaudiod
	@echo "Vudio installed. Check System Settings > Sound > Output."

uninstall:
	sudo rm -rf $(INSTALL_DIR)/$(DRIVER_BUNDLE)
	sudo killall coreaudiod
	@echo "Vudio uninstalled."
