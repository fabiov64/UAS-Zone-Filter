# Makefile — UAS Zone Filter (C/ObjC port)
# Builds a native, double-clickable macOS .app with the Xcode command-line
# tools (clang). No third-party libraries required.
# Requires macOS 11+ (uses Cocoa + WebKit for the native window).
#
#   make           build the .app bundle (build_MacOS/UAS Zone Filter.app)
#   make run       build and launch it
#   make bin       build just the command-line binary
#   make convert   build and run a headless ED-269 -> ED-318 conversion
#                  (override with: make convert IN=foo.json OUT=bar.json)
#   make clean     remove build artifacts

CC      := clang
CFLAGS  := -O2 -Wall -Wextra -std=gnu11 -fobjc-arc
LDFLAGS := -framework Cocoa -framework WebKit
SRC     := main.m json.c core.c gzip.c
HDR     := json.h core.h gzip.h

APP_NAME := UAS Zone Filter
BIN_NAME := uaszonefilter
BUILD    := build_MacOS
BIN      := $(BUILD)/$(BIN_NAME)
APPDIR   := $(BUILD)/$(APP_NAME).app

# Optional custom icon: drop an AppIcon.icns next to this Makefile and it gets
# bundled automatically.
ICON := AppIcon.icns

.PHONY: all app bin run convert clean

all: app

bin: $(BIN)

$(BIN): $(SRC) $(HDR)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ $(SRC) $(LDFLAGS)

app: $(BIN) Info.plist
	rm -rf "$(APPDIR)"
	mkdir -p "$(APPDIR)/Contents/MacOS"
	mkdir -p "$(APPDIR)/Contents/Resources"
	cp "$(BIN)" "$(APPDIR)/Contents/MacOS/$(BIN_NAME)"
	cp Info.plist "$(APPDIR)/Contents/Info.plist"
	@if [ -f "$(ICON)" ]; then cp "$(ICON)" "$(APPDIR)/Contents/Resources/AppIcon.icns"; \
	  echo "Bundled custom icon."; else echo "No AppIcon.icns found (using default icon)."; fi
	@/usr/bin/touch "$(APPDIR)"
	@echo "Built \"$(APPDIR)\" — double-click it in Finder to launch."

run: app
	open "$(APPDIR)"

IN  ?= ../ED-269.json
OUT ?= filtered.json
convert: $(BIN)
	"$(BIN)" --convert "$(IN)" "$(OUT)"

clean:
	rm -rf $(BUILD)
