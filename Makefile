CXX      = g++
CXXFLAGS = -std=c++17 -Wall -Wextra -Wpedantic -O2 -g
LDFLAGS  = -pthread
GTK      = $(shell pkg-config --cflags --libs gtk+-3.0 webkit2gtk-4.1 2>/dev/null)

# Terminal server
server: server.cpp
	$(CXX) $(CXXFLAGS) -o $@ $< $(LDFLAGS)

# Desktop app: same server.cpp, run on a pthread inside a GTK window
app: app.cpp server.cpp
	@pkg-config --exists gtk+-3.0 webkit2gtk-4.1 || \
	  (echo "Missing libs. Run: sudo apt install libwebkit2gtk-4.1-dev"; exit 1)
	$(CXX) $(CXXFLAGS) -DTHREADFORGE_EMBED -o threadforge app.cpp server.cpp $(GTK) $(LDFLAGS)

all: server app

clean:
	rm -f server threadforge

test: server
	./test.sh

.PHONY: all clean test
