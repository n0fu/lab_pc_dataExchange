CXXFLAGS = -std=c++17 -Wall -Wextra -O3 -g -fno-omit-frame-pointer -fno-optimize-sibling-calls
node: node.cpp config.hpp autostart.o
	$(CXX) $(CXXFLAGS) -static -o node node.cpp autostart.o
autostart.o: autostart.c config.h autostart.h ethernet.h
	$(CC) -std=c17 -D_GNU_SOURCE -Wall -O2 -c autostart.c
fuzz: node
	python3 fuzz.py
.PHONY: fuzz
