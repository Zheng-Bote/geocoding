# re-geocode pkg-config example

---

<!-- START doctoc generated TOC please keep comment here to allow auto update -->
<!-- DON'T EDIT THIS SECTION, INSTEAD RE-RUN doctoc TO UPDATE -->
**Table of Contents**

- [Usage via pkg-config (for Makefiles or Terminal)](#usage-via-pkg-config-for-makefiles-or-terminal)
  - [A. Directly in the Terminal (Quick & Dirty)](#a-directly-in-the-terminal-quick--dirty)
  - [B. Integration into a classic Makefile](#b-integration-into-a-classic-makefile)

<!-- END doctoc generated TOC please keep comment here to allow auto update -->

---

## Usage via pkg-config (for Makefiles or Terminal)

pkg-config is the standard on Linux systems for querying compiler and linker flags for installed libraries. This assumes that you have run `sudo make install` and (ideally) your CMake configuration has installed a .pc file (or you simply use the paths if they are standard).

**Prerequisite**: The library is located under /usr/local/lib and headers under /usr/local/include.

### A. Directly in the Terminal (Quick & Dirty)

If you want to test a small main.cpp quickly without setting up CMake:

```bash
# regeocode.pc already pulls in libcurl and nlohmann_json as transitive
# requirements, so a single pkg-config call is enough.
g++ -std=c++23 main.cpp -o my_app $(pkg-config --cflags --libs regeocode)
```

### B. Integration into a classic Makefile

If you have a project that still uses Make instead of CMake:

```makefile
CXX      = g++
CXXFLAGS = -std=c++23 -Wall -Wextra -O2 $(shell pkg-config --cflags regeocode)
# Link libraries: regeocode plus its transitive dependencies (libcurl,
# nlohmann_json) as declared in regeocode.pc
LIBS     = $(shell pkg-config --libs regeocode)

TARGET   = my_app
SRC      = main.cpp

all: $(TARGET)

$(TARGET): $(SRC)
	$(CXX) $(CXXFLAGS) -o $(TARGET) $(SRC) $(LIBS)

clean:
	rm -f $(TARGET)
```

```bash
g++ main.cpp $(pkg-config --cflags --libs regeocode)
```
