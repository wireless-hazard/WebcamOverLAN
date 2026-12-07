# Builds the Raspberry Pi camera sender. Run on the Raspberry Pi.
#
#   make          build ./sender
#   make clean    remove build outputs
#
# Needs: g++, make, pkg-config and libcamera-dev (see the README).

TARGET := sender
SRCS   := sender.cpp
OBJS   := $(SRCS:.cpp=.o)
DEPS   := $(OBJS:.o=.d)

PKGS   := libcamera

CXX      ?= g++
CXXFLAGS ?= -O2 -Wall -Wextra
CXXFLAGS += -std=c++17 -pthread $(shell pkg-config --cflags $(PKGS))
LDLIBS   += $(shell pkg-config --libs $(PKGS)) -pthread

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CXX) $(LDFLAGS) -o $@ $^ $(LDLIBS)

# -MMD -MP also writes .d files, so header changes trigger a rebuild.
%.o: %.cpp
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP -c -o $@ $<

clean:
	rm -f $(TARGET) $(OBJS) $(DEPS)

-include $(DEPS)
