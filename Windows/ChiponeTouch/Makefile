# Cross-compile KMDF driver with clang-cl + Windows SDK/WDK from NuGet
# Requires: clang, lld, python3, nuget (or download SDK/WDK zips)

SDK_VERSION = 10.0.19041.4
WDK_VERSION = 10.0.28000.3231

SDK_URL = https://api.nuget.org/v3-flatcontainer/microsoft.windows.sdk.cpp.arm64/$(SDK_VERSION)/microsoft.windows.sdk.cpp.arm64.$(SDK_VERSION).nupkg
WDK_URL = https://api.nuget.org/v3-flatcontainer/microsoft.windows.wdk.arm64/$(WDK_VERSION)/microsoft.windows.wdk.arm64.$(WDK_VERSION).nupkg

BUILD_DIR = build
SDK_DIR = $(BUILD_DIR)/sdk
WDK_DIR = $(BUILD_DIR)/wdk

CLANG_CL = clang-cl
LLD_LINK = lld-link

# ARM64 target
TARGET = aarch64-windows-msvc

# Include paths
INCLUDES = -I. \
  -I"$(SDK_DIR)/Include/$(SDK_VERSION)/ucrt" \
  -I"$(SDK_DIR)/Include/$(SDK_VERSION)/um" \
  -I"$(SDK_DIR)/Include/$(SDK_VERSION)/shared" \
  -I"$(SDK_DIR)/Include/$(SDK_VERSION)/winrt" \
  -I"$(WDK_DIR)/Include/$(WDK_VERSION)/km" \
  -I"$(WDK_DIR)/Include/$(WDK_VERSION)/km/crt" \
  -I"$(WDK_DIR)/Include/$(WDK_VERSION)/km/wdf" \
  -I"$(WDK_DIR)/Include/$(WDK_VERSION)/shared" \
  -I"$(WDK_DIR)/Include/$(WDK_VERSION)/um"

# Compiler flags
CFLAGS = -target $(TARGET) -m64 \
  -D_KERNEL_MODE -DWINAPI_FAMILY=WINAPI_FAMILY_DESKTOP_APP \
  -DNTDDI_VERSION=0x0A000006 -D_WIN32_WINNT=0x0A00 \
  -DPOOL_TAGGING=1 -DBINARY_COMPATIBLE=1 \
  -DNT_PROCESS -DNT_INSTANTIATE_KM_IMPORTS \
  -Wno-microsoft -Wno-invalid-source-encoding \
  -fno-exceptions -fno-rtti -fshort-wchar \
  -O2 -DNDEBUG

# Linker flags
LDFLAGS = -target $(TARGET) -m64 \
  -subsystem:native,10.0 -entry:DriverEntry \
  -dll -nodefaultlib \
  -libpath:"$(SDK_DIR)/Lib/$(SDK_VERSION)/ucrt/arm64" \
  -libpath:"$(SDK_DIR)/Lib/$(SDK_VERSION)/um/arm64" \
  -libpath:"$(WDK_DIR)/Lib/$(WDK_VERSION)/km/arm64" \
  -libpath:"$(WDK_DIR)/Lib/$(WDK_VERSION)/km/wdf/arm64" \
  ntoskrnl.lib wdf.lib vhfkm.lib hal.lib

all: $(BUILD_DIR)/ChiponeTouch.sys

$(BUILD_DIR)/ChiponeTouch.sys: ChiponeTouch.c | $(BUILD_DIR) setup-sdk
	$(CLANG_CL) $(CFLAGS) $(INCLUDES) -c ChiponeTouch.c -o $(BUILD_DIR)/ChiponeTouch.obj
	$(LLD_LINK) $(LDFLAGS) $(BUILD_DIR)/ChiponeTouch.obj -out:$@

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

setup-sdk:
	@if [ ! -d "$(SDK_DIR)" ] || [ ! -d "$(WDK_DIR)" ]; then \
		mkdir -p $(BUILD_DIR); \
		echo "Downloading Windows SDK..."; \
		wget -q -O $(BUILD_DIR)/sdk.nupkg "$(SDK_URL)" || exit 1; \
		cd $(BUILD_DIR) && unzip -q sdk.nupkg -d sdk && rm sdk.nupkg; \
		echo "Downloading WDK..."; \
		wget -q -O $(BUILD_DIR)/wdk.nupkg "$(WDK_URL)" || exit 1; \
		cd $(BUILD_DIR) && unzip -q wdk.nupkg -d wdk && rm wdk.nupkg; \
	fi

clean:
	rm -rf $(BUILD_DIR)

.PHONY: all clean setup-sdk