CXX      := clang++
CXXFLAGS := -std=c++17 -O2 -Wall
GAME     := phase1-game/main.cpp

.PHONY: all phase1 phase2 phase3 phase4 test test-game test-cheat test-detection clean
all: phase1 phase2 phase3 phase4

phase1: build/doom
phase2: build/doom_stripped build/doom.asm
phase3: build/hax
phase4: build/doom_ac

build:
	mkdir -p build

build/doom: $(GAME) | build
	$(CXX) $(CXXFLAGS) -o $@ $<
build/doom_stripped: build/doom
	strip -o $@ $<
build/doom.asm: build/doom_stripped
	otool -tvV $< > $@
build/hax: phase3-cheat/hax.cpp | build
	$(CXX) $(CXXFLAGS) -o $@ $<
build/doom_ac: phase4-detection/doom_ac.cpp phase4-detection/anticheat.h $(GAME) | build
	$(CXX) $(CXXFLAGS) -o $@ $<
build/hax_test: phase3-cheat/hax_test.cpp phase3-cheat/hax.cpp $(GAME) | build
	$(CXX) -std=c++17 -O2 -o $@ $<
build/ac_test: phase4-detection/ac_test.cpp phase4-detection/doom_ac.cpp phase4-detection/anticheat.h phase3-cheat/hax.cpp $(GAME) | build
	$(CXX) -std=c++17 -O2 -o $@ $<

test: test-game test-cheat test-detection
test-game: build/doom
	build/doom --selftest
test-cheat: build/hax_test
	build/hax_test
test-detection: build/ac_test
	build/ac_test

clean:
	rm -rf build
