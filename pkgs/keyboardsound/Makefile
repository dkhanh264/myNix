CXX ?= g++
PKG_CONFIG ?= pkg-config

PREFIX ?= /usr/local
PROFILES_DIR ?= $(PREFIX)/share/keyboardsound/sounds/profiles
MOUSE_DIR ?= $(PREFIX)/share/keyboardsound/sounds/mouse
ICONS_DIR ?= $(PREFIX)/share/keyboardsound/icons

PULSE_CFLAGS := $(shell $(PKG_CONFIG) --cflags libpulse)
PULSE_LIBS := $(shell $(PKG_CONFIG) --libs libpulse)
SYSTEMD_CFLAGS := $(shell $(PKG_CONFIG) --cflags libsystemd)
SYSTEMD_LIBS := $(shell $(PKG_CONFIG) --libs libsystemd)

CXXFLAGS ?= -O2
CXXFLAGS += -std=c++20 -Wall -Wextra -Wpedantic -pthread $(PULSE_CFLAGS) $(SYSTEMD_CFLAGS) \
            -DKEYBOARDSOUND_DEFAULT_PROFILES_DIR=\"$(PROFILES_DIR)\" \
            -DKEYBOARDSOUND_DEFAULT_MOUSE_DIR=\"$(MOUSE_DIR)\" \
            -DKEYBOARDSOUND_DEFAULT_ICONS_DIR=\"$(ICONS_DIR)\"
LDFLAGS += -pthread $(PULSE_LIBS) $(SYSTEMD_LIBS) -lm

SRCS := \
	src/wav_audio.cpp \
	src/audio_engine.cpp \
	src/input_monitor.cpp \
	src/config.cpp \
	src/ipc.cpp \
	src/tray_sni.cpp \
	src/main.cpp

OBJS := $(SRCS:.cpp=.o)
TARGET := keyboardsound

.PHONY: all clean install

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(LDFLAGS)

src/%.o: src/%.cpp
	$(CXX) $(CXXFLAGS) -c -o $@ $<

install: $(TARGET)
	install -Dm755 $(TARGET) "$(DESTDIR)$(PREFIX)/bin/$(TARGET)"

clean:
	rm -f $(OBJS) $(TARGET)
