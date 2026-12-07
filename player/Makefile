# Builds the low-latency player.
#
#   make          build ./player
#   make tests    build the effect test programs in test/
#   make clean    remove build outputs
#
# Needs: g++, make, pkg-config, and the FFmpeg and SDL2 development packages
# (see the README).

TARGET := player
SRCS   := main.cpp decoder.cpp overlay.cpp noise.cpp
OBJS   := $(SRCS:.cpp=.o)

# Test programs that show the effects on their own (see test/*.cpp).
TESTS     := test/overlay_test test/noise_test
TEST_OBJS := $(TESTS:=.o)

DEPS   := $(OBJS:.o=.d) $(TEST_OBJS:.o=.d)

PKGS   := libavformat libavcodec libswscale libavutil sdl2

CXX      ?= g++
CXXFLAGS ?= -O2 -Wall -Wextra
CXXFLAGS += -std=c++17 -pthread $(shell pkg-config --cflags $(PKGS))
LDLIBS   += $(shell pkg-config --libs $(PKGS)) -pthread

.PHONY: all tests clean

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CXX) $(LDFLAGS) -o $@ $^ $(LDLIBS)

tests: $(TESTS)

test/overlay_test: test/overlay_test.o overlay.o
	$(CXX) $(LDFLAGS) -o $@ $^ $(LDLIBS)

test/noise_test: test/noise_test.o noise.o
	$(CXX) $(LDFLAGS) -o $@ $^ $(LDLIBS)

# -MMD -MP also writes .d files, so a change to decoder.hpp rebuilds what includes it.
%.o: %.cpp
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP -c -o $@ $<

clean:
	rm -f $(TARGET) $(OBJS) $(TESTS) $(TEST_OBJS) $(DEPS)

-include $(DEPS)
