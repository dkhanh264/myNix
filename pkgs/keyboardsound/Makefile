CXX ?= g++
PKG_CONFIG ?= pkg-config

PREFIX ?= /usr/local
PROFILES_DIR ?= $(PREFIX)/share/keyboardsound/sounds/profiles

PULSE_CFLAGS := $(shell $(PKG_CONFIG) --cflags libpulse)
PULSE_LIBS := $(shell $(PKG_CONFIG) --libs libpulse)

CXXFLAGS ?= -O2
CXXFLAGS += -std=c++20 -Wall -Wextra -Wpedantic -pthread $(PULSE_CFLAGS) \
            -DKEYBOARDSOUND_DEFAULT_PROFILES_DIR=\"$(PROFILES_DIR)\"
LDFLAGS += -pthread $(PULSE_LIBS) -lm

SRCS := \
	src/wav_audio.cpp \
	src/audio_engine.cpp \
	src/input_monitor.cpp \
	src/config.cpp \
	src/ipc.cpp \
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
