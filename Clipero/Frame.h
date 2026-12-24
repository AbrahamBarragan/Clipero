#pragma once
#include <vector>
#include <cstdint>

struct Frame {
    int ancho;
    int alto;
	std::vector<uint8_t> pixeles;

    Frame(int w, int h) : ancho(w), alto(h), pixeles(w * h * 4) {}
};