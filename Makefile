# FalloutNVVE: a plain libnx homebrew NRO.
# DEVKITPRO is set by build.sh (the toolchain install on this machine).
ifeq ($(strip $(DEVKITPRO)),)
$(error "Please set DEVKITPRO in your environment, or run ./build.sh")
endif

TOPDIR     := $(CURDIR)
LIBNX      := $(DEVKITPRO)/libnx
PORTLIBS   := $(DEVKITPRO)/portlibs/switch
TARGET     := FalloutNVVE
BUILD      := build
ICON       := icon.jpg

ARCH       := -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE
INCLUDES   := -I$(TOPDIR)/src \
              -I$(LIBNX)/include -I$(PORTLIBS)/include
DEFINES    := -D__SWITCH__
CFLAGS     := -g -Wall -O2 -ffunction-sections $(ARCH) $(DEFINES) $(INCLUDES)
CXXFLAGS   := $(CFLAGS) -std=gnu++20
LDFLAGS    := -specs=$(LIBNX)/switch.specs -g $(ARCH) \
              -Wl,-Map,$(BUILD)/$(TARGET).map \
              -L$(LIBNX)/lib -L$(PORTLIBS)/lib
LIBS       := -lnx

CXX        := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-g++
CC         := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-gcc
ELF2NRO    := $(DEVKITPRO)/tools/bin/elf2nro

CPP_SOURCES := src/main.cpp src/fnv_save.cpp

C_SOURCES :=

OBJECTS := $(CPP_SOURCES:%=$(BUILD)/%.o) $(C_SOURCES:%=$(BUILD)/%.o)
DEPS    := $(OBJECTS:.o=.d)

all: $(TARGET).nro

$(TARGET).nro: $(TARGET).elf $(ICON)
	$(ELF2NRO) $< $@ --icon=$(ICON)

$(TARGET).elf: $(OBJECTS)
	$(CXX) $(LDFLAGS) -o $@ $(OBJECTS) $(LIBS)

$(BUILD)/%.cpp.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/%.c.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

-include $(DEPS)

clean:
	rm -rf $(BUILD) $(TARGET).elf $(TARGET).nro

.PHONY: all clean
